// Replays low-render-rate pointer packets through the vendored Dear ImGui widgets.
#include "../src/metahead-framework/studio_pointer.h"
#include "../src/metahead-framework/studio_pause.h"
#include <imgui_internal.h>
#include "../src/metahead-framework/studio_gamepad.h"
#include <cmath>
#include <iostream>
#include <vector>
#include <stdexcept>
#include <string>

static void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

struct Replay {
    metahead_ui::StudioPointer pointer;
    ImGuiIO& io;
    ImVec2 size;
    ImVec2 button{}, sliderStart{}, sliderEnd{}, wheelLeft{}, wheelRight{};
    float scroll[2]{}, slider{};
    int presses{};

    Replay(int width, int height, float hz) : io(ImGui::GetIO()), size(float(width),float(height)) {
        io.IniFilename=nullptr;
        io.DisplaySize=size;
        io.DeltaTime=1.f/hz;
        unsigned char* pixels=nullptr;
        int atlasWidth=0, atlasHeight=0;
        io.Fonts->GetTexDataAsRGBA32(&pixels,&atlasWidth,&atlasHeight);
        pointer.open(size,true,ImVec2(22,24));
        for (int i=0;i<3;++i) frame();
    }
    void frame() {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos({0,0});
        ImGui::SetNextWindowSize(size);
        ImGui::Begin("Replay",nullptr,ImGuiWindowFlags_NoDecoration|ImGuiWindowFlags_NoMove);
        if (ImGui::Button("Apply",{140,45})) ++presses;
        button=ImGui::GetItemRectMin();
        button.x+=50;button.y+=19;
        ImGui::SetNextItemWidth(270);
        ImGui::SliderFloat("Value",&slider,0.f,1.f);
        sliderStart=ImGui::GetItemRectMin();sliderStart.x+=10;sliderStart.y+=8;
        sliderEnd=sliderStart;sliderEnd.x+=245;
        for (int i=0;i<2;++i) {
            if (i) ImGui::SameLine();
            ImGui::BeginChild(i?"Right":"Left",{size.x*.38f,size.y*.60f},true);
            ImVec2 center=ImGui::GetWindowPos();
            center.x+=size.x*.15f;center.y+=size.y*.22f;
            (i?wheelRight:wheelLeft)=center;
            for (int j=0;j<140;++j) ImGui::Text("item %d",j);
            scroll[i]=ImGui::GetScrollY();
            ImGui::EndChild();
        }
        ImGui::End(); ImGui::Render();
    }
    void drain() {
        for (int i=0;i<6;++i) frame();
        require(ImGui::GetCurrentContext()->InputEventsQueue.empty(),"ImGui input queue did not drain");
    }
    void move(ImVec2 pos, float scaleX, float scaleY) {
        // DirectInput reports client-space travel while the hidden Windows cursor stays centered.
        const ImVec2 raw{(pos.x-pointer.pos.x)/scaleX,(pos.y-pointer.pos.y)/scaleY};
        const ImVec2 os{size.x*.5f,size.y*.5f};
        pointer.begin(size,true,true,os,io.DeltaTime);
        pointer.submit({raw.x*scaleX,raw.y*scaleY},true,os,-1,false,0.f);
    }
    void buttonEdge(bool down) { pointer.submit({},false,{},0,down,0.f); }
};

