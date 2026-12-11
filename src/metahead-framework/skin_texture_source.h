#pragma once
#include "../agy-m2-gpu-composer/gpu_composer_core.h"
#include <unordered_map>

namespace metahead {
// The torso shader binds Texture2D. A cube, array or volume with a plausible
// filename cannot be sampled as an ordinary body map, even if its first face fits.
inline bool isFlatSkinDds(const std::vector<std::uint8_t>& bytes) {
    using namespace agy_m2;
    if (bytes.size()<4+sizeof(DdsHeader) || std::memcmp(bytes.data(),"DDS ",4)!=0) return false;
    DdsHeader hdr{};
    std::memcpy(&hdr,bytes.data()+4,sizeof(hdr));
    constexpr unsigned cubeAndFaces=0xfe00, volume=0x200000;
    if (hdr.depth>1 || (hdr.caps2&(cubeAndFaces|volume))) return false;
    if (!(hdr.ddspf.flags&4u) || hdr.ddspf.fourCC!=0x30315844u) return true;
    DdsHeaderDX10 ext{};
    if (bytes.size()<4+sizeof(hdr)+sizeof(ext)) return false;
    std::memcpy(&ext,bytes.data()+4+sizeof(hdr),sizeof(ext));
    return ext.resourceDimension==D3D11_RESOURCE_DIMENSION_TEXTURE2D && ext.arraySize==1 &&
           !(ext.miscFlag&D3D11_RESOURCE_MISC_TEXTURECUBE);
}

inline ID3D11ShaderResourceView* flatSkinView(ID3D11ShaderResourceView* view) {
    if (!view) return nullptr;
    D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
    view->GetDesc(&desc);
    return desc.ViewDimension==D3D11_SRV_DIMENSION_TEXTURE2D ? view : nullptr;
}

struct MissingSkinPaths {
    static constexpr std::uint64_t retryMs=5000;
    std::unordered_map<std::string,std::uint64_t> retryAfter;
    std::uint64_t sweepAt=0;
    bool waiting(const std::string& key,std::uint64_t now) {
        if (now>=sweepAt) {
            std::erase_if(retryAfter,[now](const auto& item){return now>=item.second;});
            sweepAt=now+retryMs;
        }
        auto it=retryAfter.find(key);
        return it!=retryAfter.end() && now<it->second;
    }
    void miss(const std::string& key,std::uint64_t now) { retryAfter[key]=now+retryMs; }
    void clear() { retryAfter.clear(); sweepAt=0; }
};
}
