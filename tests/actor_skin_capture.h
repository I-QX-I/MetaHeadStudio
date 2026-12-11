#include "../src/metahead-framework/receiver_rim.h"
#include "../src/metahead-framework/face_detail_texture.h"

// Off-screen material-stage reference for the two face/body shader permutations.
// Inputs are the composer's real BC7 base, its separate actor tint texture and
// the receiver diffuse SRV. Lighting, ENB and skin scattering are not exercised.
inline std::vector<unsigned char> captureActorSkin(
    ID3D11Device* dev, ID3D11DeviceContext* ctx, const agy_m2::CanonicalPackGPU& pack,
    const agy_m2::ComposedActorTexturesGPU& actor, const agy_m2::ComposeParams& params, bool fullFace=false)
{
    static constexpr char shader[] = R"(
        Texture2D<float4> face : register(t0);
        Texture2D<float4> tint : register(t1);
        Texture2D<float4> body : register(t2);
        StructuredBuffer<float2> rim : register(t3);
        StructuredBuffer<float2> adjacent : register(t4);
        Texture2D<float4> detail : register(t5);
        cbuffer SampleInputs : register(b0) { float4 expectedTint; };
        RWTexture2D<unorm float4> output : register(u0);
        SamplerState bilinear : register(s0);
        [numthreads(8,8,1)]
        void main(uint3 id : SV_DispatchThreadID) {
            uint width,height;
            output.GetDimensions(width,height);
            if(id.x>=width || id.y>=height) return;
            bool diagnostic=height!=width;
            uint col=id.x*8+4;
            float3 actual=tint.Load(int3(0,0,0)).rgb;
            if(diagnostic && id.y==259){output[id.xy]=float4(actual,1);return;}
            bool torso=diagnostic && id.y>=257;
            float2 uv=(float2(id.xy)+0.5)/float(width);
            if(diagnostic && id.y==256) uv=float2((col+0.5)/2048.0,2047.5/2048.0);
            if(torso) uv=lerp(rim[col],adjacent[col],id.y==257?0.0:0.22);
            float3 raw=torso ? body.SampleLevel(bilinear,uv,0).rgb : face.SampleLevel(bilinear,uv,0).rgb;
            float3 T=torso?expectedTint.rgb:actual;
            float3 scale=torso ? float3(1.01171875,0.99609375,1.01171875) :
                3.984375*(detail.SampleLevel(bilinear,uv,0).rgb+float3(1,0,1)/255.0);
            output[id.xy]=float4((raw*raw+2.0*T*raw*(1.0-raw))*scale,1);
        }
    )";
    ComPtr<ID3DBlob> bytecode, errors;
    const auto hr=D3DCompile(shader,sizeof(shader)-1,nullptr,nullptr,nullptr,"main","cs_5_0",0,0,&bytecode,&errors);
    check(SUCCEEDED(hr),errors?static_cast<const char*>(errors->GetBufferPointer()):"Skin material probe shader");
    ComPtr<ID3D11ComputeShader> cs;
    check(SUCCEEDED(dev->CreateComputeShader(bytecode->GetBufferPointer(),bytecode->GetBufferSize(),nullptr,&cs)),"Skin probe CS");
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width=fullFace?2048:256; desc.Height=fullFace?2048:260;
    desc.ArraySize=desc.MipLevels=desc.SampleDesc.Count=1;
    desc.BindFlags=D3D11_BIND_UNORDERED_ACCESS; desc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
    ComPtr<ID3D11Texture2D> rendered,staging;
    ComPtr<ID3D11UnorderedAccessView> target;
    check(SUCCEEDED(dev->CreateTexture2D(&desc,nullptr,&rendered)) &&
          SUCCEEDED(dev->CreateUnorderedAccessView(rendered.Get(),nullptr,&target)),"Skin probe output");
    desc.Usage=D3D11_USAGE_STAGING; desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ; desc.BindFlags=0;
    check(SUCCEEDED(dev->CreateTexture2D(&desc,nullptr,&staging)),"Skin probe staging");
    D3D11_SAMPLER_DESC smp{};
    smp.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR; smp.AddressU=smp.AddressV=smp.AddressW=D3D11_TEXTURE_ADDRESS_WRAP;
    smp.MaxLOD=D3D11_FLOAT32_MAX; smp.ComparisonFunc=D3D11_COMPARISON_ALWAYS; smp.MaxAnisotropy=1;
    ComPtr<ID3D11SamplerState> sampler;
    check(SUCCEEDED(dev->CreateSamplerState(&smp,&sampler)),"Skin probe sampler");
    ComPtr<ID3D11Texture2D> detailTexture;
    ComPtr<ID3D11ShaderResourceView> detailView;
    check(metahead::ensureFaceDetailTexture(dev,detailTexture,detailView),"Receiver skin detail input");
    float constants[]{params.actorTintRGB[0],params.actorTintRGB[1],params.actorTintRGB[2],0.f};
    D3D11_BUFFER_DESC buff{}; buff.ByteWidth=sizeof(constants); buff.Usage=D3D11_USAGE_IMMUTABLE;
    buff.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
    D3D11_SUBRESOURCE_DATA initial{constants,0,0}; ComPtr<ID3D11Buffer> cb;
    check(SUCCEEDED(dev->CreateBuffer(&buff,&initial,&cb)),"Skin probe constants");
    ID3D11ShaderResourceView* views[]{actor.basecolorBC7Srv.Get(),actor.tint4x4Srv.Get(),params.bodyDiffSrv,
        pack.botBodyUVSrv.Get(),pack.topBodyUVSrv.Get(),detailView.Get()};
    ctx->CSSetShader(cs.Get(),nullptr,0); ctx->CSSetShaderResources(0,6,views);
    ctx->CSSetConstantBuffers(0,1,cb.GetAddressOf()); ctx->CSSetSamplers(0,1,sampler.GetAddressOf());
    ctx->CSSetUnorderedAccessViews(0,1,target.GetAddressOf(),nullptr);
    ctx->Dispatch((desc.Width+7)/8,(desc.Height+7)/8,1);
    ctx->ClearState(); // The acceptance program owns this isolated device/context.
    ctx->CopyResource(staging.Get(),rendered.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    check(SUCCEEDED(ctx->Map(staging.Get(),0,D3D11_MAP_READ,0,&mapped)),"Skin probe readback");
    const size_t stride=4*desc.Width;
    std::vector<unsigned char> bytes(stride*desc.Height);
    for(size_t y=0;y<desc.Height;++y) std::memcpy(bytes.data()+y*stride,
        static_cast<const unsigned char*>(mapped.pData)+y*mapped.RowPitch,stride);
    ctx->Unmap(staging.Get(),0);
    return bytes;
}

