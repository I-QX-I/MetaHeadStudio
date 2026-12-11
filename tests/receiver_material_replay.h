#pragma once
#include "../src/metahead-framework/advanced_skin_cache.h"
#include <sstream>
#include <thread>

namespace receiver_replay {
namespace adv=metahead::advanced;
namespace fs=std::filesystem;
inline adv::Bytes readAsset(const fs::path& file) {
    std::ifstream stream(file,std::ios::binary|std::ios::ate);
    if (!stream || stream.tellg()<=0 || stream.tellg()>128*1024*1024) throw std::runtime_error("Invalid chart asset");
    adv::Bytes bytes(static_cast<size_t>(stream.tellg()));
    stream.seekg(0);
    if (!stream.read(reinterpret_cast<char*>(bytes.data()),bytes.size())) throw std::runtime_error("Short chart asset");
    return bytes;
}
// Each TSV row changes the pack or the material on the same simulated actor.
// Use real pack coordinate tables and real DDS files. Output is machine-readable.
inline int run(const fs::path& packs,const fs::path& vfs,const fs::path& actions,const fs::path& out) {
    auto probeWet=[](adv::UV u,adv::UV v,adv::Color expected) {
        adv::Color p{204.f,127.5f,229.5f,53.f};
        adv::orientWetNormal(p,u,v);
        for (size_t c=0;c<p.size();++c) if (std::abs(p[c]-expected[c])>.01f)
            throw std::runtime_error("Wet normal orientation or coverage");
    };
    probeWet({.01f,0},{0,.01f},{204.f,127.5f,229.5f,53.f});
    probeWet({0,.01f},{-.01f,0},{127.5f,51.f,229.5f,53.f});
    probeWet({-.01f,0},{0,.01f},{51.f,127.5f,229.5f,53.f});
    probeWet({0,0},{0,.01f},{127.5f,127.5f,255.f,53.f});
    std::ifstream rows(actions);
    std::string line;
    adv::BakeQueue queue;
    std::unordered_map<std::string,std::shared_ptr<const adv::Chart>> charts;
    if (!rows) throw std::runtime_error("Missing receiver actions");
    std::size_t total=0;
    while (std::getline(rows,line)) {
        if (line.empty()) continue;
        std::array<std::string,6> field;
        std::istringstream columns(line);
        for (auto& f:field) if (!std::getline(columns,f,'\t')) throw std::runtime_error("Invalid receiver action");
        auto& chart=charts[field[1]];
        if (!chart) {
            const auto dir=packs/fs::u8path(field[1]);
            chart=adv::makeChart(readAsset(dir/"Canonical_NeckBridge_QuatLUT.bin"),readAsset(dir/"VanillaFaceUV_to_MetaUV.dds"));
            if (!chart) throw std::runtime_error("Pack chart rejected");
        }
        std::array<std::string,4> slots{};
        for (auto& slot:slots) if (std::getline(columns,slot,'\t') && !slot.empty()) slot=adv::texturePath(slot);
        const auto body=adv::skinCompanions("",field[2],{slots[0],slots[1]});
        const auto head=adv::skinCompanions("",field[3],{slots[2],slots[3]});
        const auto spec=adv::texturePath(field[4]);
        const int shift=std::stoi(field[5]);
        auto key=adv::recipeKey(field[1],chart->signature,body,head,spec,0,{2048,2048,shift,0});
        std::size_t bytes=0,opens=0,largestTick=0,ticks=0;
        auto open=[&](const std::string& name)->adv::ReadAt {
            ++opens;
            auto file=std::make_shared<std::ifstream>(vfs/fs::u8path(name),std::ios::binary);
            if (!*file) return {};
            return [file,&bytes](std::uint64_t offset,std::uint8_t* ptr,std::size_t size) {
                file->seekg(static_cast<std::streamoff>(offset));
                bytes+=size;
                return bool(file->read(reinterpret_cast<char*>(ptr),size));
            };
        };
        auto prepare=[&]{
            auto rim=chart->rim;
            for (auto& uv:rim) uv[0]+=float(shift)/2048.f;
            return adv::prepareInput(chart,rim,body,head,spec,open);
        };
        auto start=std::chrono::steady_clock::now();
        auto result=queue.request(key,1,out,"replay",prepare);
        if (result.status=="pending") {
            if (result.alias!=adv::ordinaryAlias) throw std::runtime_error("A new receiver retained a previous advanced mask");
            // A second game reference enters while A is still transferring.
            auto waiting=queue.request(key+"|other",2,out,"replay",[&]()->adv::PendingInput{
                throw std::runtime_error("Concurrent staging exceeded one source");
            });
            if (waiting.status!="pending" || waiting.alias!=adv::ordinaryAlias) throw std::runtime_error("Stale concurrent binding");
            std::set<std::uint32_t> wake;
            do {
                auto before=bytes;
                queue.poll([&](auto actor){wake.insert(actor);});
                largestTick=std::max(largestTick,bytes-before);
                if (++ticks>30000 || largestTick>128*1024) throw std::runtime_error("Receiver read budget");
                if (queue.busy()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            } while (queue.busy());
            if (wake!=std::set<std::uint32_t>{1,2}) throw std::runtime_error("Missing receiver wakeup");
            result=queue.request(key,1,out,"replay",prepare);
        }
        if (result.status=="pending") throw std::runtime_error("Incomplete receiver delivery");
        const auto ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
        std::cout<<field[0]<<'\t'<<result.status<<'\t'<<result.alias<<'\t'<<result.extra<<'\t'<<result.wet
                 <<'\t'<<opens<<'\t'<<bytes<<'\t'<<largestTick<<'\t'<<ticks<<'\t'<<ms<<"\n";
        ++total;
    }
    if (!total) throw std::runtime_error("Empty receiver replay");
    return 0;
}
}
