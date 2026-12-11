// Replay one decoded vanilla or mod NIF against the shipping head and fit solver.
#include "../src/metahead-framework/framework_state.h"
#include "../src/metahead-framework/reference_scene.h"
#include <iostream>
#include <chrono>
#include <stdexcept>
#include <d3d11.h>
#include <wrl/client.h>

#include "hair_shadow_depth.h"

using agy_m3::Mat4;
using agy_m3::Vec3;
using namespace metahead_fw;

void check(bool ok,const char* why) { if (!ok) throw std::runtime_error(why); }
void verifyGpuIsolation(const std::vector<std::uint8_t>& rest,const std::vector<std::uint8_t>& a,
                        const std::vector<std::uint8_t>& b) {
    using Microsoft::WRL::ComPtr;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    check(SUCCEEDED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,
        device.GetAddressOf(),nullptr,context.GetAddressOf())),"D3D11 WARP");
    D3D11_BUFFER_DESC desc{};
    desc.ByteWidth=static_cast<UINT>(rest.size()); desc.BindFlags=D3D11_BIND_VERTEX_BUFFER;
    D3D11_SUBRESOURCE_DATA init{}; init.pSysMem=rest.data();
    ComPtr<ID3D11Buffer> original,first,second,readable;
    for (auto** target:{original.GetAddressOf(),first.GetAddressOf(),second.GetAddressOf()})
        check(SUCCEEDED(device->CreateBuffer(&desc,&init,target)),"vertex buffer");
    desc.BindFlags=0; desc.Usage=D3D11_USAGE_STAGING; desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    check(SUCCEEDED(device->CreateBuffer(&desc,nullptr,readable.GetAddressOf())),"readback buffer");
    auto verify=[&](ID3D11Buffer* buffer,const auto& expected) {
        context->CopyResource(readable.Get(),buffer);
        D3D11_MAPPED_SUBRESOURCE m{};
        check(SUCCEEDED(context->Map(readable.Get(),0,D3D11_MAP_READ,0,&m)),"readback");
        bool equal=std::memcmp(m.pData,expected.data(),expected.size())==0;
        context->Unmap(readable.Get(),0); check(equal,"GPU reference isolation");
    };
    verify(first.Get(),rest);verify(second.Get(),rest);
    context->UpdateSubresource(first.Get(),0,nullptr,a.data(),0,0);
    verify(second.Get(),rest);
    context->UpdateSubresource(second.Get(),0,nullptr,b.data(),0,0);
    verify(first.Get(),a); verify(second.Get(),b); verify(original.Get(),rest);
    first=original;
    verify(first.Get(),rest); verify(second.Get(),b);
    second=original; verify(second.Get(),rest);
}
std::vector<std::uint8_t> bytes(const std::filesystem::path& p) {
    std::ifstream file(p,std::ios::binary|std::ios::ate);
    check(bool(file),"cannot open input");
    std::vector<std::uint8_t> data(static_cast<std::size_t>(file.tellg()));
    file.seekg(0); file.read(reinterpret_cast<char*>(data.data()),data.size());
    check(bool(file),"short read");
    return data;
}

#include "external_hair_gameplay.h"

