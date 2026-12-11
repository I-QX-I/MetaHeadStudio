#include <RE/Skyrim.h>
#include <SKSE/SKSE.h>
#include <cstdio>
#include "../src/metahead-framework/studio_pause.h"
#include "runtime_host_services.h"

// Each invocation reads one trusted Address Library file through the shipped static library.
int wmain(int argc, wchar_t** argv) {
    if (argc==2 && std::wstring_view(argv[1])==L"--portrait-hair-axes") {
        const RE::NiPoint3 rest{1,0,0};
        for (const float angle:{-.8f,-.2f,.15f,.9f}) {
            const RE::NiPoint3 desired{std::cos(angle),std::sin(angle),0.f};
            auto axis=rest.Cross(desired);
            const float sine=axis.Unitize();
            RE::NiMatrix3 rotation;
            rotation.MakeRotation(metahead::PortraitHairSwingAngle(sine,rest.Dot(desired)),axis);
            const auto moved=rotation*rest;
            const float expected=std::clamp(angle,-.45f,.45f);
            if (std::abs(moved.x-std::cos(expected))>1.e-5f ||
                std::abs(moved.y-std::sin(expected))>1.e-5f) return 1;
        }
        std::puts("actual Skyrim math library: hair swings toward tip on both sides within cap PASS");
        return 0;
    }
    if (argc==2 && std::wstring_view(argv[1])==L"--host-services") return runtime_host_test::run();
    if (argc==3 && std::wstring_view(argv[1])==L"--file-version") {
        const auto version=REL::GetFileVersion(argv[2]);
        if (!version) return 1;
        std::printf("%u.%u.%u.%u\n",(*version)[0],(*version)[1],(*version)[2],(*version)[3]);
        return 0;
    }
    if (argc != 4) return 2;
    unsigned minor{}, build{};
    wchar_t extra{};
    if (swscanf_s(argv[2], L"%u%c", &minor, &extra, 1u) != 1 ||
        swscanf_s(argv[3], L"%u%c", &build, &extra, 1u) != 1 || minor > 7 || build > 4095) return 2;
    const REL::Version version{1, static_cast<std::uint16_t>(minor), static_cast<std::uint16_t>(build), 0};
    const bool se = minor == 5;
    if (!REL::Module::mock(version, se ? REL::Module::Runtime::SE : REL::Module::Runtime::AE) ||
        !REL::IDDB::inject(argv[1], version)) return 1;
    struct Symbol { const char* name; std::uint64_t se; std::uint64_t ae; };
    constexpr Symbol symbols[] = {
        {"input_manager", 516574, 402776}, {"hud_menu", 268816, 215362},
        {"cursor_menu", 268567, 215246}, {"face_node", 252410, 200333},
        {"head_part_attach", 26466, 27061}, {"facegen_manager", 514182, 400331},
        {"prepare_shaders", 26259, 26838},
        {"shadow_scene_attach", 99696, 106330}, {"shadow_scene_detach", 99705, 106339},
        {"shader_manager_state", 513211, 390951}, {"graphics_state", 524998, 411479},
        {"receiver_texture_set", 99886, 107172}
    };
    for (auto& symbol : symbols) {
        const auto id = se ? symbol.se : symbol.ae;
        const auto offset = REL::IDDB::get().id2offset(id);
        if (!offset) return 1;
        std::printf("%s %llu %zu\n", symbol.name, static_cast<unsigned long long>(id), offset);
    }
    return 0;
}
