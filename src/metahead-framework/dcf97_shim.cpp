// ============================================================================
// DCF97TintParity No-Op Supersede Shim (MetaHeadFramework Unified Runtime)
// Cleanly overrides legacy DCF97TintParity.dll in lower MO2 layers without
// modifying any read-only upstream folders.
// ============================================================================
#include <RE/Skyrim.h>
#include <SKSE/SKSE.h>

SKSEPluginInfo(
    .Version = { 4, 0, 0, 0 },
    .Name = "DCF97TintParity",
    .Author = "Antigravity AGY Fork",
    .StructCompatibility = SKSE::StructCompatibility::Independent,
    .RuntimeCompatibility = SKSE::VersionIndependence::AddressLibrary
)

SKSEPluginLoad(const SKSE::LoadInterface* skse) {
    SKSE::Init(skse, false);
    return true;
}
