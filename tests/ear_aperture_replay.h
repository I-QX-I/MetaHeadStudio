#pragma once
#include "../src/metahead-framework/framework_state.h"
#include <fstream>

inline void ReplayEarAperture(const std::filesystem::path& data,const std::filesystem::path& report) {
    auto bytes=[](const std::filesystem::path& p) {
        std::ifstream f(p,std::ios::binary);
        if (!f) throw std::runtime_error("Missing input " + p.filename().string());
        return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(f), {});
    };
    using namespace metahead_fw;
    std::unordered_map<std::uint32_t,ActorCustomizationState> actors, restored;
    actors[0x14].earApertureDeg=3.f;
    actors[0x1234].earApertureDeg=-2.f;
    auto save=SerializeActorMapToCosaveBlob(actors);
    auto identity=[](std::uint32_t old,std::uint32_t& id){id=old;return true;};
    if (!DeserializeActorMapFromCosaveBlob(save.data(),save.size(),restored,identity) ||
        restored.size()!=2 || restored.at(0x14).earApertureDeg!=3.f || restored.at(0x1234).earApertureDeg!=-2.f)
        throw std::runtime_error("Ear angle did not survive an independent two-actor co-save round trip");
    ActorCustomizationState loaded{};
    loaded.earApertureDeg=4.f;
    std::string err;
    if (!DeserializeActorStateFromJson(R"({"schema":"agy-metahead-preset/6"})",loaded,err) || loaded.earApertureDeg!=0.f)
        throw std::runtime_error("Legacy preset inherited the previous recipient's ear angle");
    for (const auto& entry:std::filesystem::directory_iterator(data/"SKSE/Plugins/MetaHeadPacks")) {
        const auto dir=entry.path();
        if (!std::filesystem::is_regular_file(dir/"pack.json")) continue;
        const auto neck=bytes(dir/"NeckBasis_G.bin"), sculpt=bytes(dir/"SculptBasis.bin");
        agy_m3::CanonicalGeometryPack pack;
        std::string error;
        if (!pack.LoadFromMemory(neck.data(),neck.size(),sculpt.data(),sculpt.size(),error)) throw std::runtime_error(error);
        const auto& rest=pack.parts.front().restPos;
        const auto tri=bytes(data/"meshes/MetaHeadPacks"/dir.filename()/(pack.parts[0].name+".tri"));
        std::vector<std::uint16_t> tris;
        metahead_fw::NeckSectionTriangles(tri,rest,pack.renderVertexClass,&tris);
        pack.earAperture.build(rest,tris,pack.scalpToHeadRender);
        if (!pack.earAperture.available()) throw std::runtime_error("Missing registered ear region");
        std::vector<std::vector<agy_m3::Vec3>> parts;
        auto out=report/dir.filename();
        std::filesystem::create_directories(out);
        auto dump=[&](const char* name,float angle,const std::array<float,24>& weights,float inclination) {
            agy_m3::EvaluateMultiPartGeometry(pack,nullptr,nullptr,weights,parts,inclination,angle);
            for (std::size_t part: {0u,8u}) {
                std::ofstream f(out/(std::string(name)+(part?"-scalp":"-face")+".bin"),std::ios::binary);
                const auto& vertices=parts.at(part);
                f.write(reinterpret_cast<const char*>(vertices.data()),static_cast<std::streamsize>(vertices.size()*sizeof(agy_m3::Vec3)));
                if (!f) throw std::runtime_error("Could not save ear replay");
            }
        };
        std::array<float,24> weights{};
        dump("open",agy_m3::kEarOpenLimit,weights,0);
        dump("in3",3.f,weights,0);
        dump("closed",agy_m3::kEarCloseLimit,weights,0);
        dump("reset",0.f,weights,0);
        if (std::memcmp(parts.front().data(),rest.data(),rest.size()*sizeof(agy_m3::Vec3))!=0)
            throw std::runtime_error("Ear reset did not recover exact neutral head");
        weights[22]=.75f;weights[0]=-.35f;
        dump("sculpt0",0,weights,4);
        dump("sculpt3",3,weights,4);
        // Unknown connectivity with the same vertex and triangle counts must be inert.
        tris[0]=tris[1];pack.earAperture.build(rest,tris,pack.scalpToHeadRender);
        if (pack.earAperture.available()) throw std::runtime_error("Invalid ear topology accepted");
    }
}

