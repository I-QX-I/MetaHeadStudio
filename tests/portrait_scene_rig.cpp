// Build twice with /I pointing at the archived or current framework header.
// The historical build uses its original camera/anchor equation from the released plugin.
#include "framework_state.h"
#ifndef HISTORICAL_SCENE
#include "portrait_light_scene.h"
#endif
#include <cstdio>

int wmain(int argc, wchar_t** argv) {
    if(argc!=2) return 2;
    FILE* out=nullptr;
    if(_wfopen_s(&out,argv[1],L"wb") || !out) return 2;
    for (int preset=0; preset<6; ++preset) {
        metahead_fw::StudioLightConfig cfg;
        cfg.ApplyPreset(preset);
        auto rig=metahead_fw::EvaluatePortraitLights(cfg);
        struct Vec {float x,y,z;};
        const Vec anchor{0,0,0}, camera{0,-85,0};
#ifndef HISTORICAL_SCENE
        auto positions=metahead::portrait::SceneLampPositions(anchor,camera,rig);
#endif
        for(unsigned i=0;i<rig.size();++i) {
            const auto& lamp=rig[i];
#ifdef HISTORICAL_SCENE
            const float dx=0,dy=-1,rx=-dy,ry=dx;
            Vec p{anchor.x+rx*lamp.offset[0]+dx*lamp.offset[1],anchor.y+ry*lamp.offset[0]+dy*lamp.offset[1],anchor.z+lamp.offset[2]};
#else
            auto p=positions[i];
#endif
            std::array<float,8> sample{p.x,p.y,p.z,lamp.radius,
                lamp.radiance[0],lamp.radiance[1],lamp.radiance[2],cfg.enabled?1.f:0.f};
            if(fwrite(sample.data(),sizeof(float),sample.size(),out)!=sample.size()) return 3;
        }
    }
    return fclose(out)!=0;
}