// Replay a recorded material choice without needing the game's renderer or distributing its textures.
// --skin-replay Data pack-id body.dds body_msn.dds tintR8 tintG8 tintB8 capture.rgba
inline int replaySkinMaterial(wchar_t** argv) {
    const fs::path data=argv[2];
    const std::string id=fs::path(argv[3]).string();
    auto reader=[&](const std::string& path,std::vector<std::uint8_t>& bytes) {
        bytes=readFile(data/path);
        return !bytes.empty();
    };
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    for (auto driver : {D3D_DRIVER_TYPE_HARDWARE,D3D_DRIVER_TYPE_WARP}) {
        if (SUCCEEDED(D3D11CreateDevice(nullptr,driver,nullptr,0,nullptr,0,D3D11_SDK_VERSION,
                                        &device,nullptr,&context))) break;
    }
    check(device && context,"Skin replay requires a D3D11 device");
    std::string error;
    metahead_fw::MultiPackRegistry registry;
    check(registry.InitializeFromVFS(reader,error,data/L"SKSE/Plugins/MetaHeadPacks"),error);
    check(registry.EnsureGeometryLoaded(id,reader,error),error);
    check(registry.EnsureGpuPackLoaded(id,device.Get(),reader,error),error);
    auto* pack=registry.FindLoaded(id);
    check(pack!=nullptr,"Missing skin replay pack");
    auto texture=[&](const fs::path& path) {
        auto bytes=readFile(path);
        ComPtr<ID3D11ShaderResourceView> view;
        check(!bytes.empty(),"Missing replay texture");
        check(agy_m2::CreateSrvFromDdsBytes(device.Get(),bytes.data(),bytes.size(),view,error),error);
        return view;
    };
    auto diffuse=texture(argv[4]);
    auto normal=texture(argv[5]);
    agy_m2::ComposeParams params{};
    params.bodyDiffSrv=diffuse.Get();
    params.bodyNormSrv=normal.Get();
    params.builtinDecalAlpha=0.f;
    for (int channel=0;channel<3;++channel) {
        const int value=std::stoi(argv[6+channel]);
        check(value>=0 && value<=255,"Tint channel outside 0..255");
        params.actorTintRGB[channel]=value/255.f;
    }
    agy_m2::MetaHeadGpuComposerEngine engine;
    agy_m2::ComposedActorTexturesGPU result;
    check(engine.EnsureInitialized(device.Get(),error),error);
    check(engine.ComposeActorOnGPU(context.Get(),pack->gpuPack,params,result,error),error);
    auto pixels=captureActorSkin(device.Get(),context.Get(),pack->gpuPack,result,params);
    std::ofstream output(fs::path(argv[9]),std::ios::binary);
    output.write(reinterpret_cast<const char*>(pixels.data()),pixels.size());
    check(bool(output),"Failed to save D3D11 skin capture");
    return 0;
}

