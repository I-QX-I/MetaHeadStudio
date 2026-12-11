#pragma once
#include "canonical_hair_surface.h"
#include "../common/asset_digest.h"

namespace metahead_fw {

// Actor-owned references keep one copy of a fitted rest stream for every
// distinct source mesh and receiving field currently worn in the scene.
class HairRestCache {
    using Points=std::vector<agy_m3::Vec3>;
    struct Entry {
        std::weak_ptr<const CanonicalHairSurface> surface;
        std::weak_ptr<const Points> points;
    };
    std::mutex mutex_;
    std::unordered_multimap<std::string,Entry> entries_;
public:
    std::shared_ptr<const Points> acquire(const std::shared_ptr<const CanonicalHairSurface>& surface,const Points& original) {
        static_assert(sizeof(agy_m3::Vec3)==3*sizeof(float));
        const auto key=metahead::DigestAssetBytes(reinterpret_cast<const std::uint8_t*>(original.data()),
                                                     original.size()*sizeof(agy_m3::Vec3));
        std::scoped_lock lock(mutex_);
        auto [first,last]=entries_.equal_range(key);
        for (;first!=last;++first) if (first->second.surface.lock()==surface)
            if (auto points=first->second.points.lock()) return points;
        std::erase_if(entries_,[](const auto& row){return row.second.points.expired() || row.second.surface.expired();});
        auto points=std::make_shared<Points>();
        points->reserve(original.size());
        for (const auto& p:original) points->push_back(surface->fit(p));
        entries_.emplace(key,Entry{surface,points});
        return points;
    }
};

}
