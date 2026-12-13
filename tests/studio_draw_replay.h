#pragma once
#include "../src/metahead-framework/studio_draw_receipt.h"
#include <backends/imgui_impl_dx11.h>

// A backend that returns early must not keep the pause / input lease alive.
static void checkStudioDrawDelivery() {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> ctx;
    check(SUCCEEDED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,
        D3D11_SDK_VERSION,&device,nullptr,&ctx)),"D3D11 WARP unavailable");
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width=640; desc.Height=360; desc.MipLevels=desc.ArraySize=1; desc.SampleDesc.Count=1;
    desc.Format=DXGI_FORMAT_R8G8B8A8_UNORM; desc.BindFlags=D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> tex,copy;
    ComPtr<ID3D11RenderTargetView> view;
    check(SUCCEEDED(device->CreateTexture2D(&desc,nullptr,&tex)) &&
          SUCCEEDED(device->CreateRenderTargetView(tex.Get(),nullptr,&view)),"Render target");
    desc.Usage=D3D11_USAGE_STAGING; desc.BindFlags=0; desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    check(SUCCEEDED(device->CreateTexture2D(&desc,nullptr,&copy)),"Staging texture");
    auto* previous=ImGui::GetCurrentContext();
    auto* current=ImGui::CreateContext();
    ImGui::SetCurrentContext(current);
    auto& io=ImGui::GetIO();
    io.IniFilename=nullptr; io.DisplaySize=ImVec2(640.f,360.f);
    check(ImGui_ImplDX11_Init(device.Get(),ctx.Get()),"Backend initialization");
    for (unsigned i=0;i<9;++i) {
        const bool interrupt=i%3==1;
        ID3D11RenderTargetView* target=view.Get();
        ctx->OMSetRenderTargets(1,&target,nullptr);
        float black[4]{};
        ctx->ClearRenderTargetView(target,black);
        ImGui_ImplDX11_NewFrame();
        ImGui::NewFrame();
        ImGui::GetBackgroundDrawList()->AddRectFilled({2.f,2.f},{30.f,30.f},IM_COL32_WHITE);
        metahead::StudioDrawReceipt receipt;
        receipt.append();
        ImGui::Render();
        if (interrupt) ImGui_ImplDX11_InvalidateDeviceObjects();
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        ctx->OMSetRenderTargets(0,nullptr,nullptr);
        ctx->CopyResource(copy.Get(),tex.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        check(SUCCEEDED(ctx->Map(copy.Get(),0,D3D11_MAP_READ,0,&mapped)),"Readback failed");
        const auto pixel=static_cast<const unsigned char*>(mapped.pData)[10*mapped.RowPitch+10*4];
        ctx->Unmap(copy.Get(),0);
        check(receipt.submitted==!interrupt && pixel==(interrupt?0:255),"Backend submission and pixels disagree");
    }
    ImGui_ImplDX11_Shutdown();
    ImGui::DestroyContext(current);
    ImGui::SetCurrentContext(previous);
    std::cout<<"WARP frames=9 backend_interruptions=3 pixel_readback=PASS recovery=PASS\n";
}