// Compose full-resolution BC7 base, normal/gloss, slot-7 specular and soft (_sk) maps for
// arbitrary body skin textures (pass "none" for optional _s or _sk).
// --skin-material-dump Data pack-id body_d.dds body_msn.dds body_s.dds body_sk.dds tintR8 tintG8 tintB8 outDir
inline int dumpSkinMaterials(wchar_t** argv, bool authorDefaults=false, std::wstring_view without={}, bool rainfall=false, bool nativeSkin=false) {
    const fs::path data=argv[2];
    const std::string id=fs::path(argv[3]).string();
    const fs::path outDir=argv[11];
    fs::create_directories(outDir);
    auto reader=[&](const std::string& path,std::vector<std::uint8_t>& bytes) {
        bytes=readFile(data/path);
        return !bytes.empty();
    };
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    for (auto driver : {D3D_DRIVER_TYPE_HARDWARE,D3D_DRIVER_TYPE_WARP}) {
        if (SUCCEEDED(D3D11CreateDevice(nullptr,driver,nullptr,0,nullptr,0,D3D11_SDK_VERSION,
                                        &device,nullptr,&context))) break;
    }
    check(device && context,"Skin material dump requires a D3D11 device");
    std::string error;
    metahead_fw::MultiPackRegistry registry;
    check(registry.InitializeFromVFS(reader,error,data/L"SKSE/Plugins/MetaHeadPacks"),error);
    check(registry.EnsureGeometryLoaded(id,reader,error),error);
    check(registry.EnsureGpuPackLoaded(id,device.Get(),reader,error),error);
    auto* pack=registry.FindLoaded(id);
    check(pack!=nullptr,"Missing skin dump pack");
    auto loadTex=[&](const wchar_t* arg,bool optional) -> ComPtr<ID3D11ShaderResourceView> {
        if (optional && std::wstring_view(arg)==L"none") return {};
        auto bytes=readFile(fs::path(arg));
        ComPtr<ID3D11ShaderResourceView> view;
        check(!bytes.empty(),"Missing dump input texture");
        check(agy_m2::CreateSrvFromDdsBytes(device.Get(),bytes.data(),bytes.size(),view,error),error);
        return view;
    };
    auto diffuse=loadTex(argv[4],false);
    auto normal=loadTex(argv[5],false);
    auto spec=loadTex(argv[6],true);
    auto soft=loadTex(argv[7],true);
    agy_m2::ComposeParams params{};
    params.bodyDiffSrv=diffuse.Get();
    params.bodyNormSrv=normal.Get();
    ComPtr<ID3D11ShaderResourceView> nativeGloss,nativeSoft;
    if (nativeSkin) {
        nativeGloss=loadTex(argv[12],true);
        nativeSoft=loadTex(argv[13],true);
        params.nativeFaceGloss=nativeGloss.Get(); params.nativeFaceSoft=nativeSoft.Get();
        params.nativeGlossInAlpha=std::wstring_view(argv[14])==L"alpha";
    }
    params.bodySpecSrv=spec.Get();
    params.bodySoftSrv=soft.Get();
    params.bodyIsMSN=true;
    params.builtinDecalAlpha=0.f;
    params.browOpacity=0.f;
    metahead_fw::ActorCustomizationState appearance{};
    if (authorDefaults) {
        appearance.ApplyPackDefaults(pack->meta,true);
        params.browStyle=std::min(appearance.browStyle,3u);
        params.browOpacity=appearance.browStyle<4 ? appearance.browOpacity : 0.f;
        params.browTintStrength=appearance.browTintStrength;
        std::copy_n(appearance.browTintRGB,3,params.browTintRGB);
        std::copy_n(appearance.lipTintRGB,3,params.lipTintRGB);
        std::copy_n(appearance.eyeshadowRGB,3,params.eyeshadowRGB);
        std::copy_n(appearance.eyelinerRGB,3,params.eyelinerRGB);
        std::copy_n(appearance.blushRGB,3,params.blushRGB);
        params.lipTintStrength=appearance.lipTintStrength;
        params.eyeshadowStrength=appearance.eyeshadowStrength;
        params.eyelinerStrength=appearance.eyelinerStrength;
        params.blushStrength=appearance.blushStrength;
        params.lipGlossBoost=appearance.lipGlossBoost;
        params.lipStyle=appearance.lipStyle;
        params.blushStyle=appearance.blushStyle;
        params.eyeshadowStyle=appearance.eyeshadowStyle;
        params.eyelinerStyle=appearance.eyelinerStyle;
        params.lowerLinerWeight=appearance.lowerLinerWeight;
        if (without==L"blush") params.blushStrength=0.f;
        else if (without==L"lip") params.lipTintStrength=0.f;
        else if (without==L"eyeliner") params.eyelinerStrength=0.f;
        else if (without==L"eyeshadow") params.eyeshadowStrength=0.f;
        else check(without.empty(),"Unknown makeup channel to mute");
    }
    for (int channel=0;channel<3;++channel) {
        const int value=std::stoi(argv[8+channel]);
        check(value>=0 && value<=255,"Tint channel outside 0..255");
        params.actorTintRGB[channel]=value/255.f;
    }
    agy_m2::MetaHeadGpuComposerEngine engine;
    agy_m2::ComposedActorTexturesGPU result;
    if (rainfall && std::wstring_view(argv[1])==L"--receiver-rain-dump-low") result.baseDim=1024;
    check(engine.EnsureInitialized(device.Get(),error),error);
    check(engine.ComposeActorOnGPU(context.Get(),pack->gpuPack,params,result,error),error);

    auto baseHdr=readFile(data/pack->meta.staticFaceDiffuse);
    check(baseHdr.size()>=148,"Missing pack DX10 BC7 DDS header");
    baseHdr.resize(148);
    auto writeBc7=[&](const std::string& suffix, ID3D11Texture2D* tex) {
        D3D11_TEXTURE2D_DESC td{}; tex->GetDesc(&td);
        auto raw=pixels(device.Get(),context.Get(),tex);
        auto hdr=baseHdr;
        const std::uint32_t h=td.Height, w=td.Width, linear=w*h, one=1;
        std::memcpy(hdr.data()+12,&h,4);
        std::memcpy(hdr.data()+16,&w,4);
        std::memcpy(hdr.data()+20,&linear,4);
        std::memcpy(hdr.data()+28,&one,4);
        std::ofstream f(outDir/(id+suffix),std::ios::binary);
        f.write(reinterpret_cast<const char*>(hdr.data()),hdr.size());
        f.write(reinterpret_cast<const char*>(raw.data()),raw.size());
        check(bool(f),"Failed to write BC7 skin dump: "+suffix);
    };
    writeBc7("-base.dds",result.basecolorBC7Tex.Get());
    writeBc7("-normal.dds",result.normalGlossBC7Tex.Get());
    writeBc7("-spec.dds",result.specularBC7Tex.Get());
    writeBc7("-soft.dds",result.softBC7Tex.Get());
    if (rainfall) {
        const auto row=metahead_fw::stageReceiverRim(device.Get(),context.Get(),result.normalGlossBC7Tex.Get());
        check(bool(row),"Receiver BC7 block row");
        metahead_fw::ReceiverRimField field{};
        context->Flush(); // Test process only. The game polls its ordinary sync queue.
        auto status=metahead_fw::RimRead::waiting;
        for (auto until=Clock::now()+std::chrono::seconds(10);status==metahead_fw::RimRead::waiting && Clock::now()<until;) {
            status=metahead_fw::readReceiverRim(context.Get(),row.Get(),field);
            if (status==metahead_fw::RimRead::waiting) Sleep(1);
        }
        check(status==metahead_fw::RimRead::ready,"Receiver normals unavailable");
        auto input=readFile(outDir/"face.raw");
        check(input.size()>=20,"Missing shipping NIF vertex data");
        unsigned v[5]{}; std::memcpy(v,input.data(),20);
        metahead_fw::CleanFaceVertexSnapshot base{};
        base.vertexCount=v[0]; base.stride=v[1]; base.normalOffset=v[2]; base.tangentOffset=v[3]; base.uvOffset=v[4];
        check(v[0]>0 && v[0]<=65535 && v[1]>=12 && v[1]<=128 && input.size()==20+size_t(v[0])*(v[1]+4),"Invalid vertex fixture");
        base.bytes.assign(input.begin()+20,input.end()-4*v[0]);
        base.tangentX.resize(v[0]);std::memcpy(base.tangentX.data(),input.data()+20+base.bytes.size(),4*v[0]);
        const auto fitted=metahead_fw::makeReceiverRimSnapshot(base,pack->geomPack.renderVertexClass,field,
            pack->gpuPack.header.texSize,pack->gpuPack.header.neckRows);
        check(bool(fitted) && fitted->receiverVertices.size()<v[0],"Scoped receiver rim");
        std::ofstream out(outDir/"fitted.raw",std::ios::binary);
        out.write(reinterpret_cast<const char*>(fitted->bytes.data()),fitted->bytes.size());
        out.write(reinterpret_cast<const char*>(fitted->tangentX.data()),4*v[0]);check(bool(out),"Fitted vertex output");
        params.receiverRim=&field;
        const auto dryBase=pixels(device.Get(),context.Get(),result.basecolorBC7Tex.Get());
        check(engine.ComposeActorOnGPU(context.Get(),pack->gpuPack,params,result,error),error);
        writeBc7("-wet-normal.dds",result.normalGlossBC7Tex.Get());
        check(dryBase==pixels(device.Get(),context.Get(),result.basecolorBC7Tex.Get()),"Rain calibration changed skin colour or makeup");
        // Exercise real actor-private resources on one shared composer and device, interleaved.
        std::ifstream inputs(outDir/"other-skins.txt");
        if (inputs) {
            std::array<agy_m2::ComposedActorTexturesGPU,2> other;
            std::array<agy_m2::ComposeParams,2> opt{params,params};
            std::array<ComPtr<ID3D11ShaderResourceView>,4> maps;
            std::array<std::vector<unsigned char>,2> initial;
            const auto first=pixels(device.Get(),context.Get(),result.normalGlossBC7Tex.Get());
            for (unsigned j=0;j<2;++j) {
                for (unsigned k=0;k<2;++k) {
                    std::string path; check(bool(std::getline(inputs,path)),"Expected two other diffuse/normal pairs");
                    maps[2*j+k]=loadTex(fs::u8path(path).c_str(),false);
                }
                opt[j].bodyDiffSrv=maps[2*j].Get();opt[j].bodyNormSrv=maps[2*j+1].Get();opt[j].receiverRim=nullptr;
                check(engine.ComposeActorOnGPU(context.Get(),pack->gpuPack,opt[j],other[j],error),error);
                initial[j]=pixels(device.Get(),context.Get(),other[j].normalGlossBC7Tex.Get());
            }
            check(initial[0]!=initial[1],"Different receivers generated identical normals");
            // Alternate an actor's body twice. The other NPC and player retain their exact texture bytes.
            for (auto index:{1u,0u}) {
                check(engine.ComposeActorOnGPU(context.Get(),pack->gpuPack,opt[index],other[0],error),error);
                check(pixels(device.Get(),context.Get(),other[0].normalGlossBC7Tex.Get())==initial[index] &&
                      pixels(device.Get(),context.Get(),other[1].normalGlossBC7Tex.Get())==initial[1] &&
                      pixels(device.Get(),context.Get(),result.normalGlossBC7Tex.Get())==first,"Receiver material leak");
            }
        }
        std::cout<<"receiver_rain vertices="<<fitted->receiverVertices.size()<<" alternate_receivers="<<(inputs.is_open()?2:0)<<" PASS\\n";
    }
    if (authorDefaults) {
        auto face=captureActorSkin(device.Get(),context.Get(),pack->gpuPack,result,params,true);
        std::ofstream file(outDir/(id+"-receiver.rgba"),std::ios::binary);
        file.write(reinterpret_cast<const char*>(face.data()),static_cast<std::streamsize>(face.size()));
        check(bool(file),"Failed to save receiver face colours");
        agy_m2::DynamicRgbaMipTextureGPU eyes;
        check(pack->eyeColorSrv && engine.ComposeEyeOnGPU(context.Get(),pack->eyeColorSrv.Get(),
            appearance.eyeBrightness,.42f,eyes,error,appearance.scleraBrightness),error);
        auto rgba=pixels(device.Get(),context.Get(),eyes.tex.Get());
        std::uint32_t size[]{eyes.width,eyes.height};
        check(rgba.size()==size_t(size[0])*size[1]*4,"Incomplete composed eye atlas");
        std::ofstream eyeFile(outDir/(id+"-eyes.rgba"),std::ios::binary);
        eyeFile.write(reinterpret_cast<const char*>(size),sizeof(size));
        eyeFile.write(reinterpret_cast<const char*>(rgba.data()),static_cast<std::streamsize>(rgba.size()));
        check(bool(eyeFile),"Failed to save composed eye colours");
    }
    return 0;
}
