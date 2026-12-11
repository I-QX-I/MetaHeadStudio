#pragma once
#include "../src/metahead-framework/face_detail_texture.h"
#include <d3dcompiler.h>
#include <iomanip>

static ComPtr<ID3D11ShaderResourceView> makeByteView(ID3D11Device* device,
    const std::array<std::uint8_t,4>& rgba, bool srgb)
{
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = desc.Height = desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_TYPELESS;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    const D3D11_SUBRESOURCE_DATA data{rgba.data(),4,4};
    ComPtr<ID3D11Texture2D> texture;
    check(SUCCEEDED(device->CreateTexture2D(&desc, &data, &texture)), "Byte texture");
    D3D11_SHADER_RESOURCE_VIEW_DESC view{};
    view.Format = srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
    view.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    view.Texture2D.MipLevels = 1;
    ComPtr<ID3D11ShaderResourceView> output;
    check(SUCCEEDED(device->CreateShaderResourceView(texture.Get(), &view, &output)), "Byte view");
    return output;
}

static std::array<float,16> sampleFourViews(ID3D11Device* device, ID3D11DeviceContext* context,
    ID3D11ShaderResourceView* const (&inputs)[4])
{
    constexpr char program[] = R"(
        Texture2D<float4> oldValue : register(t0);
        Texture2D<float4> newValue : register(t1);
        Texture2D<float4> byteValue : register(t2);
        Texture2D<float4> srgbValue : register(t3);
        SamplerState filtered : register(s0);
        RWStructuredBuffer<float4> result : register(u0);
        [numthreads(1,1,1)] void main() {
            float2 uv = float2(768.5 / 2048, 2047.5 / 2048);
            result[0] = oldValue.SampleLevel(filtered,uv,0);
            result[1] = newValue.SampleLevel(filtered,uv,0);
            result[2] = byteValue.SampleLevel(filtered,uv,0);
            result[3] = srgbValue.SampleLevel(filtered,uv,0);
        })";
    ComPtr<ID3DBlob> compiled, diag;
    check(SUCCEEDED(D3DCompile(program,sizeof(program)-1,nullptr,nullptr,nullptr,"main","cs_5_0",
        0,0,&compiled,&diag)), "Compile sample kernel");
    ComPtr<ID3D11ComputeShader> shader;
    check(SUCCEEDED(device->CreateComputeShader(compiled->GetBufferPointer(),compiled->GetBufferSize(),
        nullptr,&shader)), "Create sample kernel");
    D3D11_SAMPLER_DESC samplerDesc{};
    samplerDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    samplerDesc.AddressU = samplerDesc.AddressV = samplerDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    samplerDesc.MaxLOD = D3D11_FLOAT32_MAX;
    samplerDesc.ComparisonFunc = D3D11_COMPARISON_NEVER;
    ComPtr<ID3D11SamplerState> sampler;
    check(SUCCEEDED(device->CreateSamplerState(&samplerDesc,&sampler)), "Linear sampler");
    D3D11_BUFFER_DESC buf{};
    buf.ByteWidth = 4 * 4 * sizeof(float);
    buf.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    buf.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    buf.StructureByteStride = 4 * sizeof(float);
    ComPtr<ID3D11Buffer> output, readback;
    check(SUCCEEDED(device->CreateBuffer(&buf,nullptr,&output)), "Sample output");
    ComPtr<ID3D11UnorderedAccessView> uav;
    check(SUCCEEDED(device->CreateUnorderedAccessView(output.Get(),nullptr,&uav)), "Sample output view");
    buf.Usage = D3D11_USAGE_STAGING;
    buf.BindFlags = buf.MiscFlags = buf.StructureByteStride = 0;
    buf.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    check(SUCCEEDED(device->CreateBuffer(&buf,nullptr,&readback)), "Sample readback");
    context->CSSetShader(shader.Get(),nullptr,0);
    context->CSSetShaderResources(0,4,inputs);
    context->CSSetSamplers(0,1,sampler.GetAddressOf());
    context->CSSetUnorderedAccessViews(0,1,uav.GetAddressOf(),nullptr);
    context->Dispatch(1,1,1);
    ID3D11UnorderedAccessView* empty = nullptr;
    context->CSSetUnorderedAccessViews(0,1,&empty,nullptr);
    context->CopyResource(readback.Get(),output.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    check(SUCCEEDED(context->Map(readback.Get(),0,D3D11_MAP_READ,0,&mapped)), "Map sample output");
    std::array<float,16> values{};
    std::memcpy(values.data(),mapped.pData,sizeof(values));
    context->Unmap(readback.Get(),0);
    return values;
}