static void run(int w,int h,float hz,float xScale,float yScale) {
    ImGui::CreateContext();
    Replay ui(w,h,hz);
    // A click and subsequent motion all arrived before the next render.
    ui.move(ui.button,xScale,yScale);
    ui.buttonEdge(true);
    ui.buttonEdge(false);
    ui.move(ui.wheelRight,xScale,yScale);
    ui.frame();
    require(ui.io.MouseDown[0] && ui.presses==0,"same-position fast press was lost");
    ui.frame();
    require(!ui.io.MouseDown[0] && ui.presses==1,"same-position release waited an extra frame");
    ui.drain();
    require(ui.presses==1,"batched click used the tail position");
    ui.move(ui.sliderStart,xScale,yScale);
    ui.buttonEdge(true);
    ui.move(ui.sliderEnd,xScale,yScale);
    // Sample a held-drag position before input reports the release.
    ui.frame();ui.frame();
    require(ui.slider>.88f && ui.io.MouseDown[0],"slider did not follow delayed relative drag");
    ui.buttonEdge(false);ui.drain();
    require(!ui.io.MouseDown[0],"slider did not release");
    // Finish a complete slider drag inside a single low-rate game frame.
    ui.move(ui.sliderStart,xScale,yScale);ui.buttonEdge(true);
    ui.move(ui.sliderEnd,xScale,yScale);ui.buttonEdge(false);
    ui.drain();
    require(ui.slider>.88f,"fast drag released before its last movement was applied");

    // Capturing a wheel at its input position protects adjacent independently scrollable children.
    ui.move(ui.wheelLeft,xScale,yScale);
    ui.pointer.submit({},false,{},-1,false,-2.f);
    ui.move(ui.wheelRight,xScale,yScale);
    ui.drain();
    require(ui.scroll[0]>0 && ui.scroll[1]==0,"wheel scrolled the wrong pane");

    // Prime a held slider and another still-pending pointer event, then change sessions.
    ui.move(ui.sliderEnd,xScale,yScale);ui.buttonEdge(true);ui.frame();
    ui.move(ui.button,xScale,yScale);ui.buttonEdge(false);
    require(ImGui::IsAnyItemActive() && ui.io.MouseDown[0],"did not establish stale held state");
    metahead_ui::ResetStudioPointerInput();
    ui.pointer.open(ui.size,true,ui.wheelLeft);
    ui.frame();
    require(!ui.io.MouseDown[0] && !ImGui::IsAnyItemActive() && ui.presses==1,"stale gesture crossed session boundary");
    ui.move(ui.button,xScale,yScale);ui.buttonEdge(true);ui.buttonEdge(false);ui.drain();
    require(ui.presses==2,"first click after reopen was lost");
    ui.move(ui.sliderStart,xScale,yScale);ui.buttonEdge(true);ui.frame();
    ui.io.AddFocusEvent(false);ui.frame();
    require(!ui.io.MouseDown[0],"focus loss left mouse held");
    ui.io.AddFocusEvent(true);ui.pointer.open(ui.size,true,ui.button);ui.frame();
    ui.move(ui.button,xScale,yScale);ui.buttonEdge(true);ui.buttonEdge(false);ui.drain();
    require(ui.presses==3,"first click after focus restore was lost");

    // A physical mouse supplies both scaled Windows coordinates and raw counts.
    // A full press, accelerated motion and release can all be in one poll;
    // GetCursorPos may already be at the release location for *both* buttons.
    metahead_ui::ResetStudioPointerInput();
    ui.pointer.open(ui.size, true, ui.sliderStart);
    ui.io.AddMousePosEvent(ui.sliderStart.x, ui.sliderStart.y);
    ui.frame();
    ui.slider = 0.f;
    const ImVec2 raw{(ui.sliderEnd.x - ui.sliderStart.x) / 4.f, 0};
    ui.pointer.begin(ui.size, true, true, ui.sliderEnd, ui.io.DeltaTime, raw);
    ui.pointer.submit({}, true, ui.sliderEnd, 0, true, 0);
    require(ui.pointer.pos.x == ui.sliderStart.x, "press moved to the poll's terminal OS position");
    ui.pointer.submit(raw, true, ui.sliderEnd, 0, false, 0);
    ui.pointer.mouse({}, true, ui.sliderEnd);
    ui.io.AddMousePosEvent(ui.pointer.pos.x, ui.pointer.pos.y);
    require(!ui.pointer.relative && ui.pointer.pos.x == ui.sliderEnd.x, "raw counts overrode accelerated Windows travel");
    ui.drain();
    require(ui.slider > .88f && !ui.io.MouseDown[0], "accelerated drag missed its slider release");

    // Losing an OS sample at a game-centred cursor must still deliver raw travel
    // every frame, even if the UI target has a different size than the client.
    const ImVec2 centre{ui.size.x * .5f, ui.size.y * .5f};
    ui.pointer.open(ui.size, true, centre);
    for (unsigned frame = 0; frame < 24; ++frame) {
        const ImVec2 movement{3.f * xScale, yScale};
        const ImVec2 os = frame % 2 == 0 ? ImVec2{centre.x+10.f, centre.y+3.f} : centre;
        ui.pointer.begin(ui.size, true, true, os, ui.io.DeltaTime, movement);
        ui.pointer.mouse(movement, true, os);
        require(ui.pointer.relative, "recentering game cursor took over the raw drag");
    }
    require(std::abs(ui.pointer.pos.x - centre.x - 72.f*xScale) < .01f &&
            std::abs(ui.pointer.pos.y - centre.y - 24.f*yScale) < .01f, "lost part of a pinned drag");
    ImGui::DestroyContext();
    std::cout<<w<<"x"<<h<<" "<<hz<<"Hz  scale "<<xScale<<"x"<<yScale<<"  PASS\n";
}

