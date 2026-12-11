// ============================================================================
// DCF424ScopedRendererPair No-Op Supersede Shim (MetaHeadFramework Unified)
// Cleanly overrides legacy v424's SE-pinned CPU soft-skinning DLL in MO2 VFS.
// ============================================================================
#include <RE/Skyrim.h>
#include <SKSE/SKSE.h>

SKSEPluginInfo(
    .Version = { 4, 0, 0, 0 },
    .Name = "DCF424ScopedRendererPair",
    .Author = "Antigravity AGY Fork",
    .StructCompatibility = SKSE::StructCompatibility::Independent,
    .RuntimeCompatibility = SKSE::VersionIndependence::AddressLibrary
)

SKSEPluginLoad(const SKSE::LoadInterface* skse) {
    SKSE::Init(skse, false);
    return true;
}
