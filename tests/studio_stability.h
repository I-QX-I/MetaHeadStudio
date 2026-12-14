#pragma once
#include "../src/metahead-framework/studio_safety.h"
#include "../src/metahead-framework/studio_callbacks.h"

static void checkStabilityAndEvents() {
    using namespace metahead;
    using namespace metahead_sdk;
    metahead_fw::FrameworkConfig cfg;
    check(!cfg.enableBtps && !cfg.preserveCamera && !cfg.traceStudioOpen && cfg.enableStudioExtensions,"Unexpected integration defaults");
    cfg.LoadCompatibility("\xef\xbb\xbfPreserveGameCamera=true\r\nEnableBTPSIntegration=true\nTraceStudioOpen=1\nEnableStudioExtensions=false\nUILanguage=en\nStudioHotkeyDIK=0x44");
    check(cfg.preserveCamera && cfg.enableBtps && cfg.traceStudioOpen && !cfg.enableStudioExtensions && cfg.uiLanguage=="zh" &&
        cfg.studioHotkeyDIK==0x3c,"Compatibility overlay changed unrelated settings");
    using Open=StudioOpenGate::Action;
    {
        StudioWindowFocus focus;
        StudioOpenGate gate;
        auto sample=focus.poll(0,0);
        check(!sample.focused && sample.blockOpen(true),"No HWND must not accept input");
        sample=focus.poll(10,11);
        check(sample.blockOpen(true),"Studio opened behind another window");
        sample=focus.poll(10,10);
        check(sample.focused && sample.changed && !sample.blockOpen(true),"Focused game cannot open");
        gate.poll(true,sample.blockOpen(true),true,1);
        sample=focus.poll(10,0);
        check(sample.changed && !sample.focused && sample.blockOpen(false),"Lost foreground");
        gate.poll(false,sample.blockOpen(false),false,2);
        sample=focus.poll(10,10);
        check(sample.changed && !gate.waiting && gate.poll(false,sample.blockOpen(false),false,3)==Open::none,
            "Returned to stale Studio request");
        sample=focus.poll(10,10);
        check(!sample.changed && !sample.blockOpen(false),"Repeated input reset while focused");
        gate.poll(true,false,true,4);
        sample=focus.poll(11,11);
        check(sample.changed && gate.poll(false,sample.blockOpen(false),false,5)==Open::none && !gate.waiting,
            "Held request crossed a window replacement");
        check(gate.poll(true,sample.blockOpen(true),false,6)==Open::open,"New window refused fresh request");
    }
    for (unsigned i=0;i<10000;++i) {
        StudioOpenGate gate;
        const uint64_t now=uint64_t(i)*5000;
        check(gate.poll(true,false,true,now)==Open::none,"Opening with a held gesture");
        check(gate.poll(false,false,false,now+1)==Open::open && gate.poll(false,false,false,now+2)==Open::none,
            "Gesture release must open exactly once");
        gate.poll(true,false,true,now);
        gate.poll(false,true,false,now+1);
        check(gate.poll(false,false,false,now+2)==Open::none,"Opened after blocked request");
        gate.poll(true,false,true,now);
        check(gate.poll(false,false,true,now+2500)==Open::timeout && !gate.waiting,"Stale open request");
        StudioDrawWatch watch;
        watch.begin(now);
        check(!watch.lost(now+7999,false) && watch.lost(now+8000,false),"Missing first frame");
        watch.begin(now);
        check(!watch.lost(now+1,true) && !watch.lost(now+4000,false) && watch.lost(now+4001,false),
            "No new frames while editing");
    }
    metahead_fw::StudioFrameQueue q;
    std::vector<std::function<void()>> work;
    auto schedule=[&](auto fn) {work.emplace_back(fn);};
    int calls=0;
    q.Request(schedule,[&]{calls+=100;});
    q.Reset();
    q.Request(schedule,[&]{++calls;});
    work[0]();
    q.Request(schedule,[&]{calls+=10;});
    check(work.size()==2 && calls==0,"Stale task cleared a new save's work");
    work[1]();
    check(calls==1,"New save lost input");
    try {q.Request([](auto){ throw std::runtime_error("queue unavailable"); },[]{});} catch(...) {}
    q.Request(schedule,[&]{++calls;});
    work.back()();
    check(calls==2,"A queue allocation error permanently stopped new frames");
    agy_m3::Vec3 p{7,8,9};
    agy_m3::Mat3 m{};
    check(UsableStageSubject(p,0.f,1.f) && UsablePoseRotation(m),"Valid pose");
    for (auto v:{std::numeric_limits<float>::quiet_NaN(),std::numeric_limits<float>::infinity(),1.e30f}) {
        m.m[0][0]=v;
        check(!UsablePoseRotation(m) && !UsableStageSubject(p,v,1) && !UsableStageSubject(p,0,v) &&
            !UsablePortraitBone(p,agy_m3::Vec3{v,8,9},1.f),"Nonfinite animation input accepted");
    }
    check(!UsablePortraitBone(p,agy_m3::Vec3{7,8,20000},1.f),"Detached head anchored camera");
    static_assert(sizeof(MHS_API)==16 && sizeof(MHS_API2)==32 && sizeof(MHS_API3)==40 &&
                  sizeof(MHS_API4)==56 && sizeof(MHS_Subscription)==24 && sizeof(MHS_Event)==24);
    StudioEvents bus;
    SessionEvents state;
    struct Observer { StudioEvents* bus; uint64_t token{},other{}; unsigned count{},mask{},busy{},removed{};
        uint32_t last{}; } watcher{&bus};
    MHS_Subscription hook{sizeof(MHS_Subscription),MHS_ALL_STUDIO_EVENTS,[](const MHS_Event* ev,void* context){
        auto& self=*static_cast<Observer*>(context);
        ++self.count; self.mask|=ev->kind; self.last=ev->actor;
        self.busy+=self.bus->Remove(self.token)==MHS_BUSY;
        if (self.other) {self.removed=self.bus->Remove(self.other)==MHS_OK; self.other=0;}
    },&watcher};
    check(bus.Add(&hook,&watcher.token)==MHS_OK,"Subscribe");
    unsigned cancelled=0, failed=0;
    MHS_Subscription late{sizeof(hook),7,[](const MHS_Event*,void* n){++*static_cast<unsigned*>(n);},&cancelled};
    check(bus.Add(&late,&watcher.other)==MHS_OK,"Subscribe second");
    MHS_Subscription bad{sizeof(hook),7,[](const MHS_Event*,void* n){++*static_cast<unsigned*>(n);throw 7;},&failed};
    uint64_t t=0;
    check(bus.Add(&bad,&t)==MHS_OK && state.Update(bus,4,0x14,false)==1,"Bad listener not isolated");
    for (int i=0;i<1000;++i) state.Update(bus,4,0x14,false);
    state.Update(bus,4,0x800,true); state.Close(bus,true); state.Close(bus,true);
    check(watcher.count==3 && watcher.busy==3 && watcher.mask==7 && watcher.last==0x800 && watcher.removed &&
        !cancelled && failed==1 && bus.Remove(t)==MHS_OK && bus.Remove(watcher.token)==MHS_OK,"Event delivery or quarantine");
    StudioActions buttons;
    MHS_Action badAction{sizeof(MHS_Action),"test.throw","Test",[](uint32_t,void* n){++*static_cast<unsigned*>(n);throw 7;},&failed};
    check(buttons.Add(&badAction,&t)==MHS_OK && buttons.Invoke(t,20)==MHS_INTERNAL_ERROR &&
        buttons.Invoke(t,20)==MHS_INTERNAL_ERROR && failed==2 && buttons.Remove(t)==MHS_OK,"Bad button repeated");
    std::cout<<"stability gestures=10000 pause_release=PASS camera_math=PASS stale_queue=PASS events_v4=PASS quarantine=PASS\n";
}
