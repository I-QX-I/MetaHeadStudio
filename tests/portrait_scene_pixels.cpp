// Offline Windows D3D11 test. The supplied pixel-shader programs and materials are local inputs.
#define NOMINMAX
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <vector>
#include "../src/metahead-framework/face_detail_texture.h"
using Microsoft::WRL::ComPtr;
namespace fs=std::filesystem;
constexpr UINT size=288;
using Vec=std::array<float,4>;
using Rig=std::array<std::array<float,8>,3>;
void ok(HRESULT h){if(FAILED(h)) throw std::runtime_error("D3D call failed "+std::to_string(h));}
void get(std::ifstream& f,void* p,size_t n){if(!f.read(static_cast<char*>(p),n))throw std::runtime_error("Incomplete test input");}
struct Mesh { ComPtr<ID3D11Buffer> vb,ib;ComPtr<ID3D11ShaderResourceView> color,normal;UINT count{},id{},alphaOp{},threshold{}; };

struct TestRenderer {
    ComPtr<ID3D11Device>d; ComPtr<ID3D11DeviceContext>c;
    ComPtr<ID3D11Texture2D> image,stage,z;
    ComPtr<ID3D11RenderTargetView> rt; ComPtr<ID3D11DepthStencilView> depth;
    ComPtr<ID3D11VertexShader> vs, genericVS;
    std::array<ComPtr<ID3D11PixelShader>,4> programs;
    ComPtr<ID3D11DepthStencilState> matchDepth;
    ComPtr<ID3D11BlendState> depthOnly;
    ComPtr<ID3D11InputLayout>layout;ComPtr<ID3D11SamplerState>samp;ComPtr<ID3D11RasterizerState>raster;
    std::array<ComPtr<ID3D11Buffer>,13> cb;
    std::array<ComPtr<ID3D11ShaderResourceView>,4> neutral;
    std::vector<Mesh> meshes;std::string api;
    using Block = std::array<Vec,128>;
    ComPtr<ID3D11Buffer> buffer(UINT bytes,UINT bind,const void* data,UINT stride=0) {
        D3D11_BUFFER_DESC b{};b.ByteWidth=bytes;b.BindFlags=bind;b.Usage=data?D3D11_USAGE_IMMUTABLE:D3D11_USAGE_DEFAULT;
        if(stride){b.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;b.StructureByteStride=stride;}
        D3D11_SUBRESOURCE_DATA sub{data,0,0}; ComPtr<ID3D11Buffer> result;
        ok(d->CreateBuffer(&b,data?&sub:nullptr,&result));return result;
    }
    ComPtr<ID3D11ShaderResourceView> texture(UINT w,UINT h,const void* texels) {
        D3D11_TEXTURE2D_DESC t{};t.Width=w;t.Height=h;t.ArraySize=t.MipLevels=1;t.SampleDesc.Count=1;
        t.Format=DXGI_FORMAT_R8G8B8A8_UNORM;t.Usage=D3D11_USAGE_IMMUTABLE;t.BindFlags=D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA sub{texels,w*4,0};ComPtr<ID3D11Texture2D> img;
        ComPtr<ID3D11ShaderResourceView> rv;ok(d->CreateTexture2D(&t,&sub,&img));ok(d->CreateShaderResourceView(img.Get(),nullptr,&rv));return rv;
    }
    ComPtr<ID3D11ShaderResourceView> list(const void* src,UINT count,UINT stride) {
        auto b=buffer(count*stride,D3D11_BIND_SHADER_RESOURCE,src,stride);
        D3D11_SHADER_RESOURCE_VIEW_DESC s{};s.ViewDimension=D3D11_SRV_DIMENSION_BUFFER;s.Buffer.NumElements=count;
        ComPtr<ID3D11ShaderResourceView> r;ok(d->CreateShaderResourceView(b.Get(),&s,&r));return r;
    }
    void set(UINT slot,const Block& values) { c->UpdateSubresource(cb[slot].Get(),0,nullptr,&values,0,0); }
    ComPtr<ID3DBlob> compile(fs::path p,const char* e,const char* target,bool generic=false) {
        const D3D_SHADER_MACRO community[]={{"COMMUNITY_SURFACE","1"},{nullptr,nullptr}};
        const D3D_SHADER_MACRO simple[]={{"GENERIC_NO_VIEW","1"},{nullptr,nullptr}};
        ComPtr<ID3DBlob> code,msg;auto h=D3DCompileFromFile(p.c_str(),api=="stock"?(generic?simple:nullptr):community,nullptr,e,target,D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&code,&msg);
        if(FAILED(h)&&msg) std::cerr<<static_cast<const char*>(msg->GetBufferPointer());ok(h);return code;
    }
    TestRenderer(const fs::path& shader,const fs::path& skin,const fs::path& object,const fs::path& body,std::string renderer):api(std::move(renderer)) {
        D3D_FEATURE_LEVEL feature;ok(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&d,&feature,&c));
        ComPtr<IDXGIDevice> dx;ComPtr<IDXGIAdapter> adapter;DXGI_ADAPTER_DESC desc{};
        ok(d.As(&dx));ok(dx->GetAdapter(&adapter));ok(adapter->GetDesc(&desc));std::wcout<<desc.Description<<L" D3D feature 0x"<<std::hex<<feature<<L"\n";
        auto v=compile(shader,"VS","vs_5_0");ok(d->CreateVertexShader(v->GetBufferPointer(),v->GetBufferSize(),nullptr,&vs));
        if(api=="stock"){
            auto g=compile(shader,"VS","vs_5_0",true);ok(d->CreateVertexShader(g->GetBufferPointer(),g->GetBufferSize(),nullptr,&genericVS));
        }
        D3D11_INPUT_ELEMENT_DESC in[]={{"POSITION",0,DXGI_FORMAT_R32G32B32_FLOAT,0,0,D3D11_INPUT_PER_VERTEX_DATA,0},{"NORMAL",0,DXGI_FORMAT_R32G32B32_FLOAT,0,12,D3D11_INPUT_PER_VERTEX_DATA,0},{"TANGENT",0,DXGI_FORMAT_R32G32B32_FLOAT,0,24,D3D11_INPUT_PER_VERTEX_DATA,0},{"BINORMAL",0,DXGI_FORMAT_R32G32B32_FLOAT,0,36,D3D11_INPUT_PER_VERTEX_DATA,0},{"TEXCOORD",0,DXGI_FORMAT_R32G32_FLOAT,0,48,D3D11_INPUT_PER_VERTEX_DATA,0}};
        ok(d->CreateInputLayout(in,5,v->GetBufferPointer(),v->GetBufferSize(),&layout));
        auto mask=compile(shader,"Mask","ps_5_0");ok(d->CreatePixelShader(mask->GetBufferPointer(),mask->GetBufferSize(),nullptr,&programs[3]));
        unsigned i=0;for(auto path:{skin,object,body}){ComPtr<ID3DBlob>b;ok(D3DReadFileToBlob(path.c_str(),&b));ok(d->CreatePixelShader(b->GetBufferPointer(),b->GetBufferSize(),nullptr,&programs[i++]));}
        D3D11_TEXTURE2D_DESC t{};t.Width=t.Height=size;t.ArraySize=t.MipLevels=1;t.SampleDesc.Count=1;t.Format=DXGI_FORMAT_R8G8B8A8_UNORM;t.BindFlags=D3D11_BIND_RENDER_TARGET;
        ok(d->CreateTexture2D(&t,nullptr,&image));ok(d->CreateRenderTargetView(image.Get(),nullptr,&rt));
        t.BindFlags=0;t.Usage=D3D11_USAGE_STAGING;t.CPUAccessFlags=D3D11_CPU_ACCESS_READ;ok(d->CreateTexture2D(&t,nullptr,&stage));
        t.BindFlags=D3D11_BIND_DEPTH_STENCIL;t.Usage=D3D11_USAGE_DEFAULT;t.CPUAccessFlags=0;t.Format=DXGI_FORMAT_D32_FLOAT;ok(d->CreateTexture2D(&t,nullptr,&z));ok(d->CreateDepthStencilView(z.Get(),nullptr,&depth));
        c->OMSetRenderTargets(1,rt.GetAddressOf(),depth.Get());D3D11_VIEWPORT vp{0,0,float(size),float(size),0,1};c->RSSetViewports(1,&vp);
        D3D11_DEPTH_STENCIL_DESC depthMatch{};depthMatch.DepthEnable=TRUE;depthMatch.DepthFunc=D3D11_COMPARISON_EQUAL;depthMatch.DepthWriteMask=D3D11_DEPTH_WRITE_MASK_ZERO;
        ok(d->CreateDepthStencilState(&depthMatch,&matchDepth));
        D3D11_BLEND_DESC noColor{};noColor.RenderTarget[0].RenderTargetWriteMask=0;ok(d->CreateBlendState(&noColor,&depthOnly));
        D3D11_SAMPLER_DESC ss{};ss.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;ss.AddressU=ss.AddressV=ss.AddressW=D3D11_TEXTURE_ADDRESS_WRAP;ss.MaxLOD=D3D11_FLOAT32_MAX;ok(d->CreateSamplerState(&ss,&samp));
        for(unsigned j=0;j<16;++j)c->PSSetSamplers(j,1,samp.GetAddressOf());
        D3D11_RASTERIZER_DESC rs{};rs.FillMode=D3D11_FILL_SOLID;rs.CullMode=D3D11_CULL_NONE;rs.DepthClipEnable=TRUE;ok(d->CreateRasterizerState(&rs,&raster));c->RSSetState(raster.Get());
        c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);c->IASetInputLayout(layout.Get());c->VSSetShader(vs.Get(),nullptr,0);
        for(unsigned j=0;j<cb.size();++j){cb[j]=buffer(sizeof(Block),D3D11_BIND_CONSTANT_BUFFER,nullptr);set(j,{});c->PSSetConstantBuffers(j,1,cb[j].GetAddressOf());}
        c->VSSetConstantBuffers(7,1,cb[7].GetAddressOf());
        const unsigned colors[]={0xff000000,0xff808080,0xff404040,0xffffffff};
        for(unsigned j=0;j<4;++j) neutral[j]=texture(1,1,colors+j);
        for(UINT j:{2u,6u,9u,11u,12u})c->PSSetShaderResources(j,1,neutral[0].GetAddressOf());
        ComPtr<ID3D11Texture2D> detailTex;ComPtr<ID3D11ShaderResourceView> detailView;
        if(!metahead::ensureFaceDetailTexture(d.Get(),detailTex,detailView))throw std::runtime_error("Face detail");
        c->PSSetShaderResources(4,1,detailView.GetAddressOf());
        // The live GPU compositor binds the actor's 4x4 tint, not the pre-load
        // fallback neutral tint. The matching test body's RGB is (255,255,255).
        const std::array<UINT,16> actorTint=[] {std::array<UINT,16> a{};a.fill(0x00ffffff);return a;}();
        auto faceTint=texture(4,4,actorTint.data());c->PSSetShaderResources(3,1,faceTint.GetAddressOf());
        c->PSSetShaderResources(14,1,neutral[3].GetAddressOf());
        Block frame{},shared{},settings{},perm{},tech{},mat{};
        for(unsigned m:{0u,4u,8u,12u,16u,20u,24u,28u,32u,36u}) for(unsigned n=0;n<4;++n)frame[m+n][n]=1;
        frame[40]={0,-85,0,0};frame[42]={0,0,0,0};frame[43]=frame[44]={1,1,1,1};set(12,frame);
        shared[33]={1000,1,0,0};shared[34]={float(size),float(size),1.f/size,1.f/size};set(5,shared);
        UINT dimensions[4]{1,1,1,0};std::memcpy(&settings[api=="os"?12:11],dimensions,16);
        // The two installed feature-buffer layouts differ. Hold the documented
        // directional, point, ambient and related color multipliers at unity.
        if(api=="cs"){settings[47][2]=settings[47][3]=1;settings[48]={1,1,1,1};}
        if(api=="os"){settings[60]={1,1,1,1};settings[61][0]=1;settings[73]={1,1,1,1};settings[74][3]=1;}
        set(6,settings);
        UINT flags[4]{0,0,1,0};std::memcpy(perm.data(),flags,16);set(4,perm);
        tech[0][3]=1;tech[1]={8,8,8,0};tech[2]={0,0,1.f/size,1.f/size};set(0,tech);
        mat[1]={1,1,1,1};mat[4]={.12,.12,.12,18};mat[7]={.25,0,0,0};set(1,mat);
    }
    void load(const fs::path& path) {
        std::ifstream f(path,std::ios::binary);unsigned count;get(f,&count,4);if(count<2 || count>16)throw std::runtime_error("surface count");
        for(unsigned i=0;i<count;++i) {
            std::array<UINT,7> h;get(f,h.data(),sizeof(h));auto [id,n,index,w,height,alphaOp,threshold]=h;
            if(!n || n>524288 || !index || index>3145728 || !w || w>2048 || !height || height>2048)throw std::runtime_error("surface size");
            std::vector<float>v(size_t(n)*14);std::vector<UINT>b(index),pixels(size_t(w)*height);
            get(f,v.data(),4*v.size());get(f,b.data(),4*b.size());if(*std::max_element(b.begin(),b.end())>=n)throw std::runtime_error("index");
            Mesh m;m.id=id;m.count=index;m.alphaOp=alphaOp;m.threshold=threshold;m.vb=buffer(n*56,D3D11_BIND_VERTEX_BUFFER,v.data());m.ib=buffer(index*4,D3D11_BIND_INDEX_BUFFER,b.data());
            get(f,pixels.data(),4*pixels.size());m.color=texture(w,height,pixels.data());
            get(f,pixels.data(),4*pixels.size());m.normal=texture(w,height,pixels.data());meshes.push_back(std::move(m));
        }
    }
    void render(const Rig& lights,int room,float receiverX,int gear,const fs::path& save,bool mask=false) {
        Block geom{};
        const Vec ambient=room==0 ? Vec{.21,.25,.33,1} : Vec{.30,.20,.14,1};
        geom[0]={-.18,-.78,.6,0};geom[1]={.12f*ambient[0],.12f*ambient[1],.12f*ambient[2],0};
        geom[3][2]=1;geom[7][1]=1;for(int ch=0;ch<3;++ch)geom[11+ch][3]=ambient[ch];
        const bool on=lights[0][7]>0;
        const UINT stride=api=="os"?96:80;std::array<unsigned char,96*3> data{};
        for(UINT i=0;i<3;++i){const auto& l=lights[i];std::copy_n(l.begin(),4,geom[15+i].begin());std::copy_n(l.begin()+4,3,geom[22+i].begin());
            float* dst=reinterpret_cast<float*>(data.data()+stride*i);
            std::copy_n(l.begin()+4,3,dst);dst[3]=1;dst[4]=l[3];dst[5]=1/l[3];dst[6]=1/l[3];dst[7]=1;
            std::copy_n(l.begin(),3,dst+8);if(api=="os")std::copy_n(l.begin(),3,dst+12);}
        geom[29][0]=(on&&api=="stock")?3.f:0.f;set(2,geom);
        const UINT ids[3]{0,1,2},grid[4]{0,on?3u:0u,0,0};
        auto ls=list(data.data(),3,stride),ix=list(ids,3,4),gr=list(grid,1,16);
        c->PSSetShaderResources(35,1,ls.GetAddressOf());c->PSSetShaderResources(36,1,ix.GetAddressOf());c->PSSetShaderResources(37,1,gr.GetAddressOf());
        const float bg[]={.015f,.02f,.025f,0},blank[4]{};c->ClearRenderTargetView(rt.Get(),mask?blank:bg);c->ClearDepthStencilView(depth.Get(),D3D11_CLEAR_DEPTH,1,0);
        for(auto& m:meshes){if((m.id==3 && gear==3)||(m.id==4 && gear!=1)||(m.id==5 && gear!=2)||
            ((m.id==6 || m.id==7) && gear!=3))continue;
            Block placement{};placement[0]={receiverX,float(m.id),m.threshold/255.f,float(m.alphaOp)};set(7,placement);
            UINT width=56,start=0;c->IASetVertexBuffers(0,1,m.vb.GetAddressOf(),&width,&start);c->IASetIndexBuffer(m.ib.Get(),DXGI_FORMAT_R32_UINT,0);
            c->VSSetShader(m.id>=4 && m.id<=6 && genericVS ? genericVS.Get() : vs.Get(),nullptr,0);
            c->PSSetShaderResources(0,1,m.color.GetAddressOf());c->PSSetShaderResources(1,1,m.normal.GetAddressOf());
            if(m.alphaOp && !mask) {
                // Respect the original NiAlphaProperty coverage even when testing a
                // retail receiver program compiled without its own alpha-test variant.
                c->OMSetBlendState(depthOnly.Get(),nullptr,0xffffffff);c->PSSetShader(programs[3].Get(),nullptr,0);
                c->DrawIndexed(m.count,0,0);
                c->OMSetBlendState(nullptr,nullptr,0xffffffff);c->OMSetDepthStencilState(matchDepth.Get(),0);
            }
            unsigned program = mask ? 3 : ((m.id==3 || m.id==7) ? 2 : (m.id<=2 ? 0 : 1));
            c->PSSetShader(programs[program].Get(),nullptr,0);
            c->DrawIndexed(m.count,0,0);c->OMSetDepthStencilState(nullptr,0);
        }
        c->CopyResource(stage.Get(),image.Get());D3D11_MAPPED_SUBRESOURCE mapped{};ok(c->Map(stage.Get(),0,D3D11_MAP_READ,0,&mapped));
        std::ofstream out(save,std::ios::binary);for(UINT y=0;y<size;++y)out.write((char*)mapped.pData+y*mapped.RowPitch,size*4);
        c->Unmap(stage.Get(),0);if(!out)throw std::runtime_error("readback write failed");
    }
};
int sceneMain(int argc,wchar_t**argv) {
    if(argc!=9 && argc!=10)return 2;
    TestRenderer renderer(argv[1],argv[2],argv[3],argv[4],fs::path(argv[5]).string());renderer.load(argv[6]);
    std::ifstream f(argv[7],std::ios::binary);fs::path out(argv[8]);fs::create_directories(out);
    if(argc==10) {
        if(std::wstring_view(argv[9])!=L"--motion")return 2;
        unsigned count=0;get(f,&count,sizeof(count));
        if(count==0 || count>512)throw std::runtime_error("Invalid motion sample count");
        for(unsigned i=0;i<count;++i) {
            std::array<unsigned,3> settings;Rig rig;
            get(f,settings.data(),sizeof(settings));get(f,&rig,sizeof(rig));
            const auto [room,gear,mask]=settings;
            if(room>1 || gear>3 || mask>1)throw std::runtime_error("Invalid scene sample");
            renderer.render(rig,room,0,gear,out/(std::to_string(i)+".rgba"),mask!=0);
        }
        if(f.peek()!=std::char_traits<char>::eof())throw std::runtime_error("Unexpected motion input");
        return 0;
    }
    std::array<Rig,6> rigs;get(f,rigs.data(),sizeof(rigs));
    for(int room=0;room<2;++room)for(int gear=0;gear<3;++gear) {
        auto tag=std::to_string(room)+"-"+std::to_string(gear)+"-";
        renderer.render(rigs[5],room,0,gear,out/(tag+"mask.rgba"),true);
        for(int p=0;p<6;++p)renderer.render(rigs[p],room,0,gear,out/(tag+std::to_string(p)+".rgba"));
        renderer.render(rigs[5],room,0,gear,out/(tag+"return.rgba"));
    }
    for(int apart:{24,80,150,360})renderer.render(rigs[1],1,(float)apart,0,out/("near-"+std::to_string(apart)+".rgba"));
    renderer.render(rigs[5],1,360,0,out/"far-off.rgba");return 0;
}
int wmain(int argc,wchar_t**argv){try{return sceneMain(argc,argv);}catch(const std::exception&e){std::cerr<<e.what();return 1;}}
