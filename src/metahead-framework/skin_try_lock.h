#pragma once
#include <Windows.h>
#include <RE/N/NiSkinInstance.h>
#include <REL/Module.h>
struct SkinTryLockGuard {
    CRITICAL_SECTION* cs = nullptr;
    bool acquired = false;
    explicit SkinTryLockGuard(RE::NiSkinInstance* skin) {
        if (skin && !REL::Module::IsVR()) {
            cs = reinterpret_cast<CRITICAL_SECTION*>(reinterpret_cast<std::uint8_t*>(skin) + 0x60);
            acquired = (TryEnterCriticalSection(cs) != 0);
        } else {
            acquired = true;
        }
    }
    ~SkinTryLockGuard() {
        if (cs && acquired) LeaveCriticalSection(cs);
    }
    SkinTryLockGuard(const SkinTryLockGuard&) = delete;
    SkinTryLockGuard& operator=(const SkinTryLockGuard&) = delete;
};