static void checkPresentations() {
    metahead_ui::StudioPresentation gate;
    unsigned frames = 0;
    for (unsigned count = 0; count < 144; ++count) {
        auto pass = [&](bool cursor) { frames += gate.begin(1, 11, count, cursor, count*7u); };
        switch (count % 4) {
        case 0: pass(false); pass(true); break;
        case 1: pass(false); break; // Open cursor menu did not deliver this draw.
        case 2: pass(true); break;  // Hidden HUD.
        case 3: pass(true); pass(false); pass(true); break;
        }
        require(frames == count+1, "HUD/cursor cadence skipped or redrew a presentation");
    }
    require(gate.begin(1,12,143,true,1100) && gate.begin(2,12,143,true,1100), "changed swap chain or fresh session lost a frame");
    require(gate.begin(2,12,0xffffffff,false,1107) && gate.begin(2,12,0,false,1114), "present counter wrap lost a frame");
    require(!gate.nativeLastFrame, "open but undrawn cursor movie hid the Studio pointer");
    require(!gate.begin(2,12,0,true,1114) && gate.begin(2,12,1,false,1121) && gate.nativeLastFrame, "native cursor did not recover");
    require(gate.begin(2,12,std::nullopt,false,1130) && !gate.begin(2,12,std::nullopt,true,1130), "DXGI statistics fallback drew twice");
    require(gate.begin(2,12,std::nullopt,false,1140) && gate.begin(2,12,std::nullopt,false,1150), "isolated HUD was starved");
    require(!gate.begin(2,12,std::nullopt,true,1150) && gate.begin(2,12,std::nullopt,true,1160), "isolated cursor was starved");
    for (auto broken : {0u, 77u}) {
        metahead_ui::StudioPresentation wrapped;
        for (unsigned i=0; i<40; ++i) {
            const bool draw=wrapped.begin(3,21,broken,false,i*10);
            require(draw, "constant or lagged DXGI counter dropped a Studio UI frame");
            if (i%2==0) require(!wrapped.begin(3,21,broken,true,i*10), "constant-counter fallback drew a second frame");
        }
        require(wrapped.begin(3,21,broken+1,false,400) && !wrapped.begin(3,21,broken+1,true,403),
                "recovered DXGI counter did not resume deduplication");
    }
    // Simulated async DX12SwapChain/FSR3 1-2 frame GetLastPresentCount lag during heavy GPU edits:
    // must draw exactly once per frame with ZERO dropped frames and ZERO double-draws.
    {
        metahead_ui::StudioPresentation asyncLag;
        const std::uint32_t laggedCounts[] = {10, 10, 10, 11, 11, 12, 14, 14, 15};
        unsigned drawn = 0;
        for (unsigned f = 0; f < std::size(laggedCounts); ++f) {
            const std::uint64_t t = 1000u + f * 20u;
            drawn += asyncLag.begin(4, 31, laggedCounts[f], false, t, false) ? 1u : 0u;
            drawn += asyncLag.begin(4, 31, laggedCounts[f], true,  t, false) ? 1u : 0u;
            require(drawn == f + 1, "lagged GetLastPresentCount dropped or double-drew a Studio frame");
        }
    }
    // Synchronous BSGraphics::State::frameCount deduplication across every pass order.
    {
        metahead_ui::StudioPresentation syncGate;
        unsigned drawn = 0;
        for (unsigned fc = 1; fc <= 32; ++fc) {
            if (fc % 3 == 0) {
                drawn += syncGate.begin(5, 41, fc, true,  fc * 16u, true) ? 1u : 0u;
                drawn += syncGate.begin(5, 41, fc, false, fc * 16u, true) ? 1u : 0u;
                drawn += syncGate.begin(5, 41, fc, true,  fc * 16u, true) ? 1u : 0u;
            } else {
                drawn += syncGate.begin(5, 41, fc, false, fc * 16u, true) ? 1u : 0u;
                drawn += syncGate.begin(5, 41, fc, true,  fc * 16u, true) ? 1u : 0u;
            }
            require(drawn == fc, "synchronous frameCount failed to draw exactly once per frame");
        }
    }
    // Prefer visible CursorMenu over hidden HUDMenu, with automatic 1-frame fallback if CursorMenu skips PostDisplay.
    {
        metahead_ui::StudioPresentation preferCursor;
        for (unsigned fc = 1; fc <= 5; ++fc) {
            require(preferCursor.deferHudToCursor(6, 51, fc, true), "visible CursorMenu should own Studio draw");
            require(preferCursor.begin(6, 51, fc, true, fc * 16u, true), "CursorMenu pass did not draw after HUD deferral");
        }
        // Now simulate a broken custom cursor movie that stays visible but stops firing CursorMenu::PostDisplay:
        require(preferCursor.deferHudToCursor(6, 51, 6u, true), "first missed frame defers once");
        require(!preferCursor.deferHudToCursor(6, 51, 7u, true), "HUD did not recover after missed CursorMenu pass");
        require(preferCursor.begin(6, 51, 7u, false, 7u * 16u, true), "HUD fallback draw failed");
        require(!preferCursor.deferHudToCursor(6, 51, 8u, true), "HUD fallback should stay active until CursorMenu returns");
    }
    std::cout << "144 presentations: both orders, repeated/sparse/hidden menus, reopen, missing/stalled/wrapped counters PASS\n";
    std::cout << "async lag zero-drop + sync frameCount + CursorMenu preference PASS\n";
}

