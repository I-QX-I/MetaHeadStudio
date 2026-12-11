inline int checkInstalledMakeupLibrary(const fs::path& data, const std::string& id) {
    using namespace metahead_fw;
    const auto catalog=ScanCustomMakeupDirectories({data/"textures/MetaHeadMakeup",data/"SKSE/Plugins/MetaHeadUser/CustomMakeup"});
    check(catalog.size()>=6,"Installed framework is missing the starter makeup library");
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    auto makeDevice=[&](D3D_DRIVER_TYPE type) {
        return D3D11CreateDevice(nullptr,type,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&context);
    };
    check(SUCCEEDED(makeDevice(D3D_DRIVER_TYPE_HARDWARE)) || SUCCEEDED(makeDevice(D3D_DRIVER_TYPE_WARP)),"D3D11 device");
    std::string error;
    agy_m2::MetaHeadGpuComposerEngine engine;
    check(engine.EnsureInitialized(device.Get(),error),error);
    MultiPackRegistry registry;
    auto reader=[&](const std::string& key,std::vector<uint8_t>& out) {out=readFile(data/fs::path(key));return !out.empty();};
    check(registry.InitializeFromVFS(reader,error,data/"SKSE/Plugins/MetaHeadPacks"),error);
    check(registry.EnsureGpuPackLoaded(id,device.Get(),reader,error),error);
    auto* pack=registry.FindLoaded(id);
    check(pack && pack->gpuPack.canAlbedoSrv,"Missing installed head");
    std::unordered_map<std::string,ComPtr<ID3D11ShaderResourceView>> textures;
    std::vector<CustomMakeupSlotState> selected;
    for (const auto& entry:catalog) {
        auto bytes=readFile(entry.filePath);
        auto& srv=textures[entry.id];
        check(agy_m2::CreateSrvFromImageOrDdsBytes(device.Get(),bytes.data(),bytes.size(),srv,error),error);
        auto& slot=selected.emplace_back();
        slot.textureId=entry.id; slot.blendMode=entry.defaultMode;
        slot.strength=entry.defaultStrength; slot.glossBoost=entry.defaultGlossBoost;
        std::copy_n(entry.defaultTintRGB,3,slot.tintRGB);
    }
    using Slots=std::array<CustomMakeupSlotState,4>;
    agy_m2::ComposedActorTexturesGPU surface;
    auto bake=[&](const Slots& slots,bool match) {
        agy_m2::ComposeParams params{};
        params.bodyDiffSrv=pack->gpuPack.canAlbedoSrv.Get();
        params.bodyNormSrv=pack->gpuPack.canNormGlossSrv.Get();
        params.matchBodyColour=match; params.browOpacity=0; params.builtinDecalAlpha=0;
        BindCustomMakeup(slots,params,[&](const std::string& key) {return textures.at(key).Get();});
        check(engine.ComposeActorOnGPU(context.Get(),pack->gpuPack,params,surface,error),error);
        return pixels(device.Get(),context.Get(),surface.basecolorBC7Tex.Get());
    };
    for (bool match:{false,true}) {
        const auto bare=bake({},match);
        check(bare.size()==512u*512u*16u,"Expected a 2048-square BC7 output");
        for (size_t i=0;i<selected.size();++i) {
            Slots slots{};
            slots[i%slots.size()]=selected[i];
            const auto painted=bake(slots,match);
            unsigned changed=0,neck=0;
            for (size_t offset=0;offset<bare.size();offset+=16) {
                if (!std::memcmp(bare.data()+offset,painted.data()+offset,16)) continue;
                ++changed;
                if (offset/16/512>=450) ++neck;
            }
            check(changed>0 && neck==0,"Layer invisible or leaking into the lower neck: "+selected[i].textureId);
            std::cout<<"installed_makeup "<<selected[i].textureId<<" slot="<<(i%4+1)<<" match="<<match
                     <<" changed_bc7_blocks="<<changed<<" lower_neck_blocks="<<neck<<"\n";
        }
        Slots stacked{};
        std::copy_n(selected.begin(),4,stacked.begin());
        const auto all=bake(stacked,match);
        for (size_t i=0;i<stacked.size();++i) {
            auto omitted=stacked; omitted[i]={};
            check(bake(omitted,match)!=all,"Missing contribution from stacked slot "+std::to_string(i+1));
        }
        check(bake({},match)==bare,"Removing custom makeup did not restore the original surface");
    }
    std::cout<<"installed_makeup layers="<<catalog.size()<<" four_slots=PASS remove=PASS\n";
    return 0;
}
