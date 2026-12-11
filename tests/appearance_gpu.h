// Read the D3D11 outputs from installed head packs. Test every style against its own
// anatomical region and a distant control region, independently of the actor tint.
inline void checkLashReplay(const fs::path& directory,const metahead_fw::LoadedHeadPack& pack) {
    check(bool(pack.lashPose),"Lash pose attachment unavailable");
    const auto& binding=*pack.lashPose;
    unsigned files=0;
    for (const auto& file:fs::directory_iterator(directory)) {
        if (!file.path().filename().string().starts_with(pack.meta.packId+"--") || file.path().extension()!=".pose") continue;
        const auto bytes=readFile(file.path());
        uint32_t counts[3]{};
        check(bytes.size()>=16 && !std::memcmp(bytes.data(),"MLT1",4),"Invalid pose fixture");
        std::memcpy(counts,bytes.data()+4,12);
        const auto [nf,nv,nFrames]=counts;
        check(nf==binding.faceVertices && nv==binding.column.size() && nFrames>40 &&
            bytes.size()==16ull+12ull*(nv+nf)*nFrames,"Invalid replay size");
        static_assert(sizeof(agy_m3::Vec3)==12);
        std::vector<agy_m3::Vec3> face(nf),lash(nv),targets;
        size_t offset=16;
        float maxBefore=0,maxAfter=0,maxShaft=0;
        for (unsigned frame=0;frame<nFrames;++frame) {
            std::memcpy(face.data(),bytes.data()+offset,12*nf);offset+=12*nf;
            std::memcpy(lash.data(),bytes.data()+offset,12*nv);offset+=12*nv;
            auto original=lash;
            auto sample=[&](size_t i){return face[i];};
            binding.SampleTargets(sample,targets);
            const auto expected=targets;
            for(size_t j=0;j<expected.size();++j)
                maxBefore=std::max(maxBefore,agy_m3::Length(expected[j]-lash[binding.roots[j].vertex]));
            auto run=[&](){
                return binding.CorrectColumns(targets,[&](size_t i){return lash[i];},
                    [&](size_t i,agy_m3::Vec3 delta){lash[i]+=delta;});
            };
            run();
            for(size_t j=0;j<expected.size();++j)
                maxAfter=std::max(maxAfter,agy_m3::Length(expected[j]-lash[binding.roots[j].vertex]));
            for(size_t i=0;i<lash.size();++i){
                size_t r=binding.roots[binding.column[i]].vertex;
                maxShaft=std::max(maxShaft,agy_m3::Length((lash[i]-lash[r])-(original[i]-original[r])));
            }
            binding.SampleTargets(sample,targets);check(!run(),"Repeated update moved already attached lashes");
        }
        check(maxBefore>.02f && maxAfter<.0001f && maxShaft<.0001f,"Cross-head lash replay tolerance");
        std::cout<<"lash_replay "<<file.path().filename().string()<<" frames="<<nFrames<<" initial="<<maxBefore
                 <<" corrected="<<maxAfter<<" shaft_drift="<<maxShaft<<"\n";
        ++files;
    }
    check(files>0,"Missing cross-head lash fixture");
}

