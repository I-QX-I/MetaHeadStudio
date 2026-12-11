// D3D11 post-transform cache and colour test with the two index orders of the same groom.
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <vector>
using Microsoft::WRL::ComPtr;
using namespace std::filesystem;

static void ok(HRESULT hr) { if (FAILED(hr)) throw std::runtime_error("D3D11 failure"); }
static std::vector<char> read(const path& p) {
    std::ifstream f(p,std::ios::binary|std::ios::ate);
    const auto size=f.tellg();
    if (size<=0 || size>120000000) throw std::runtime_error("Invalid fixture");
    f.seekg(0); std::vector<char> v(static_cast<size_t>(size));
    if (!f.read(v.data(),size)) throw std::runtime_error("Truncated fixture");
    return v;
}
int wmain(int argc,wchar_t** argv) try {
    if (argc!=2) return 2;
    const path dir=argv[1];
    ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx;
    ok(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&dev,nullptr,&ctx));
    auto buffer=[&](const std::vector<char>& bytes,UINT flags) {
        D3D11_BUFFER_DESC desc{};desc.ByteWidth=static_cast<UINT>(bytes.size());desc.Usage=D3D11_USAGE_IMMUTABLE;desc.BindFlags=flags;
        D3D11_SUBRESOURCE_DATA data{bytes.data()};ComPtr<ID3D11Buffer> b;ok(dev->CreateBuffer(&desc,&data,&b));return b;
    };
    auto vb=buffer(read(dir/L"vertices.bin"),D3D11_BIND_VERTEX_BUFFER);
    auto first=buffer(read(dir/L"split.bin"),D3D11_BIND_INDEX_BUFFER), second=buffer(read(dir/L"adjacent.bin"),D3D11_BIND_INDEX_BUFFER);
    auto ranges=read(dir/L"ranges.bin"), atlas=read(dir/L"rgba.bin");
    const UINT n=static_cast<UINT>(std::sqrt(static_cast<double>(atlas.size()/4)));
    if (4ull*n*n!=atlas.size() || ranges.size()%12) throw std::runtime_error("Bad fixture shape");
    D3D11_TEXTURE2D_DESC td{};td.Width=td.Height=n;td.MipLevels=td.ArraySize=td.SampleDesc.Count=1;
    td.Format=DXGI_FORMAT_R8G8B8A8_UNORM;td.BindFlags=D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA input{atlas.data(),4*n};ComPtr<ID3D11Texture2D> tex;
    ok(dev->CreateTexture2D(&td,&input,&tex));ComPtr<ID3D11ShaderResourceView> srv;ok(dev->CreateShaderResourceView(tex.Get(),nullptr,&srv));
    constexpr UINT width=320;
    td.Width=td.Height=width;td.BindFlags=D3D11_BIND_RENDER_TARGET;ComPtr<ID3D11Texture2D> image;
    ok(dev->CreateTexture2D(&td,nullptr,&image));ComPtr<ID3D11RenderTargetView> target;ok(dev->CreateRenderTargetView(image.Get(),nullptr,&target));
    td.BindFlags=0;td.Usage=D3D11_USAGE_STAGING;td.CPUAccessFlags=D3D11_CPU_ACCESS_READ;ComPtr<ID3D11Texture2D> staging;
    ok(dev->CreateTexture2D(&td,nullptr,&staging));
    td.BindFlags=D3D11_BIND_DEPTH_STENCIL;td.Usage=D3D11_USAGE_DEFAULT;td.CPUAccessFlags=0;td.Format=DXGI_FORMAT_D32_FLOAT;
    ComPtr<ID3D11Texture2D> z;ok(dev->CreateTexture2D(&td,nullptr,&z));ComPtr<ID3D11DepthStencilView> depth;ok(dev->CreateDepthStencilView(z.Get(),nullptr,&depth));
    const char hlsl[]=R"(cbuffer Params {float2 az; float dim; float threshold;} Texture2D atlas:register(t0);
        struct Output {float4 p:SV_Position; float2 uv:TEXCOORD; float3 n:NORMAL;};
        Output VS(float3 p:POSITION,float3 n:NORMAL,float2 uv:TEXCOORD){Output o;
        o.p=float4(dot(p.xy,az)/12,(p.z-123.6)/12,.5+dot(p.xy,float2(-az.y,az.x))/40,1);
        o.uv=uv;o.n=n;return o;}
        float4 PS(Output o):SV_Target {float4 c=atlas.Load(int3(clamp(o.uv,0,.999999)*dim,0));
        clip(c.a-threshold);return float4(c.rgb*(.55+.45*abs(normalize(o.n).x)),1);})";
    auto compile=[&](const char* entry,const char* profile) {ComPtr<ID3DBlob> b,e;
        ok(D3DCompile(hlsl,sizeof(hlsl),nullptr,nullptr,nullptr,entry,profile,0,0,&b,&e));return b;};
    auto vsb=compile("VS","vs_5_0"),psb=compile("PS","ps_5_0");
    ComPtr<ID3D11VertexShader> vs;ComPtr<ID3D11PixelShader> ps;
    ok(dev->CreateVertexShader(vsb->GetBufferPointer(),vsb->GetBufferSize(),nullptr,&vs));
    ok(dev->CreatePixelShader(psb->GetBufferPointer(),psb->GetBufferSize(),nullptr,&ps));
    D3D11_INPUT_ELEMENT_DESC elements[]={{"POSITION",0,DXGI_FORMAT_R32G32B32_FLOAT,0,0},{"NORMAL",0,DXGI_FORMAT_R32G32B32_FLOAT,0,12},{"TEXCOORD",0,DXGI_FORMAT_R32G32_FLOAT,0,24}};
    ComPtr<ID3D11InputLayout> layout;ok(dev->CreateInputLayout(elements,3,vsb->GetBufferPointer(),vsb->GetBufferSize(),&layout));
    UINT stride=32,offset=0;ctx->IASetVertexBuffers(0,1,vb.GetAddressOf(),&stride,&offset);ctx->IASetInputLayout(layout.Get());
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);ctx->VSSetShader(vs.Get(),nullptr,0);ctx->PSSetShader(ps.Get(),nullptr,0);
    ctx->PSSetShaderResources(0,1,srv.GetAddressOf());ctx->OMSetRenderTargets(1,target.GetAddressOf(),depth.Get());
    D3D11_VIEWPORT vp{0,0,width,width,0,1};ctx->RSSetViewports(1,&vp);
    D3D11_BUFFER_DESC cbd{};cbd.ByteWidth=16;cbd.BindFlags=D3D11_BIND_CONSTANT_BUFFER;ComPtr<ID3D11Buffer> cb;
    ok(dev->CreateBuffer(&cbd,nullptr,&cb));ctx->VSSetConstantBuffers(0,1,cb.GetAddressOf());ctx->PSSetConstantBuffers(0,1,cb.GetAddressOf());
    D3D11_QUERY_DESC query{D3D11_QUERY_PIPELINE_STATISTICS,0};ComPtr<ID3D11Query> count;ok(dev->CreateQuery(&query,&count));
    UINT64 total[2]{},differentPixels=0,renderedPixels=0;
    for (unsigned angle=0;angle<8;++angle) {
        std::vector<unsigned> reference(width*width);
        for (unsigned pass=0;pass<2;++pass) {
            const float clear[4]{};ctx->ClearRenderTargetView(target.Get(),clear);ctx->ClearDepthStencilView(depth.Get(),D3D11_CLEAR_DEPTH,1,0);
            ctx->IASetIndexBuffer(pass?second.Get():first.Get(),DXGI_FORMAT_R16_UINT,0);ctx->Begin(count.Get());
            const auto* draws=reinterpret_cast<const UINT*>(ranges.data());UINT index=0;
            for(size_t r=0;r<ranges.size()/12;++r) {
                const float a=angle*.785398163f,params[]={std::cos(a),std::sin(a),static_cast<float>(n),draws[3*r+2]/255.f};
                ctx->UpdateSubresource(cb.Get(),0,nullptr,params,0,0);
                ctx->DrawIndexed(draws[3*r],index,draws[3*r+1]);index+=draws[3*r];
            }
            ctx->End(count.Get());ctx->CopyResource(staging.Get(),image.Get());D3D11_MAPPED_SUBRESOURCE mapped{};
            ok(ctx->Map(staging.Get(),0,D3D11_MAP_READ,0,&mapped));
            for(unsigned y=0;y<width;++y) for(unsigned x=0;x<width;++x) {
                auto c=reinterpret_cast<const unsigned*>(static_cast<const char*>(mapped.pData)+y*mapped.RowPitch)[x];
                if (!pass) {reference[y*width+x]=c;renderedPixels+=c!=0;} else differentPixels+=c!=reference[y*width+x];
            }
            ctx->Unmap(staging.Get(),0);D3D11_QUERY_DATA_PIPELINE_STATISTICS stats{};
            while(ctx->GetData(count.Get(),&stats,sizeof(stats),0)==S_FALSE) Sleep(0);
            total[pass]+=stats.VSInvocations;
        }
    }
    std::cout<<"{\"legacy_vs\":"<<total[0]<<",\"adjacent_vs\":"<<total[1]<<",\"colour_different_pixels\":"<<differentPixels
             <<",\"covered_pixels\":"<<renderedPixels<<",\"views\":8}\n";
    return renderedPixels>0 && total[1]<total[0] && differentPixels==0 ? 0 : 1;
} catch(const std::exception& e) {std::cerr<<e.what()<<'\n';return 2;}