int wmain(int argc,wchar_t** argv) try {
    if (argc>=4 && std::wstring_view(argv[1])==L"--head-shell") {
        std::vector<std::string> names;
        for (int i=3;i<argc;++i) {
            const auto v=std::filesystem::path(argv[i]).u8string();
            names.emplace_back(v.begin(),v.end());
        }
        const auto shell=externalHeadShell(std::wstring_view(argv[2])==L"hidden",unsigned(names.size()),
            [&](unsigned i){return std::string_view(names[i]);});
        std::cout<<(shell==ExternalHeadShell::head?"head":shell==ExternalHeadShell::weighted?"weighted":"other");
        return 0;
    }
    if (argc>=4 && std::wstring_view(argv[1])==L"--body-collider") {
        const auto utf8=[](const wchar_t* text) {
            const auto s=std::filesystem::path(text).u8string();
            return std::string(s.begin(),s.end());
        };
        const auto role=metahead::hairNodeRole(utf8(argv[2]),false);
        const bool visible=std::wstring_view(argv[3])==L"visible" && role==metahead::HairNodeRole::surface;
        std::cout<<(metahead::bodyHairCollider(role,visible,argc-4,[&](std::size_t i){return utf8(argv[i+4]);})?"body":"hair");
        return 0;
    }
    if (argc==4 && std::wstring_view(argv[1])==L"--shadow-depth") return rasterHairDepth(argv[2],argv[3]);
    const bool proxy=argc==7 && std::wstring_view(argv[6])==L"--proxy";
    const bool gameplay=argc==5 && std::wstring_view(argv[2])==L"--gameplay-contact";
    const bool contacts=argc==5 && std::wstring_view(argv[2])==L"--mount-contact";
    const bool withPose=argc==6 || proxy;
    check(argc==3 || ((argc==4 || argc==5) && std::wstring_view(argv[2])==L"--fit-group") || contacts || gameplay || withPose,"expected a pack and fit fixture");
    const std::filesystem::path packDir(argv[1]);
    auto neck=bytes(packDir/L"NeckBasis_G.bin"),sculpt=bytes(packDir/L"SculptBasis.bin");
    agy_m3::CanonicalGeometryPack pack;
    std::string error;
    check(pack.LoadFromMemory(neck.data(),neck.size(),sculpt.data(),sculpt.size(),error),"invalid pack");
    const auto tri=packDir.parent_path().parent_path().parent_path().parent_path()/L"meshes"/L"MetaHeadPacks"/packDir.filename()/
        (pack.parts[0].name+".tri");
    std::vector<std::uint16_t> indices;
    if (std::filesystem::is_regular_file(tri))
        NeckSectionTriangles(bytes(tri),pack.parts[0].restPos,pack.renderVertexClass,&indices);
    std::vector<std::uint16_t> lower;
    const auto triangles=CranialSurfaceTriangles(pack.parts[0].restPos,indices,gameplay ? &lower : nullptr);
    const auto points=[](const std::filesystem::path& file) {
        const auto group=bytes(file);
        check(!group.empty() && group.size()%sizeof(Vec3)==0,"invalid point fixture");
        std::vector<Vec3> cap(group.size()/sizeof(Vec3));
        std::memcpy(cap.data(),group.data(),group.size());
        return cap;
    };
    if (gameplay) { replayGameplayHair(pack,triangles,lower,argv[3],argv[4]);return 0; }
    if (contacts) {
        const auto& face=pack.parts.front().restPos;
        const auto field=ExternalHairContact::build(face,triangles);
        check(bool(field),"receiver contact");
        const auto input=points(argv[3]);
        std::ofstream out(std::filesystem::path(argv[4]),std::ios::binary);
        const std::uint32_t counts[]{std::uint32_t(face.size()),std::uint32_t(triangles.size()),std::uint32_t(input.size())};
        out.write(reinterpret_cast<const char*>(counts),sizeof(counts));
        out.write(reinterpret_cast<const char*>(face.data()),face.size()*sizeof(Vec3));
        out.write(reinterpret_cast<const char*>(triangles.data()),triangles.size()*sizeof(std::uint16_t));
        for (auto v:input) {
            const auto p=pack.restBones[2].TransformPoint(v);
            const Vec3 row[]{p,field->outside(p),field->outside(p,true)};
            out.write(reinterpret_cast<const char*>(row),sizeof(row));
        }
        check(bool(out),"write mount replay");
        return 0;
    }
    if (argc==4 || argc==5) {
        auto cap=points(argv[3]);
        for (auto& v:cap) v=pack.restBones[2].TransformPoint(v);
        ActorCustomizationState fit;
        HairFitQuality q;
        const auto start=std::chrono::steady_clock::now();
        const bool measured=SolveSmartExternalHairAutoFit(cap,pack.parts[0].restPos,fit,nullptr,&q,triangles);
        const double solveMs=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
        if (argc==5 && measured) {
            CranialAntiClipField field;
            BuildCranialAntiClipField(pack.parts[0].restPos,field,triangles);
            Vec3 pivot{},off{}; float scale=1.f;
            EvaluateCrossPackHairTransform(pack.parts[0].restPos,pack.parts[0].restPos,1.f,
                fit.hairFitOffsetY,fit.hairFitOffsetZ,pivot,scale,off,true);
            std::ofstream out(std::filesystem::path(argv[4]),std::ios::binary);
            const auto& face=pack.parts[0].restPos;
            const std::uint32_t counts[3]={std::uint32_t(face.size()),std::uint32_t(triangles.size()),std::uint32_t(cap.size())};
            out.write(reinterpret_cast<const char*>(counts),sizeof(counts));
            out.write(reinterpret_cast<const char*>(&field.center),sizeof(Vec3));
            out.write(reinterpret_cast<const char*>(face.data()),face.size()*sizeof(Vec3));
            out.write(reinterpret_cast<const char*>(triangles.data()),triangles.size()*sizeof(std::uint16_t));
            for (const auto& v:cap) {
                const Vec3 after=TransformHairVertexInCanonicalSpace(v,pivot,scale,off,fit,&field);
                out.write(reinterpret_cast<const char*>(&v),sizeof(v));
                out.write(reinterpret_cast<const char*>(&after),sizeof(after));
            }
            check(bool(out),"write fitted mesh");
        }
        std::cout<<"{\"measured\":"<<(measured?"true":"false")<<",\"vertices\":"<<cap.size()
            <<",\"sectors\":"<<q.measuredSectors<<",\"solve_ms\":"<<solveMs<<",\"push_out\":"<<fit.hairSkullPushOut<<",\"pitch\":"<<fit.hairFitPitchDeg
            <<",\"frontal_sectors\":"<<q.frontalSectors<<",\"front_hover_before\":"<<q.frontHoverBefore<<",\"front_hover_after\":"<<q.frontHoverAfter
            <<",\"rear_sectors\":"<<q.rearSectors<<",\"rear_gap_before\":"<<q.rearGapBefore<<",\"rear_gap_after\":"<<q.rearGapAfter
            <<",\"rear_opening\":"<<q.rearOpening
            <<",\"root_contact_min\":"<<*std::min_element(fit.hairRootContact.begin(),fit.hairRootContact.end())
            <<",\"offset_y\":"<<fit.hairFitOffsetY<<",\"offset_z\":"<<fit.hairFitOffsetZ<<",\"error_before\":"<<q.errorBefore
            <<",\"error_after\":"<<q.errorAfter<<",\"penetration_before\":"<<q.insideBefore
            <<",\"penetration_after\":"<<q.insideAfter<<",\"penetration_after_surface\":"<<q.insideAfterSurface<<",\"hover_before\":"<<q.hoverBefore<<",\"hover_after\":"<<q.hoverAfter
            <<",\"scalp_triangles\":"<<triangles.size()/3<<"}";
        return 0;
    }
    auto fixture=bytes(argv[2]);
    std::size_t at=0;
    auto read=[&]<class T>(T& value) {
        check(at+sizeof(value)<=fixture.size(),"truncated fixture");
        std::memcpy(&value,fixture.data()+at,sizeof(value)); at+=sizeof(value);
    };
    std::uint64_t desc{}; std::uint32_t n{},stride{},dynamic{};
    Mat4 sourceToAnchor{}, anchorToSource{};
    read(desc); read(n); read(stride); read(dynamic); read(sourceToAnchor); read(anchorToSource);
    check(n && stride>=12 && std::size_t(n)*stride==fixture.size()-at,"invalid fixture length");
    check(dynamic || metahead::hasSseHairPositions(desc),"invalid static float3 attributes");
    const auto forward=pack.restBones[2]*sourceToAnchor;
    const auto& head=pack.restBones[2];
    Mat4 invHead{};
    const float s2=head.m[0][0]*head.m[0][0]+head.m[1][0]*head.m[1][0]+head.m[2][0]*head.m[2][0];
    for (int i=0;i<3;++i) {
        for (int j=0;j<3;++j) invHead.m[i][j]=head.m[j][i]/s2;
        invHead.m[i][3]=-(invHead.m[i][0]*head.m[0][3]+invHead.m[i][1]*head.m[1][3]+invHead.m[i][2]*head.m[2][3]);
    }
    const auto independentInverse=anchorToSource*invHead;
    Mat4 inverse{};
    check(metahead::invertHairBindFrame(forward,inverse),"singular authoring frame");
    std::vector<Vec3> cap;
    for (unsigned i=0;i<n;++i) {
        Vec3 p;
        check(metahead::readSseHairPosition(fixture.data()+at+i*stride,p),"nonfinite source");
        auto canon=forward.TransformPoint(p);
        check(agy_m3::Length(inverse.TransformPoint(canon)-p)<0.002f,"roundtrip");
        check(agy_m3::Length(independentInverse.TransformPoint(canon)-p)<0.002f,"independent inverse");
        cap.push_back(canon);
    }
    auto& face=pack.parts.at(0).restPos;
    ActorCustomizationState user{};
    user.hairMode=1;
    user.ResetHairFit();
    check(!HasNonDefaultHairFitParams(user),"trial must use the source vertex stream untouched");
    auto autoFit=user;
    HairFitQuality quality;
    if (withPose) {
        cap=points(argv[3]);
        for (auto& v:cap) v=pack.restBones[2].TransformPoint(v);
    }
    bool measured=SolveSmartExternalHairAutoFit(cap,face,autoFit,nullptr,&quality,triangles);
    CranialAntiClipField field{};
    BuildCranialAntiClipField(face,field,triangles);
    check(field.valid,"invalid target skull");
    Vec3 pivot{},defaultOffset{};
    float scale=1;
    EvaluateCrossPackHairTransform(face,face,1,0,0,pivot,scale,defaultOffset,true);
    const auto contact=ExternalHairContact::build(face,triangles);
    check(bool(contact),"target contact triangles");
    auto fit=[&](Vec3 p,const ActorCustomizationState& st,bool surface) {
        auto offset=defaultOffset+Vec3{0,st.hairFitOffsetY,st.hairFitOffsetZ};
        auto transformed=TransformHairVertexInCanonicalSpace(forward.TransformPoint(p),pivot,scale,offset,st,surface ? &field : nullptr);
        return inverse.TransformPoint(surface ? contact->outside(transformed) : transformed);
    };
    // The old reader used VF_FULLPREC alone for SSE; replay the old byte writes
    // against the known model. A correct draw preserves UVs, normals and skin.
    unsigned oldBad=0,oldVisible=0; float maxMove=0; unsigned changed=0;
    std::vector<std::uint8_t> other(fixture.begin()+at,fixture.end()), actor=other;
    const auto original=other;
    auto secondFit=autoFit;
    secondFit.hairFitOffsetX+=0.7f;
    secondFit.hairFitPitchDeg=8.f;
    std::ofstream poseOutput;
    if (withPose) poseOutput.open(std::filesystem::path(argv[5]),std::ios::binary);
    for (unsigned i=0;i<n;++i) {
        auto* src=original.data()+i*stride;
        auto* dst=actor.data()+i*stride;
        Vec3 p{},q{}; metahead::readSseHairPosition(src,p);
        q=fit(p,autoFit,!proxy);
        metahead::writeSseHairPosition(dst,q);
        const auto manual=fit(p,secondFit,!proxy);
        metahead::writeSseHairPosition(other.data()+i*stride,manual);
        if (withPose) poseOutput.write(reinterpret_cast<const char*>(&manual),sizeof(manual));
        Vec3 out{};
        check(metahead::readSseHairPosition(dst,out),"nonfinite fitted vertex");
        check(std::memcmp(src+12,dst+12,stride-12)==0,"nonposition field changed");
        float move=agy_m3::Length(out-p);
        maxMove=std::max(maxMove,move); changed+=move>.005f;
        if (!dynamic && !(desc&(std::uint64_t{0x400}<<44))) {
            std::uint16_t h[3]; std::memcpy(h,src,6);
            auto old=fit({HalfBitsToFloat16(h[0]),HalfBitsToFloat16(h[1]),HalfBitsToFloat16(h[2])},user,!proxy);
            std::uint16_t outHalf[]{FloatToHalfBits16(old.x),FloatToHalfBits16(old.y),FloatToHalfBits16(old.z)};
            Vec3 wrong=p; std::memcpy(&wrong,outHalf,6);
            oldBad+=!std::isfinite(wrong.x) || !std::isfinite(wrong.y) || !std::isfinite(wrong.z) ||
                agy_m3::Length(wrong-p)>30.f;
            oldVisible+=!std::isfinite(agy_m3::Length(wrong-p)) || agy_m3::Length(wrong-p)>.5f;
        }
    }
    if (withPose) {
        for (const auto& v:points(argv[4])) {
            const auto fitted=fit(v,secondFit,false);
            poseOutput.write(reinterpret_cast<const char*>(&fitted),sizeof(fitted));
        }
        poseOutput.close();
        check(static_cast<bool>(poseOutput),"cannot export fitted vertices and joint pivots");
    }
    check(maxMove<30.f && other!=actor,"invalid displacement or equal distinct fits");
    verifyGpuIsolation(original,actor,other);
    std::cout<<"{\"vertices\":"<<n<<",\"measured_cap\":"<<(measured?"true":"false")
        <<",\"sectors\":"<<quality.measuredSectors<<",\"clearance_error_before\":"<<quality.errorBefore
        <<",\"clearance_error_after\":"<<quality.errorAfter<<",\"penetration_before\":"<<quality.insideBefore
        <<",\"penetration_after\":"<<quality.insideAfter<<",\"penetration_after_surface\":"<<quality.insideAfterSurface
        <<",\"v310_nonfinite_or_over_30_units\":"<<oldBad<<",\"v310_over_half_unit_or_nonfinite\":"<<oldVisible
        <<",\"authored_source_bytes_unchanged\":"<<(std::equal(original.begin(),original.end(),fixture.begin()+at)?"true":"false")
        <<",\"whole_style_measurement\":"<<(withPose?"true":"false")
        <<",\"warp_independent_fits_and_restore\":true,\"fit_max_displacement\":"<<maxMove
        <<",\"fitted_vertices_changed\":"<<changed<<",\"other_attributes_and_rollback_exact\":true}";
    return 0;
} catch(const std::exception& e) { std::cerr<<e.what(); return 1; }