static int checkFaceDetailSampling()
{
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    check(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
        D3D11_SDK_VERSION, &device, nullptr, &context)), "Hardware D3D11 device");
    UINT support{};
    check(SUCCEEDED(device->CheckFormatSupport(metahead::kFaceDetailFormat, &support)) &&
        (support & D3D11_FORMAT_SUPPORT_SHADER_SAMPLE) && (support & D3D11_FORMAT_SUPPORT_TEXTURE2D),
        "Half-float sample support");

    ComPtr<ID3D11Texture2D> exactTexture;
    ComPtr<ID3D11ShaderResourceView> exact;
    check(!metahead::ensureFaceDetailTexture(nullptr, exactTexture, exact) && !exactTexture && !exact,
        "Unavailable device, no partial allocation");
    check(metahead::ensureFaceDetailTexture(device.Get(), exactTexture, exact), "Runtime texture allocation");
    auto* firstView = exact.Get();
    check(metahead::ensureFaceDetailTexture(device.Get(), exactTexture, exact) && exact.Get() == firstView,
        "Texture is reused");
    D3D11_SHADER_RESOURCE_VIEW_DESC exactDesc{};
    exact->GetDesc(&exactDesc);
    check(exactDesc.Format == metahead::kFaceDetailFormat, "Runtime view format");

    auto legacy = makeByteView(device.Get(), {64,64,64,255}, false);
    auto nonlinearByte = makeByteView(device.Get(), {128,128,128,255}, false);
    auto decodedByte = makeByteView(device.Get(), {128,128,128,255}, true);
    ID3D11ShaderResourceView* inputs[]{legacy.Get(), exact.Get(), nonlinearByte.Get(), decodedByte.Get()};
    const auto values = sampleFourViews(device.Get(), context.Get(), inputs);
    for (int c=0;c<3;++c) {
        check(std::abs(values[c]-64.0f/255.0f) < 1e-6f && values[4+c] == .25f, "Legacy and exact RGB");
        check(std::abs(values[8+c]-128.0f/255.0f) < 1e-6f && std::abs(values[12+c]-.21586f) < .002f,
            "UNORM and sRGB input units");
    }
    check(values[3]==1 && values[7]==1 && values[11]==1 && values[15]==1,"Filtered alpha");
    std::cout << std::setprecision(10) << "{\"hardware\":true,\"filter\":\"linear\",\"legacy\":" << values[0]
              << ",\"exact\":" << values[4] << ",\"alpha\":" << values[7] << ",\"format\":" << exactDesc.Format
              << ",\"unorm128\":" << values[8] << ",\"srgb128\":" << values[12] << "}\n";
    return 0;
}

static int checkReceiverTransfer(const fs::path& data, const std::string& id)
{
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    check(SUCCEEDED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,0,nullptr,0,D3D11_SDK_VERSION,
        &device,nullptr,&context)), "Hardware D3D11 receiver replay");
    auto read = [&](const std::string& name, std::vector<std::uint8_t>& bytes) {
        bytes = readFile(data/name);
        return !bytes.empty();
    };
    metahead_fw::MultiPackRegistry registry;
    std::string error;
    check(registry.InitializeFromVFS(read,error,data/"SKSE/Plugins/MetaHeadPacks"),error);
    check(registry.EnsureGpuPackLoaded(id,device.Get(),read,error),error);
    auto* pack = registry.FindLoaded(id);
    check(pack != nullptr,"Receiver replay pack");
    agy_m2::MetaHeadGpuComposerEngine engine;
    agy_m2::ComposedActorTexturesGPU output;
    agy_m2::ComposeParams params{};
    params.bodyNormSrv = pack->gpuPack.canNormGlossSrv.Get();
    params.bodyIsMSN = false;
    params.browOpacity = params.builtinDecalAlpha = 0.f;
    constexpr std::array<std::uint8_t,4> warmSkin{173,128,83,255};
    auto unorm = makeByteView(device.Get(),warmSkin,false);
    auto srgb = makeByteView(device.Get(),warmSkin,true);
    bool aligned = true;
    ID3D11Texture2D* firstAtlas = nullptr;
    std::array<float,3> originalUnorm{};
    std::cout << std::setprecision(10) << "{\"samples\":[";
    for (int pass = 0; pass < 3; ++pass) {
        params.bodyDiffSrv = pass == 1 ? srgb.Get() : unorm.Get();
        check(engine.ComposeActorOnGPU(context.Get(),pack->gpuPack,params,output,error),error);
        if (pass == 0) firstAtlas = output.basecolorBC7Tex.Get();
        check(firstAtlas == output.basecolorBC7Tex.Get(),"Outfit/source change must reuse the atlas");
        ID3D11ShaderResourceView* inputs[]{params.bodyDiffSrv,output.basecolorBC7Srv.Get(),unorm.Get(),srgb.Get()};
        const auto values = sampleFourViews(device.Get(),context.Get(),inputs);
        for (int i=0;i<3;++i) {
            aligned = aligned && std::abs(values[i] - values[4+i]) <= 2.f/255.f;
            if (pass == 0) originalUnorm[i] = values[4+i];
            if (pass == 2) check(values[4+i] == originalUnorm[i],"Repeated UNORM result changed");
        }
        if (pass != 0) std::cout << ',';
        std::cout << "{\"body_format\":" << (pass==1 ? 29 : 28) << ",\"body_rgb\":["
                  << values[0] << ',' << values[1] << ',' << values[2] << "],\"head_rgb\":["
                  << values[4] << ',' << values[5] << ',' << values[6] << "]}";
    }
    std::cout << "],\"atlas_reused\":true}\n";
    check(aligned,"Final BC7 head and the body SRV must present the same collar pixel to skin shading");
    return 0;
}
