#pragma once
#include <imgui.h>
#include <imgui_internal.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>

namespace metahead_ui {
// Both menus can be rendered in one presentation. A custom cursor movie can
// also skip a callback while the game still considers its menu open.
struct StudioPresentation {
    std::optional<std::uint32_t> lastPresent;
    std::uintptr_t chain{};
    std::uint64_t session{};
    bool hudAwaitingCursor = false;
    bool cursorSeen = false;
    bool nativeLastFrame = true;
    unsigned seenPasses = 0, repeatedPasses = 0;
    std::uint64_t lastChangeMs = 0;
    bool stalled = false;
    bool cursorDeferred = false;
    std::optional<std::uint32_t> deferredCount;

    // Prefer drawing Studio on visible CursorMenu::PostDisplay (depth 12, active Scaleform UI RTV
    // / Community Shaders uiTexture) instead of hidden HUDMenu::PostDisplay (depth 5).
    // If a custom cursor movie skips its PostDisplay callback for even one frame, automatically
    // fall back to HUDMenu on the next frame so Studio is never starved.
    bool deferHudToCursor(std::uint64_t epoch, std::uintptr_t swapChain,
                          std::optional<std::uint32_t> count, bool cursorVisible) noexcept {
        if (session != epoch || chain != swapChain) {
            *this = {};
            session = epoch;
            chain = swapChain;
        }
        if (!cursorVisible) {
            cursorDeferred = false;
            deferredCount.reset();
            return false;
        }
        if (cursorDeferred && (!count || !deferredCount || *count != *deferredCount)) {
            // CursorMenu never fired after our previous deferral -> fall back to HUDMenu.
            cursorDeferred = false;
            deferredCount.reset();
            cursorSeen = false;
            nativeLastFrame = false;
            return false;
        }
        if (!nativeLastFrame) return false;
        cursorDeferred = true;
        deferredCount = count;
        return true;
    }

    bool begin(std::uint64_t epoch, std::uintptr_t swapChain, std::optional<std::uint32_t> count,
               bool cursorPass, std::uint64_t nowMs, bool synchronousFrameCounter = false) {
        if (session != epoch || chain != swapChain) {
            *this = {};
            session = epoch;
            chain = swapChain;
        }
        if (cursorPass) {
            cursorDeferred = false;
            deferredCount.reset();
        }
        const unsigned pass = cursorPass ? 2u : 1u;
        if (count && count != lastPresent) {
            hudAwaitingCursor = false;
            if (lastPresent) nativeLastFrame = cursorSeen;
            cursorSeen = cursorPass;
            seenPasses = pass;
            repeatedPasses = 0;
            lastChangeMs = nowMs;
            stalled = false;
            lastPresent = count;
            return true;
        }
        if (count && synchronousFrameCounter) {
            // Skyrim increments BSGraphics::State::frameCount synchronously once per CPU render
            // frame before UI::Render(), so matching count is guaranteed to be the same frame.
            cursorSeen |= cursorPass;
            seenPasses |= pass;
            return false;
        }
        if (count && !stalled) {
            if ((seenPasses & pass) && nowMs != lastChangeMs) {
                // Async DXGI GetLastPresentCount can lag 1-2 frames behind CPU Present under
                // flip-model, DX12SwapChain, FSR3/DLSS-FG, or heavy GPU compute. A repeated
                // menu pass on a later tick proves a new frame has begun; never drop frames.
                nativeLastFrame = cursorSeen;
                cursorSeen = cursorPass;
                seenPasses = pass;
                lastChangeMs = nowMs;
                hudAwaitingCursor = !cursorPass;
                return true;
            }
            cursorSeen |= cursorPass;
            seenPasses |= pass;
            return false;
        }
        if (!count) lastPresent.reset();
        // The HUD has lower menu depth than the cursor. Older swap-chain
        // wrappers without statistics still draw when only one menu is visible.
        const bool alreadyDrawn = cursorPass && hudAwaitingCursor;
        if (!cursorPass && hudAwaitingCursor) nativeLastFrame = false;
        if (cursorPass) nativeLastFrame = true;
        hudAwaitingCursor = !cursorPass;
        return !alreadyDrawn;
    }
};

inline void ResetStudioPointerInput() {
    auto& io = ImGui::GetIO();
    io.ClearEventsQueue();
    io.ClearInputKeys();
    ImGui::ClearActiveID();
}
// Skyrim may keep the hidden Windows cursor centred while reporting real mouse
// travel separately. Never mix that absolute position into a relative drag.
struct StudioPointer {
    ImVec2 pos{}, size{};
    bool relative = false;
    ImVec2 previousOS{};
    bool havePreviousOS = false;
    unsigned osOnlyFrames = 0;
    double osOnlySeconds = 0.;
    bool rawInBatch = false;
    ImVec2 rawGain{1, 1}, osOffset{};

