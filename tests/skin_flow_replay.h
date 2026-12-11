#pragma once
// The optional provider is supplied by the tester. Run its unmodified compute shader
// on D3D11 with independent head/body surfaces and a known cross-UV seam.
namespace skin_flow_replay {
struct Surface {
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11ShaderResourceView> view;
    ComPtr<ID3D11UnorderedAccessView> output;
};
inline int run(const fs::path& directory) {
    constexpr unsigned size=8;
    using Texel=std::array<float,4>;
    using Map=std::array<Texel,size*size>;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    for (auto driver:{D3D_DRIVER_TYPE_HARDWARE,D3D_DRIVER_TYPE_WARP})
        if (SUCCEEDED(D3D11CreateDevice(nullptr,driver,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&context))) break;
    check(device && context,"D3D11 skin provider replay");
    auto compile=[&](const wchar_t* file,const char* entry,const char* target,const D3D_SHADER_MACRO* macros=nullptr){
        ComPtr<ID3DBlob> code,errors;
        const auto hr=D3DCompileFromFile((directory/file).c_str(),macros,nullptr,entry,target,D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&code,&errors);
        check(SUCCEEDED(hr),errors ? static_cast<char*>(errors->GetBufferPointer()) : "Provider shader compilation");
        return code;
    };
    auto compute=[&](const char* entry){
        const auto code=compile(L"Flow.hlsl",entry,"cs_5_0");
        ComPtr<ID3D11ComputeShader> result;
        check(SUCCEEDED(device->CreateComputeShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&result)),"Create flow shader");
        return result;
    };
    compile(L"Gravity.hlsl","GSMain","gs_5_0");
    for (unsigned flags=0;flags<4;++flags) {
        D3D_SHADER_MACRO m[3]{}; unsigned count=0;
        if (flags&1) m[count++]={"MODELSPACENORMALS","1"};
        if (flags&2) m[count++]={"SEAM_CAPTURE","1"};
        compile(L"Gravity.hlsl","PSMain","ps_5_0",m);
    }
    const auto step=compute("CSMain"),send=compute("CSSend"),fill=compute("CSFill");
    auto surface=[&](DXGI_FORMAT format,const void* initial,unsigned stride) {
        Surface s;
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width=desc.Height=size;
        desc.ArraySize=desc.MipLevels=desc.SampleDesc.Count=1;
        desc.Format=format; desc.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_UNORDERED_ACCESS;
        D3D11_SUBRESOURCE_DATA data{initial,stride,0};
        check(SUCCEEDED(device->CreateTexture2D(&desc,&data,&s.texture)) &&
              SUCCEEDED(device->CreateShaderResourceView(s.texture.Get(),nullptr,&s.view)) &&
              SUCCEEDED(device->CreateUnorderedAccessView(s.texture.Get(),nullptr,&s.output)),"Allocate isolated surface");
        return s;
    };
    auto buffer=[&](unsigned bytes,unsigned bind,const void* initial,unsigned stride=0) {
        D3D11_BUFFER_DESC b{};b.ByteWidth=bytes;b.BindFlags=bind;
        if(stride) {b.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;b.StructureByteStride=stride;}
        D3D11_SUBRESOURCE_DATA data{initial,0,0};
        ComPtr<ID3D11Buffer> result;
        check(SUCCEEDED(device->CreateBuffer(&b,&data,&result)),"Provider constants or seam map");
        return result;
    };
    Map empty{},gravity{},wet{};
    for(auto& uv:gravity) uv={1,0,0,float(size)};
    // A drop at x=7 leaves the head through its right edge and enters x=0 on the wearer's body.
    wet[3*size+7]={2,0,0,0};
    std::array<unsigned,size*size> zeros{};
    const auto vectorMap=[&](const Map& m){return surface(DXGI_FORMAT_R32G32B32A32_FLOAT,m.data(),size*sizeof(Texel));};
    const auto integerMap=[&](){return surface(DXGI_FORMAT_R32_UINT,zeros.data(),size*4);};
    auto slope=vectorMap(gravity),head=vectorMap(wet),body=vectorMap(empty),other=vectorMap(empty);
    auto bodyStep=vectorMap(empty),otherStep=vectorMap(empty),covered=vectorMap(empty);
    auto headInput=integerMap(),bodyInput=integerMap(),otherInput=integerMap(),links=integerMap();
    struct Inputs {float dt; unsigned step,size; float amount,sweat,speed,evaporation,residual,pore; unsigned seams,pad[2];};
    Inputs constants{1,0,size,0,.2f,8,0,.125f,.2f,1,{}};
    const std::array<unsigned,4> range{0,1,0,0};
    const std::array<unsigned,2> edge{7|(3<<12),3<<12};
    auto cb=buffer(sizeof(constants),D3D11_BIND_CONSTANT_BUFFER,&constants);
    auto seamCb=buffer(sizeof(range),D3D11_BIND_CONSTANT_BUFFER,range.data());
    auto edges=buffer(sizeof(edge),D3D11_BIND_SHADER_RESOURCE,edge.data(),sizeof(edge));
    ComPtr<ID3D11ShaderResourceView> edgesView;
    check(SUCCEEDED(device->CreateShaderResourceView(edges.Get(),nullptr,&edgesView)),"Provider seam table");
    ID3D11Buffer* cbs[]{cb.Get(),seamCb.Get()};
    context->CSSetConstantBuffers(0,2,cbs);
    auto dispatch=[&](ID3D11ComputeShader* cs,const Surface& input,const Surface& output,const Surface& inflow,
                      const Surface& target,const Surface& terrain) {
        ID3D11ShaderResourceView* sources[]{terrain.view.Get(),input.view.Get(),links.view.Get(),edgesView.Get(),nullptr};
        ID3D11UnorderedAccessView* outputs[]{output.output.Get(),inflow.output.Get(),target.output.Get()};
        context->CSSetShader(cs,nullptr,0);
        context->CSSetShaderResources(0,5,sources);
        context->CSSetUnorderedAccessViews(0,3,outputs,nullptr);
        context->Dispatch(1,1,1);
        ID3D11UnorderedAccessView* clearU[3]{};
        ID3D11ShaderResourceView* clearR[5]{};
        context->CSSetUnorderedAccessViews(0,3,clearU,nullptr);
        context->CSSetShaderResources(0,5,clearR);
    };
    auto read=[&](const Surface& s){
        D3D11_TEXTURE2D_DESC d{};s.texture->GetDesc(&d);
        d.BindFlags=0; d.Usage=D3D11_USAGE_STAGING; d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> staging;
        check(SUCCEEDED(device->CreateTexture2D(&d,nullptr,&staging)),"Flow readback allocation");
        context->CopyResource(staging.Get(),s.texture.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        check(SUCCEEDED(context->Map(staging.Get(),0,D3D11_MAP_READ,0,&mapped)),"Read water film");
        Map m{};
        for(unsigned y=0;y<size;++y) std::memcpy(&m[y*size],static_cast<const std::uint8_t*>(mapped.pData)+mapped.RowPitch*y,size*sizeof(Texel));
        context->Unmap(staging.Get(),0);return m;
    };
    dispatch(send.Get(),head,bodyStep,headInput,bodyInput,slope);
    dispatch(step.Get(),other,otherStep,otherInput,headInput,slope);
    dispatch(step.Get(),body,bodyStep,bodyInput,headInput,slope);
    const auto seam=read(bodyStep);
    check(std::abs(seam[3*size][0]-1.875f)<.001f && read(otherStep)==empty,"Provider transferred water to the wrong actor/surface");
    constants.evaporation=.5f;constants.seams=0;context->UpdateSubresource(cb.Get(),0,nullptr,&constants,0,0);
    dispatch(step.Get(),bodyStep,body,bodyInput,headInput,slope);
    const auto drying=read(body);
    float mass=0;for(auto p:drying) mass+=p[0];
    check(mass>0 && mass<1.875f && read(otherStep)==empty,"Provider drying or isolation failed");
    dispatch(step.Get(),body,bodyStep,bodyInput,headInput,covered);
    check(read(bodyStep)==empty && read(head)==wet,"Missing body surface changed the head or retained water");
    std::cout<<"shader_variants=8 seam_transfer="<<seam[3*size][0]<<" drying_mass="<<mass<<" other_actor_water=0 covered_surface_water=0 PASS\n";
    return 0;
}
} // namespace skin_flow_replay

