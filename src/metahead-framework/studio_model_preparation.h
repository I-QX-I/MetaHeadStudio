#pragma once
#include <algorithm>
#include <chrono>
#include <string>
#include <vector>

namespace metahead_fw {

// Hold only source NIFs while preparing a click. The actor and its face are resolved
// again at commit time. Dropping this queue releases every acquired model.
template<class Source> struct StudioModelPreparation {
    struct Asset { std::string path; Source source{}; };
    std::vector<Asset> assets;
    std::vector<std::string> geometryPacks;
    std::size_t nextGeometry=0;
    std::size_t next{};
    unsigned frames{};
    double peakMs{};
    enum class Result { more, ready, failed };

    void Add(const char* path) {
        if (path && *path && std::none_of(assets.begin(),assets.end(),[&](const Asset& a){return a.path==path;}))
            assets.push_back({path,{}});
    }

    Source Find(const char* path) const {
        for (const auto& asset:assets) if (asset.path==path) return asset.source;
        return {};
    }

    template<class Load, class Now> Result Advance(Load load, Now now) {
        const auto start=now();
        ++frames;
        // A single engine demand is indivisible. Yield before the next model when the
        // time budget is spent, and cap cheap cache hits per frame as well.
        for (unsigned count=0;next<assets.size() && count<4;++count) {
            auto& asset=assets[next];
            const bool ok=load(asset.path.c_str(),asset.source);
            const double ms=std::chrono::duration<double,std::milli>(now()-start).count();
            peakMs=std::max(peakMs,ms);
            if (!ok) return Result::failed;
            ++next;
            if (ms>=3.0) break;
        }
        return next==assets.size() ? Result::ready : Result::more;
    }
};

}
