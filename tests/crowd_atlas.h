#include <set>

// Replay the pack-backed hair/eye texture paths with and without atlas sharing.
// The GPU timestamps cover texture synthesis and copies, not Skyrim frame time.
inline int checkCrowdAtlases(const fs::path& data) {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    check(SUCCEEDED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,0,nullptr,0,
        D3D11_SDK_VERSION,&device,nullptr,&context)), "D3D11 hardware unavailable");
    agy_m2::MetaHeadGpuComposerEngine engine;
    std::string error;
    check(engine.EnsureInitialized(device.Get(),error),error);
    auto loadView=[&](const fs::path& path) {
        auto bytes=readFile(path);
        ComPtr<ID3D11ShaderResourceView> view;
        check(agy_m2::CreateSrvFromDdsBytes(device.Get(),bytes.data(),bytes.size(),view,error),error);
        return view;
    };
    auto hair=loadView(data/"textures/MetaHeadPacks/diao-chan/GroomColor.dds");
    auto eyes=loadView(data/"SKSE/Plugins/MetaHeadPacks/diao-chan/Eyes_Color.dds");
    using Image=agy_m2::DynamicRgbaMipTextureGPU;
    using Ref=agy_m2::AssetAtlasRef;
    const float brown[]{.43f,.22f,.12f};
    const float silver[]{.85f,.82f,.8f};
    auto rawHair=[&](Image& image,const float* rgb) {
        check(engine.ComposeGroomOnGPU(context.Get(),hair.Get(),nullptr,rgb,.36f,.44f,0.f,image,error,false,1.f),error);
    };
    auto rawEyes=[&](Image& image,float iris) {
        check(engine.ComposeEyeOnGPU(context.Get(),eyes.Get(),iris,.42f,image,error,1.f),error);
    };
    auto acquireHair=[&](Ref& ref,const float* rgb) {
        check(engine.AcquireGroomAtlas(context.Get(),hair.Get(),nullptr,rgb,.36f,.44f,0.f,ref,error,false,1.f),error);
    };
    auto acquireEyes=[&](Ref& ref,float iris) {
        check(engine.AcquireEyeAtlas(context.Get(),eyes.Get(),iris,.42f,ref,error,1.f),error);
    };
    auto readMips=[&](const Image& image) {
        D3D11_TEXTURE2D_DESC desc{};
        image.tex->GetDesc(&desc);
        check(desc.Format==DXGI_FORMAT_R8G8B8A8_UNORM,"Unexpected atlas format");
        desc.Usage=D3D11_USAGE_STAGING;
        desc.BindFlags=0;
        desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> staging;
        check(SUCCEEDED(device->CreateTexture2D(&desc,nullptr,&staging)),"Mip staging");
        context->CopyResource(staging.Get(),image.tex.Get());
        std::vector<std::uint8_t> result;
        for (UINT m=0;m<desc.MipLevels;++m) {
            D3D11_MAPPED_SUBRESOURCE mapped{};
            check(SUCCEEDED(context->Map(staging.Get(),m,D3D11_MAP_READ,0,&mapped)),"Mip readback");
            const auto rowBytes=4u*std::max(1u,desc.Width>>m);
            for (UINT y=0;y<std::max(1u,desc.Height>>m);++y) {
                const auto* row=static_cast<const std::uint8_t*>(mapped.pData)+size_t(y)*mapped.RowPitch;
                result.insert(result.end(),row,row+rowBytes);
            }
            context->Unmap(staging.Get(),m);
        }
        return result;
    };
    Image privateHair,privateEyes;
    rawHair(privateHair,brown);
    rawEyes(privateEyes,1.f);
    const auto hairBytes=readMips(privateHair),eyeBytes=readMips(privateEyes);
    const auto bytesPerActor=hairBytes.size()+eyeBytes.size();
    Ref aHair,bHair,aEye,bEye;
    acquireHair(aHair,brown); acquireHair(bHair,brown);
    acquireEyes(aEye,1.f); acquireEyes(bEye,1.f);
    check(aHair==bHair && aEye==bEye,"Identical atlases recomposed");
    check(readMips(aHair->image)==hairBytes && readMips(aEye->image)==eyeBytes,"Shared atlas altered mip pixels");
    acquireHair(aHair,silver); acquireEyes(aEye,1.6f);
    rawHair(privateHair,silver); rawEyes(privateEyes,1.6f);
    const auto silverBytes=readMips(privateHair),brightBytes=readMips(privateEyes);
    check(aHair!=bHair && aEye!=bEye && readMips(aHair->image)==silverBytes && readMips(aEye->image)==brightBytes &&
          silverBytes!=hairBytes && brightBytes!=eyeBytes,"Actor edits lost");
    check(readMips(bHair->image)==hairBytes && readMips(bEye->image)==eyeBytes,"Actor edit leaked to neighbour");
    const auto edited=aHair->image.tex.Get();
    const float black[]{.12f,.08f,.05f};
    acquireHair(aHair,black);
    check(aHair->image.tex.Get()==edited,"Exclusive slider update reallocated the atlas");
    acquireHair(aHair,brown); acquireEyes(aEye,1.f);
    check(aHair==bHair && aEye==bEye,"Restoring the selected look failed to reuse the atlas");
    {
        Ref soft,withAttr,otherSource;
        check(engine.AcquireGroomAtlas(context.Get(),hair.Get(),nullptr,brown,.36f,.44f,0.f,soft,error,true,1.f),error);
        check(engine.AcquireGroomAtlas(context.Get(),hair.Get(),eyes.Get(),brown,.36f,.44f,0.f,withAttr,error,false,1.f),error);
        auto other=loadView(data/"textures/MetaHeadPacks/diao-chan/BrowColor.dds");
        check(engine.AcquireGroomAtlas(context.Get(),other.Get(),nullptr,brown,.36f,.44f,0.f,otherSource,error,false,1.f),error);
        check(soft!=aHair && withAttr!=aHair && otherSource!=aHair && otherSource->image.width==1024,
              "Alpha mode, attribute view or diffuse view incorrectly shared");
        check(!engine.AcquireEyeAtlas(context.Get(),nullptr,1.f,.42f,bEye,error,1.f) && bEye==aEye,
              "Failed source load replaced a live eye atlas");
        // Custom eye colour atlas sharing, copy-on-write, and in-place exclusive update
        const float glacier[]{.24f,.52f,.78f}, crimson[]{.68f,.14f,.16f}, emerald[]{.16f,.52f,.30f};
        Ref defaultWithIgnoredRgb;
        check(engine.AcquireEyeAtlas(context.Get(),eyes.Get(),1.f,.42f,defaultWithIgnoredRgb,error,1.f,false,glacier),error);
        check(defaultWithIgnoredRgb==aEye,"Disabled custom eye colour must share the default eye atlas regardless of stored RGB");
        Ref cEyeA,cEyeB;
        check(engine.AcquireEyeAtlas(context.Get(),eyes.Get(),1.f,.42f,cEyeA,error,1.f,true,glacier),error);
        check(engine.AcquireEyeAtlas(context.Get(),eyes.Get(),1.f,.42f,cEyeB,error,1.f,true,glacier),error);
        check(cEyeA==cEyeB && cEyeA!=aEye,"Matching custom eye colours must share one GPU atlas distinct from default");
        const auto glacierBytes=readMips(cEyeA->image);
        check(glacierBytes!=eyeBytes,"Custom eye colour must alter composed iris pixels");
        check(engine.AcquireEyeAtlas(context.Get(),eyes.Get(),1.f,.42f,cEyeA,error,1.f,true,crimson),error);
        check(cEyeA!=cEyeB && readMips(cEyeB->image)==glacierBytes,"Changing actor A eye colour must not mutate actor B");
        const auto exclusiveEyeTex=cEyeA->image.tex.Get();
        check(engine.AcquireEyeAtlas(context.Get(),eyes.Get(),1.f,.42f,cEyeA,error,1.f,true,emerald),error);
        check(cEyeA->image.tex.Get()==exclusiveEyeTex,"Exclusive custom eye colour drag must reuse texture in place");
        check(engine.AcquireEyeAtlas(context.Get(),eyes.Get(),1.f,.42f,cEyeA,error,1.f,true,glacier),error);
        check(cEyeA==cEyeB,"Reverting custom eye colour must rejoin shared atlas");
    }
    const std::weak_ptr<const agy_m2::AssetAtlasGPU> expires=bHair;
    aHair.reset(); bHair.reset(); aEye.reset(); bEye.reset();
    check(expires.expired(),"Engine retained an unloaded actor's atlas");
    privateHair={}; privateEyes={};
    std::cout<<"all_mips_identical=true copy_on_write=true exclusive_slider_reuse=true distinct_inputs=true failed_load_keeps_owner=true release=true pair_bytes="<<bytesPerActor<<"\n";

    auto query=[&](D3D11_QUERY kind) {
        D3D11_QUERY_DESC desc{kind,0};
        ComPtr<ID3D11Query> value;
        check(SUCCEEDED(device->CreateQuery(&desc,&value)),"GPU timer creation");
        return value;
    };
    auto readQuery=[&](ID3D11Query* q,auto& value) {
        const auto deadline=Clock::now()+std::chrono::seconds(15);
        HRESULT status;
        while ((status=context->GetData(q,&value,sizeof(value),0))==S_FALSE && Clock::now()<deadline) Sleep(0);
        check(status==S_OK,"GPU timer timed out or failed");
    };
    for (const unsigned actors : {1u,4u,8u}) {
        for (const unsigned variants : {1u,2u}) {
            if (variants>actors) continue;
            std::vector<double> gpuMs[2],wallMs[2];
            for (unsigned trial=0;trial<6;++trial) for (unsigned order=0;order<2;++order) {
                const bool shared=(order+trial)%2!=0;
                std::vector<Image> h(actors),e(actors);
                std::vector<Ref> hr(actors),er(actors);
                std::set<ID3D11Texture2D*> distinct;
                auto disjoint=query(D3D11_QUERY_TIMESTAMP_DISJOINT);
                auto start=query(D3D11_QUERY_TIMESTAMP),finish=query(D3D11_QUERY_TIMESTAMP);
                context->Begin(disjoint.Get());
                context->End(start.Get());
                const auto begin=Clock::now();
                for (unsigned i=0;i<actors;++i) {
                    const auto variant=i%variants;
                    const auto* tint=variant ? silver : brown;
                    const float iris=variant ? 1.6f : 1.f;
                    if (shared) {
                        acquireHair(hr[i],tint); acquireEyes(er[i],iris);
                        distinct.insert(hr[i]->image.tex.Get()); distinct.insert(er[i]->image.tex.Get());
                    } else {
                        rawHair(h[i],tint); rawEyes(e[i],iris);
                        distinct.insert(h[i].tex.Get()); distinct.insert(e[i].tex.Get());
                    }
                }
                context->End(finish.Get());
                context->End(disjoint.Get());
                D3D11_QUERY_DATA_TIMESTAMP_DISJOINT interval{};
                UINT64 from{},to{};
                readQuery(disjoint.Get(),interval); readQuery(start.Get(),from); readQuery(finish.Get(),to);
                check(!interval.Disjoint && interval.Frequency && to>=from,"GPU clock changed during replay");
                check(distinct.size()==2u*(shared ? variants : actors),"Unexpected number of real D3D textures");
                if (trial>0) {
                    gpuMs[shared].push_back(1000.*double(to-from)/interval.Frequency);
                    wallMs[shared].push_back(std::chrono::duration<double,std::milli>(Clock::now()-begin).count());
                }
            }
            for (bool shared : {false,true}) {
                const auto pairs=shared ? variants : actors;
                std::sort(gpuMs[shared].begin(),gpuMs[shared].end());
                std::sort(wallMs[shared].begin(),wallMs[shared].end());
                std::cout<<"actors="<<actors<<" variants="<<variants<<" shared="<<shared
                         <<" textures="<<2u*pairs<<" atlas_bytes="<<bytesPerActor*pairs
                         <<" gpu_batch_median_ms="<<gpuMs[shared][2]
                         <<" completed_wall_median_ms="<<wallMs[shared][2]<<"\n";
            }
        }
    }
    return 0;
}
