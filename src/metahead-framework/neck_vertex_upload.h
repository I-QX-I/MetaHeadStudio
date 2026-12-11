#pragma once

#include <d3d11.h>
#include <algorithm>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>

namespace metahead_fw {

struct NeckVertexBytes {
    std::uint32_t begin{}, end{};

    static std::optional<NeckVertexBytes> fromMask(std::uint32_t vertices, std::uint32_t stride,
        std::span<const std::uint16_t> ids, std::span<const std::uint8_t> writable) {
        if (!stride || vertices > std::numeric_limits<std::uint32_t>::max()/stride ||
            ids.size()!=writable.size()) return {};
        std::uint32_t low=vertices, high=0;
        for (std::size_t i=0; i<ids.size(); ++i) {
            if (ids[i]>=vertices) return {};
            if (writable[i]) {
                low=std::min(low,std::uint32_t(ids[i]));
                high=std::max(high,std::uint32_t(ids[i])+1);
            }
        }
        return high ? NeckVertexBytes{low*stride,high*stride} : NeckVertexBytes{};
    }

    void submit(ID3D11DeviceContext* context, ID3D11Buffer* buffer,
                std::span<const std::uint8_t> data, bool partial) const {
        if (begin>=end || end>data.size()) return;
        if (partial && (begin || end!=data.size())) {
            D3D11_BOX box{begin,0,0,end,1,1};
            context->UpdateSubresource(buffer,0,&box,data.data()+begin,0,0);
        } else {
            context->UpdateSubresource(buffer,0,nullptr,data.data(),0,0);
        }
    }
};

} // namespace metahead_fw
