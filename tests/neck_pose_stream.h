#pragma once
#include "../src/metahead-framework/neck_pose_stream.h"
#include "../src/metahead-framework/neck_vertex_upload.h"

inline void checkNeckUploadBytes(ID3D11Device* device, ID3D11DeviceContext* context, unsigned vertices,
    std::span<const std::uint16_t> ids,std::span<const std::uint8_t> mask) {
    constexpr unsigned stride=24;
    const auto bounds=metahead_fw::NeckVertexBytes::fromMask(vertices,stride,ids,mask);
    check(bounds.has_value(),"Valid neck upload span rejected");
    std::vector<std::uint8_t> rest(vertices*stride);
    for (std::size_t i=0;i<rest.size();++i) rest[i]=static_cast<std::uint8_t>((i*113+19)%251);
    auto pose=rest;
    for (std::size_t i=0;i<ids.size();++i) if(mask[i]) {
        const auto off=std::size_t(ids[i])*stride+4;
        for(unsigned b=0;b<8;++b)pose[off+b]^=0xff;
    }
    D3D11_BUFFER_DESC vb{};
    vb.ByteWidth=static_cast<UINT>(rest.size());
    vb.Usage=D3D11_USAGE_DEFAULT;
    vb.BindFlags=D3D11_BIND_VERTEX_BUFFER;
    D3D11_SUBRESOURCE_DATA init{rest.data(),0,0};
    ComPtr<ID3D11Buffer> local, source, readback;
    check(SUCCEEDED(device->CreateBuffer(&vb,&init,&local)) && SUCCEEDED(device->CreateBuffer(&vb,&init,&source)),
        "Create isolated vertex buffers");
    vb.BindFlags=0;vb.Usage=D3D11_USAGE_STAGING;vb.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    check(SUCCEEDED(device->CreateBuffer(&vb,nullptr,&readback)),"Create neck readback");
    auto match=[&](ID3D11Buffer* input,const auto& expected) {
        context->CopyResource(readback.Get(),input);
        D3D11_MAPPED_SUBRESOURCE result{};
        check(SUCCEEDED(context->Map(readback.Get(),0,D3D11_MAP_READ,0,&result)),"Map neck readback");
        const bool same=std::memcmp(result.pData,expected.data(),expected.size())==0;
        context->Unmap(readback.Get(),0);
        check(same,"Neck upload changed untouched vertices or failed to apply the pose");
    };
    for(bool partial : {true,false}) {
        bounds->submit(context,local.Get(),pose,partial);
        match(local.Get(),pose);
        bounds->submit(context,local.Get(),rest,partial);
        match(local.Get(),rest);
    }
    match(source.Get(),rest);
    std::cout<<"neck_vertex_upload head_bytes="<<rest.size()<<" updated_span="<<bounds->end-bounds->begin
             <<" begin="<<bounds->begin<<" end="<<bounds->end<<" roundtrip=pose,rest,source-untouched\n";
}

inline void checkNeckUploadCases(ID3D11Device* device,ID3D11DeviceContext* context) {
    const std::array<std::uint16_t,6> scattered{20,1,6,51,25,22};
    const std::array<std::uint8_t,6> mask{1,0,1,0,1,0};
    checkNeckUploadBytes(device,context,55,scattered,mask);
    checkNeckUploadBytes(device,context,55,scattered,std::array<std::uint8_t,6>{});
    check(!metahead_fw::NeckVertexBytes::fromMask(20,24,scattered,mask),"Invalid vertex was admitted");
    check(!metahead_fw::NeckVertexBytes::fromMask(55,24,scattered,std::span(mask).first(3)),"Mask mismatch was admitted");
    check(!metahead_fw::NeckVertexBytes::fromMask(0xffffffffu,24,scattered,mask),"Byte range overflow was admitted");
}

