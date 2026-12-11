// Isolated hardware replay. Its measurements deliberately exclude Skyrim, FSMP and skinning.
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>
using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;
using Point = std::array<float,4>;

static void check(HRESULT value) {
    if (FAILED(value)) throw std::runtime_error("D3D failure " + std::to_string(static_cast<unsigned>(value)));
}
struct Input {
    ComPtr<ID3D11ShaderResourceView> view;
    UINT points = 0;
    Input(ID3D11Device* device, const fs::path& path, UINT stride=sizeof(Point)) {
        std::ifstream stream(path,std::ios::binary | std::ios::ate);
        const auto bytes = stream.tellg();
        // All inputs use bounded offline fixtures.
        constexpr auto maxReplayBytes = 786432LL * 6 * 48;
        if (bytes <= 0 || bytes % stride || bytes > maxReplayBytes) throw std::runtime_error("invalid input");
        points = static_cast<UINT>(bytes / stride);
        std::vector<char> data(static_cast<size_t>(bytes));
        stream.seekg(0);
        if (!stream.read(data.data(), bytes)) throw std::runtime_error("input truncated");
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth=points*stride; desc.Usage=D3D11_USAGE_IMMUTABLE; desc.BindFlags=D3D11_BIND_SHADER_RESOURCE;
        desc.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED; desc.StructureByteStride=stride;
        D3D11_SUBRESOURCE_DATA initial{data.data(),0,0};
        ComPtr<ID3D11Buffer> buffer;
        check(device->CreateBuffer(&desc,&initial,&buffer));
        check(device->CreateShaderResourceView(buffer.Get(),nullptr,&view));
    }
};
struct Frame {
    UINT mode, rings;
    float center, halfWidth, yaw, padding[3];
};
template<class T> static T queryData(ID3D11DeviceContext* ctx, ID3D11Query* query) {
    T data{}; HRESULT h=S_FALSE;
    while ((h=ctx->GetData(query,&data,sizeof(data),0))==S_FALSE) Sleep(0);
    check(h); return data;
}
template<class Work> static double gpuTime(ID3D11Device* dev,ID3D11DeviceContext* ctx,Work work) {
    ComPtr<ID3D11Query> disjoint,start,end;
    D3D11_QUERY_DESC q{D3D11_QUERY_TIMESTAMP_DISJOINT,0};
    check(dev->CreateQuery(&q,&disjoint)); q.Query=D3D11_QUERY_TIMESTAMP;
    check(dev->CreateQuery(&q,&start)); check(dev->CreateQuery(&q,&end));
    ctx->Begin(disjoint.Get()); ctx->End(start.Get()); work(); ctx->End(end.Get()); ctx->End(disjoint.Get());
    auto time=queryData<D3D11_QUERY_DATA_TIMESTAMP_DISJOINT>(ctx,disjoint.Get());
    auto a=queryData<UINT64>(ctx,start.Get()),b=queryData<UINT64>(ctx,end.Get());
    return time.Disjoint ? -1. : 1000.*(b-a)/time.Frequency;
}
static ComPtr<ID3DBlob> compile(const fs::path& shader,const char* target,const char* entry) {
    ComPtr<ID3DBlob> result,error;
    auto hr=D3DCompileFromFile(shader.c_str(),nullptr,nullptr,entry,target,D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&result,&error);
    if (FAILED(hr) && error) std::cerr<<static_cast<const char*>(error->GetBufferPointer());
    check(hr); return result;
}
int wmain(int argc,wchar_t** argv) {
    if (argc!=3) return 2;
    try {
        fs::path dir(argv[1]),shader(argv[2]);
        constexpr UINT width=768;
        ComPtr<ID3D11Device> dev;
        ComPtr<ID3D11DeviceContext> ctx;
        D3D_FEATURE_LEVEL level;
        check(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&dev,&level,&ctx));
        ComPtr<IDXGIDevice> dxgi; ComPtr<IDXGIAdapter> adapter;
        check(dev.As(&dxgi)); check(dxgi->GetAdapter(&adapter));
        DXGI_ADAPTER_DESC adapterDesc{}; check(adapter->GetDesc(&adapterDesc));
        std::wcout<<L"adapter "<<adapterDesc.Description<<L" / feature "<<level<<L'\n';
        UINT quality=0; check(dev->CheckMultisampleQualityLevels(DXGI_FORMAT_R8G8B8A8_UNORM,4,&quality));
        if (!quality) throw std::runtime_error("4x MSAA unavailable");
        D3D11_TEXTURE2D_DESC td{};
        td.Width=td.Height=width; td.MipLevels=td.ArraySize=1; td.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count=4; td.BindFlags=D3D11_BIND_RENDER_TARGET;
        ComPtr<ID3D11Texture2D> target,depth,resolved,readback;
        check(dev->CreateTexture2D(&td,nullptr,&target));
        ComPtr<ID3D11RenderTargetView> rtv; check(dev->CreateRenderTargetView(target.Get(),nullptr,&rtv));
        td.Format=DXGI_FORMAT_D32_FLOAT; td.BindFlags=D3D11_BIND_DEPTH_STENCIL;
        check(dev->CreateTexture2D(&td,nullptr,&depth));
        ComPtr<ID3D11DepthStencilView> dsv; check(dev->CreateDepthStencilView(depth.Get(),nullptr,&dsv));
        td.Format=DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count=1; td.BindFlags=0;
        check(dev->CreateTexture2D(&td,nullptr,&resolved));
        td.Usage=D3D11_USAGE_STAGING; td.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        check(dev->CreateTexture2D(&td,nullptr,&readback));
        auto vb=compile(shader,"vs_5_0","VS"), pb=compile(shader,"ps_5_0","PS");
        ComPtr<ID3D11VertexShader> vs; ComPtr<ID3D11PixelShader> ps;
        check(dev->CreateVertexShader(vb->GetBufferPointer(),vb->GetBufferSize(),nullptr,&vs));
        check(dev->CreatePixelShader(pb->GetBufferPointer(),pb->GetBufferSize(),nullptr,&ps));
        D3D11_BUFFER_DESC cbd{}; cbd.ByteWidth=sizeof(Frame); cbd.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
        ComPtr<ID3D11Buffer> cb; check(dev->CreateBuffer(&cbd,nullptr,&cb));
        D3D11_RASTERIZER_DESC rd{}; rd.FillMode=D3D11_FILL_SOLID; rd.CullMode=D3D11_CULL_NONE;
        rd.DepthClipEnable=TRUE; rd.MultisampleEnable=TRUE;
        ComPtr<ID3D11RasterizerState> raster; check(dev->CreateRasterizerState(&rd,&raster));
        rd.CullMode=D3D11_CULL_BACK; rd.FrontCounterClockwise=TRUE;
        ComPtr<ID3D11RasterizerState> backCull; check(dev->CreateRasterizerState(&rd,&backCull));
        ctx->RSSetState(raster.Get());
        D3D11_VIEWPORT viewport{0,0,float(width),float(width),0,1}; ctx->RSSetViewports(1,&viewport);
        ctx->OMSetRenderTargets(1,rtv.GetAddressOf(),dsv.Get());
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(vs.Get(),nullptr,0); ctx->PSSetShader(ps.Get(),nullptr,0);
        ctx->VSSetConstantBuffers(0,1,cb.GetAddressOf()); ctx->PSSetConstantBuffers(0,1,cb.GetAddressOf());
        std::array<Input,3> inputs={Input(dev.Get(),dir/L"head.bin"),Input(dev.Get(),dir/L"native.bin"),Input(dev.Get(),dir/L"all.bin")};
        Input nativePosed(dev.Get(), dir/L"native-posed.bin");
        std::vector<std::array<UINT,3>> draws;
        std::ifstream ranges(dir/L"native-draws.txt");
        std::array<UINT,3> range{};
        UINT indexCount=0;
        while(ranges>>range[0]>>range[1]>>range[2]) {
            if (!range[0] || range[0]>65535u*3u || range[1]>1 || range[2]>=inputs[1].points/3)
                throw std::runtime_error("Invalid NIF draw range");
            indexCount+=range[0]; draws.push_back(range);
        }
        if (!indexCount || indexCount>786432u*6u) throw std::runtime_error("Invalid NIF index total");
        // Each NIF has a local 16-bit palette of vertices. The shader fetches
        // positions through an SRV, so bind a matching slice for each call.
        std::array<std::vector<ComPtr<ID3D11ShaderResourceView>>,2> slices;
        for (UINT pose=0;pose<2;++pose) {
            auto& input=pose?nativePosed:inputs[1];
            ComPtr<ID3D11Resource> resource; input.view->GetResource(&resource);
            D3D11_SHADER_RESOURCE_VIEW_DESC desc{}; input.view->GetDesc(&desc);
            for (std::size_t part=0;part<draws.size();++part) {
                desc.Buffer.FirstElement=draws[part][2]*3u;
                const auto end=part+1<draws.size()?draws[part+1][2]*3u:input.points;
                if (end<=desc.Buffer.FirstElement) throw std::runtime_error("Invalid NIF vertex slice");
                desc.Buffer.NumElements=end-desc.Buffer.FirstElement;
                check(dev->CreateShaderResourceView(resource.Get(),&desc,&slices[pose].emplace_back()));
            }
        }
        std::vector<std::uint16_t> elements(indexCount);
        std::ifstream indices(dir/L"native-index.bin",std::ios::binary);
        if (!indices.read(reinterpret_cast<char*>(elements.data()),indexCount*2)) throw std::runtime_error("Truncated indices");
        D3D11_BUFFER_DESC ib{}; ib.ByteWidth=indexCount*2; ib.Usage=D3D11_USAGE_IMMUTABLE; ib.BindFlags=D3D11_BIND_INDEX_BUFFER;
        D3D11_SUBRESOURCE_DATA initIndex{elements.data(),0,0}; ComPtr<ID3D11Buffer> indexBuffer;
        check(dev->CreateBuffer(&ib,&initIndex,&indexBuffer));
        ctx->IASetIndexBuffer(indexBuffer.Get(),DXGI_FORMAT_R16_UINT,0);
        auto draw=[&](UINT mode,float yaw,ID3D11ShaderResourceView* source=nullptr,UINT vertices=0,float pitch=0.f) {
            Frame frame{mode,14,123.8f,15.2f,yaw,{pitch}};
            ctx->UpdateSubresource(cb.Get(),0,nullptr,&frame,0,0);
            if(!source) source=inputs[mode].view.Get();
            ctx->VSSetShaderResources(0,1,&source);
            if (mode==1) {
                UINT start=0;
                for (std::size_t i=0;i<draws.size();++i) {
                    const auto& part=draws[i];
                    if (vertices && start>=vertices) break;
                    auto* slice=slices[source==nativePosed.view.Get()][i].Get();
                    ctx->VSSetShaderResources(0,1,&slice);
                    ctx->RSSetState(part[1] ? raster.Get() : backCull.Get());
                    ctx->DrawIndexed(part[0],start,0); start+=part[0];
                }
            } else {
                ctx->RSSetState(raster.Get());
                ctx->Draw(mode==2 ? inputs[mode].points/14*13*6 : inputs[mode].points/3,0);
            }
        };
        std::ofstream measurements(dir/L"gpu-ms.csv");
        measurements<<"view,mode,frame,gpu_ms\n";
        // Test the same palette update a world-pass consumer would supply.
        Input families(dev.Get(),dir/L"families.bin",4),skin(dev.Get(),dir/L"guide-skin.bin",32),palette(dev.Get(),dir/L"palette.bin");
        auto compute=compile(shader.parent_path()/L"strand_skin.hlsl","cs_5_0","CS");
        ComPtr<ID3D11ComputeShader> cs; check(dev->CreateComputeShader(compute->GetBufferPointer(),compute->GetBufferSize(),nullptr,&cs));
        std::array<ID3D11ShaderResourceView*,4> srvs={inputs[2].view.Get(),families.view.Get(),skin.view.Get(),palette.view.Get()};
        D3D11_BUFFER_DESC outDesc{};
        outDesc.ByteWidth=inputs[2].points*sizeof(Point); outDesc.BindFlags=D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
        outDesc.StructureByteStride=sizeof(Point); outDesc.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        ComPtr<ID3D11Buffer> posed,readPoints;
        check(dev->CreateBuffer(&outDesc,nullptr,&posed));
        ComPtr<ID3D11UnorderedAccessView> uav; check(dev->CreateUnorderedAccessView(posed.Get(),nullptr,&uav));
        struct Info { UINT count,rings,fitOffset;float scale; } info{inputs[2].points,14,palette.points-3,1.035f};
        D3D11_BUFFER_DESC meta{};meta.ByteWidth=16;meta.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
        D3D11_SUBRESOURCE_DATA initial{&info,0,0};ComPtr<ID3D11Buffer> constants;check(dev->CreateBuffer(&meta,&initial,&constants));
        ctx->CSSetShader(cs.Get(),nullptr,0);ctx->CSSetShaderResources(0,4,srvs.data());
        ctx->CSSetUnorderedAccessViews(0,1,uav.GetAddressOf(),nullptr);ctx->CSSetConstantBuffers(0,1,constants.GetAddressOf());
        for(UINT frame=0;frame<13;frame++) {
            double elapsed=gpuTime(dev.Get(),ctx.Get(),[&](){ctx->Dispatch((info.count+63)/64,1,1);});
            if(frame && elapsed>=0) measurements<<0<<','<<3<<','<<frame<<','<<elapsed<<'\n';
        }
        ID3D11UnorderedAccessView* clearUav=nullptr;
        ctx->CSSetUnorderedAccessViews(0,1,&clearUav,nullptr);
        outDesc.BindFlags=outDesc.MiscFlags=outDesc.StructureByteStride=0;
        outDesc.Usage=D3D11_USAGE_STAGING; outDesc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        check(dev->CreateBuffer(&outDesc,nullptr,&readPoints));ctx->CopyResource(readPoints.Get(),posed.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};check(ctx->Map(readPoints.Get(),0,D3D11_MAP_READ,0,&mapped));
        std::ofstream(dir/L"gpu-posed.bin",std::ios::binary).write(static_cast<const char*>(mapped.pData),outDesc.ByteWidth);
        ctx->Unmap(readPoints.Get(),0);
        ComPtr<ID3D11ShaderResourceView> posedView;
        check(dev->CreateShaderResourceView(posed.Get(),nullptr,&posedView));
        std::array<UINT,2> lod{};
        if(!(std::ifstream(dir/L"lod-counts.txt")>>lod[0]>>lod[1]) || !lod[1] || lod[1]>=lod[0] || lod[0]>=indexCount)
            throw std::runtime_error("Invalid native strand LOD draw bounds");
        constexpr std::array<float,9> viewYaw{0.f,.78f,0.f,1.5707963f,3.1415926f,0.f,0.f,-.87f,.86f};
        for (UINT view=0;view<viewYaw.size();++view) for (UINT mode=view==2?2:1;mode<=(view>4?1u:2u);++mode) {
            float yaw=viewYaw[view];
            for (UINT frame=0;frame<13;++frame) {
                const float clear[4]={.19f,.21f,.23f,0};
                ctx->ClearRenderTargetView(rtv.Get(),clear); ctx->ClearDepthStencilView(dsv.Get(),D3D11_CLEAR_DEPTH,1,0);
                const float pitch=view==7?.65f:0.f;
                draw(0,yaw,nullptr,0,pitch);
                auto* source=view==2?posedView.Get():view==8?nativePosed.view.Get():nullptr;
                double elapsed=gpuTime(dev.Get(),ctx.Get(),[&](){draw(mode,yaw,source,(view==5||view==6)?lod[view-5]:0,pitch);});
                if (frame && elapsed>=0) measurements<<view<<','<<mode<<','<<frame<<','<<elapsed<<'\n';
            }
            ctx->ResolveSubresource(resolved.Get(),0,target.Get(),0,DXGI_FORMAT_R8G8B8A8_UNORM);
            ctx->CopyResource(readback.Get(),resolved.Get());
            D3D11_MAPPED_SUBRESOURCE map{}; check(ctx->Map(readback.Get(),0,D3D11_MAP_READ,0,&map));
            std::ofstream shot(dir/(std::to_string(view)+"-"+std::to_string(mode)+".rgba"),std::ios::binary);
            for (UINT y=0;y<width;++y) shot.write(static_cast<const char*>(map.pData)+y*map.RowPitch,4*width);
            ctx->Unmap(readback.Get(),0);
        }
    } catch(std::exception const& ex) { std::cerr<<ex.what()<<'\n'; return 1; }
    return 0;
}
