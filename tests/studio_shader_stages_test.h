#pragma once
#include "../src/metahead-framework/studio_shader_stages.h"
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <stdexcept>
#include <iostream>
#include <cstring>

// Exercise the same three stages that ImGui clears, with real D3D11 bindings.
inline void verifyStudioShaderStages() {
    using Microsoft::WRL::ComPtr;
    auto require=[](bool value) { if (!value) throw std::runtime_error("D3D11 Studio state restoration failed"); };
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> ctx;
    require(SUCCEEDED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,
        D3D11_SDK_VERSION,&device,nullptr,&ctx)));
    const char* source=R"(
        struct P {float3 p:POSITION;};
        struct F {float e[3]:SV_TessFactor; float i:SV_InsideTessFactor;};
        F constants(InputPatch<P,3> p){F f;f.e[0]=f.e[1]=f.e[2]=f.i=1;return f;}
        [domain("tri")][partitioning("integer")][outputtopology("triangle_cw")]
        [outputcontrolpoints(3)][patchconstantfunc("constants")]
        P hs(InputPatch<P,3> p,uint i:SV_OutputControlPointID){return p[i];}
        [domain("tri")] float4 ds(F f,float3 b:SV_DomainLocation,const OutputPatch<P,3> p):SV_Position{
            return float4(b.x*p[0].p+b.y*p[1].p+b.z*p[2].p,1);}
        [numthreads(1,1,1)] void cs(){}
    )";
    auto compile=[&](const char* entry,const char* profile){
        ComPtr<ID3DBlob> blob;
        require(SUCCEEDED(D3DCompile(source,std::strlen(source),nullptr,nullptr,nullptr,entry,profile,0,0,&blob,nullptr)));
        return blob;
    };
    auto hs=compile("hs","hs_5_0"),ds=compile("ds","ds_5_0"),cs=compile("cs","cs_5_0");
    ComPtr<ID3D11HullShader> hull;
    ComPtr<ID3D11DomainShader> domain;
    ComPtr<ID3D11ComputeShader> compute;
    require(SUCCEEDED(device->CreateHullShader(hs->GetBufferPointer(),hs->GetBufferSize(),nullptr,&hull)));
    require(SUCCEEDED(device->CreateDomainShader(ds->GetBufferPointer(),ds->GetBufferSize(),nullptr,&domain)));
    require(SUCCEEDED(device->CreateComputeShader(cs->GetBufferPointer(),cs->GetBufferSize(),nullptr,&compute)));
    for (unsigned mask=0;mask<8;++mask) {
        ctx->HSSetShader(mask&1?hull.Get():nullptr,nullptr,0);
        ctx->DSSetShader(mask&2?domain.Get():nullptr,nullptr,0);
        ctx->CSSetShader(mask&4?compute.Get():nullptr,nullptr,0);
        {
            SavedStudioShaderStage<ID3D11HullShader> h(ctx.Get(),&ID3D11DeviceContext::HSGetShader,&ID3D11DeviceContext::HSSetShader);
            SavedStudioShaderStage<ID3D11DomainShader> d(ctx.Get(),&ID3D11DeviceContext::DSGetShader,&ID3D11DeviceContext::DSSetShader);
            SavedStudioShaderStage<ID3D11ComputeShader> c(ctx.Get(),&ID3D11DeviceContext::CSGetShader,&ID3D11DeviceContext::CSSetShader);
            ctx->HSSetShader(nullptr,nullptr,0);
            ctx->DSSetShader(nullptr,nullptr,0);
            ctx->CSSetShader(nullptr,nullptr,0);
        }
        ComPtr<ID3D11HullShader> h;
        ComPtr<ID3D11DomainShader> d;
        ComPtr<ID3D11ComputeShader> c;
        ctx->HSGetShader(&h,nullptr,nullptr);
        ctx->DSGetShader(&d,nullptr,nullptr);
        ctx->CSGetShader(&c,nullptr,nullptr);
        require(h.Get()==(mask&1?hull.Get():nullptr) && d.Get()==(mask&2?domain.Get():nullptr) && c.Get()==(mask&4?compute.Get():nullptr));
    }
    std::cout<<"D3D11 WARP: all 8 HS/DS/CS binding combinations restored\n";
}