    void open(ImVec2 display, bool haveOS, ImVec2 os) noexcept {
        *this = {};
        size = display;
        pos = haveOS ? os : ImVec2(display.x * .62f, display.y * .46f);
        rememberOS(haveOS, os);
    }
    void begin(ImVec2 display, bool rawTravel, bool haveOS, ImVec2 os, double dt, ImVec2 rawSum = {}) noexcept {
        if (size.x != display.x || size.y != display.y) {
            const ImVec2 ratio{display.x / std::max(1.f, size.x), display.y / std::max(1.f, size.y)};
            pos = ImVec2(pos.x * ratio.x, pos.y * ratio.y);
            osOffset = ImVec2(osOffset.x * ratio.x, osOffset.y * ratio.y);
            size = display;
            rememberOS(haveOS, os);
        }
        const bool osMoved = haveOS && havePreviousOS &&
            (os.x != previousOS.x || os.y != previousOS.y);
        rawInBatch = rawTravel;
        rawGain = {1, 1};
        if (rawTravel) {
            const ImVec2 winDelta{os.x - previousOS.x, os.y - previousOS.y};
            const auto atCentre = [&](ImVec2 point) {
                return std::abs(point.x - size.x * .5f) <= 1.f && std::abs(point.y - size.y * .5f) <= 1.f;
            };
            const float dot = winDelta.x * rawSum.x + winDelta.y * rawSum.y;
            const float rawSquared = rawSum.x * rawSum.x + rawSum.y * rawSum.y;
            const float osSquared = winDelta.x * winDelta.x + winDelta.y * winDelta.y;
            // Real accelerated travel still points in the same direction. A game
            // cursor that alternates around its centre must keep relative ownership.
            const bool sameDirection = dot > 0.f && dot * dot >= .5f * rawSquared * osSquared;
            if (osMoved && !atCentre(os) && !atCentre(previousOS) && sameDirection) {
                // Windows acceleration, DPI and touchpad motion can differ from
                // raw counts. Keep per-button packet positions in the same scale.
                if (relative) osOffset = {pos.x - previousOS.x, pos.y - previousOS.y};
                relative = false;
                if (winDelta.x * rawSum.x > 0.f) rawGain.x = winDelta.x / rawSum.x;
                if (winDelta.y * rawSum.y > 0.f) rawGain.y = winDelta.y / rawSum.y;
            } else {
                relative = true;
            }
        }
        if (relative && !rawTravel && osMoved) {
            ++osOnlyFrames;
            osOnlySeconds += std::min(dt, .05);
            // A pen/remote cursor can replace the physical mouse mid-session.
            // One isolated reset to the centre must never take ownership.
            if (osOnlyFrames >= 3 && osOnlySeconds >= .045) {
                relative = false;
                osOffset = {};
            }
        } else {
            osOnlyFrames = 0;
            osOnlySeconds = 0.;
        }
    }
    void travel(float dx, float dy) noexcept {
        pos.x = std::clamp(pos.x + dx, 0.f, size.x - 1.f);
        pos.y = std::clamp(pos.y + dy, 0.f, size.y - 1.f);
    }
    void mouse(ImVec2 delta, bool haveOS, ImVec2 os) noexcept {
        if (relative) travel(delta.x, delta.y);
        else if (haveOS && (!havePreviousOS || os.x != previousOS.x || os.y != previousOS.y)) {
            pos = {std::clamp(os.x + osOffset.x, 0.f, size.x - 1.f),
                   std::clamp(os.y + osOffset.y, 0.f, size.y - 1.f)};
        }
        rememberOS(haveOS, os);
    }
    void rememberOS(bool valid, ImVec2 os) noexcept {
        havePreviousOS = valid;
        previousOS = os;
    }
    void submit(ImVec2 delta, bool haveOS, ImVec2 os, int button, bool down, float wheel) {
        // Windows may return the end-of-poll point for every button in the
        // batch. Integrate recorded segments up to each edge, then reconcile
        // the final screen position in mouse() after all edges were delivered.
        if (rawInBatch) travel(delta.x * rawGain.x, delta.y * rawGain.y);
        else if (relative || haveOS) mouse(delta, haveOS, os);
        auto& io = ImGui::GetIO();
        io.AddMousePosEvent(pos.x, pos.y);
        if (button >= 0) io.AddMouseButtonEvent(button, down);
        if (wheel != 0.f) io.AddMouseWheelEvent(0.f, wheel);
    }
};
}