inline int replayNeckUpload(int argc,wchar_t** argv) {
    ComPtr<ID3D11Device> device;ComPtr<ID3D11DeviceContext> context;
    check(SUCCEEDED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,
        &device,nullptr,&context)),"WARP device unavailable");
    checkNeckUploadCases(device.Get(),context.Get());
    for(int i=2;i<argc;++i) {
        const auto data=readFile(argv[i]);
        agy_m3::NeckMusclePsdHeader hdr{};
        check(data.size()>=sizeof(hdr),"Missing PSD header");
        std::memcpy(&hdr,data.data(),sizeof(hdr));
        agy_m3::NeckMusclePsdPack pack;
        std::string error;
        check(hdr.numHeadVerts>0 && hdr.numHeadVerts<=65535 && pack.LoadFromMemory(data.data(),data.size(),hdr.numHeadVerts,error),
            "Invalid neck PSD fixture: "+error);
        checkNeckUploadBytes(device.Get(),context.Get(),hdr.numHeadVerts,pack.neckVertIndices,pack.neckFreeMask);
    }
    return 0;
}

#include "../src/metahead-framework/headwear_fit.h"

inline int checkNeckPoseStream(const fs::path& faceTri,const fs::path& muscleFile) {
    const auto tri=readFile(faceTri),raw=readFile(muscleFile);
    auto word=[&](std::size_t off) {
        check(off+4<=tri.size(),"TRI word truncated");
        std::uint32_t n; std::memcpy(&n,tri.data()+off,4);return n;
    };
    check(tri.size()>=64 && std::memcmp(tri.data(),"FRTRI003",8)==0,"TRI header");
    const unsigned nv=word(8),nt=word(12),uv=word(28),nm=word(36);
    check(nv<=65535 && nm && nm<=128 && !word(16),"triangulated expression input");
    std::size_t cursor=64ull+nv*12ull+nt*24ull+uv*8ull;
    agy_m3::NeckMusclePsdPack psd;
    std::string error;
    check(psd.LoadFromMemory(raw.data(),raw.size(),nv,error),"PSD "+error);
    const auto& ids=psd.neckVertIndices;
    const auto& mask=psd.neckFreeMask;
    const auto count=ids.size();
    using Point=metahead_fw::NeckPoseStream::Point;
    std::vector<Point> rest(count),expected(count),morph(count);
    std::vector<bool> expressed(count);
    for (std::size_t i=0;i<count;++i) {
        const std::size_t p=64+12ull*ids[i];
        check(p+12<=tri.size(),"TRI positions");
        std::memcpy(rest[i].data(),tri.data()+p,12);
    }
    expected=rest;
    std::vector<float> stream(nv*4u,0.f);
    auto writeNative=[&](std::size_t i) {
        std::copy(expected[i].begin(),expected[i].end(),stream.data()+ids[i]*4u);
    };
    for (std::size_t i=0;i<count;++i) writeNative(i);
    metahead_fw::NeckPoseStream overlay;
    std::vector<agy_m3::Vec3> positions(count),delta;
    std::vector<agy_m3::PackedNeckVertexBasis> basis;
    for (unsigned m=0;m<nm;++m) {
        const auto nameBytes=word(cursor);
        cursor+=4ull+nameBytes;
        check(cursor+4+nv*6ull<=tri.size(),"TRI morph bytes");
        float scale; std::memcpy(&scale,tri.data()+cursor,4);cursor+=4;
        for (std::size_t i=0;i<count;++i) {
            std::int16_t d[3];
            std::memcpy(d,tri.data()+cursor+6ull*ids[i],6);
            for (unsigned c=0;c<3;++c) morph[i][c]=rest[i][c]+scale*d[c];
            if (mask[i] && morph[i]!=rest[i]) expressed[i]=true;
        }
        cursor+=nv*6ull;
        // No native writes / partial / full / partial and overlapping native calls.
        for (unsigned step=0;step<4;++step) {
            check(overlay.begin(),"outer pass");
            overlay.strip(stream.data(),ids,mask);
            check(!overlay.begin() && !overlay.finish(),"nested native pass must not reapply");
            for (std::size_t i=0;i<count;++i) {
                check(std::equal(expected[i].begin(),expected[i].end(),stream.data()+ids[i]*4u),"residual muscle displacement");
                if (step==2 || (step && (i+step+m)%7==0)) {
                    expected[i]=step==3 ? rest[i] : morph[i];
                    writeNative(i);
                }
            }
            check(overlay.finish(),"outer native completion");
            overlay.capture(stream.data(),ids);
            check(overlay.native==expected,"partial FaceGen refresh changed other vertices");
            for (std::size_t i=0;i<count;++i) positions[i]={expected[i][0],expected[i][1],expected[i][2]};
            std::array<float,6> weights{};weights[m%6]=.6f;
            agy_m3::EvaluateNeckMuscleDeltasAndNormals(psd,weights,positions.data(),delta,basis);
            overlay.drawn.resize(count);
            for (std::size_t i=0;i<count;++i) {
                const auto p=positions[i]+delta[i];
                overlay.drawn[i]={p.x,p.y,p.z};
            }
            overlay.apply(stream.data(),ids,mask);
        }
    }
    const auto t0=Clock::now();
    for (unsigned pass=0;pass<1500;++pass) {
        overlay.strip(stream.data(),ids,mask);
        check(!overlay.capture(stream.data(),ids),"stable pose drifted");
        overlay.apply(stream.data(),ids,mask);
    }
    const auto us=std::chrono::duration<double,std::micro>(Clock::now()-t0).count()/1500.;
    // 3.5.13 regression: verify post-FaceGen OnVisible idempotency (`matchesDrawn`),
    // async `'Face morphing'` overwrite detection, and idle hysteresis `clearDrawn()` guard.
    overlay.apply(stream.data(),ids,mask);
    check(overlay.matchesDrawn(stream.data(),ids,mask),"second OnVisible pass in same frame must see identical drawn");
    {
        // Simulate Skyrim's async `'Face morphing'` job overwriting dynamicData with a fresh morph
        // while `overlay.applied` is still true.
        std::size_t writableIdx = 0;
        while (writableIdx < count && !mask[writableIdx]) ++writableIdx;
        check(writableIdx < count, "no writable neck vertex");
        const std::size_t gi = ids[writableIdx];
        stream[4u*gi + 2u] += 0.037f;
        check(!overlay.matchesDrawn(stream.data(),ids,mask),"async Face morphing overwrite was not detected");
        auto mixed = expected;
        mixed[writableIdx][2] = stream[4u*gi + 2u];
        overlay.strip(stream.data(), ids, mask);
        for (std::size_t n = 0; n < count; ++n)
            check(std::equal(mixed[n].begin(),mixed[n].end(),stream.data()+4u*ids[n]),
                  "partial post-draw native update lost or accumulated a muscle coordinate");
        writeNative(writableIdx);
    }
    overlay.strip(stream.data(),ids,mask);
    overlay.clearDrawn();
    check(overlay.drawn.empty() && !overlay.matchesDrawn(stream.data(),ids,mask),
          "idle strip did not clear stale drawn pose for 15-frame hysteresis window");
    check(!overlay.capture(stream.data(),ids),"restoration failed");
    // Verify incremental differential basis rotation preserves authored 4-ring body-collar
    // welded normals with 0.000 deg / 0-byte discontinuity at w=0 and smooth tilt under load.
    {
        std::vector<agy_m3::PackedNeckVertexBasis> authored(count);
        for (std::size_t i = 0; i < count; ++i) {
            // Synthetic upward-tilted collar normal (N.z = +0.58, ~37 deg away from raw cylinder normal)
            authored[i].nrmAndTuY[0] = 169u; // +0.325
            authored[i].nrmAndTuY[1] = 223u; // +0.749
            authored[i].nrmAndTuY[2] = 202u; // +0.584
            authored[i].nrmAndTuY[3] = 96u;
            authored[i].bitAndTuZ[0] = 100u;
            authored[i].bitAndTuZ[1] = 180u;
            authored[i].bitAndTuZ[2] = 60u;
            authored[i].bitAndTuZ[3] = 140u;
            authored[i].tuX = 0.72f;
        }
        std::vector<agy_m3::Vec3> restPos(count);
        for (std::size_t i = 0; i < count; ++i) restPos[i] = {rest[i][0], rest[i][1], rest[i][2]};
        std::vector<agy_m3::Vec3> d0, dTiny, dFull;
        std::vector<agy_m3::PackedNeckVertexBasis> b0, bTiny, bFull;
        agy_m3::EvaluateNeckMuscleDeltasAndNormals(psd, {}, restPos.data(), d0, b0, authored.data());
        for (std::size_t i = 0; i < count; ++i) {
            check(std::memcmp(b0[i].nrmAndTuY, authored[i].nrmAndTuY, 4) == 0 &&
                  std::memcmp(b0[i].bitAndTuZ, authored[i].bitAndTuZ, 4) == 0 &&
                  b0[i].tuX == authored[i].tuX,
                  "authored 4-ring collar basis jumped at w=0");
        }
        agy_m3::EvaluateNeckMuscleDeltasAndNormals(psd, {0.002f, 0, 0, 0, 0, 0}, restPos.data(), dTiny, bTiny, authored.data());
        auto unpackN = [](const agy_m3::PackedNeckVertexBasis& b) {
            agy_m3::Vec3 n{
                (static_cast<float>(b.nrmAndTuY[0]) / 255.0f) * 2.0f - 1.0f,
                (static_cast<float>(b.nrmAndTuY[1]) / 255.0f) * 2.0f - 1.0f,
                (static_cast<float>(b.nrmAndTuY[2]) / 255.0f) * 2.0f - 1.0f
            };
            const float l = agy_m3::Length(n);
            return l > 1e-6f ? n * (1.0f / l) : agy_m3::Vec3{0, 1, 0};
        };
        float maxTinyDeg = 0.0f;
        for (std::size_t i = 0; i < count; ++i) {
            const float dot = std::clamp(agy_m3::Dot(unpackN(authored[i]), unpackN(bTiny[i])), -1.0f, 1.0f);
            maxTinyDeg = std::max(maxTinyDeg, std::acos(dot) * 57.2957795f);
        }
        check(maxTinyDeg < 1.0f, "tiny weight onset snapped authored collar normal");
        agy_m3::EvaluateNeckMuscleDeltasAndNormals(psd, {1.0f, 0, 0, 0, 0, 0}, restPos.data(), dFull, bFull, authored.data());
        float maxFullDeg = 0.0f;
        for (std::size_t i = 0; i < count; ++i) {
            if (!mask[i]) continue;
            const float dot = std::clamp(agy_m3::Dot(unpackN(authored[i]), unpackN(bFull[i])), -1.0f, 1.0f);
            maxFullDeg = std::max(maxFullDeg, std::acos(dot) * 57.2957795f);
        }
        check(maxFullDeg >= 3.5f, "differential basis rotation suppressed dynamic SCM normal tilt");
    }
    metahead_fw::NeckNormalUpload upload;
    upload.queue();
    const auto first=upload.requested;
    check(upload.pending(),"busy skin must keep request");
    upload.queue();upload.finish(first);
    check(upload.pending(),"old upload consumed newer normals");
    upload.finish(upload.requested);check(!upload.pending(),"normals never released");
    metahead_fw::NeckSceneSlots<std::shared_ptr<unsigned>> scene;
    std::array<std::uint64_t,24> actors{};
    std::array<std::weak_ptr<unsigned>,24> handles{};
    for (unsigned i=0;i<actors.size();++i) {
        auto shape=std::make_shared<unsigned>(i);
        handles[i]=shape;
        actors[i]=scene.add(std::move(shape));
    }
    for (unsigned i=0;i<actors.size();++i) {
        check(*scene.active.at(actors[i])==i,"crowded room evicted a live neck");
        scene.remove(actors[i],[](const auto&){return true;});
    }
    check(scene.active.empty(),"stale worker can still reach a retired registration");
    scene.drain([](const auto& s){return *s%2==0;});
    for (unsigned i=0;i<actors.size();++i) check(handles[i].expired()==(i%2==0),"wrong actor's partition retired");
    scene.drain([](const auto&){return true;});
    check(std::all_of(handles.begin(),handles.end(),[](auto& h){return h.expired();}),"cross-save ownership retained");
    check(scene.add(std::make_shared<unsigned>(0))>actors.back(),"old registration aliased a new scene");
    int firstBody{},secondBody{};
    std::vector<int*> candidates{&secondBody,&firstBody};
    metahead_fw::PreferCollarCandidate(candidates,&firstBody);
    check(candidates.front()==&firstBody,"reordered outfit displaced the live collar");
    metahead_fw::LiveCollarHistory history;
    check(history.Choose(false,true,"",350)==metahead_fw::CollarSource::CachedLive,"busy owner lost its cached ring");
    std::cout<<"neck_stream morphs="<<nm<<" free_vertices_with_expression="<<std::count(expressed.begin(),expressed.end(),true)
             <<" native_frames="<<4u*nm<<" scene_slots=24 stale_registrations=0 stable_passes=1500 exact_restore=true stable_overlay_mean_us="<<us<<"\n";
    return 0;
}
