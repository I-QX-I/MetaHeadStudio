#pragma once
#include "../src/metahead-framework/skin_texture_source.h"

// Two real pack atlases on one hardware device. Material binding below uses
// the production owner decision and an off-screen pair of material handles.
static int checkReceiverRecovery(const fs::path& data) {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    check(SUCCEEDED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,0,nullptr,0,
        D3D11_SDK_VERSION,&device,nullptr,&context)),"Hardware D3D11 required");
    std::string error;
    metahead_fw::MultiPackRegistry registry;
    auto read=[&](const std::string& path,std::vector<std::uint8_t>& bytes) {
        bytes=readFile(data/path);return !bytes.empty();
    };
    check(registry.InitializeFromVFS(read,error,data/"SKSE/Plugins/MetaHeadPacks"),error);
    for (auto id : {"diao-chan","default-male"})
        check(registry.EnsureGpuPackLoaded(id,device.Get(),read,error),error);
    auto& female=*registry.FindLoaded("diao-chan");
    auto& male=*registry.FindLoaded("default-male");
    auto staticBytes=readFile(data/female.meta.staticFaceDiffuse);
    check(metahead::isFlatSkinDds(staticBytes),"Pack skin must be a flat texture");
    ComPtr<ID3D11ShaderResourceView> staticFace;
    check(agy_m2::CreateSrvFromDdsBytes(device.Get(),staticBytes.data(),staticBytes.size(),staticFace,error),error);
    check(staticBytes.size()>=148 && std::memcmp(staticBytes.data()+84,"DX10",4)==0,"Expected DX10 pack skin");
    for (unsigned i=0;i<5;++i) {
        auto wrong=staticBytes;
        if (i==0) wrong[136]|=4; // DDS DX10 cube / array of one cube
        if (i==1) wrong[132]=4;  // DDS DX10 texture3D
        if (i==2) wrong[113]|=2; // classic DDSCAPS2_CUBEMAP
        if (i==3) wrong[140]=2;  // 2 ordinary array slices
        if (i==4) wrong[114]|=32; // classic DDSCAPS2_VOLUME
        check(!metahead::isFlatSkinDds(wrong),"Non-2D DDS became a skin map");
    }
    D3D11_TEXTURE2D_DESC td{};
    td.Width=td.Height=td.MipLevels=td.SampleDesc.Count=1;td.ArraySize=6;
    td.Format=DXGI_FORMAT_R8G8B8A8_UNORM;td.BindFlags=D3D11_BIND_SHADER_RESOURCE;td.MiscFlags=D3D11_RESOURCE_MISC_TEXTURECUBE;
    ComPtr<ID3D11Texture2D> cube;
    ComPtr<ID3D11ShaderResourceView> cubeView;
    check(SUCCEEDED(device->CreateTexture2D(&td,nullptr,&cube)) &&
          SUCCEEDED(device->CreateShaderResourceView(cube.Get(),nullptr,&cubeView)) &&
          !metahead::flatSkinView(cubeView.Get()) && metahead::flatSkinView(staticFace.Get())==staticFace.Get(),
          "Live cube vs flat skin input");
    metahead::MissingSkinPaths missing;
    unsigned diskReads=0;
    for (auto now : {1,21,60,1000,4900,5000,5001}) {
        for (unsigned actor=0;actor<20;++actor) {
            if (!missing.waiting("armor/skin.dds",now)) {
                ++diskReads;missing.miss("armor/skin.dds",now);
            }
        }
    }
    check(diskReads==2 && !missing.waiting("new/skin.dds",10002) && missing.retryAfter.empty(),
          "Shared missing source must throttle and expire");
    auto warm=makeByteView(device.Get(),{173,128,83,255},true);
    auto cool=makeByteView(device.Get(),{108,152,185,255},false);
    auto normal=makeByteView(device.Get(),{128,128,255,138},false);
    auto spec=makeByteView(device.Get(),{168,168,168,255},false);
    auto soft=makeByteView(device.Get(),{77,54,32,255},false);
    agy_m2::MetaHeadGpuComposerEngine engine;
    agy_m2::ComposedActorTexturesGPU a,b;
    agy_m2::ComposeParams pa{},pb{};
    pa.bodyDiffSrv=warm.Get();pa.bodyNormSrv=normal.Get();pa.bodySpecSrv=spec.Get();pa.bodySoftSrv=soft.Get();pa.bodyIsMSN=true;
    pb.bodyDiffSrv=cool.Get();pb.bodyNormSrv=normal.Get();pb.bodyIsMSN=false;
    auto sample=[&](auto& actor,ID3D11ShaderResourceView* base) {
        ID3D11ShaderResourceView* views[]{base,actor.normalGlossBC7Srv.Get(),actor.specularBC7Srv.Get(),actor.softBC7Srv.Get()};
        return sampleFourViews(device.Get(),context.Get(),views);
    };
    auto compose=[&](auto& pack,auto& params,auto& actor) {
        check(engine.ComposeActorOnGPU(context.Get(),pack.gpuPack,params,actor,error),error);
        return sample(actor,actor.basecolorBC7Srv.Get());
    };
    const auto initialA=compose(female,pa,a),initialB=compose(male,pb,b);
    check(initialA!=initialB && a.basecolorBC7Tex.Get()!=b.basecolorBC7Tex.Get(),"Independent actor atlases");
    for (int absent=0;absent<3;++absent) {
        auto bad=pa;
        if (absent!=1) bad.bodyDiffSrv=nullptr;
        if (absent!=0) bad.bodyNormSrv=nullptr;
        check(!engine.ComposeActorOnGPU(context.Get(),female.gpuPack,bad,a,error) &&
              error=="invalid_compose_args","Missing mandatory color or normal");
        check(sample(a,a.basecolorBC7Srv.Get())==initialA && sample(b,b.basecolorBC7Srv.Get())==initialB,
              "Rejected input modified an atlas");
    }
    std::array<std::uint8_t,128> corrupt{};
    ComPtr<ID3D11ShaderResourceView> bad;
    check(!agy_m2::CreateSrvFromDdsBytes(device.Get(),corrupt.data(),corrupt.size(),bad,error) && !bad,
          "Unreadable DDS admitted");
    metahead::ReceiverSkinOwner owner;
    std::array<std::uint32_t,5> records{1,2,0,4,5};
    owner.observe(records,female.meta.packId,false);
    auto* displayed=a.basecolorBC7Srv.Get();
    if (owner.observe(records,female.meta.packId,false).restoreFace) displayed=staticFace.Get();
    check(sample(a,displayed)==initialA,"Transient loss on unchanged source should retain the last result");
    records[3]^=1;
    if (owner.observe(records,female.meta.packId,false).restoreFace) displayed=staticFace.Get();
    const auto authored=sample(a,displayed);
    check(displayed==staticFace.Get() && !std::equal(authored.begin(),authored.begin()+3,initialA.begin()),
          "Changed receiver kept the previous skin despite complete loss");
    const auto recovered=compose(female,pb,a);
    check(recovered!=initialA && sample(b,b.basecolorBC7Srv.Get())==initialB && compose(female,pa,a)==initialA,
          "Recovery and source restoration must leave the other actor alone");
    auto rgb=[](const auto& v) {std::cout<<'['<<v[0]<<','<<v[1]<<','<<v[2]<<']';};
    std::cout<<std::setprecision(9)<<"{\"hardware\":true,\"mandatory_loss_cases\":3,\"invalid_dds_rejected\":true,"
             <<"\"rejected_disk_shapes\":5,\"live_cube_rejected\":true,\"disk_reads_140_missing_lookups\":"<<diskReads
             <<",\"unchanged_bystander\":true,\"identical_a_round_trip\":true,\"normal_spaces\":[\"model\",\"tangent\"],"
             <<"\"formats\":[\"sRGB\",\"UNORM\"],\"optional_spec_and_soft_absent\":true,\"old_face_rgb\":";
    rgb(initialA);std::cout<<",\"authored_face_rgb\":";rgb(authored);std::cout<<",\"recovered_face_rgb\":";rgb(recovered);
    std::cout<<",\"bystander_face_rgb\":";rgb(initialB);std::cout<<"}\n";return 0;
}