int main() try {
    {
        metahead::StudioPadButtons pad;
        std::vector<std::pair<unsigned,bool>> edges;
        auto event=[&](unsigned button,bool down){edges.emplace_back(button,down);};
        pad.button(0x1000,true,100,event);
        pad.sample(0x1000,110,event); // same press from XInput
        pad.sample(0,120,event);
        pad.button(0x1000,false,125,event);
        pad.sample(1,140,event); pad.sample(1,459,event); pad.sample(1,460,event); pad.sample(0,479,event);
        require(edges==std::vector<std::pair<unsigned,bool>>{{0x1000,true},{0x1000,false},{1,true},{1,true},{1,false}},
                "native + polled pad repeats, release on disconnect");
        require(pad.axis(.15f)==0.f && pad.axis(-1.f)==-1.f && pad.axis(1.f)==1.f,"controller deadzone");
    }
    // The provider may restore a transform after a head turn. Re-sample the draw
    // transform and verify two skin-weighted paths agree, including a nonzero bind.
    struct Affine {
        double scale, offset;
        Affine operator*(Affine b) const {return {scale*b.scale,scale*b.offset+offset};}
        Affine inverse() const {return {1/scale,-offset/scale};}
        double apply(double x) const {return scale*x+offset;}
    };
    const Affine authored{0.9,-3}, desired{1.1,7};
    for (const auto live : {Affine{1,0},Affine{0.95,-12},Affine{1.2,35}}) {
        const auto bind=metahead::PortraitHairBind(live.inverse(),desired,authored);
        require(std::abs((live*bind).apply(16)-(desired*authored).apply(16))<1.e-8,
            "a late frozen joint pose pulls the preview away from the selected head");
    }
    std::cout << "paused hair draw after provider overwrites live transform PASS\n";
    // Hot-swap while the head has already turned and the provider's joint is stale.
    const Affine headRest{.8,14}, jointRest{1.3,-2}, mesh{1.1,32}, headNow{1.2,-9};
    const auto local=metahead::PortraitJointFromBind(headRest.inverse()*mesh, mesh.inverse()*jointRest);
    require(std::abs((headNow*local).apply(3)-(headNow*headRest.inverse()*jointRest).apply(3))<1.e-8,
        "new joint anchored to old provider pose instead of authored bind");
    for (const int fps:{12,30,60,144,240}) {
        float tip=0.f, velocity=0.f, peak=0.f;
        metahead::HairSpringStep step(1.f/fps);
        step.Follow(tip,velocity,1.f);
        require(tip>0 && tip<1 && velocity>0,"hair inertia lost on turn");
        for (int frame=1;frame<fps*2;++frame) {
            step.Follow(tip,velocity,1.f);
            peak=std::max(peak,tip);
        }
        require(peak>1.08f && peak<1.25f && std::abs(tip-1)<.0001f,"hair failed to swing and settle after stop");
    }
    std::cout<<"authored hair swap anchor and damped swing at 12-240 fps PASS\n";
    using metahead::CheckPortraitPause;
    using metahead::PortraitPause;
    require(CheckPortraitPause(false,0,false,0)==PortraitPause::Waiting, "deferred menu show");
    require(CheckPortraitPause(true,1,false,10)==PortraitPause::Editing, "Studio owns pause");
    require(CheckPortraitPause(true,2,true,20)==PortraitPause::HandOff, "nested menu keeps its pause");
    require(CheckPortraitPause(false,1,true,20)==PortraitPause::HandOff, "remaining pause belongs to another menu");
    require(CheckPortraitPause(false,0,true,20)==PortraitPause::Lost, "external hide releases portrait");
    require(CheckPortraitPause(true,0,false,1001)==PortraitPause::Lost, "unpaused menu fails closed");
    metahead::PortraitChannel preview;
    float live[]{.8f,.72f}, replacement[]{.8f,.4f};
    preview.storage=live; preview.count=2;
    preview.before[0]=.26f; preview.before[1]=.11f;
    preview.applied[0]=.8f; preview.applied[1]=.4f;
    preview.Restore(replacement,2);
    require(replacement[0]==.8f,"rebuilt face storage is independent");
    preview.Restore(live,1);
    require(live[0]==.8f,"resized channel is independent");
    preview.Restore(live,2);
    require(live[0]==.26f && live[1]==.72f,"release only Studio-owned expression values");
    std::cout << "Studio pause ownership, handoff, timeout and scoped expression restore PASS\n";
    metahead_ui::StudioPointer pointer;
    const ImVec2 size{1920,1080}, start{80,60}, end{176,108}, raw{24,12};
    pointer.open(size,true,start);
    pointer.begin(size,true,true,end,1./60.,raw);
    pointer.mouse(raw,true,end);
    require(pointer.pos.x-start.x==96 && pointer.pos.y-start.y==48, "mixed mouse sample lost Windows travel");
    std::cout << "Windows travel 96x48 + simultaneous 24x12 raw counts -> UI travel 96x48 PASS\n";
    checkPresentations();
    for(float hz:{12.f,20.f,60.f,144.f}) {
        run(1280,720,hz,1.f,1.f);
        run(1920,1080,hz,1.5f,1.5f);
        run(3440,1440,hz,1.34f,1.5f);
        run(3840,2160,hz,2.f,2.f);
        run(1920,1080,hz,.5f,.5f);
    }
    return 0;
} catch(const std::exception& ex) {
    std::cerr<<ex.what()<<"\n";
    return 1;
}

