// Build this replay against either release's framework_state.h. Feed both builds
// identical head and hair vertices. The optional output contains final positions.
#include "framework_state.h"
#include <chrono>
#include <fstream>
#include <iostream>

namespace {
using agy_m3::Vec3;
using namespace metahead_fw;
std::vector<std::uint8_t> readFile(const fs::path& path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input) throw std::runtime_error("missing fixture");
    const auto length=input.tellg();
    if (length<=0 || length>256*1024*1024) throw std::runtime_error("invalid fixture size");
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(length));
    input.seekg(0);
    if (!input.read(reinterpret_cast<char*>(bytes.data()),length)) throw std::runtime_error("incomplete fixture");
    return bytes;
}
}

int wmain(int argc,wchar_t** argv) try {
    if (argc!=4) return 2;
    const fs::path packDir=argv[1];
    auto neck=readFile(packDir/"NeckBasis_G.bin");
    auto sculpt=readFile(packDir/"SculptBasis.bin");
    agy_m3::CanonicalGeometryPack pack;
    std::string error;
    if (!pack.LoadFromMemory(neck.data(),neck.size(),sculpt.data(),sculpt.size(),error)) return 3;
    const auto bytes=readFile(argv[2]);
    if (bytes.size()%sizeof(Vec3)) return 4;
    const auto& face=pack.parts.front().restPos;
    std::vector<Vec3> source(bytes.size()/sizeof(Vec3)),result(source.size());
    std::memcpy(source.data(),bytes.data(),bytes.size());
    for (auto& v:source) v=pack.restBones[2].TransformPoint(v);
#ifdef MHS_TRIANGLE_HAIR_FIT
    const auto data=packDir.parent_path().parent_path().parent_path().parent_path();
    const auto tri=data/"meshes/MetaHeadPacks"/packDir.filename()/(pack.parts.front().name+".tri");
    std::vector<std::uint16_t> faceIndices;
    NeckSectionTriangles(readFile(tri),face,pack.renderVertexClass,&faceIndices);
    const auto triangles=CranialSurfaceTriangles(face,faceIndices);
#endif
    using clock=std::chrono::steady_clock;
    std::array<double,9> measured{};
    for (int i=-1;i<int(measured.size());++i) {
        const auto start=clock::now();
        ActorCustomizationState fit;
        CranialAntiClipField field;
#ifdef MHS_TRIANGLE_HAIR_FIT
        BuildCranialAntiClipField(face,field,triangles);
        if (!SolveSmartExternalHairAutoFit(source,face,fit,&face,nullptr,triangles,&field)) return 5;
#else
        if (!SolveSmartExternalHairAutoFit(source,face,fit,&face)) return 5;
        BuildCranialAntiClipField(face,field);
#endif
        Vec3 pivot{},offset{};
        float scale=1;
        EvaluateCrossPackHairTransform(face,face,1.f,fit.hairFitOffsetY,fit.hairFitOffsetZ,pivot,scale,offset,true);
        for (std::size_t j=0;j<source.size();++j)
            result[j]=TransformHairVertexInCanonicalSpace(source[j],pivot,scale,offset,fit,&field);
        if (i>=0) measured[i]=std::chrono::duration<double,std::milli>(clock::now()-start).count();
    }
    std::ofstream out(fs::path(argv[3]),std::ios::binary);
    out.write(reinterpret_cast<const char*>(result.data()),result.size()*sizeof(Vec3));
    if (!out) return 6;
    std::sort(measured.begin(),measured.end());
    std::cout<<"{\"samples\":"<<measured.size()<<",\"median_ms\":"<<measured[4]<<",\"max_ms\":"<<measured.back()<<"}\n";
    return 0;
} catch (const std::exception& error) {
    std::cerr<<error.what()<<'\n'; return 1;
}

