// Test entry for reading the exact default 3D facial-hair pigment back from a D3D11 device.
int checkGroomPigment(int argc, wchar_t** argv) {
    check(argc==7 || argc==10,"--groom-pigment INPUT.dds OUTPUT_DIR RED GREEN BLUE [ROOT SILVER DENSITY]");
    const fs::path output(argv[3]); fs::create_directories(output);
    const float rgb[]{std::stof(argv[4]),std::stof(argv[5]),std::stof(argv[6])};
    const auto bytes=readFile(argv[2]); check(!bytes.empty(),"Unreadable groom DDS");
    ComPtr<ID3D11Device> device; ComPtr<ID3D11DeviceContext> context;
    check(SUCCEEDED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&context)),"D3D11 hardware unavailable");
    agy_m2::MetaHeadGpuComposerEngine engine; std::string error; ComPtr<ID3D11ShaderResourceView> source;
    check(engine.EnsureInitialized(device.Get(),error),error);
    check(agy_m2::CreateSrvFromDdsBytes(device.Get(),bytes.data(),bytes.size(),source,error),error);
    agy_m2::DynamicRgbaMipTextureGPU result; const metahead_fw::ActorCustomizationState settings{};
    const bool headHair=std::wstring_view(argv[1])==L"--hair-pigment";
    const bool brow=std::wstring_view(argv[1])==L"--brow-pigment";
    const float root=argc==10 ? std::stof(argv[7]) : (brow ? settings.browRootDarkening : settings.beardRootDarkening);
    const float silver=argc==10 ? std::stof(argv[8]) : settings.beardSilverRatio;
    const float density=argc==10 ? std::stof(argv[9]) : (brow ? settings.browAlphaScale : settings.beardAlphaScale);
    double last=-1.;
    for (const auto [tag,scale] : {std::pair{"half",.5f*density},std::pair{"default",density},std::pair{"dense",std::min(3.5f,1.5f*density)}}) {
        check(engine.ComposeGroomOnGPU(context.Get(),source.Get(),nullptr,rgb,root,.44f,
                    silver,result,error,!headHair,scale,false,headHair),error);
        D3D11_TEXTURE2D_DESC description{};result.tex->GetDesc(&description);
        description.MipLevels=1;description.BindFlags=0;description.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        description.MiscFlags=0;description.Usage=D3D11_USAGE_STAGING;
        ComPtr<ID3D11Texture2D> staging;check(SUCCEEDED(device->CreateTexture2D(&description,nullptr,&staging)),"Groom staging");
        context->CopySubresourceRegion(staging.Get(),0,0,0,0,result.tex.Get(),0,nullptr);
        D3D11_MAPPED_SUBRESOURCE mapped{};check(SUCCEEDED(context->Map(staging.Get(),0,D3D11_MAP_READ,0,&mapped)),"Groom readback");
        std::ofstream file(output/(std::string(tag)+".rgba"),std::ios::binary);double sum=0.;
        for(UINT y=0;y<description.Height;++y){
            auto row=static_cast<const std::uint8_t*>(mapped.pData)+y*mapped.RowPitch;
            file.write(reinterpret_cast<const char*>(row),description.Width*4);
            for(UINT x=0;x<description.Width;++x) sum+=row[4*x+3]/255.;
        }
        context->Unmap(staging.Get(),0);check(bool(file),"Writing groom RGBA");
        if (std::string_view(tag)=="default") {
            const UINT mip=4;
            description.Width=std::max(1u,description.Width>>mip);
            description.Height=std::max(1u,description.Height>>mip);
            ComPtr<ID3D11Texture2D> reduced;
            check(SUCCEEDED(device->CreateTexture2D(&description,nullptr,&reduced)), "Groom mip staging");
            context->CopySubresourceRegion(reduced.Get(),0,0,0,0,result.tex.Get(),mip,nullptr);
            check(SUCCEEDED(context->Map(reduced.Get(),0,D3D11_MAP_READ,0,&mapped)), "Groom mip readback");
            std::ofstream mipFile(output/"default-mip4.rgba",std::ios::binary);
            for(UINT y=0;y<description.Height;++y)
                mipFile.write(static_cast<const char*>(mapped.pData)+y*mapped.RowPitch,description.Width*4);
            context->Unmap(reduced.Get(),0);check(bool(mipFile),"Writing groom mip RGBA");
        }
        const double mean=sum/(result.width*result.height);
        check(mean>last && mean>0.,"Facial groom concentration did not increase");last=mean;
        std::cout<<tag<<" size="<<result.width<<"x"<<result.height<<" mean_alpha="<<mean<<"\n";
    }
    return 0;
}