inline int checkAppearance(const fs::path& data, const fs::path& replay={},const fs::path& capture={}) {
    verifyStudioClicks();
    ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx;
    check(SUCCEEDED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&dev,nullptr,&ctx)), "D3D11 creation");
    std::string error; agy_m2::MetaHeadGpuComposerEngine engine;
    check(engine.EnsureInitialized(dev.Get(),error),error);
    metahead_fw::MultiPackRegistry registry;
    auto reader=[&](const std::string& key,std::vector<uint8_t>& buf) {buf=readFile(data/fs::path(key));return !buf.empty();};
    check(registry.InitializeFromVFS(reader,error,data/"SKSE/Plugins/MetaHeadPacks"),error);
    check(!registry.entries.empty(),"No appearance test subjects");
    using Params=agy_m2::ComposeParams;
    struct Cosmetic {
        const char* name; float Params::* strength; uint32_t Params::* style;
        int x0,y0,x1,y1;
    };
    const Cosmetic cases[]={
        {"lip",&Params::lipTintStrength,&Params::lipStyle,850,1112,1200,1276},
        {"shadow",&Params::eyeshadowStrength,&Params::eyeshadowStyle,680,675,860,795},
        {"liner",&Params::eyelinerStrength,&Params::eyelinerStyle,680,740,860,806},
        {"blush",&Params::blushStrength,&Params::blushStyle,560,800,835,1020},
        {"nose",&Params::noseContourStrength,nullptr,902,800,1070,955},
        {"jaw",&Params::faceContourStrength,nullptr,540,935,770,1130},
        {"underEye",&Params::underEyeStrength,nullptr,690,785,850,835},
        {"highlight",&Params::highlightStrength,nullptr,975,805,1075,955}
    };
    auto difference=[](const auto& first,const auto& second,int x0,int y0,int x1,int y1) {
        int count=0;
        for(int y=y0/4;y<y1/4;++y) for(int x=x0/4;x<x1/4;++x) {
            const size_t block=(size_t(y)*512+x)*16;
            count+=std::memcmp(first.data()+block,second.data()+block,16)!=0;
        }
        return count;
    };
    for (const auto& entry:registry.entries) {
        check(registry.EnsureGpuPackLoaded(entry.packId,dev.Get(),reader,error),error);
        auto* pack=registry.FindLoaded(entry.packId);
        check(registry.EnsureGeometryLoaded(entry.packId,reader,error),error);
        const auto lashBytes=readFile(data/"SKSE/Plugins/MetaHeadPacks"/entry.folder/"LashRoots.bin");
        if (!lashBytes.empty()) {
            if (!replay.empty()) checkLashReplay(replay,*pack);
            check(pack->lashRoots.valid && !pack->lashRootNode.empty(),"Authored lash binding did not load");
            auto invalid=lashBytes;
            invalid[44]=255; invalid[45]=255;
            std::string name; metahead_fw::CanonicalGroomBinding candidate;
            check(!metahead_fw::ReadLashRoots(invalid,entry.packId,pack->geomPack,name,candidate) &&
                  !candidate.valid,"Invalid face index accepted");
            invalid.resize(40);
            check(!metahead_fw::ReadLashRoots(invalid,entry.packId,pack->geomPack,name,candidate),"Truncated attachment accepted");
        }
        Params base{};base.browOpacity=0;base.builtinDecalAlpha=0;base.matchBodyColour=false;
        base.bodyDiffSrv=pack->gpuPack.canAlbedoSrv.Get();base.bodyNormSrv=pack->gpuPack.canNormGlossSrv.Get();
        agy_m2::ComposedActorTexturesGPU surface;
        auto bake=[&](const Params& cp,bool normal=false){
            check(engine.ComposeActorOnGPU(ctx.Get(),pack->gpuPack,cp,surface,error),error);
            return pixels(dev.Get(),ctx.Get(),normal?surface.normalGlossBC7Tex.Get():surface.basecolorBC7Tex.Get());
        };
        const auto bare=bake(base);
        auto dump=[&](const std::string& surfaceName,const std::vector<uint8_t>& bytes) {
            if(capture.empty())return;
            fs::create_directories(capture);
            std::ofstream file(capture/(entry.packId+"-"+surfaceName+".bc7"),std::ios::binary);
            file.write(reinterpret_cast<const char*>(bytes.data()),bytes.size());check(bool(file),"Material capture write");
        };
        // Use the installed head's actual defaults, via the same reset used by the Studio.
        metahead_fw::ActorCustomizationState authoredState;
        authoredState.ResetMakeupToPackDefaults(entry);
        Params authored=base;
        for (int i=0;i<3;++i) {
            authored.lipTintRGB[i]=authoredState.lipTintRGB[i];
            authored.eyeshadowRGB[i]=authoredState.eyeshadowRGB[i];
            authored.eyelinerRGB[i]=authoredState.eyelinerRGB[i];
            authored.blushRGB[i]=authoredState.blushRGB[i];
        }
        authored.lipTintStrength=authoredState.lipTintStrength;
        authored.eyeshadowStrength=authoredState.eyeshadowStrength;
        authored.eyelinerStrength=authoredState.eyelinerStrength;
        authored.blushStrength=authoredState.blushStrength;
        authored.lipStyle=authoredState.lipStyle;
        authored.blushStyle=authoredState.blushStyle;
        authored.eyeshadowStyle=authoredState.eyeshadowStyle;
        authored.eyelinerStyle=authoredState.eyelinerStyle;
        authored.lowerLinerWeight=authoredState.lowerLinerWeight;
        const auto authoredPixels=bake(authored);
        dump("authored-colour",authoredPixels);
        if (pack->gpuPack.makeupStylesAtlas1Srv) {
            Params ring=base;
            ring.eyelinerStrength=1.f;
            ring.eyelinerStyle=2u;
            ring.lowerLinerWeight=0.f;
            const auto upper=bake(ring);
            ring.lowerLinerWeight=.55f;
            const auto feathered=bake(ring);
            ring.lowerLinerWeight=1.f;
            const auto full=bake(ring);
            check(difference(upper,feathered,660,740,890,830)>0 && difference(feathered,full,1160,740,1390,830)>0,
                  "Full-surround lower lash line did not change both eyes");
            check(!difference(upper,full,840,1112,1200,1276) && !difference(upper,full,0,1740,2048,2048),
                  "Lower lash line changed lips or neck");
            std::cout<<"full_surround "<<entry.packId<<" left/right delta, lips and neck isolated PASS\n";
        }
        for (const auto& layer:cases) {
            if (!(authored.*(layer.strength)>0.f)) continue;
            Params without=authored;
            without.*(layer.strength)=0.f;
            const int region=difference(authoredPixels,bake(without),layer.x0,layer.y0,layer.x1,layer.y1);
            check(region>0,"Authored makeup missing from target region");
            std::cout<<"authored_makeup "<<entry.packId<<" "<<layer.name<<" strength="<<authored.*(layer.strength)
                     <<" changed_blocks="<<region<<"\n";
        }
        for(bool match:{false,true}) {
            Params finish=base;finish.matchBodyColour=match;finish.lipTintStrength=0;
            finish.lipGlossBoost=.10f;
            const auto matte=bake(finish,true);
            const auto drySpec=pixels(dev.Get(),ctx.Get(),surface.specularBC7Tex.Get());
            finish.lipGlossBoost=3.5f;
            const auto wet=bake(finish,true);
            const auto wetSpec=pixels(dev.Get(),ctx.Get(),surface.specularBC7Tex.Get());
            check(difference(matte,wet,850,1112,1200,1276)>25 &&
                  difference(matte,wet,970,547,1070,590)==0,"Lip gloss did not isolate normal/gloss changes");
            int lipBlocks=0,foreheadBlocks=0;
            for(int y=0;y<128;++y)for(int x=0;x<128;++x) {
                const size_t offset=(y*128+x)*16;
                if(!std::memcmp(drySpec.data()+offset,wetSpec.data()+offset,16))continue;
                if(x>=53&&x<75&&y>=69&&y<80)++lipBlocks;
                if(x>=60&&x<66&&y>=34&&y<37)++foreheadBlocks;
            }
            check(lipBlocks>12 && !foreheadBlocks,"Separate specular texture failed lip/forehead isolation");
            finish.lipGlossBoost=.1f;
            check(bake(finish,true)==matte && pixels(dev.Get(),ctx.Get(),surface.specularBC7Tex.Get())==drySpec,"Matte restore");
            std::cout<<"lip_finish "<<entry.packId<<" body_match="<<match<<" specular_blocks="<<lipBlocks<<" forehead="<<foreheadBlocks<<" restore=PASS\n";
            if(!match){dump("dry-normal",matte);dump("wet-normal",wet);dump("dry-reflection",drySpec);dump("wet-reflection",wetSpec);}
        }
        {
            Params wet=base;wet.lipTintStrength=0;wet.lipGlossBoost=3.5f;
            const auto before=pixels(dev.Get(),ctx.Get(),surface.specularBC7Tex.Get());
            agy_m2::ComposedActorTexturesGPU other;
            check(engine.ComposeActorOnGPU(ctx.Get(),pack->gpuPack,wet,other,error),error);
            check(other.specularBC7Tex.Get()!=surface.specularBC7Tex.Get() &&
                  pixels(dev.Get(),ctx.Get(),other.specularBC7Tex.Get())!=before &&
                  pixels(dev.Get(),ctx.Get(),surface.specularBC7Tex.Get())==before,"Two actor gloss isolation");
        }
        std::cout<<"lip_finish "<<entry.packId<<" second_actor_isolated=PASS\n";
        if(!capture.empty()) {
            dump("bare",bare);
            Params painted=base;
            painted.noseContourStrength=.75f;painted.faceContourStrength=.60f;painted.underEyeStrength=.38f;
            painted.highlightStrength=.36f;painted.blushStrength=.85f;painted.lipTintStrength=.85f;
            painted.eyeshadowStrength=.9f;painted.eyelinerStrength=.68f;
            dump("makeup",bake(painted));
            Params nose=base;nose.noseContourStrength=1.55f;
            dump("nose",bake(nose));
        }
        if(pack->gpuPack.builtinDecalSrv) {
            const int boxes[][4]={{965,518,1073,613},{550,827,1504,1000},{646,883,753,990}};
            for(unsigned i=0;i<3;++i) {
                Params mark=base;mark.builtinDecalIdx=i+1;mark.builtinDecalAlpha=1;
                const auto marked=bake(mark);
                const auto& b=boxes[i];
                check(difference(bare,marked,b[0],b[1],b[2],b[3])>8 &&
                      difference(bare,marked,950,1350,1100,1420)==0,"Missing or misplaced marking");
                mark.builtinDecalAlpha=0;
                check(bake(mark)==bare,"Marking leaves residue at zero opacity");
                std::cout<<"surface "<<entry.packId<<" marking="<<i+1<<" local=PASS clear=PASS\n";
            }
        }
        for(const auto& layer:cases) {
            std::vector<std::vector<uint8_t>> prior;
            Params state=base;state.*layer.strength=2.5f;
            for(uint32_t style=0;style<(layer.style?4u:1u);++style) {
                if(layer.style)state.*layer.style=style;
                auto image=bake(state);
                const int local=difference(bare,image,layer.x0,layer.y0,layer.x1,layer.y1);
                const int control=difference(bare,image,970,547,1070,590);
                std::cout<<"surface "<<entry.packId<<" "<<layer.name<<" "<<style<<" region="<<local<<" forehead_control="<<control<<"\n";
                check(local>=12 && control==0,std::string("Spatial response: ")+layer.name);
                for(const auto& previous:prior)check(image!=previous,std::string("Identical styles: ")+layer.name);
                prior.push_back(std::move(image));
            }
        }
        Params lit=base;lit.eyeshadowStrength=1.4f;
        const auto matte=bake(lit,true);lit.eyeshadowShimmer=2.f;
        check(difference(matte,bake(lit,true),680,675,860,795)>=12,"Shimmer did not reach normal/gloss");
        lit=base;lit.matchBodyColour=true;
        check(bake(lit)!=bare && bake(base)==bare,"Body matching and restoring authored skin");
        auto eyeRgb=[&](float iris,float white,bool custom=false,const float* rgb=nullptr){
            agy_m2::DynamicRgbaMipTextureGPU output;
            check(engine.ComposeEyeOnGPU(ctx.Get(),pack->eyeColorSrv.Get(),iris,.42f,output,error,white,custom,rgb),error);
            D3D11_TEXTURE2D_DESC desc{};output.tex->GetDesc(&desc);
            desc.MipLevels=1;desc.BindFlags=0;desc.MiscFlags=0;desc.Usage=D3D11_USAGE_STAGING;desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
            ComPtr<ID3D11Texture2D> stage;check(SUCCEEDED(dev->CreateTexture2D(&desc,nullptr,&stage)),"Eye staging");
            ctx->CopySubresourceRegion(stage.Get(),0,0,0,0,output.tex.Get(),0,nullptr);
            D3D11_MAPPED_SUBRESOURCE mapped{};check(SUCCEEDED(ctx->Map(stage.Get(),0,D3D11_MAP_READ,0,&mapped)),"Eye readback");
            std::array<std::array<int,3>,4> samples{};int i=0;
            for(float u:{.5f,.61f,.70f,.94f}){
                auto* row=static_cast<const uint8_t*>(mapped.pData)+(desc.Height/2)*mapped.RowPitch;
                const size_t o=4*size_t(u*desc.Width);
                samples[i++]={row[o+0],row[o+1],row[o+2]};
            }
            ctx->Unmap(stage.Get(),0);
            return samples;
        };
        const auto initial=eyeRgb(1.f,1.f), bright=eyeRgb(1.7f,1.f), dark=eyeRgb(1.f,.65f);
        check(initial[0][0]==bright[0][0] && initial[0][0]==dark[0][0] && initial[1][0]<bright[1][0] && initial[1][0]==dark[1][0],"Pupil/iris leakage");
        check(initial[2][0]>dark[2][0] && initial[2][0]<193 && initial[2][0]>initial[3][0]+3,"Sclera lacks graded exposure");
        const float glacier[3]{.24f,.52f,.78f}, crimson[3]{.68f,.14f,.16f}, emerald[3]{.16f,.52f,.30f};
        const auto blueEye=eyeRgb(1.f,1.f,true,glacier), redEye=eyeRgb(1.f,1.f,true,crimson), greenEye=eyeRgb(1.f,1.f,true,emerald);
        const auto brightBlueEye=eyeRgb(1.7f,1.f,true,glacier);
        check(blueEye[0]==initial[0] && redEye[0]==initial[0] && greenEye[0]==initial[0],"Custom eye colour leaked into pupil");
        check(blueEye[2]==initial[2] && blueEye[3]==initial[3] && redEye[2]==initial[2] && greenEye[2]==initial[2],"Custom eye colour leaked into sclera");
        check(blueEye[1][2]>blueEye[1][0]+35 && redEye[1][0]>redEye[1][2]+45 &&
              greenEye[1][1]>greenEye[1][0]+25 && greenEye[1][1]>greenEye[1][2]+12,"Custom iris pigment hue transfer failed");
        const auto dimBlueEye=eyeRgb(.65f,1.f,true,glacier);
        const auto luma=[](const std::array<int,3>& rgb) {
            return .2126f*rgb[0] + .7152f*rgb[1] + .0722f*rgb[2];
        };
        std::cout<<"iris_gain "<<entry.packId<<" dim="<<luma(dimBlueEye[1])<<" neutral="<<luma(blueEye[1])
                 <<" bright="<<luma(brightBlueEye[1])<<" blue_channel="<<blueEye[1][2]<<","<<brightBlueEye[1][2]<<"\n";
        check(luma(brightBlueEye[1])>luma(blueEye[1])+4 && luma(blueEye[1])>luma(dimBlueEye[1])+4 &&
              brightBlueEye[0]==initial[0] && dimBlueEye[0]==initial[0],
              "Iris brightness must change pigment luminance in both directions without pupil bleed");
        std::cout<<"optics "<<entry.packId<<" pupil="<<initial[0][0]<<" iris="<<initial[1][0]
                 <<" sclera="<<initial[2][0]<<" periphery="<<initial[3][0]
                 <<" custom_blue="<<blueEye[1][0]<<","<<blueEye[1][1]<<","<<blueEye[1][2]
                 <<" custom_red="<<redEye[1][0]<<","<<redEye[1][1]<<","<<redEye[1][2]
                 <<" custom_green="<<greenEye[1][0]<<","<<greenEye[1][1]<<","<<greenEye[1][2]<<"\n";
    }
    std::cout<<"PASS appearance D3D11\n";return 0;
}
