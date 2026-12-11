#pragma once
#include "advanced_skin_material.h"
#include "face_vertex_guard.h"
#include "framework_state.h"
#include "../agy-m2-gpu-composer/gpu_composer_core.h"
#include "../agy-m3-geometry-sculpt/geometry_sculpt_core.h"

namespace metahead_fw {
using agy_m2::ReceiverRimField;

// Copy one block row of the receiver's uncorrected composite. A pending transfer is
// reference-local and is discarded when its originating face, UVs or normal map changes.
inline Microsoft::WRL::ComPtr<ID3D11Texture2D> stageReceiverRim(
    ID3D11Device* device, ID3D11DeviceContext* context, ID3D11Texture2D* source) {
    Microsoft::WRL::ComPtr<ID3D11Texture2D> row;
    if (!device || !context || !source) return row;
    D3D11_TEXTURE2D_DESC desc{};
    source->GetDesc(&desc);
    const UINT height=desc.Height;
    if (desc.Width<64 || desc.Width>2048 || desc.Width%64 || height<4 || height%4 ||
        (desc.Format!=DXGI_FORMAT_BC7_TYPELESS && desc.Format!=DXGI_FORMAT_BC7_UNORM)) return row;
    desc.Height=4; desc.MipLevels=1; desc.ArraySize=1; desc.BindFlags=0; desc.MiscFlags=0;
    desc.Usage=D3D11_USAGE_STAGING; desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    if (SUCCEEDED(device->CreateTexture2D(&desc,nullptr,row.GetAddressOf()))) {
        D3D11_BOX box{0,height-4,0,desc.Width,height,1};
        context->CopySubresourceRegion(row.Get(),0,0,0,0,source,0,&box);
    }
    return row;
}

inline agy_m3::Vec3 unitRim(agy_m3::Vec3 v) noexcept {
    const float len=agy_m3::Length(v);
    return len>1.e-6f ? v*(1.f/len) : agy_m3::Vec3{0,0,1};
}

inline bool decodeReceiverRim(const std::uint8_t* row, unsigned width, ReceiverRimField& field) noexcept {
    if (!row || width<64 || width>2048 || width%64) return false;
    std::array<agy_m3::Vec3,64> sums{};
    std::array<metahead::advanced::Pixel,16> block;
    for (unsigned x=0;x<width;x+=4) {
        bcdec_bc7(row+4*x,block.data(),16);
        for (unsigned i=0;i<4;++i) {
            const auto& p=block[12+i];
            sums[(x+i)*64/width]+={float(p[0])*2/255-1,float(p[1])*2/255-1,float(p[2])*2/255-1};
        }
    }
    for (size_t i=0;i<sums.size();++i) {
        const auto n=unitRim(sums[i]);
        if (n.z<0.35f) return false;
        field[i]={n.x,n.y,n.z,0};
    }
    return true;
}

enum class RimRead { waiting, ready, unavailable };
inline RimRead readReceiverRim(ID3D11DeviceContext* context, ID3D11Texture2D* row, ReceiverRimField& field) {
    if (!context || !row) return RimRead::unavailable;
    D3D11_MAPPED_SUBRESOURCE mapped{};
    const auto hr=context->Map(row,0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&mapped);
    if (hr==DXGI_ERROR_WAS_STILL_DRAWING) return RimRead::waiting;
    if (FAILED(hr)) return RimRead::unavailable;
    D3D11_TEXTURE2D_DESC desc{};
    row->GetDesc(&desc);
    const bool success=mapped.RowPitch>=desc.Width*4 && decodeReceiverRim(
        static_cast<const std::uint8_t*>(mapped.pData),desc.Width,field);
    context->Unmap(row,0);
    return success ? RimRead::ready : RimRead::unavailable;
}

inline agy_m3::Vec3 receiverRimNormal(const ReceiverRimField& field,float u,float height) noexcept {
    const float x=(u-std::floor(u))*64-.5f;
    const auto first=static_cast<int>(std::floor(x));
    const auto& a=field[first&63];
    const auto& b=field[(first+1)&63];
    const float t=x-std::floor(x);
    auto n=unitRim({std::lerp(a[0],b[0],t),std::lerp(a[1],b[1],t),std::lerp(a[2],b[2],t)});
    const float h=std::clamp(height/.60f,0.f,1.f);
    const float fade=h*h*(3-2*h);
    return unitRim(n*(1-fade)+agy_m3::Vec3{0,0,fade});
}

inline std::shared_ptr<const CleanFaceVertexSnapshot> makeReceiverRimSnapshot(
    const CleanFaceVertexSnapshot& source,std::span<const std::int16_t> classes,
    ReceiverRimField& field,unsigned texSize,unsigned neckRows) {
    if (!source.valid() || classes.size()!=source.vertexCount || source.tangentX.size()!=classes.size() ||
        source.uvOffset>source.stride-4 || neckRows<2 || neckRows>texSize) return {};
    struct Station {float u; agy_m3::Vec3 t,b,n,desired;};
    struct NeckSample {std::uint16_t vertex; float u,height;};
    std::vector<Station> stations;
    std::vector<NeckSample> freeNeck;
    auto result=std::make_shared<CleanFaceVertexSnapshot>(source);
    auto unpack=[](std::uint8_t b){return static_cast<float>(b)*(2.f/255.f)-1.f;};
    auto fitVertex=[&](size_t i,float u,float h) -> Station {
        auto* vertex=result->bytes.data()+i*result->stride;
        agy_m3::PackedNeckVertexBasis rest{}, rotated{};
        std::memcpy(rest.nrmAndTuY,vertex+source.normalOffset,4);
        std::memcpy(rest.bitAndTuZ,vertex+source.tangentOffset,4);
        rest.tuX=source.tangentX[i];
        const auto normal=unitRim({unpack(rest.nrmAndTuY[0]),unpack(rest.nrmAndTuY[1]),unpack(rest.nrmAndTuY[2])});
        const auto tangent=unitRim({rest.tuX,unpack(rest.nrmAndTuY[3]),unpack(rest.bitAndTuZ[3])});
        const auto bitangent=unitRim({unpack(rest.bitAndTuZ[0]),unpack(rest.bitAndTuZ[1]),unpack(rest.bitAndTuZ[2])});
        const auto n=receiverRimNormal(field,u,h);
        const auto desired=unitRim(tangent*n.x+bitangent*n.y+normal*n.z);
        agy_m3::ApplyNeckBasisDeltaRotation(rest,agy_m3::ShortestArcNeckDeltaQuat(normal,desired),rotated);
        std::memcpy(vertex+source.normalOffset,rotated.nrmAndTuY,4);
        std::memcpy(vertex+source.tangentOffset,rotated.bitAndTuZ,4);
        result->tangentX[i]=rotated.tuX;
        return {u,tangent,bitangent,normal,unitRim({unpack(rotated.nrmAndTuY[0]),
            unpack(rotated.nrmAndTuY[1]),unpack(rotated.nrmAndTuY[2])})};
    };
    for (size_t i=0;i<classes.size();++i) {
        if (classes[i]<0) continue;
        std::uint16_t uv[2]{};
        std::memcpy(uv,source.bytes.data()+i*source.stride+source.uvOffset,4);
        const float u=HalfBitsToFloat16(uv[0]), v=HalfBitsToFloat16(uv[1]);
        if (!std::isfinite(u) || !std::isfinite(v)) return {};
        const bool welded=classes[i]>=1000;
        const float h=welded ? 0.f : ((1-v)*texSize-.5f)/(neckRows-1);
        if (h>=.60f) continue;
        const auto vertex=static_cast<std::uint16_t>(i);
        if (welded) stations.push_back(fitVertex(i,u,0.f));
        else freeNeck.push_back({vertex,u,h});
        result->receiverVertices.push_back(vertex);
    }
    // A real collar interpolates a finite number of vertices. Compensating every
    // ripple of the measured texture would remove normal detail the mesh cannot carry.
    if (stations.size()<3) return {};
    std::sort(stations.begin(),stations.end(),[](auto& a,auto& b){return a.u<b.u;});
    for (unsigned i=0;i<field.size();++i) {
        const float u=(i+.5f)/field.size();
        const auto hi=std::upper_bound(stations.begin(),stations.end(),u,[](float x,auto& st){return x<st.u;});
        const auto& a=hi==stations.begin() ? stations.back() : *std::prev(hi);
        const auto& b=hi==stations.end() ? stations.front() : *hi;
        const float lo=a.u-(hi==stations.begin() ? 1.f : 0.f), end=b.u+(hi==stations.end() ? 1.f : 0.f);
        if (end<=lo || end-lo>.25f) return {};
        const float t=std::clamp((u-lo)/(end-lo),0.f,1.f);
        auto blend=[t](auto x,auto y){return unitRim(x*(1-t)+y*t);};
        const auto desired=blend(a.desired,b.desired);
        const auto normal=unitRim({agy_m3::Dot(desired,blend(a.t,b.t)),agy_m3::Dot(desired,blend(a.b,b.b)),
                                   agy_m3::Dot(desired,blend(a.n,b.n))});
        field[i]={normal.x,normal.y,normal.z,0};
    }
    // Use the same representable rotations as the inverse texture transform
    // throughout the free neck so coarse mesh spacing cannot change its dry relief.
    for (const auto& sample:freeNeck) fitVertex(sample.vertex,sample.u,sample.height);
    return result;
}
} // namespace metahead_fw
