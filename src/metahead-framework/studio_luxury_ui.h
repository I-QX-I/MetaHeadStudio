#pragma once
// ============================================================================
// MetaHead Studio UI v2.1 — "Graphite & Bone" Atelier
// ----------------------------------------------------------------------------
// Layout (viewport-first, RaceMenu / modern character-creator inspired):
//   [Top-left]   Target bar  : who is being edited + showcase model controls
//   [Stage]      ~70% of the screen stays clean for the character
//   [Bottom]     Stage dock  : camera framing, drag mode, compare, expressions
//   [Right]      Inspector   : icon rail (6 sections) + scrolling content
//                              + header (actor identity, undo/redo, close)
//                              + footer (toast, reset defaults, done)
//
// Design rules:
//   * Typography + whitespace build hierarchy; very few boxes and borders.
//   * One neutral graphite palette, one "bone" accent for selection,
//     one "ember" signal colour for modified values / warnings.
//   * Every slider is a single compact row (label | track | value);
//     poles appear only while hovering; double-click / right-click resets.
//   * Plain language labels; technical notes live in tooltips.
//
// Threading contract (unchanged): this file runs on the Render thread and
// talks to the game ONLY through `metahead_fw::StudioUiStateBridge`
// (read snapshot -> push value commands). Zero `RE::*`, zero engine locks,
// zero head-pack specific strings.
// ============================================================================

#include <imgui.h>
#include <imgui_internal.h>
#include <shlobj.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "framework_state.h"

namespace metahead_ui {

namespace fs = std::filesystem;

// ----------------------------------------------------------------------------
// Navigation
// ----------------------------------------------------------------------------
inline constexpr int kTabCount = 6;
enum NavTab : int {
    kTabHeads  = 0,  // 头模
    kTabGrooms = 1,  // 毛发
    kTabSculpt = 2,  // 塑形
    kTabSkin   = 3,  // 妆容
    kTabLight  = 4,  // 光影
    kTabSystem = 5   // 设置
};

// Screen-space rectangles of key controls, refreshed every frame.
// Used by the offline click-regression gate (`7A-ClickGate`) so tests do not
// depend on hard-coded pixel offsets of a particular visual design.
struct UiHitRect {
    ImVec2 min{ 0.0f, 0.0f };
    ImVec2 max{ 0.0f, 0.0f };
    bool   valid = false;
    [[nodiscard]] ImVec2 Center() const noexcept { return ImVec2((min.x + max.x) * 0.5f, (min.y + max.y) * 0.5f); }
};

struct UiTestHooks {
    UiHitRect camPreset0;
    UiHitRect panel;
    // Every interactive widget registers "<id> -> screen rect" here each frame, so the offline
    // functional gate can click ANY control by id without hard-coded pixel offsets.
    std::vector<std::pair<std::string, UiHitRect>> named;

    [[nodiscard]] const UiHitRect* Find(std::string_view id) const noexcept {
        for (const auto& kv : named) {
            if (kv.first == id) return &kv.second;
        }
        return nullptr;
    }
};

// ----------------------------------------------------------------------------
// Session (Render-thread only UI state)
// ----------------------------------------------------------------------------
struct ExternalGroomRows {
    std::weak_ptr<const metahead_fw::StudioStaticCatalog> catalog;
    const std::vector<metahead_fw::ExternalGroomOption>* source = nullptr;
    std::vector<std::size_t> indices;
    std::string query;
    std::size_t genderTotal = 0;
    bool filterGender = false;
    bool male = false;

    bool update(const std::shared_ptr<const metahead_fw::StudioStaticCatalog>& owner,
                const std::vector<metahead_fw::ExternalGroomOption>& pool,
                std::string_view search, bool genderFilter, bool wantMale);
};

struct LuxuryUiSession : metahead_fw::StudioEditHistory {
    uint64_t lastFitNoticeSerial=0;
    std::optional<metahead_fw::ActorCustomizationState> fitUndo;
    std::uint64_t lastPortraitSerial=0;
    std::uint64_t lastHeadActionSerial=0;
    std::uint64_t boundStudioSession=0;
    bool lastMaterialPending=false;
    bool                                               chineseFontAvailable = true;
    ImFont*                                            fontBody = nullptr;
    ImFont*                                            fontTitle = nullptr;
    ImVector<ImWchar>                                  glyphRanges;
    ImVector<ImWchar>                                  titleGlyphRanges;
    std::vector<std::uint8_t>                          vfsFontBytes;
    float                                              fontBakeScale = 1.0f;
    float                                              uiScale = 1.0f;
    int                                                pendingTabDelta = 0;
    int                                                pendingPadStepDelta = 0;     // D-Pad Left/Right fine slider step or sub-tab cycle
    bool                                               pendingPadResetHovered = false; // Gamepad X reset hovered slider or camera
    bool                                               pendingPadToggleDragMode = false; // Gamepad L3 toggle head-turn vs orbit
    bool                                               pendingPadCycleCameraPreset = false; // Gamepad R3 cycle camera preset
    bool                                               padHoldCompare = false;      // Gamepad Y hold-to-compare baseline
    bool                                               showGamepadGuide = false;    // Settings `##padGuide` toggle

    std::uint32_t                                      boundFid = 0;
    std::uint64_t                                      boundRevision = 0;
    std::uint64_t                                      lastStateEditRequest = 0;
    metahead_fw::ActorCustomizationState               workingState{};

    uint64_t lastLightRequest=0;
    metahead_fw::StudioLightConfig                     workingLightCfg{};
    bool                                               hasWorkingLight = false;
    bool                                               isDraggingLight = false;

    // 32-step undo / redo ring per editing session
    metahead_fw::ActorCustomizationState               dragStartSnapshot{};
    bool                                               isDraggingAnyWidget = false;
    bool                                               colorPopupUndoCaptured = false;
    int                                                stageDragButton = -1; // -1=none, 0=Left, 1=Right, 2=Middle
    bool                                               hairViewportDragMode = false; // Direct 3D-stage hair manipulation mode
    bool                                               hairStageDragUndoArmed = false;

    int                                                activeNavTab = kTabHeads;
    int                                                groomSubTab = 0;        // 0 hair, 1 brow, 2 lash, 3 beard, 4 headgear
    int                                                browsingExternalTab = -1;
    int                                                skinSubTab = 0;         // Skin, lips/cheeks, eyes/brows, contour, layers
    int                                                activeCustomSlot = 0;   // 0..3 custom makeup layer slot
    int                                                sculptFilterGroup = 0;  // 0 all, 1..5 -> group 0..4
    bool                                               sculptOnlyModified = false;
    bool                                               showAdvanced = false;
    bool                                               langEn = false;
    bool                                               holdComparePrev = false;

    char                                               externalHairFilterBuf[64] = "";
    char                                               externalEyebrowFilterBuf[64] = "";
    char                                               externalBeardFilterBuf[64] = "";
    ExternalGroomRows                                  externalRows;
    char                                               presetNameBuf[64] = "my_preset_01";
    std::vector<std::string>                           cachedPresets;
    bool                                               presetsDirty = true;
    std::string                                        pendingDeletePreset;
    double                                             pendingDeleteExpire = 0.0;
    std::string                                        toastMessage;
    double                                             toastExpireTime = 0.0;
    std::string                                        lastSeenVfsWarn;
    std::string                                        dismissedVfsWarn;
    double                                             lastHeavyActionTime = -100.0; // debounce for expensive main-thread rebuilds

    UiTestHooks                                        testHooks{};
    bool                                               recordTestBounds = false;

    void SetToast(std::string msg, double durationSec = 3.6) {
        toastMessage = std::move(msg);
        toastExpireTime = ImGui::GetTime() + std::max(1.5, durationSec);
    }
};

// ----------------------------------------------------------------------------
// Theme — "Graphite & Bone"
// ----------------------------------------------------------------------------
namespace theme {
inline constexpr ImU32 kPanel      = IM_COL32(16, 16, 18, 238);
inline constexpr ImU32 kRail       = IM_COL32(11, 11, 13, 250);
inline constexpr ImU32 kFloat      = IM_COL32(16, 16, 18, 222);
inline constexpr ImU32 kSurface    = IM_COL32(255, 255, 255, 9);
inline constexpr ImU32 kSurfaceHi  = IM_COL32(255, 255, 255, 18);
inline constexpr ImU32 kSurfaceAct = IM_COL32(255, 255, 255, 26);
inline constexpr ImU32 kLine       = IM_COL32(255, 255, 255, 20);
inline constexpr ImU32 kLineStrong = IM_COL32(255, 255, 255, 44);
inline constexpr ImU32 kText       = IM_COL32(238, 234, 226, 255);
inline constexpr ImU32 kText2      = IM_COL32(164, 159, 150, 255);
inline constexpr ImU32 kText3      = IM_COL32(112, 108, 102, 255);
inline constexpr ImU32 kBone       = IM_COL32(231, 220, 197, 255);
inline constexpr ImU32 kBoneSoft   = IM_COL32(231, 220, 197, 40);
inline constexpr ImU32 kInk        = IM_COL32(22, 21, 19, 255);
inline constexpr ImU32 kEmber      = IM_COL32(222, 154, 98, 255);
inline constexpr ImU32 kEmberSoft  = IM_COL32(222, 154, 98, 30);
inline constexpr ImU32 kShadow     = IM_COL32(0, 0, 0, 90);

inline ImU32 WithAlpha(ImU32 c, float a) noexcept {
    const float base = static_cast<float>((c >> IM_COL32_A_SHIFT) & 0xFFu);
    const auto na = static_cast<ImU32>(std::clamp(base * a, 0.0f, 255.0f));
    return (c & ~IM_COL32_A_MASK) | (na << IM_COL32_A_SHIFT);
}

inline ImU32 Mix(ImU32 a, ImU32 b, float t) noexcept {
    t = std::clamp(t, 0.0f, 1.0f);
    auto ch = [&](int sh) -> ImU32 {
        const float x = static_cast<float>((a >> sh) & 0xFFu);
        const float y = static_cast<float>((b >> sh) & 0xFFu);
        return static_cast<ImU32>(x + (y - x) * t + 0.5f) << sh;
    };
    return ch(IM_COL32_R_SHIFT) | ch(IM_COL32_G_SHIFT) | ch(IM_COL32_B_SHIFT) | ch(IM_COL32_A_SHIFT);
}

inline ImU32 FromRgb(const float rgb[3], float a = 1.0f) noexcept {
    return IM_COL32(static_cast<int>(std::clamp(rgb[0], 0.0f, 1.0f) * 255.0f),
                    static_cast<int>(std::clamp(rgb[1], 0.0f, 1.0f) * 255.0f),
                    static_cast<int>(std::clamp(rgb[2], 0.0f, 1.0f) * 255.0f),
                    static_cast<int>(std::clamp(a, 0.0f, 1.0f) * 255.0f));
}
} // namespace theme

// Style for the few stock ImGui widgets still used (input text, popups,
// colour picker, tooltips, scrollbars). Name kept for host compatibility.
inline void ApplyLuxuryAtelierStyle(ImGuiStyle& s, float uiScale = 1.0f) {
    const float k = std::clamp(uiScale, 0.75f, 2.50f);
    ImGui::StyleColorsDark(&s);
    s.WindowRounding    = std::round(14.0f * k);
    s.ChildRounding     = std::round(10.0f * k);
    s.FrameRounding     = std::round(8.0f * k);
    s.PopupRounding     = std::round(10.0f * k);
    s.ScrollbarRounding = std::round(6.0f * k);
    s.GrabRounding      = std::round(6.0f * k);
    s.TabRounding       = std::round(6.0f * k);
    s.WindowBorderSize  = 0.0f;
    s.ChildBorderSize   = 0.0f;
    s.PopupBorderSize   = 1.0f;
    s.FrameBorderSize   = 1.0f;
    s.ScrollbarSize     = std::round(12.0f * k);
    s.WindowPadding     = ImVec2(std::round(14.0f * k), std::round(12.0f * k));
    s.FramePadding      = ImVec2(std::round(10.0f * k), std::round(7.0f * k));
    s.ItemSpacing       = ImVec2(std::round(8.0f * k), std::round(8.0f * k));
    s.ItemInnerSpacing  = ImVec2(std::round(6.0f * k), std::round(4.0f * k));
    s.WindowMinSize     = ImVec2(8.0f, 8.0f);

    ImVec4* c = s.Colors;
    auto v = [](int r, int g, int b, float a) { return ImVec4(r / 255.0f, g / 255.0f, b / 255.0f, a); };
    c[ImGuiCol_WindowBg]             = v(16, 16, 18, 0.94f);
    c[ImGuiCol_ChildBg]              = v(0, 0, 0, 0.0f);
    c[ImGuiCol_PopupBg]              = v(22, 22, 25, 0.98f);
    c[ImGuiCol_Border]               = v(255, 255, 255, 0.08f);
    c[ImGuiCol_BorderShadow]         = v(0, 0, 0, 0.0f);
    c[ImGuiCol_Text]                 = v(238, 234, 226, 1.0f);
    c[ImGuiCol_TextDisabled]         = v(112, 108, 102, 1.0f);
    c[ImGuiCol_FrameBg]              = v(255, 255, 255, 0.04f);
    c[ImGuiCol_FrameBgHovered]       = v(255, 255, 255, 0.07f);
    c[ImGuiCol_FrameBgActive]        = v(255, 255, 255, 0.10f);
    c[ImGuiCol_Button]               = v(255, 255, 255, 0.06f);
    c[ImGuiCol_ButtonHovered]        = v(255, 255, 255, 0.10f);
    c[ImGuiCol_ButtonActive]         = v(255, 255, 255, 0.14f);
    c[ImGuiCol_Header]               = v(255, 255, 255, 0.06f);
    c[ImGuiCol_HeaderHovered]        = v(255, 255, 255, 0.10f);
    c[ImGuiCol_HeaderActive]         = v(255, 255, 255, 0.14f);
    c[ImGuiCol_CheckMark]            = v(231, 220, 197, 1.0f);
    c[ImGuiCol_SliderGrab]           = v(231, 220, 197, 0.9f);
    c[ImGuiCol_SliderGrabActive]     = v(245, 238, 222, 1.0f);
    c[ImGuiCol_ScrollbarBg]          = v(0, 0, 0, 0.0f);
    c[ImGuiCol_ScrollbarGrab]        = v(255, 255, 255, 0.12f);
    c[ImGuiCol_ScrollbarGrabHovered] = v(255, 255, 255, 0.22f);
    c[ImGuiCol_ScrollbarGrabActive]  = v(231, 220, 197, 0.45f);
    c[ImGuiCol_Separator]            = v(255, 255, 255, 0.08f);
    c[ImGuiCol_TextSelectedBg]       = v(231, 220, 197, 0.28f);
    c[ImGuiCol_NavHighlight]         = v(231, 220, 197, 0.60f);
    c[ImGuiCol_ModalWindowDimBg]     = v(0, 0, 0, 0.45f);
}

inline bool LoadLuxuryChineseFonts(
    ImGuiIO& io,
    LuxuryUiSession& sess,
    float initScale = 1.0f,
    const std::function<bool(const std::string&, std::vector<std::uint8_t>&)>& vfsReader = nullptr)
{
    // HARD GATE: bake scale <= 1.50x + TexDesiredWidth = 4096 + Oversample 1x1
    // keeps the D3D11 font atlas <= 4096x8192 at 1080p, 2K and 4K.
    const float bakeScale = std::clamp(initScale, 0.80f, 1.50f);
    sess.fontBakeScale = bakeScale;
    sess.uiScale = std::clamp(initScale, 0.80f, 2.25f);
    const float pxBody  = std::round(16.0f * bakeScale);
    const float pxTitle = std::round(21.0f * bakeScale);

    io.Fonts->TexDesiredWidth = 4096;

    static const ImWchar extraRanges[] = {
        0x0020, 0x00FF, // Basic Latin + Latin-1
        0x2000, 0x206F, // General Punctuation (— … •)
        0x2190, 0x21FF, // Arrows
        0x25A0, 0x27BF, // Geometric shapes
        0x3000, 0x303F, // CJK symbols & punctuation
        0xFF00, 0xFFEF, // Half/full width forms
        0,
    };

    sess.glyphRanges.clear();
    ImFontGlyphRangesBuilder builder;
    builder.AddRanges(io.Fonts->GetGlyphRangesChineseFull()); // NPC names must never become '?'
    builder.AddRanges(extraRanges);
    builder.BuildRanges(&sess.glyphRanges);

    sess.titleGlyphRanges.clear();
    ImFontGlyphRangesBuilder builderTitle;
    builderTitle.AddRanges(io.Fonts->GetGlyphRangesChineseSimplifiedCommon());
    builderTitle.AddRanges(extraRanges);
    builderTitle.AddText("MetaHead Studio METAHEAD STUDIO 头模毛发塑形妆容光影设置肤色彩妆眼睛热键语言高级关于修容高光自定义图层眼白鼻梁下睑鼻根纹饰不透明度清透浓密录制秒实时诊断快照@爱伦提卡制作自然微笑大笑严肃惊讶悲伤闭眼颜色光学虹膜琥珀翡翠冰川银紫罗兰绯红瞳");
    builderTitle.BuildRanges(&sess.titleGlyphRanges);

    std::vector<fs::path> fontDirs;
    wchar_t sysFontDir[MAX_PATH]{};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_FONTS, nullptr, SHGFP_TYPE_CURRENT, sysFontDir)) && sysFontDir[0] != L'\0') {
        fontDirs.emplace_back(sysFontDir);
    }
    fontDirs.emplace_back("C:\\Windows\\Fonts");
    fontDirs.emplace_back("/usr/share/fonts/opentype/noto");
    fontDirs.emplace_back("/usr/share/fonts/noto-cjk");

    static constexpr const char* kFontFiles[] = {
        "msyh.ttc", "msyh.ttf", "msyhbd.ttc", "Deng.ttf", "simhei.ttf",
        "simsun.ttc", "simkai.ttf", "NotoSansCJK-Regular.ttc", "wqy-microhei.ttc"
    };

    auto makeCfg = [](bool ownedByAtlas) {
        ImFontConfig cfg{};
        cfg.OversampleH = 1;
        cfg.OversampleV = 1;
        cfg.PixelSnapH = true;
        cfg.FontDataOwnedByAtlas = ownedByAtlas;
        return cfg;
    };

    for (const auto& dir : fontDirs) {
        for (const char* fn : kFontFiles) {
            std::error_code ec;
            const fs::path fp = dir / fn;
            if (!fs::exists(fp, ec)) continue;
            const std::string fpUtf8 = fp.string();
            ImFontConfig cfgBody = makeCfg(true);
            sess.fontBody = io.Fonts->AddFontFromFileTTF(fpUtf8.c_str(), pxBody, &cfgBody, sess.glyphRanges.Data);
            ImFontConfig cfgTitle = makeCfg(true);
            sess.fontTitle = io.Fonts->AddFontFromFileTTF(fpUtf8.c_str(), pxTitle, &cfgTitle, sess.titleGlyphRanges.Data);
            if (sess.fontBody != nullptr) {
                if (!sess.fontTitle) sess.fontTitle = sess.fontBody;
                return true;
            }
        }
    }

    if (vfsReader) {
        static constexpr const char* kVfsFonts[] = {
            "SKSE\\Plugins\\MetaHeadPacks\\font_cjk.ttf",
            "Interface\\Fonts\\msyh.ttf",
            "Interface\\Fonts\\NotoSansSC-Regular.otf"
        };
        for (const char* vp : kVfsFonts) {
            if (vfsReader(vp, sess.vfsFontBytes) && sess.vfsFontBytes.size() > 4096u) {
                ImFontConfig cfgBody = makeCfg(false);
                sess.fontBody = io.Fonts->AddFontFromMemoryTTF(
                    sess.vfsFontBytes.data(), static_cast<int>(sess.vfsFontBytes.size()), pxBody, &cfgBody, sess.glyphRanges.Data);
                ImFontConfig cfgTitle = makeCfg(false);
                sess.fontTitle = io.Fonts->AddFontFromMemoryTTF(
                    sess.vfsFontBytes.data(), static_cast<int>(sess.vfsFontBytes.size()), pxTitle, &cfgTitle, sess.titleGlyphRanges.Data);
                if (sess.fontBody != nullptr) {
                    if (!sess.fontTitle) sess.fontTitle = sess.fontBody;
                    return true;
                }
            }
        }
    }

    sess.chineseFontAvailable = false;
    sess.langEn = true;
    sess.fontBody = io.Fonts->AddFontDefault();
    sess.fontTitle = sess.fontBody;
    return false;
}

// ----------------------------------------------------------------------------
// Low-level helpers
// ----------------------------------------------------------------------------
namespace detail {

inline const char* L(bool en, const char* zh, const char* enText) noexcept {
    return en ? enText : zh;
}

// Exponential smoothing stored in the current window's ImGuiStorage.
inline float Anim(ImGuiID id, float target, float speed = 18.0f) {
    ImGuiStorage* st = ImGui::GetStateStorage();
    float* v = st->GetFloatRef(id, target);
    const float dt = std::clamp(ImGui::GetIO().DeltaTime, 0.0f, 0.1f);
    *v += (target - *v) * (1.0f - std::exp(-speed * dt));
    if (std::abs(target - *v) < 1e-3f) *v = target;
    return *v;
}

inline float BodyPx() { return ImGui::GetFontSize(); }

inline ImVec2 TextSize(const char* t, float px, ImFont* f = nullptr, const char* end = nullptr) {
    f = f ? f : ImGui::GetFont();
    return f->CalcTextSizeA(px, FLT_MAX, 0.0f, t, end);
}

inline void Text(ImDrawList* dl, ImVec2 p, ImU32 col, const char* t, float px, ImFont* f = nullptr, const char* end = nullptr) {
    dl->AddText(f ? f : ImGui::GetFont(), px, ImVec2(std::round(p.x), std::round(p.y)), col, t, end);
}

inline std::string Ellipsize(const std::string& s, float maxW, float px, ImFont* f = nullptr) {
    f = f ? f : ImGui::GetFont();
    if (f->CalcTextSizeA(px, FLT_MAX, 0.0f, s.c_str()).x <= maxW) return s;
    static const char* kEll = "\xE2\x80\xA6"; // …
    const float ellW = f->CalcTextSizeA(px, FLT_MAX, 0.0f, kEll).x;
    const char* b = s.c_str();
    const char* e = b + s.size();
    const char* p = b;
    float w = 0.0f;
    while (p < e) {
        unsigned int c = 0;
        const int n = ImTextCharFromUtf8(&c, p, e);
        if (n <= 0) break;
        const float cw = f->CalcTextSizeA(px, FLT_MAX, 0.0f, p, p + n).x;
        if (w + cw + ellW > maxW) break;
        w += cw;
        p += n;
    }
    return std::string(b, p) + kEll;
}

inline bool FontCovers(ImFont* f, const char* t) {
    if (!f || !t) return false;
    const char* e = t + std::strlen(t);
    while (t < e && *t) {
        unsigned int c = 0;
        const int n = ImTextCharFromUtf8(&c, t, e);
        if (n <= 0) break;
        if (c >= 0x80u && f->FindGlyphNoFallback(static_cast<ImWchar>(c)) == nullptr) return false;
        t += n;
    }
    return true;
}

inline bool MatchSubCI(std::string_view hay, std::string_view needle) noexcept {
    if (needle.empty()) return true;
    if (hay.size() < needle.size()) return false;
    for (std::size_t i = 0; i + needle.size() <= hay.size(); ++i) {
        bool ok = true;
        for (std::size_t j = 0; j < needle.size(); ++j) {
            if (std::tolower(static_cast<unsigned char>(hay[i + j])) !=
                std::tolower(static_cast<unsigned char>(needle[j])))
            {
                ok = false;
                break;
            }
        }
        if (ok) return true;
    }
    return false;
}

inline void RecordItemRect(UiHitRect& r) {
    r.min = ImGui::GetItemRectMin();
    r.max = ImGui::GetItemRectMax();
    r.valid = true;
}

// Render-thread-only pointer to the hooks & session currently being drawn.
inline UiTestHooks*& ActiveHooks() noexcept {
    static UiTestHooks* s_hooks = nullptr;
    return s_hooks;
}

inline LuxuryUiSession*& ActiveSession() noexcept {
    static LuxuryUiSession* s_sess = nullptr;
    return s_sess;
}

// Register the last submitted item under `id` (cheap; a few hundred entries per frame at most).
inline void HookItem(const char* id) {
    UiTestHooks* h = ActiveHooks();
    if (!h || !id) return;
    UiHitRect r;
    RecordItemRect(r);
    h->named.emplace_back(id, r);
}

// Rounded card whose background is drawn AFTER its content is measured
// (2-channel split), so it always wraps the exact content height.
class CardScope {
public:
    void Begin(float s, ImU32 bg = theme::kSurface, ImU32 border = theme::kLine, ImU32 accentBar = 0, float padX = 14.0f, float padY = 12.0f) {
        s_ = s;
        bg_ = bg;
        border_ = border;
        accent_ = accentBar;
        padX_ = std::round(padX * s);
        padY_ = std::round(padY * s);
        dl_ = ImGui::GetWindowDrawList();
        win_ = ImGui::GetCurrentWindow();
        p0_ = ImGui::GetCursorScreenPos();
        w_ = std::max(40.0f * s, ImGui::GetContentRegionAvail().x);
        savedWorkMaxX_ = win_->WorkRect.Max.x;
        savedContMaxX_ = win_->ContentRegionRect.Max.x;
        dl_->ChannelsSplit(2);
        dl_->ChannelsSetCurrent(1);
        ImGui::SetCursorScreenPos(ImVec2(p0_.x + padX_, p0_.y + padY_));
        ImGui::Indent(padX_);
        win_->WorkRect.Max.x = p0_.x + w_ - padX_;
        win_->ContentRegionRect.Max.x = p0_.x + w_ - padX_;
        ImGui::PushTextWrapPos(p0_.x + w_ - padX_);
        ImGui::BeginGroup();
    }

    void End(float gapAfter = 10.0f) {
        ImGui::EndGroup();
        const float maxY = win_->DC.CursorMaxPos.y;
        ImGui::PopTextWrapPos();
        win_->WorkRect.Max.x = savedWorkMaxX_;
        win_->ContentRegionRect.Max.x = savedContMaxX_;
        ImGui::Unindent(padX_);
        const float botY = std::max(p0_.y + padY_ * 2.0f, maxY + padY_);
        dl_->ChannelsSetCurrent(0);
        const ImVec2 p1(p0_.x + w_, botY);
        const float r = 10.0f * s_;
        dl_->AddRectFilled(p0_, p1, bg_, r);
        if (border_) dl_->AddRect(p0_, p1, border_, r, 0, 1.0f);
        if (accent_) {
            dl_->AddRectFilled(ImVec2(p0_.x, p0_.y + r * 0.6f), ImVec2(p0_.x + 2.0f * s_, p1.y - r * 0.6f), accent_, 1.0f * s_);
        }
        dl_->ChannelsMerge();
        ImGui::SetCursorScreenPos(ImVec2(p0_.x, botY + std::round(gapAfter * s_)));
        ImGui::Dummy(ImVec2(w_, 0.0f));
    }

private:
    float        s_ = 1.0f;
    float        padX_ = 14.0f;
    float        padY_ = 12.0f;
    float        w_ = 100.0f;
    float        savedWorkMaxX_ = 0.0f;
    float        savedContMaxX_ = 0.0f;
    ImVec2       p0_{};
    ImU32        bg_ = 0;
    ImU32        border_ = 0;
    ImU32        accent_ = 0;
    ImDrawList*  dl_ = nullptr;
    ImGuiWindow* win_ = nullptr;
};

} // namespace detail

// ----------------------------------------------------------------------------
// Vector icons (no icon font dependency)
// ----------------------------------------------------------------------------
enum class Icon {
    Undo, Redo, Close, Reset, Check, ChevronDown, Search,
    Head, Hair, Sculpt, Makeup, Light, Gear, Person, Plus
};

inline void DrawIcon(ImDrawList* dl, Icon ic, ImVec2 c, float r, ImU32 col, float s) {
    const float th = std::max(1.2f, 1.45f * s);
    switch (ic) {
        case Icon::Undo:
        case Icon::Redo: {
            const float dir = (ic == Icon::Undo) ? 1.0f : -1.0f;
            dl->PathClear();
            if (ic == Icon::Undo) dl->PathArcTo(ImVec2(c.x + r * 0.10f, c.y + r * 0.18f), r * 0.72f, IM_PI * 1.05f, IM_PI * 2.15f, 18);
            else                  dl->PathArcTo(ImVec2(c.x - r * 0.10f, c.y + r * 0.18f), r * 0.72f, IM_PI * 0.85f, IM_PI * 1.95f, 18);
            dl->PathStroke(col, 0, th);
            const ImVec2 tip(c.x - dir * r * 0.62f, c.y + r * 0.10f);
            dl->AddTriangleFilled(ImVec2(tip.x - dir * r * 0.05f, tip.y - r * 0.48f),
                                  ImVec2(tip.x - dir * r * 0.05f, tip.y + r * 0.20f),
                                  ImVec2(tip.x - dir * r * 0.52f, tip.y - r * 0.10f), col);
            break;
        }
        case Icon::Close:
            dl->AddLine(ImVec2(c.x - r * 0.55f, c.y - r * 0.55f), ImVec2(c.x + r * 0.55f, c.y + r * 0.55f), col, th);
            dl->AddLine(ImVec2(c.x + r * 0.55f, c.y - r * 0.55f), ImVec2(c.x - r * 0.55f, c.y + r * 0.55f), col, th);
            break;
        case Icon::Reset: {
            dl->PathClear();
            dl->PathArcTo(c, r * 0.68f, -IM_PI * 0.70f, IM_PI * 0.95f, 20);
            dl->PathStroke(col, 0, th);
            const ImVec2 tip(c.x + std::cos(-IM_PI * 0.70f) * r * 0.68f, c.y + std::sin(-IM_PI * 0.70f) * r * 0.68f);
            dl->AddTriangleFilled(ImVec2(tip.x - r * 0.40f, tip.y - r * 0.05f), ImVec2(tip.x + r * 0.20f, tip.y - r * 0.38f),
                                  ImVec2(tip.x + r * 0.12f, tip.y + r * 0.28f), col);
            break;
        }
        case Icon::Check: {
            const ImVec2 pts[3] = { ImVec2(c.x - r * 0.55f, c.y + r * 0.02f), ImVec2(c.x - r * 0.15f, c.y + r * 0.42f), ImVec2(c.x + r * 0.60f, c.y - r * 0.40f) };
            dl->AddPolyline(pts, 3, col, ImDrawFlags_None, th * 1.2f);
            break;
        }
        case Icon::ChevronDown: {
            const ImVec2 pts[3] = { ImVec2(c.x - r * 0.45f, c.y - r * 0.18f), ImVec2(c.x, c.y + r * 0.26f), ImVec2(c.x + r * 0.45f, c.y - r * 0.18f) };
            dl->AddPolyline(pts, 3, col, ImDrawFlags_None, th);
            break;
        }
        case Icon::Search:
            dl->AddCircle(ImVec2(c.x - r * 0.15f, c.y - r * 0.15f), r * 0.45f, col, 18, th);
            dl->AddLine(ImVec2(c.x + r * 0.18f, c.y + r * 0.18f), ImVec2(c.x + r * 0.62f, c.y + r * 0.62f), col, th * 1.2f);
            break;
        case Icon::Head:
        case Icon::Person:
            dl->AddCircle(ImVec2(c.x, c.y - r * 0.30f), r * 0.36f, col, 24, th);
            dl->PathClear();
            dl->PathArcTo(ImVec2(c.x, c.y + r * 0.95f), r * 0.78f, IM_PI * 1.12f, IM_PI * 1.88f, 20);
            dl->PathStroke(col, 0, th);
            break;
        case Icon::Hair:
            for (int i = -1; i <= 1; ++i) {
                const float x = c.x + static_cast<float>(i) * r * 0.42f;
                dl->AddBezierCubic(ImVec2(x - r * 0.10f, c.y - r * 0.70f), ImVec2(x + r * 0.32f, c.y - r * 0.25f),
                                   ImVec2(x - r * 0.32f, c.y + r * 0.25f), ImVec2(x + r * 0.10f, c.y + r * 0.70f), col, th, 16);
            }
            break;
        case Icon::Sculpt:
            dl->PathClear();
            dl->PathArcTo(ImVec2(c.x, c.y - r * 0.10f), r * 0.55f, IM_PI * 1.0f, IM_PI * 2.0f, 16);
            dl->PathLineTo(ImVec2(c.x + r * 0.42f, c.y + r * 0.35f));
            dl->PathLineTo(ImVec2(c.x, c.y + r * 0.72f));
            dl->PathLineTo(ImVec2(c.x - r * 0.42f, c.y + r * 0.35f));
            dl->PathStroke(col, ImDrawFlags_Closed, th);
            dl->AddLine(ImVec2(c.x - r * 0.24f, c.y - r * 0.05f), ImVec2(c.x - r * 0.08f, c.y - r * 0.05f), col, th);
            dl->AddLine(ImVec2(c.x + r * 0.08f, c.y - r * 0.05f), ImVec2(c.x + r * 0.24f, c.y - r * 0.05f), col, th);
            break;
        case Icon::Makeup:
            dl->PathClear();
            dl->PathLineTo(ImVec2(c.x, c.y - r * 0.75f));
            dl->PathBezierCubicCurveTo(ImVec2(c.x + r * 0.30f, c.y - r * 0.30f), ImVec2(c.x + r * 0.62f, c.y + r * 0.05f), ImVec2(c.x + r * 0.55f, c.y + r * 0.35f), 12);
            dl->PathArcTo(ImVec2(c.x, c.y + r * 0.30f), r * 0.55f, 0.05f, IM_PI - 0.05f, 14);
            dl->PathBezierCubicCurveTo(ImVec2(c.x - r * 0.62f, c.y + r * 0.05f), ImVec2(c.x - r * 0.30f, c.y - r * 0.30f), ImVec2(c.x, c.y - r * 0.75f), 12);
            dl->PathStroke(col, 0, th);
            break;
        case Icon::Light:
            dl->AddCircle(c, r * 0.32f, col, 20, th);
            for (int i = 0; i < 8; ++i) {
                const float a = static_cast<float>(i) * IM_PI * 0.25f;
                dl->AddLine(ImVec2(c.x + std::cos(a) * r * 0.52f, c.y + std::sin(a) * r * 0.52f),
                            ImVec2(c.x + std::cos(a) * r * 0.74f, c.y + std::sin(a) * r * 0.74f), col, th);
            }
            break;
        case Icon::Gear:
            dl->AddCircle(c, r * 0.46f, col, 24, th);
            dl->AddCircle(c, r * 0.18f, col, 16, th);
            for (int i = 0; i < 8; ++i) {
                const float a = static_cast<float>(i) * IM_PI * 0.25f + IM_PI / 8.0f;
                dl->AddLine(ImVec2(c.x + std::cos(a) * r * 0.46f, c.y + std::sin(a) * r * 0.46f),
                            ImVec2(c.x + std::cos(a) * r * 0.70f, c.y + std::sin(a) * r * 0.70f), col, th * 1.6f);
            }
            break;
        case Icon::Plus:
            dl->AddLine(ImVec2(c.x - r * 0.5f, c.y), ImVec2(c.x + r * 0.5f, c.y), col, th);
            dl->AddLine(ImVec2(c.x, c.y - r * 0.5f), ImVec2(c.x, c.y + r * 0.5f), col, th);
            break;
    }
}

// ----------------------------------------------------------------------------
// Widgets
// ----------------------------------------------------------------------------
enum class BtnKind { Primary, Secondary, Ghost };

inline bool Button(float s, const char* id, const char* label, BtnKind kind, ImVec2 size = ImVec2(0, 0), bool disabled = false) {
    ImGui::PushID(id);
    const float px = detail::BodyPx();
    const ImVec2 ts = detail::TextSize(label, px);
    if (size.x <= 0.0f) size.x = std::round(ts.x + 30.0f * s);
    if (size.y <= 0.0f) size.y = std::round(32.0f * s);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 p1(p0.x + size.x, p0.y + size.y);
    bool clicked = ImGui::InvisibleButton("##btn", size);
    detail::HookItem(id);
    const bool hov = !disabled && ImGui::IsItemHovered();
    const bool held = !disabled && ImGui::IsItemActive();
    if (disabled) clicked = false;
    const float h = detail::Anim(ImGui::GetID("##h"), hov ? 1.0f : 0.0f);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float r = 8.0f * s;
    ImU32 bg = 0, bd = 0, tx = theme::kText;
    switch (kind) {
        case BtnKind::Primary:
            bg = theme::Mix(theme::kBone, IM_COL32(250, 245, 234, 255), h * 0.6f);
            if (held) bg = theme::Mix(bg, IM_COL32(200, 188, 164, 255), 0.5f);
            tx = theme::kInk;
            break;
        case BtnKind::Secondary:
            bg = theme::Mix(theme::kSurfaceHi, theme::kSurfaceAct, h);
            bd = theme::kLine;
            tx = theme::kText;
            break;
        case BtnKind::Ghost:
            bg = theme::WithAlpha(theme::kSurfaceHi, h);
            tx = theme::Mix(theme::kText2, theme::kText, h);
            break;
    }
    if (disabled) {
        bg = theme::WithAlpha(bg, 0.35f);
        tx = theme::kText3;
    }
    if (bg) dl->AddRectFilled(p0, p1, bg, r);
    if (bd) dl->AddRect(p0, p1, bd, r, 0, 1.0f);
    detail::Text(dl, ImVec2(p0.x + (size.x - ts.x) * 0.5f, p0.y + (size.y - ts.y) * 0.5f), tx, label, px);
    ImGui::PopID();
    return clicked;
}

inline bool IconButton(float s, const char* id, Icon ic, const char* tooltip, bool disabled = false, float size = 0.0f, bool active = false) {
    ImGui::PushID(id);
    if (size <= 0.0f) size = std::round(32.0f * s);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    bool clicked = ImGui::InvisibleButton("##ib", ImVec2(size, size));
    detail::HookItem(id);
    const bool hov = !disabled && ImGui::IsItemHovered();
    if (disabled) clicked = false;
    const float h = detail::Anim(ImGui::GetID("##h"), (hov || active) ? 1.0f : 0.0f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p0, ImVec2(p0.x + size, p0.y + size), theme::WithAlpha(theme::kSurfaceHi, h), 8.0f * s);
    const ImU32 col = disabled ? theme::kText3 : theme::Mix(theme::kText2, theme::kText, h);
    DrawIcon(dl, ic, ImVec2(p0.x + size * 0.5f, p0.y + size * 0.5f), size * 0.30f, col, s);
    if (hov && tooltip && tooltip[0]) ImGui::SetItemTooltip("%s", tooltip);
    ImGui::PopID();
    return clicked;
}

inline float ChipWidth(float s, const char* label) {
    return std::round(detail::TextSize(label, detail::BodyPx() * 0.92f).x + 26.0f * s);
}

inline bool Chip(float s, const char* id, const char* label, bool active, float h = 0.0f, bool disabled = false, float w = 0.0f) {
    ImGui::PushID(id);
    const float px = detail::BodyPx() * 0.92f;
    const ImVec2 ts = detail::TextSize(label, px);
    if (h <= 0.0f) h = std::round(28.0f * s);
    if (w <= 0.0f) w = std::round(ts.x + 26.0f * s);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 p1(p0.x + w, p0.y + h);
    bool clicked = ImGui::InvisibleButton("##chip", ImVec2(w, h));
    detail::HookItem(id);
    const bool hov = !disabled && ImGui::IsItemHovered();
    if (disabled) clicked = false;
    const float a = detail::Anim(ImGui::GetID("##a"), active ? 1.0f : 0.0f);
    const float hv = detail::Anim(ImGui::GetID("##h"), hov ? 1.0f : 0.0f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float r = h * 0.5f;
    const ImU32 idleBg = theme::WithAlpha(theme::kSurfaceHi, 0.4f + 0.6f * hv);
    dl->AddRectFilled(p0, p1, theme::Mix(idleBg, theme::kBone, a), r);
    if (a < 0.99f) dl->AddRect(p0, p1, theme::WithAlpha(theme::kLine, 1.0f - a), r, 0, 1.0f);
    ImU32 tx = theme::Mix(theme::Mix(theme::kText2, theme::kText, hv), theme::kInk, a);
    if (disabled) tx = theme::kText3;
    detail::Text(dl, ImVec2(p0.x + (w - ts.x) * 0.5f, p0.y + (h - ts.y) * 0.5f), tx, label, px);
    ImGui::PopID();
    return clicked;
}

// Segmented control. `width <= 0` -> segments fit their text.
inline int Segmented(float s, const char* id, const char* const* labels, int n, int cur, float width = -1.0f,
                     float height = 0.0f, UiHitRect* outRects = nullptr)
{
    ImGui::PushID(id);
    const float px = detail::BodyPx() * 0.94f;
    if (height <= 0.0f) height = std::round(32.0f * s);
    const float pad = std::round(3.0f * s);
    std::vector<float> segW(static_cast<std::size_t>(n), 0.0f);
    float total = 0.0f;
    if (width > 0.0f) {
        for (int i = 0; i < n; ++i) segW[i] = (width - pad * 2.0f) / static_cast<float>(n);
        total = width;
    } else {
        for (int i = 0; i < n; ++i) {
            segW[i] = std::round(detail::TextSize(labels[i], px).x + 26.0f * s);
            total += segW[i];
        }
        total += pad * 2.0f;
    }
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p0, ImVec2(p0.x + total, p0.y + height), theme::kSurface, 9.0f * s);
    dl->AddRect(p0, ImVec2(p0.x + total, p0.y + height), theme::kLine, 9.0f * s, 0, 1.0f);

    // Animated selection pill
    float selX = p0.x + pad, selW = 0.0f;
    {
        float x = p0.x + pad;
        for (int i = 0; i < n; ++i) {
            if (i == cur) { selX = x; selW = segW[i]; }
            x += segW[i];
        }
    }
    if (cur >= 0 && cur < n) {
        const float ax = detail::Anim(ImGui::GetID("##selx"), selX - p0.x, 22.0f) + p0.x;
        const float aw = detail::Anim(ImGui::GetID("##selw"), selW, 22.0f);
        dl->AddRectFilled(ImVec2(ax, p0.y + pad), ImVec2(ax + aw, p0.y + height - pad), theme::kBone, 7.0f * s);
    }

    int clicked = -1;
    float x = p0.x + pad;
    for (int i = 0; i < n; ++i) {
        ImGui::SetCursorScreenPos(ImVec2(x, p0.y));
        ImGui::PushID(i);
        if (ImGui::InvisibleButton("##seg", ImVec2(segW[i], height))) clicked = i;
        const bool hov = ImGui::IsItemHovered();
        if (outRects) detail::RecordItemRect(outRects[i]);
        if (detail::ActiveHooks()) {
            const std::string segId = std::string(id) + "#" + std::to_string(i);
            detail::HookItem(segId.c_str());
        }
        ImGui::PopID();
        const ImVec2 ts = detail::TextSize(labels[i], px);
        const ImU32 tx = (i == cur) ? theme::kInk : (hov ? theme::kText : theme::kText2);
        detail::Text(dl, ImVec2(x + (segW[i] - ts.x) * 0.5f, p0.y + (height - ts.y) * 0.5f), tx, labels[i], px);
        x += segW[i];
    }
    ImGui::SetCursorScreenPos(ImVec2(p0.x, p0.y + height));
    ImGui::Dummy(ImVec2(total, 0.0f));
    ImGui::PopID();
    return clicked;
}

inline float SegmentedFitWidth(float s, const char* const* labels, int n) {
    const float px = detail::BodyPx() * 0.94f;
    float total = std::round(3.0f * s) * 2.0f;
    for (int i = 0; i < n; ++i) total += std::round(detail::TextSize(labels[i], px).x + 26.0f * s);
    return total;
}

// Section heading: title + optional caption + hairline + optional action.
inline bool SectionTitle(float s, const char* title, const char* sub = nullptr, const char* action = nullptr, bool topGap = true) {
    if (topGap) ImGui::Dummy(ImVec2(0.0f, std::round(14.0f * s)));
    ImGui::PushID(title);
    const float px = detail::BodyPx();
    const float cpx = px * 0.82f;
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const float W = ImGui::GetContentRegionAvail().x;
    const float rowH = std::round(26.0f * s);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 ts = detail::TextSize(title, px);
    detail::Text(dl, ImVec2(p0.x, p0.y + (rowH - ts.y) * 0.5f), theme::kText, title, px);
    float x = p0.x + ts.x + 10.0f * s;
    if (sub && sub[0]) {
        const ImVec2 ss = detail::TextSize(sub, cpx);
        detail::Text(dl, ImVec2(x, p0.y + (rowH - ss.y) * 0.5f + 1.0f * s), theme::kText3, sub, cpx);
        x += ss.x + 10.0f * s;
    }
    bool clicked = false;
    float lineEnd = p0.x + W;
    if (action && action[0]) {
        const ImVec2 as = detail::TextSize(action, cpx);
        const float aw = as.x + 16.0f * s;
        ImGui::SetCursorScreenPos(ImVec2(p0.x + W - aw, p0.y));
        clicked = ImGui::InvisibleButton("##act", ImVec2(aw, rowH));
        if (detail::ActiveHooks()) {
            const std::string actId = std::string(title) + "#act";
            detail::HookItem(actId.c_str());
        }
        const bool hov = ImGui::IsItemHovered();
        if (hov) dl->AddRectFilled(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), theme::kSurfaceHi, 6.0f * s);
        detail::Text(dl, ImVec2(p0.x + W - aw + 8.0f * s, p0.y + (rowH - as.y) * 0.5f), hov ? theme::kBone : theme::kText2, action, cpx);
        lineEnd = p0.x + W - aw - 8.0f * s;
    }
    if (lineEnd > x + 8.0f * s) {
        dl->AddLine(ImVec2(x, p0.y + rowH * 0.5f + 1.0f), ImVec2(lineEnd, p0.y + rowH * 0.5f + 1.0f), theme::kLine, 1.0f);
    }
    ImGui::SetCursorScreenPos(ImVec2(p0.x, p0.y + rowH + std::round(6.0f * s)));
    ImGui::Dummy(ImVec2(W, 0.0f));
    ImGui::PopID();
    return clicked;
}

inline void Caption(const char* text, ImU32 col = theme::kText3, float scale = 0.86f) {
    ImGui::SetWindowFontScale(scale);
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(col));
    ImGui::TextWrapped("%s", text);
    ImGui::PopStyleColor();
    ImGui::SetWindowFontScale(1.0f);
}

inline void Gap(float s, float h) { ImGui::Dummy(ImVec2(0.0f, std::round(h * s))); }

// Tinted callout card with optional action button.
inline bool Callout(float s, const char* id, const char* title, const char* body, ImU32 accent, const char* action = nullptr) {
    ImGui::PushID(id);
    detail::CardScope card;
    card.Begin(s, theme::WithAlpha(accent, 0.10f), theme::WithAlpha(accent, 0.30f), accent, 16.0f, 12.0f);
    if (title && title[0]) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(theme::kText));
        ImGui::TextWrapped("%s", title);
        ImGui::PopStyleColor();
    }
    if (body && body[0]) Caption(body, theme::kText2, 0.88f);
    bool clicked = false;
    if (action && action[0]) {
        Gap(s, 4.0f);
        clicked = Button(s, "##callAct", action, BtnKind::Secondary, ImVec2(0, std::round(30.0f * s)));
    }
    card.End(12.0f);
    ImGui::PopID();
    return clicked;
}

struct SliderSpec {
    const char* id;
    const char* label;
    const char* poleNeg;
    const char* polePos;
    float       vMin;
    float       vMax;
    float       def;
    const char* fmt;
    const char* help;
};

// Compact one-row slider: [● label .......|====o--------| value]
inline bool SliderRow(
    float s,
    const SliderSpec& sp,
    float* v,
    const std::function<void()>& onBeginEdit,
    const std::function<void()>& onCommit,
    const std::function<void()>& onReset,
    const std::function<void(bool)>& setDrag,
    bool en)
{
    ImGui::PushID(sp.id);
    const float px = detail::BodyPx();
    const float cpx = px * 0.78f;
    const float W = std::max(160.0f * s, ImGui::GetContentRegionAvail().x);
    const float rowH = std::round(36.0f * s);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const float range = std::max(1e-5f, sp.vMax - sp.vMin);
    const bool modified = std::abs(*v - sp.def) > range * 0.0015f;

    // Fixed label column so tracks line up across every row (incl. rows with a trailing colour dot)
    const float labelW = std::min(std::round(128.0f * s), std::round(W * 0.42f));
    const float valueW = std::round(52.0f * s);
    const float tx0 = p0.x + labelW + 12.0f * s;
    const float tx1 = p0.x + W - valueW - 10.0f * s;
    const float cy = p0.y + rowH * 0.5f;

    // Label hit area (tooltip + double click reset)
    ImGui::SetCursorScreenPos(p0);
    ImGui::InvisibleButton("##lbl", ImVec2(labelW, rowH));
    const bool lblHov = ImGui::IsItemHovered();
    bool changed = false;
    if (lblHov && (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) || ImGui::IsMouseClicked(ImGuiMouseButton_Right)) && modified) {
        if (onReset) onReset();
        *v = sp.def;
        changed = true;
    }

    // Track hit area
    ImGui::SetCursorScreenPos(ImVec2(tx0 - 8.0f * s, p0.y));
    ImGui::InvisibleButton("##trk", ImVec2((tx1 - tx0) + 16.0f * s, rowH));
    detail::HookItem(sp.id);
    const bool hov = ImGui::IsItemHovered();
    const bool act = ImGui::IsItemActive();
    if (ImGui::IsItemActivated()) {
        if (onBeginEdit) onBeginEdit();
        if (setDrag) setDrag(true);
    }
    if (hov && (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) || ImGui::IsMouseClicked(ImGuiMouseButton_Right))) {
        if (onReset) onReset();
        *v = sp.def;
        changed = true;
    } else if (act && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        const float t = std::clamp((ImGui::GetIO().MousePos.x - tx0) / std::max(1.0f, tx1 - tx0), 0.0f, 1.0f);
        float nv = sp.vMin + t * range;
        if (std::abs(nv - sp.def) < range * 0.010f) nv = sp.def; // gentle detent at default
        if (std::abs(nv - *v) > 1e-5f) {
            *v = nv;
            changed = true;
        }
    } else if (hov || lblHov) {
        if (LuxuryUiSession* curSess = detail::ActiveSession()) {
            const int arrows = int(ImGui::IsKeyPressed(ImGuiKey_RightArrow)) - int(ImGui::IsKeyPressed(ImGuiKey_LeftArrow));
            if (curSess->pendingPadStepDelta != 0 || arrows != 0) {
                const int steps = arrows ? arrows : curSess->pendingPadStepDelta;
                const float increment = arrows ? (ImGui::GetIO().KeyShift ? .0025f : .01f) : .025f;
                float nv = std::clamp(*v + static_cast<float>(steps) * range * increment, sp.vMin, sp.vMax);
                if (!arrows && std::abs(nv - sp.def) < range * 0.008f) nv = sp.def;
                curSess->pendingPadStepDelta = 0;
                if (std::abs(nv - *v) > 1e-5f) {
                    if (onReset) onReset();
                    *v = nv;
                    changed = true;
                }
            } else if (curSess->pendingPadResetHovered || ImGui::IsKeyPressed(ImGuiKey_Home,false)) {
                curSess->pendingPadResetHovered = false;
                if (modified) {
                    if (onReset) onReset();
                    *v = sp.def;
                    changed = true;
                }
            }
        }
    }
    if (ImGui::IsItemDeactivated()) {
        if (onCommit) onCommit();
        if (setDrag) setDrag(false);
    }

    const float hv = detail::Anim(ImGui::GetID("##hv"), (hov || act) ? 1.0f : 0.0f);
    ImDrawList* dl = ImGui::GetWindowDrawList();

    // Modified marker in the left gutter
    if (modified) dl->AddCircleFilled(ImVec2(p0.x - 9.0f * s, cy), 2.6f * s, theme::kEmber, 12);

    // Label (ellipsized)
    const std::string lbl = detail::Ellipsize(sp.label, labelW - 4.0f * s, px);
    const ImVec2 ls = detail::TextSize(lbl.c_str(), px);
    detail::Text(dl, ImVec2(p0.x, cy - ls.y * 0.5f), (modified || lblHov) ? theme::kText : theme::kText2, lbl.c_str(), px);

    // Track
    const float norm = std::clamp((*v - sp.vMin) / range, 0.0f, 1.0f);
    const float normDef = std::clamp((sp.def - sp.vMin) / range, 0.0f, 1.0f);
    const float xc = tx0 + norm * (tx1 - tx0);
    const float xd = tx0 + normDef * (tx1 - tx0);
    const float th = std::max(1.0f, 1.1f * s);
    dl->AddRectFilled(ImVec2(tx0, cy - th), ImVec2(tx1, cy + th), theme::Mix(IM_COL32(255, 255, 255, 30), IM_COL32(255, 255, 255, 48), hv), th);
    dl->AddLine(ImVec2(xd, cy - 5.0f * s), ImVec2(xd, cy + 5.0f * s), IM_COL32(255, 255, 255, 70), 1.0f);
    if (std::abs(xc - xd) > 0.5f) {
        dl->AddRectFilled(ImVec2(std::min(xc, xd), cy - th), ImVec2(std::max(xc, xd), cy + th),
                          theme::WithAlpha(theme::kBone, act ? 1.0f : 0.82f), th);
    }
    const float kr = (5.0f + 1.8f * hv) * s;
    if (act) dl->AddCircleFilled(ImVec2(xc, cy), kr + 5.0f * s, theme::kBoneSoft, 24);
    dl->AddCircleFilled(ImVec2(xc + 0.5f * s, cy + 1.0f * s), kr, theme::kShadow, 20);
    dl->AddCircleFilled(ImVec2(xc, cy), kr, modified ? theme::kBone : theme::kText, 20);

    // Poles fade in while hovering
    if (hv > 0.02f && sp.poleNeg && sp.polePos && sp.poleNeg[0] && sp.polePos[0]) {
        const ImU32 pc = theme::WithAlpha(theme::kText3, hv);
        detail::Text(dl, ImVec2(tx0, cy + 5.0f * s), pc, sp.poleNeg, cpx);
        const ImVec2 ps = detail::TextSize(sp.polePos, cpx);
        detail::Text(dl, ImVec2(tx1 - ps.x, cy + 5.0f * s), pc, sp.polePos, cpx);
    }

    // Value
    char vb[32]{};
    std::snprintf(vb, sizeof(vb), sp.fmt ? sp.fmt : "%+.2f", *v);
    const ImVec2 vs = detail::TextSize(vb, px * 0.92f);
    detail::Text(dl, ImVec2(p0.x + W - vs.x, cy - vs.y * 0.5f), modified ? theme::kEmber : theme::kText3, vb, px * 0.92f);

    if (lblHov) {
        ImGui::BeginTooltip();
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 18.0f);
        ImGui::TextUnformatted(sp.label);
        if (sp.help && sp.help[0]) ImGui::TextDisabled("%s", sp.help);
        if (sp.poleNeg && sp.polePos) ImGui::TextDisabled("%s  \xE2\x86\x90  \xE2\x86\x92  %s", sp.poleNeg, sp.polePos);
        ImGui::TextDisabled("%s", detail::L(en, "悬停时左右键微调，Shift 更细，Home 或右键复位", "Hover and use arrows to adjust, Shift for precision, Home or right-click to reset"));
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }

    ImGui::SetCursorScreenPos(ImVec2(p0.x, p0.y + rowH));
    ImGui::Dummy(ImVec2(W, 0.0f));
    ImGui::PopID();
    return changed;
}

inline bool ToggleRow(float s, const char* id, const char* label, const char* hint, bool* v) {
    ImGui::PushID(id);
    const float px = detail::BodyPx();
    const float W = std::max(120.0f * s, ImGui::GetContentRegionAvail().x);
    const bool hasHint = hint && hint[0];
    const float swW = std::round(38.0f * s), swH = std::round(22.0f * s);
    const float textW = W - swW - 16.0f * s;
    float hintH = 0.0f;
    if (hasHint) hintH = ImGui::GetFont()->CalcTextSizeA(px * 0.82f, FLT_MAX, textW, hint).y + 2.0f * s;
    const float rowH = std::round(std::max(36.0f * s, px + hintH + 14.0f * s));
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton("##tg", ImVec2(W, rowH));
    detail::HookItem(id);
    if (clicked) *v = !(*v);
    const bool hov = ImGui::IsItemHovered();
    const float on = detail::Anim(ImGui::GetID("##on"), *v ? 1.0f : 0.0f, 20.0f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float ty = p0.y + (rowH - (px + hintH)) * 0.5f;
    detail::Text(dl, ImVec2(p0.x, ty), hov ? theme::kText : theme::Mix(theme::kText2, theme::kText, on), label, px);
    if (hasHint) {
        dl->AddText(ImGui::GetFont(), px * 0.82f, ImVec2(p0.x, ty + px + 2.0f * s), theme::kText3, hint, nullptr, textW);
    }
    const ImVec2 s0(p0.x + W - swW, p0.y + (rowH - swH) * 0.5f);
    const ImVec2 s1(s0.x + swW, s0.y + swH);
    dl->AddRectFilled(s0, s1, theme::Mix(IM_COL32(255, 255, 255, hov ? 40 : 28), theme::kBone, on), swH * 0.5f);
    const float kx = s0.x + swH * 0.5f + (swW - swH) * on;
    dl->AddCircleFilled(ImVec2(kx, s0.y + swH * 0.5f), swH * 0.5f - 3.0f * s, theme::Mix(theme::kText2, theme::kInk, on), 20);
    ImGui::PopID();
    return clicked;
}

// Colour circle that opens a hue-wheel picker popup.
inline bool ColorDot(float s, const char* id, float rgb[3], float size, const std::function<void()>& beforeEdit, const char* tooltip = nullptr) {
    ImGui::PushID(id);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    if (ImGui::InvisibleButton("##dot", ImVec2(size, size))) ImGui::OpenPopup("##picker");
    detail::HookItem(id);
    const bool hov = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 c(p0.x + size * 0.5f, p0.y + size * 0.5f);
    dl->AddCircleFilled(c, size * 0.5f, theme::FromRgb(rgb), 28);
    dl->AddCircle(c, size * 0.5f, hov ? theme::kLineStrong : theme::kLine, 28, 1.0f);
    if (hov && tooltip) ImGui::SetItemTooltip("%s", tooltip);
    bool changed = false;
    ImGui::SetNextWindowSize(ImVec2(std::round(250.0f * s), 0.0f));
    if (ImGui::BeginPopup("##picker")) {
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::ColorPicker3("##pk", rgb, ImGuiColorEditFlags_PickerHueWheel | ImGuiColorEditFlags_NoSidePreview |
                                               ImGuiColorEditFlags_NoAlpha | ImGuiColorEditFlags_DisplayHex))
        {
            if (beforeEdit) beforeEdit();
            changed = true;
        }
        ImGui::EndPopup();
    }
    ImGui::PopID();
    return changed;
}

struct Swatch {
    const char* zh;
    const char* en;
    float       r, g, b;
};

inline bool SwatchRow(float s, const char* id, const Swatch* sw, int n, float rgb[3], bool en, const std::function<void()>& beforeEdit) {
    ImGui::PushID(id);
    const float d = std::round(26.0f * s);
    const float gap = std::round(10.0f * s);
    bool changed = false;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    for (int i = 0; i < n; ++i) {
        if (i > 0) ImGui::SameLine(0.0f, gap);
        ImGui::PushID(i);
        const ImVec2 p0 = ImGui::GetCursorScreenPos();
        if (ImGui::InvisibleButton("##sw", ImVec2(d, d))) {
            if (beforeEdit) beforeEdit();
            rgb[0] = sw[i].r; rgb[1] = sw[i].g; rgb[2] = sw[i].b;
            changed = true;
        }
        if (detail::ActiveHooks()) {
            const std::string swId = std::string(id) + "#" + std::to_string(i);
            detail::HookItem(swId.c_str());
        }
        const bool hov = ImGui::IsItemHovered();
        const bool sel = std::abs(rgb[0] - sw[i].r) < 0.004f && std::abs(rgb[1] - sw[i].g) < 0.004f && std::abs(rgb[2] - sw[i].b) < 0.004f;
        const ImVec2 c(p0.x + d * 0.5f, p0.y + d * 0.5f);
        const float col[3] = { sw[i].r, sw[i].g, sw[i].b };
        dl->AddCircleFilled(c, d * 0.5f - (sel ? 3.5f * s : 0.0f), theme::FromRgb(col), 28);
        if (sel) dl->AddCircle(c, d * 0.5f, theme::kBone, 28, 1.6f * s);
        else dl->AddCircle(c, d * 0.5f, hov ? theme::kLineStrong : theme::kLine, 28, 1.0f);
        if (hov) ImGui::SetItemTooltip("%s", en ? sw[i].en : sw[i].zh);
        ImGui::PopID();
    }
    ImGui::SameLine(0.0f, gap);
    // Custom colour
    {
        const ImVec2 p0 = ImGui::GetCursorScreenPos();
        bool matches = false;
        for (int i = 0; i < n; ++i) {
            if (std::abs(rgb[0] - sw[i].r) < 0.004f && std::abs(rgb[1] - sw[i].g) < 0.004f && std::abs(rgb[2] - sw[i].b) < 0.004f) matches = true;
        }
        const std::string customId = std::string(id) + "#custom";
        if (ColorDot(s, customId.c_str(), rgb, d, beforeEdit, detail::L(en, "自定义颜色", "Custom colour"))) changed = true;
        if (matches) {
            dl->AddCircleFilled(ImVec2(p0.x + d * 0.5f, p0.y + d * 0.5f), d * 0.5f - 0.5f, IM_COL32(30, 30, 33, 255), 28);
            dl->AddCircle(ImVec2(p0.x + d * 0.5f, p0.y + d * 0.5f), d * 0.5f, theme::kLine, 28, 1.0f);
            DrawIcon(dl, Icon::Plus, ImVec2(p0.x + d * 0.5f, p0.y + d * 0.5f), d * 0.42f, theme::kText2, s);
        } else {
            dl->AddCircle(ImVec2(p0.x + d * 0.5f, p0.y + d * 0.5f), d * 0.5f + 2.5f * s, theme::kBone, 28, 1.6f * s);
        }
    }
    ImGui::PopID();
    return changed;
}

// Selectable list row with owner tag and selection bar.
inline bool OptionRow(float s, const char* id, const std::string& title, const std::string& tag, bool selected, const char* badge = nullptr) {
    ImGui::PushID(id);
    const float px = detail::BodyPx();
    const float cpx = px * 0.80f;
    const float W = ImGui::GetContentRegionAvail().x;
    const float h = std::round(38.0f * s);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton("##row", ImVec2(W, h));
    if (detail::ActiveHooks()) {
        detail::HookItem(id);
        const std::string rowId = std::string("opt:") + title;
        detail::HookItem(rowId.c_str());
    }
    const bool hov = ImGui::IsItemHovered();
    const float hv = detail::Anim(ImGui::GetID("##h"), hov ? 1.0f : 0.0f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p1(p0.x + W, p0.y + h);
    if (selected) dl->AddRectFilled(p0, p1, theme::kSurfaceHi, 8.0f * s);
    else if (hv > 0.01f) dl->AddRectFilled(p0, p1, theme::WithAlpha(theme::kSurface, hv * 1.4f), 8.0f * s);
    if (selected) dl->AddRectFilled(ImVec2(p0.x, p0.y + 9.0f * s), ImVec2(p0.x + 2.5f * s, p1.y - 9.0f * s), theme::kBone, 1.5f * s);

    float rightX = p1.x - 12.0f * s;
    if (selected) {
        DrawIcon(dl, Icon::Check, ImVec2(rightX - 7.0f * s, p0.y + h * 0.5f), 8.0f * s, theme::kBone, s);
        rightX -= 22.0f * s;
    }
    if (badge && badge[0]) {
        const ImVec2 bs = detail::TextSize(badge, cpx);
        const ImVec2 b0(rightX - bs.x - 12.0f * s, p0.y + (h - bs.y) * 0.5f - 3.0f * s);
        const ImVec2 b1(rightX, b0.y + bs.y + 6.0f * s);
        dl->AddRectFilled(b0, b1, theme::kEmberSoft, (b1.y - b0.y) * 0.5f);
        detail::Text(dl, ImVec2(b0.x + 6.0f * s, b0.y + 3.0f * s), theme::kEmber, badge, cpx);
        rightX = b0.x - 8.0f * s;
    }
    if (!tag.empty()) {
        const std::string t = detail::Ellipsize(tag, std::max(40.0f * s, W * 0.36f), cpx);
        const ImVec2 ts = detail::TextSize(t.c_str(), cpx);
        detail::Text(dl, ImVec2(rightX - ts.x, p0.y + (h - ts.y) * 0.5f), theme::kText3, t.c_str(), cpx);
        rightX -= ts.x + 12.0f * s;
    }
    const std::string tt = detail::Ellipsize(title, std::max(40.0f * s, rightX - (p0.x + 14.0f * s)), px);
    const ImVec2 ts = detail::TextSize(tt.c_str(), px);
    detail::Text(dl, ImVec2(p0.x + 14.0f * s, p0.y + (h - ts.y) * 0.5f), selected ? theme::kText : theme::Mix(theme::kText2, theme::kText, hv), tt.c_str(), px);
    ImGui::PopID();
    return clicked;
}

// Portrait card for the head gallery.
inline bool PackCard(float s, const char* id, ImTextureID thumb, const std::string& title, const std::string& subtitle,
                     const std::string& modules, bool selected, bool dim, float w, ImFont* titleFont, const char* badge,
                     bool vanillaSilhouette = false)
{
    ImGui::PushID(id);
    const float px = detail::BodyPx();
    const float cpx = px * 0.80f;
    const float imgH = std::round(w * 0.92f);
    const float h = imgH + std::round(78.0f * s);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton("##card", ImVec2(w, h));
    detail::HookItem(id);
    const bool hov = ImGui::IsItemHovered();
    const float hv = detail::Anim(ImGui::GetID("##h"), hov ? 1.0f : 0.0f);
    const float sv = detail::Anim(ImGui::GetID("##s"), selected ? 1.0f : 0.0f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float r = 12.0f * s;
    const float alpha = dim ? 0.55f : 1.0f;
    const ImVec2 p1(p0.x + w, p0.y + h);

    dl->AddRectFilled(p0, p1, theme::WithAlpha(theme::Mix(theme::kSurface, theme::kSurfaceHi, std::max(hv, sv)), alpha), r);

    const ImVec2 i0(p0.x, p0.y);
    const ImVec2 i1(p0.x + w, p0.y + imgH);
    if (thumb) {
        dl->AddImageRounded(thumb, i0, i1, ImVec2(0.04f, 0.0f), ImVec2(0.96f, 0.92f), theme::WithAlpha(IM_COL32_WHITE, alpha), r, ImDrawFlags_RoundCornersTop);
    } else {
        dl->AddRectFilledMultiColor(i0, i1, IM_COL32(34, 33, 36, 255), IM_COL32(28, 27, 30, 255), IM_COL32(20, 20, 22, 255), IM_COL32(24, 23, 26, 255));
        const ImVec2 c(p0.x + w * 0.5f, p0.y + imgH * 0.50f);
        if (vanillaSilhouette) {
            const ImU32 sc = IM_COL32(255, 255, 255, 34);
            dl->AddCircleFilled(ImVec2(c.x, c.y - imgH * 0.10f), imgH * 0.16f, sc, 40);
            dl->PathClear();
            dl->PathArcTo(ImVec2(c.x, c.y + imgH * 0.42f), imgH * 0.34f, IM_PI, IM_PI * 2.0f, 32);
            dl->PathFillConvex(sc);
        } else {
            const char* mono = "MH";
            const ImVec2 ms = detail::TextSize(mono, px * 1.6f, titleFont);
            detail::Text(dl, ImVec2(c.x - ms.x * 0.5f, c.y - ms.y * 0.5f), theme::kText3, mono, px * 1.6f, titleFont);
        }
    }
    // Soft bottom fade into the caption area
    dl->AddRectFilledMultiColor(ImVec2(i0.x, i1.y - 26.0f * s), i1, IM_COL32(0, 0, 0, 0), IM_COL32(0, 0, 0, 0), IM_COL32(0, 0, 0, 70), IM_COL32(0, 0, 0, 70));

    if (badge && badge[0] && selected) {
        const ImVec2 bs = detail::TextSize(badge, cpx);
        const ImVec2 b0(p0.x + 10.0f * s, p0.y + 10.0f * s);
        const ImVec2 b1(b0.x + bs.x + 22.0f * s, b0.y + bs.y + 8.0f * s);
        dl->AddRectFilled(b0, b1, theme::kBone, (b1.y - b0.y) * 0.5f);
        dl->AddCircleFilled(ImVec2(b0.x + 8.0f * s, (b0.y + b1.y) * 0.5f), 2.5f * s, theme::kInk, 10);
        detail::Text(dl, ImVec2(b0.x + 14.0f * s, b0.y + 4.0f * s), theme::kInk, badge, cpx);
    }

    const float tx = p0.x + 12.0f * s;
    const float tw = w - 24.0f * s;
    ImFont* tf = (titleFont && detail::FontCovers(titleFont, title.c_str())) ? titleFont : ImGui::GetFont();
    const float tpx = (tf == titleFont) ? px * 1.06f : px;
    const std::string t1 = detail::Ellipsize(title, tw, tpx, tf);
    detail::Text(dl, ImVec2(tx, i1.y + 9.0f * s), theme::WithAlpha(selected ? theme::kText : theme::Mix(theme::kText2, theme::kText, hv), alpha), t1.c_str(), tpx, tf);
    const std::string t2 = detail::Ellipsize(subtitle, tw, cpx);
    detail::Text(dl, ImVec2(tx, i1.y + 9.0f * s + tpx + 5.0f * s), theme::WithAlpha(theme::kText3, alpha), t2.c_str(), cpx);
    if (!modules.empty()) {
        const std::string t3 = detail::Ellipsize(modules, tw, cpx);
        detail::Text(dl, ImVec2(tx, i1.y + 9.0f * s + tpx + 5.0f * s + cpx + 4.0f * s), theme::WithAlpha(theme::kText2, alpha * 0.85f), t3.c_str(), cpx);
    }

    const ImU32 bd = theme::Mix(theme::WithAlpha(theme::kLine, 1.0f + hv), theme::kBone, sv);
    dl->AddRect(p0, p1, bd, r, 0, (1.0f + 0.6f * sv) * std::max(1.0f, s));
    ImGui::PopID();
    return clicked;
}

inline bool RailItem(float s, const char* id, Icon ic, const char* label, bool active, ImVec2 pos, float w, float h) {
    ImGui::PushID(id);
    ImGui::SetCursorScreenPos(pos);
    const bool clicked = ImGui::InvisibleButton("##rail", ImVec2(w, h));
    detail::HookItem(id);
    const bool hov = ImGui::IsItemHovered();
    const float hv = detail::Anim(ImGui::GetID("##h"), hov ? 1.0f : 0.0f);
    const float av = detail::Anim(ImGui::GetID("##a"), active ? 1.0f : 0.0f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 b0(pos.x + 8.0f * s, pos.y + 4.0f * s);
    const ImVec2 b1(pos.x + w - 8.0f * s, pos.y + h - 4.0f * s);
    dl->AddRectFilled(b0, b1, theme::WithAlpha(theme::kSurfaceHi, std::max(hv * 0.7f, av)), 10.0f * s);
    if (av > 0.01f) {
        dl->AddRectFilled(ImVec2(pos.x, pos.y + h * 0.28f), ImVec2(pos.x + 2.5f * s, pos.y + h * 0.72f), theme::WithAlpha(theme::kBone, av), 1.5f * s);
    }
    const ImU32 col = theme::Mix(theme::Mix(theme::kText3, theme::kText2, hv), theme::kBone, av);
    DrawIcon(dl, ic, ImVec2(pos.x + w * 0.5f, pos.y + h * 0.40f), 11.0f * s, col, s);
    const float lpx = detail::BodyPx() * 0.76f;
    const ImVec2 ls = detail::TextSize(label, lpx);
    detail::Text(dl, ImVec2(pos.x + (w - ls.x) * 0.5f, pos.y + h * 0.66f), theme::Mix(theme::Mix(theme::kText3, theme::kText2, hv), theme::kText, av), label, lpx);
    ImGui::PopID();
    return clicked;
}

inline bool LightTile(float s, const char* id, const char* label, const metahead_fw::StudioLightConfig& preview, bool selected, float w, float h) {
    ImGui::PushID(id);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton("##lt", ImVec2(w, h));
    detail::HookItem(id);
    const bool hov = ImGui::IsItemHovered();
    const float hv = detail::Anim(ImGui::GetID("##h"), hov ? 1.0f : 0.0f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float r = 10.0f * s;
    const ImVec2 p1(p0.x + w, p0.y + h);
    dl->AddRectFilled(p0, p1, theme::Mix(theme::kSurface, theme::kSurfaceHi, hv), r);
    const float sw = h * 0.46f;
    const ImVec2 g0(p0.x + 8.0f * s, p0.y + 8.0f * s);
    const ImVec2 g1(p1.x - 8.0f * s, p0.y + 8.0f * s + sw);
    if (preview.enabled) {
        const float ki = std::clamp(preview.intensity / 1.6f, 0.25f, 1.0f);
        const float fi = std::clamp(preview.fillIntensity / 0.9f, 0.15f, 1.0f);
        const float k[3] = { preview.colorRGB[0] * ki, preview.colorRGB[1] * ki, preview.colorRGB[2] * ki };
        const float f[3] = { preview.fillColorRGB[0] * fi * 0.7f, preview.fillColorRGB[1] * fi * 0.7f, preview.fillColorRGB[2] * fi * 0.7f };
        const ImU32 kc = theme::FromRgb(k), fc = theme::FromRgb(f);
        dl->AddRectFilledMultiColor(g0, g1, fc, kc, kc, fc);
    } else {
        dl->AddRectFilled(g0, g1, IM_COL32(40, 40, 44, 255));
    }
    dl->AddRect(g0, g1, IM_COL32(0, 0, 0, 60), 0.0f, 0, 1.0f);
    const float px = detail::BodyPx() * 0.86f;
    const ImVec2 ls = detail::TextSize(label, px);
    detail::Text(dl, ImVec2(p0.x + (w - ls.x) * 0.5f, g1.y + (p1.y - g1.y - ls.y) * 0.5f), selected ? theme::kText : theme::kText2, label, px);
    dl->AddRect(p0, p1, selected ? theme::kBone : theme::WithAlpha(theme::kLine, 1.0f + hv), r, 0, selected ? 1.6f * s : 1.0f);
    ImGui::PopID();
    return clicked;
}



// ============================================================================
// Frame context shared by all zones / tabs
// ============================================================================
struct StudioFrame {
    LuxuryUiSession&                       sess;
    metahead_fw::StudioUiStateBridge&      bridge;
    const metahead_fw::StudioUiSnapshot&   snap;
    const fs::path&                        presetDir;
    float                                  s = 1.0f;
    bool                                   en = false;
    metahead_fw::StudioActorSummary        actor{};
    metahead_fw::ActorCustomizationState&  st;
    bool                                   isPackEquipped = false;
    bool                                   stateEdited = false;
    bool                                   forceFull = false;
    float                                  displayW = 1920.0f;
    float                                  displayH = 1080.0f;
    float                                  margin = 18.0f;
    float                                  panelX = 0.0f;
    float                                  panelY = 0.0f;
    float                                  panelW = 0.0f;
    float                                  panelH = 0.0f;
    float                                  stageCenterX = 0.0f;

    const char* T(const char* zh, const char* enText) const noexcept { return en ? enText : zh; }
    void Edit(bool full = false) noexcept { stateEdited = true; forceFull = forceFull || full; }

    void RequestHead(const metahead_fw::ActorCustomizationState& next,
                     const metahead_fw::ActorCustomizationState& before,
                     metahead_fw::StudioHistoryAction action=metahead_fw::StudioHistoryAction::edit,
                     bool loadHairFit=false) {
        if (sess.pendingRequest || !snap.activeFid) return;
        const auto request=bridge.PushPackCheckboxFromRender(snap.activeFid,next.packId,
            next.metaHeadEnabled,next,snap.headActionSerial,loadHairFit,snap.studioSession);
        if (request) {
            sess.WaitForHead(request,action,before);
            sess.SetToast(T("正在应用修改", "Applying change"));
        }
    }

    // Anti-stall guard: expensive actions (equip head, undo/redo, full skin re-match) each trigger a
    // full main-thread rebuild. Rapid repeated clicks are coalesced instead of queuing rebuild storms.
    bool HeavyActionAllowed(double minGapSec = 0.45) {
        const double now = ImGui::GetTime();
        if (now - sess.lastHeavyActionTime < minGapSec) {
            sess.SetToast(T("正在应用上一次修改，请稍候…", "Still applying the previous change…"));
            return false;
        }
        sess.lastHeavyActionTime = now;
        return true;
    }

    bool Slider(const metahead_fw::ActorCustomizationState& undoSnap, const SliderSpec& sp, float* v) {
        const bool ch = SliderRow(
            s, sp, v,
            [&]() { sess.dragStartSnapshot = undoSnap; },
            [&]() { if (sess.isDraggingAnyWidget) sess.PushUndo(sess.dragStartSnapshot); },
            [&]() { sess.PushUndo(undoSnap); },
            [&](bool d) { sess.isDraggingAnyWidget = d; },
            en);
        if (ch) Edit(false);
        return ch;
    }

    bool LightSlider(const SliderSpec& sp, float* v) {
        return SliderRow(s, sp, v, nullptr, nullptr, nullptr, [&](bool d) { sess.isDraggingLight = d; }, en);
    }

    std::function<void()> ColorUndo(const metahead_fw::ActorCustomizationState& undoSnap) {
        return [this, undoSnap]() {
            if (!sess.colorPopupUndoCaptured) {
                sess.PushUndo(undoSnap);
                sess.colorPopupUndoCaptured = true;
            }
        };
    }

    std::string PackName(const std::string& packId) const {
        for (const auto& c : snap.Cards()) {
            if (c.meta.packId == packId) return en ? c.meta.displayNameEn : c.meta.displayNameZh;
        }
        return packId;
    }
};

inline void TabIntro(StudioFrame& f, const char* title, const char* desc) {
    const float s = f.s;
    Gap(s, 6.0f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImFont* tf = f.sess.fontTitle ? f.sess.fontTitle : ImGui::GetFont();
    const float tpx = detail::BodyPx() * 1.32f;
    detail::Text(dl, p0, theme::kText, title, tpx, tf);
    ImGui::Dummy(ImVec2(0.0f, tpx + 4.0f * s));
    if (desc && desc[0]) Caption(desc, theme::kText3, 0.86f);
    Gap(s, 2.0f);
}

// ============================================================================
// Zone 1 — Top-left target bar
// ============================================================================
inline void DrawTargetBar(StudioFrame& f) {
    const float s = f.s;
    const auto& snap = f.snap;
    const float chipH = std::round(30.0f * s);
    const float gap = std::round(6.0f * s);
    const float padX = std::round(10.0f * s);
    const float padY = std::round(8.0f * s);

    metahead_fw::StudioActorSummary npc = snap.frontNpcActor;
    if (npc.formID == 0) {
        for (const auto& r : snap.roster) {
            if (!r.isPlayer && r.formID != 0) { npc = r; break; }
        }
    }
    const std::string pcName = snap.playerActor.displayName.empty() ? std::string("Player") : snap.playerActor.displayName;
    const std::string pcLbl = std::string(f.T("玩家 · ", "Player · ")) + detail::Ellipsize(pcName, 140.0f * s, detail::BodyPx() * 0.92f);
    std::string npcLbl;
    if (npc.formID != 0) {
        npcLbl = std::string(npc.isFrontSelected ? f.T("面前 · ", "Target · ") : f.T("附近 · ", "Nearby · ")) +
                 detail::Ellipsize(npc.displayName, 150.0f * s, detail::BodyPx() * 0.92f);
    }
    const bool hasMore = snap.roster.size() > 2u;
    const char* moreLbl = f.T("更多角色", "More");
    // Showcase models were removed from the Studio UI (user decision 2026-11-17). If an older save still
    // has one standing in the world, offer a single cleanup action so it can be put away safely.
    const bool legacyShowcaseOut = snap.femaleShowcaseRefFid != 0 || snap.maleShowcaseRefFid != 0;
    const char* disLbl = f.T("收回展示模特", "Dismiss showcase model");

    float w = ChipWidth(s, pcLbl.c_str());
    if (npc.formID != 0) w += gap + ChipWidth(s, npcLbl.c_str());
    if (hasMore) w += gap + ChipWidth(s, moreLbl) + 14.0f * s;
    if (legacyShowcaseOut) w += 21.0f * s + ChipWidth(s, disLbl);
    const float barW = std::min(w + padX * 2.0f, std::max(260.0f * s, f.panelX - f.margin * 2.0f));
    const float barH = chipH + padY * 2.0f;

    ImGui::SetNextWindowPos(ImVec2(f.margin, f.margin), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(barW, barH), ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(padX, padY));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0, 0, 0, 0));
    const ImGuiWindowFlags fl = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                                ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                                ImGuiWindowFlags_NoSavedSettings;
    ImGui::Begin("##MetaHeadTopStageBar", nullptr, fl);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 wp = ImGui::GetWindowPos();
    dl->AddRectFilled(wp, ImVec2(wp.x + barW, wp.y + barH), theme::kFloat, 14.0f * s);
    dl->AddRect(wp, ImVec2(wp.x + barW, wp.y + barH), theme::kLine, 14.0f * s, 0, 1.0f);

    ImGui::SetCursorScreenPos(ImVec2(wp.x + padX, wp.y + padY));
    bool first = true;
    if (npc.formID != 0) {
        if (Chip(s, "##tNpc", npcLbl.c_str(), snap.activeFid == npc.formID, chipH)) f.bridge.PushSelectTargetFromRender(npc,snap);
        first = false;
    }
    if (!first) ImGui::SameLine(0.0f, gap);
    if (Chip(s, "##tPc", pcLbl.c_str(), snap.activeFid == snap.playerActor.formID, chipH)) f.bridge.PushSelectTargetFromRender(snap.playerActor,snap);
    if (hasMore) {
        ImGui::SameLine(0.0f, gap);
        const float mw = ChipWidth(s, moreLbl) + 14.0f * s;
        const ImVec2 mp = ImGui::GetCursorScreenPos();
        if (Chip(s, "##tMore", moreLbl, false, chipH, false, mw)) ImGui::OpenPopup("##RosterPopup");
        DrawIcon(dl, Icon::ChevronDown, ImVec2(mp.x + mw - 14.0f * s, mp.y + chipH * 0.5f), 6.0f * s, theme::kText2, s);
    }
    if (ImGui::BeginPopup("##RosterPopup")) {
        ImGui::TextDisabled("%s", f.T("选择要编辑的角色", "Choose an actor to edit"));
        ImGui::Separator();
        for (const auto& r : snap.roster) {
            char buf[256]{};
            std::snprintf(buf, sizeof(buf), "%s   %s · %s%s##r%08X", r.displayName.c_str(), r.raceName.c_str(),
                          r.genderCode == "male" ? f.T("男", "M") : f.T("女", "F"),
                          r.hasMetaHead ? f.T("  · Meta 头部", "  · MetaHead") : "", r.formID);
            if (ImGui::Selectable(buf, r.formID == snap.activeFid)) f.bridge.PushSelectTargetFromRender(r,snap);
        }
        ImGui::EndPopup();
    }
    if (legacyShowcaseOut) {
        ImGui::SameLine(0.0f, 10.0f * s);
        const ImVec2 dp = ImGui::GetCursorScreenPos();
        dl->AddLine(ImVec2(dp.x, dp.y + 6.0f * s), ImVec2(dp.x, dp.y + chipH - 6.0f * s), theme::kLine, 1.0f);
        ImGui::Dummy(ImVec2(1.0f, chipH));
        ImGui::SameLine(0.0f, 10.0f * s);
        if (Chip(s, "##disShow", disLbl, false, chipH)) {
            f.bridge.PushShowcaseActionFromRender(false, false, true);
            f.sess.SetToast(f.T("已收回展示模特", "Showcase model dismissed"));
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetItemTooltip("%s", f.T("旧存档中留在世界里的展示模特，点击即可安全收回", "A showcase model left in the world by an older session; click to put it away"));
        }
    }
    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
}

// ============================================================================
// Zone 2 — Bottom stage dock (framing, drag mode, compare, expressions)
// ============================================================================
inline void DrawStageDock(StudioFrame& f) {
    const float s = f.s;
    const auto& snap = f.snap;
    const float rowH = std::round(32.0f * s);
    const float chipH = std::round(28.0f * s);
    const float padX = std::round(8.0f * s);
    const float padY = std::round(6.0f * s);
    const float gap = std::round(6.0f * s);

    const char* cams[4] = { f.T("特写", "Close"), f.T("头部", "Head"), f.T("头肩", "Bust"), f.T("半身", "Half") };
    const char* dragLbl = snap.leftDragTurnsHead ? f.T("拖拽：转头", "Drag: Head") : f.T("拖拽：镜头", "Drag: Camera");
    const char* cmpLbl = f.T("按住对比原版", "Hold: Original");
    const float camW = SegmentedFitWidth(s, cams, 4);
    const float iconW = rowH;
    const float row1Inner = camW + gap + iconW + 13.0f * s + ChipWidth(s, dragLbl) + gap + ChipWidth(s, cmpLbl);
    const float cpx = detail::BodyPx() * 0.80f;
    const float cap1W = row1Inner + padX * 2.0f;
    const float cap1H = rowH + padY * 2.0f;
    const float dockW = cap1W;
    const float dockH = cap1H;
    const float maxX = std::max(f.margin, f.panelX - f.margin - dockW);
    const float dockX = std::clamp(f.stageCenterX - dockW * 0.5f, f.margin, maxX);
    const float dockY = f.displayH - f.margin - dockH;

    // Faint controls hint above the dock
    {
        const char* hint = snap.poseLocked
            ? (snap.leftDragTurnsHead ? f.T("右键拖动可环绕查看", "Right-drag to orbit") : f.T("左键拖动可环绕查看", "Left-drag to orbit"))
            : snap.leftDragTurnsHead
            ? f.T("左键拖拽转头  ·  右键拖拽环绕镜头  ·  滚轮缩放  ·  中键平移", "LMB drag: turn head  ·  RMB drag: orbit  ·  Wheel: zoom  ·  MMB: pan")
            : f.T("左键拖拽环绕镜头  ·  右键拖拽转头  ·  滚轮缩放  ·  中键平移", "LMB drag: orbit  ·  RMB drag: turn head  ·  Wheel: zoom  ·  MMB: pan");
        const ImVec2 hs = detail::TextSize(hint, cpx);
        if (hs.x + 20.0f * s < f.panelX - f.margin * 2.0f) {
            ImDrawList* bg = ImGui::GetBackgroundDrawList();
            const float hx = std::clamp(f.stageCenterX - hs.x * 0.5f, f.margin, std::max(f.margin, f.panelX - f.margin - hs.x));
            const float hy = dockY - hs.y - 10.0f * s;
            detail::Text(bg, ImVec2(hx + 1.0f, hy + 1.0f), IM_COL32(0, 0, 0, 120), hint, cpx);
            detail::Text(bg, ImVec2(hx, hy), IM_COL32(220, 214, 204, 150), hint, cpx);
        }
    }

    ImGui::SetNextWindowPos(ImVec2(dockX, dockY), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(dockW, dockH), ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0, 0, 0, 0));
    const ImGuiWindowFlags fl = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                                ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                                ImGuiWindowFlags_NoSavedSettings;
    ImGui::Begin("##MetaHeadStageDock", nullptr, fl);
    ImDrawList* dl = ImGui::GetWindowDrawList();

    // Capsule 1
    const float c1x = dockX + (dockW - cap1W) * 0.5f;
    dl->AddRectFilled(ImVec2(c1x, dockY), ImVec2(c1x + cap1W, dockY + cap1H), theme::kFloat, 14.0f * s);
    dl->AddRect(ImVec2(c1x, dockY), ImVec2(c1x + cap1W, dockY + cap1H), theme::kLine, 14.0f * s, 0, 1.0f);
    ImGui::SetCursorScreenPos(ImVec2(c1x + padX, dockY + padY));
    UiHitRect camRects[4];
    const int camHit = Segmented(s, "##cam", cams, 4, snap.cameraPreset, -1.0f, rowH, camRects);
    f.sess.testHooks.camPreset0 = camRects[0];
    if (camHit >= 0) f.bridge.PushCameraPresetFromRender(camHit);
    ImGui::SameLine(0.0f, gap);
    ImGui::SetCursorScreenPos(ImVec2(ImGui::GetCursorScreenPos().x, dockY + padY));
    if (IconButton(s, "##camRst", Icon::Reset, f.T("复位镜头和头部朝向", "Reset camera and head pose"), false, rowH)) {
        f.bridge.PushCameraPresetFromRender(99);
        f.bridge.PushResetHeadPoseFromRender();
        f.sess.SetToast(f.T("已复位镜头与头部朝向", "Camera and head pose reset"));
    }
    ImGui::SameLine(0.0f, 6.0f * s);
    {
        const ImVec2 dp = ImGui::GetCursorScreenPos();
        dl->AddLine(ImVec2(dp.x, dockY + padY + 7.0f * s), ImVec2(dp.x, dockY + padY + rowH - 7.0f * s), theme::kLine, 1.0f);
        ImGui::Dummy(ImVec2(1.0f, rowH));
    }
    ImGui::SameLine(0.0f, 6.0f * s);
    ImGui::SetCursorScreenPos(ImVec2(ImGui::GetCursorScreenPos().x, dockY + padY + (rowH - chipH) * 0.5f));
    if (Chip(s, "##dragM", dragLbl, false, chipH)) f.bridge.PushLeftDragModeFromRender(!snap.leftDragTurnsHead);
    if (ImGui::IsItemHovered()) ImGui::SetItemTooltip("%s", f.T("切换左键拖拽是转动头部还是环绕镜头", "Toggle whether left-drag turns the head or orbits the camera"));
    ImGui::SameLine(0.0f, gap);
    ImGui::SetCursorScreenPos(ImVec2(ImGui::GetCursorScreenPos().x, dockY + padY + (rowH - chipH) * 0.5f));
    (void)Chip(s, "##holdCmp", cmpLbl, f.sess.holdComparePrev, chipH);
    const bool wantCompare = (f.isPackEquipped || f.st.originalPartMask) && (ImGui::IsItemActive() || f.sess.padHoldCompare);
    if (ImGui::IsItemHovered()) ImGui::SetItemTooltip("%s", f.T("按住看角色原来的脸，松开回到当前头模。", "Hold to see the original face. Release to return to the current head."));
    if (wantCompare != f.sess.holdComparePrev) {
        f.sess.holdComparePrev = wantCompare;
        f.bridge.PushHoldCompareFromRender(wantCompare,snap.activeFid,snap.studioSession);
    }

    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
}

// ============================================================================
// Inspector tabs
// ============================================================================
inline void DrawTabHeads(StudioFrame& f) {
    if (f.snap.activeMaterialPending) {
        Callout(f.s,"##materialPending",f.T("材质同步中","Synchronizing materials"),
            f.T("头部已装配。MetaHead Studio界面会在角色材质就绪后自动完成肤色和颈部同步。",
                "Head equipped. Studio will retry skin and neck synchronization as actor materials become available."),theme::kBone);
    }
    const float s = f.s;
    const auto& snap = f.snap;
    auto& st = f.st;
    TabIntro(f, f.T("头模", "Heads"),
             f.T("为当前角色选择一套标准头部包。选择「原版头部」即恢复角色本来的样貌。",
                 "Choose a standard head pack for this actor. Pick \"Original\" to restore the actor's own head."));

    if (!snap.RejectedPackWarnings().empty()) {
        std::string body;
        for (const auto& w : snap.RejectedPackWarnings()) body += "\xE2\x80\xA2 " + w + "\n";
        char title[128]{};
        std::snprintf(title, sizeof(title), f.T("%d 个头部包未通过标准校验，已被安全忽略", "%d head pack(s) failed validation and were ignored"),
                      static_cast<int>(snap.RejectedPackWarnings().size()));
        Gap(s, 8.0f);
        Callout(s, "##rej", title, body.c_str(), theme::kEmber);
    }

    if (snap.activeSavedHeadMissing) {
        Callout(s,"##missingSavedHead",f.T("此角色所用的头包未安装","This actor's saved head pack is missing"),
            f.T("现在显示角色原貌。重新安装头包会恢复之前的选择。若要让这个角色以后也用原版头部，请在下方选择并保存游戏。",
                "This actor is using their original head. Reinstalling the pack restores the saved choice. To keep the original head, choose it below and save the game."),theme::kBone);
    }
    if (snap.Cards().empty()) {
        Gap(s, 8.0f);
        Callout(s, "##empty", f.T("还没有安装任何头部包", "No head packs installed"),
                f.T("现在可以到「毛发」试戴原版和已启用模组提供的部件。安装头部包后，这里会出现新的头模。",
                    "Open Grooms to try parts from the game and enabled mods. Installed head packs will appear here."),
                theme::kBone);
        if ((st.originalPartMask || snap.activeSavedHeadMissing) && Button(s,"##restoreAllOriginal",f.T("恢复角色原有全部部件","Restore all original parts"),BtnKind::Secondary)) {
            auto next=st;
            next.originalPartMask=0;
            if (snap.activeSavedHeadMissing) next.packId.clear();
            f.RequestHead(next,st);
        }
        return;
    }
    if (f.actor.isBeastRace) {
        Gap(s, 8.0f);
        Callout(s, "##beast", f.T("该种族暂不支持", "Race not supported"),
                f.T("虎人与亚龙人使用兽族骨骼。MetaHead 头部包适用于人类、精灵、兽人与吸血鬼。",
                    "Khajiit and Argonians use beast skeletons. MetaHead packs support humans, elves, orcs and vampires."),
                theme::kEmber);
        return;
    }

    std::vector<const metahead_fw::StudioPackCardView*> match, other;
    for (const auto& c : snap.Cards()) {
        const bool g = c.meta.gender.empty() || f.actor.genderCode.empty() || c.meta.gender == f.actor.genderCode;
        (g ? match : other).push_back(&c);
    }
    const bool canEquip = f.actor.hasMetaHead || f.actor.canEquipMetaHead;
    const metahead_fw::StudioPackCardView* equipped = nullptr;
    for (const auto* c : match) {
        if (st.metaHeadEnabled && st.packId == c->meta.packId && canEquip) equipped = c;
    }

    char sub[96]{};
    std::snprintf(sub, sizeof(sub), f.T("%d 套 · 适用于%s", "%d · for %s"), static_cast<int>(match.size()),
                  f.actor.genderCode == "male" ? f.T("男性", "male actors") : f.T("女性", "female actors"));
    SectionTitle(s, f.T("选择头模", "Choose a head"), sub);

    const float gap = std::round(12.0f * s);
    const float cw = std::floor((ImGui::GetContentRegionAvail().x - gap) * 0.5f);
    auto modulesOf = [&](const metahead_fw::PackRegistryEntry& m) {
        char b[128]{};
        std::snprintf(b, sizeof(b), f.T("3D 发型 %d · 眉 %d · 睫 %d · 须 %d", "3D hair %d · brow %d · lash %d · beard %d"),
                      static_cast<int>(m.hairs.size()), static_cast<int>(m.eyebrows.size()),
                      static_cast<int>(m.eyelashes.size()), static_cast<int>(m.beards.size()));
        return std::string(b);
    };

    Caption(f.T("卡片列出本包可单独切换的 3D 部件。画在皮肤上的眉妆可在「妆容」调整。","Cards count selectable 3D parts in each pack. Painted brows are under Makeup."));
    int idx = 0;
    // Card 0: original head
    if (PackCard(s, "##vanilla", nullptr, f.T("原版头部", "Original head"),
                 f.T("保留角色本来的样貌", "Keep the actor's own look"), "", equipped == nullptr, false, cw,
                 f.sess.fontTitle, f.T("使用中", "In use"), true))
    {
        if ((equipped || st.originalPartMask || snap.activeSavedHeadMissing) && f.HeavyActionAllowed()) {
            auto candidate=st;
            candidate.metaHeadEnabled=false;
            candidate.originalPartMask=0;
            if (snap.activeSavedHeadMissing) candidate.packId.clear();
            f.RequestHead(candidate,st);
        }
    }
    ++idx;
    for (const auto* c : match) {
        if (idx % 2 == 1) ImGui::SameLine(0.0f, gap);
        const bool sel = (c == equipped);
        const std::string title = f.en ? c->meta.displayNameEn : c->meta.displayNameZh;
        const std::string subt = f.en ? c->meta.subtitleEn : c->meta.subtitleZh;
        if (PackCard(s, c->meta.packId.c_str(), reinterpret_cast<ImTextureID>(c->thumbSrv.Get()), title, subt, modulesOf(c->meta),
                     sel, false, cw, f.sess.fontTitle, f.T("使用中", "In use")))
        {
            if (!sel && f.HeavyActionAllowed()) {
                auto candidate=st;
                candidate.ApplyPackDefaults(c->meta,false);
                candidate.metaHeadEnabled=true;
                f.RequestHead(candidate,st,metahead_fw::StudioHistoryAction::edit,true);
            }
        }
        if (ImGui::IsItemHovered() && !c->meta.author.empty()) {
            const auto& author = !f.en && !c->meta.authorZh.empty() ? c->meta.authorZh : c->meta.author;
            ImGui::SetItemTooltip("%s %s", f.T("作者：", "Author:"), author.c_str());
        }
        ++idx;
    }

    if (equipped) {
        SectionTitle(s, f.T("头模肖像", "Portrait"), f.T("画廊缩略图", "Gallery thumbnail"));
        if (Button(s, "##capP", f.T("用当前画面拍摄肖像", "Capture from current view"), BtnKind::Secondary)) {
            f.bridge.PushCapturePortraitFromRender(equipped->meta.packId,f.snap.activeFid,f.snap.studioSession);
            f.sess.SetToast(f.T("正在读取当前画面", "Capturing the scene"));
        }
        if (equipped->hasUserPortraitOverride) {
            ImGui::SameLine(0.0f, 8.0f * s);
            if (Button(s, "##rstP", f.T("恢复默认肖像", "Restore default"), BtnKind::Ghost) && f.HeavyActionAllowed(1.0)) {
                f.bridge.PushResetPortraitFromRender(equipped->meta.packId,f.snap.activeFid,f.snap.studioSession);
                f.sess.SetToast(f.T("正在恢复默认肖像", "Restoring the default portrait"));
            }
        }
    }

    if (!other.empty()) {
        SectionTitle(s, f.T("其他性别", "Other gender"), f.T("仅预览 · 其毛发模块可在「毛发」中混搭", "Preview only · their grooms are shared"));
        const float cw2 = std::floor((ImGui::GetContentRegionAvail().x - gap * 2.0f) / 3.0f);
        int j = 0;
        for (const auto* c : other) {
            if (j % 3 != 0) ImGui::SameLine(0.0f, gap);
            const bool male = (c->meta.gender == "male");
            const std::string title = f.en ? c->meta.displayNameEn : c->meta.displayNameZh;
            (void)PackCard(s, (std::string("x_") + c->meta.packId).c_str(), reinterpret_cast<ImTextureID>(c->thumbSrv.Get()), title,
                           male ? f.T("男性头模", "Male head") : f.T("女性头模", "Female head"), "", false, true, cw2, f.sess.fontTitle, nullptr);
            if (ImGui::IsItemHovered()) {
                ImGui::SetItemTooltip("%s", male ? f.T("适用于男性角色：在游戏中对准一名男性 NPC 后按热键打开 Studio 即可使用", "For male actors: aim at a male NPC and open the Studio")
                                                 : f.T("适用于女性角色：在游戏中对准一名女性 NPC 后按热键打开 Studio 即可使用", "For female actors: aim at a female NPC and open the Studio"));
            }
            ++j;
        }
    }
    Gap(s, 12.0f);
}

// Modular (pack-contributed) groom list
inline bool ModularGroomList(StudioFrame& f, const char* id, const std::vector<metahead_fw::ModularGroomEntry>& pool,
                             std::string& ioKey, const metahead_fw::ActorCustomizationState& undoSnap,
                             bool stageUndo = true)
{
    ImGui::PushID(id);
    bool picked = false;
    if (pool.empty()) {
        Caption(f.T("已安装的头模包没有提供这一类的模块。", "No installed pack provides this category."));
        ImGui::PopID();
        return false;
    }
    for (std::size_t i = 0; i < pool.size(); ++i) {
        const auto& g = pool[i];
        const bool sel = metahead_fw::MultiPackRegistry::EqualsCI(g.groomKey, ioKey) ||
                         metahead_fw::MultiPackRegistry::EqualsCI(g.groomId, ioKey);
        const std::string owner = f.en ? g.ownerPackNameEn : g.ownerPackNameZh;
        const bool cross = !f.st.packId.empty() && g.ownerPackId != f.st.packId;
        ImGui::PushID(static_cast<int>(i));
        if (OptionRow(f.s, "##g", f.en ? g.displayNameEn : g.displayNameZh, owner.empty() ? g.ownerPackId : owner, sel,
                      cross ? f.T("跨头模", "Cross-pack") : nullptr))
        {
            if (!sel) {
                if (stageUndo) f.sess.PushUndo(undoSnap);
                ioKey = g.groomKey;
                picked = true;
            }
        }
        if (cross && ImGui::IsItemHovered()) {
            ImGui::SetItemTooltip("%s", f.T("来自其他头模包，会自动贴合当前头型", "From another pack; automatically conformed to this head"));
        }
        ImGui::PopID();
    }
    ImGui::PopID();
    return picked;
}

// External (load-order) groom browser with search + virtualised list
inline bool ExternalGroomRows::update(const std::shared_ptr<const metahead_fw::StudioStaticCatalog>& owner,
                                     const std::vector<metahead_fw::ExternalGroomOption>& pool,
                                     std::string_view search, bool genderFilter, bool wantMale)
{
    if (owner && catalog.lock() == owner && source == &pool &&
        query == search && filterGender == genderFilter && male == wantMale) return false;
    catalog = owner;
    source = &pool;
    query = search;
    filterGender = genderFilter;
    male = wantMale;
    genderTotal = 0;
    indices.clear();
    indices.reserve(pool.size());
    for (std::size_t i = 0; i < pool.size(); ++i) {
        const auto& option = pool[i];
        if (filterGender && (male ? !option.isMale : !option.isFemale)) continue;
        ++genderTotal;
        if (query.empty() || detail::MatchSubCI(option.displayName, query) ||
            detail::MatchSubCI(option.editorID, query) || detail::MatchSubCI(option.pluginName, query))
            indices.push_back(i);
    }
    return true;
}

inline bool ExternalGroomList(StudioFrame& f, const char* id, const char* hint, char (&filter)[64],
                              const std::vector<metahead_fw::ExternalGroomOption>& pool, std::string& ioPlugin,
                              std::uint32_t& ioFid, std::string& ioEditorId, const metahead_fw::ActorCustomizationState& undoSnap,
                              bool genderFilter = true,bool stageUndo = true)
{
    ImGui::PushID(id);
    const float s = f.s;
    bool picked = false;
    const bool wantMale = (f.actor.genderCode == "male");
    // Search field
    {
        const float W = ImGui::GetContentRegionAvail().x;
        const ImVec2 p0 = ImGui::GetCursorScreenPos();
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(30.0f * s, 8.0f * s));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 9.0f * s);
        ImGui::PushStyleColor(ImGuiCol_Border, ImGui::ColorConvertU32ToFloat4(theme::kLine));
        ImGui::SetNextItemWidth(W);
        ImGui::InputTextWithHint("##search", hint, filter, sizeof(filter));
        ImGui::PopStyleColor();
        ImGui::PopStyleVar(2);
        DrawIcon(ImGui::GetWindowDrawList(), Icon::Search, ImVec2(p0.x + 15.0f * s, p0.y + ImGui::GetItemRectSize().y * 0.5f), 8.0f * s, theme::kText3, s);
    }
    auto& filtered = f.sess.externalRows;
    filtered.update(f.snap.sharedCatalog, pool, filter, genderFilter, wantMale);
    const auto& rows = filtered.indices;
    const auto genderTotal = filtered.genderTotal;
    char cnt[96]{};
    std::snprintf(cnt, sizeof(cnt), f.T("显示 %d / %d 项 · 每项标有来源插件", "Showing %d / %d · Source plugin shown on each row"), static_cast<int>(rows.size()), static_cast<int>(genderTotal));
    Gap(s, 2.0f);
    Caption(cnt);

    const float rowH = std::round(38.0f * s);
    const float listH = std::min(static_cast<float>(std::max<std::size_t>(rows.size(), 1u)) * rowH + 8.0f * s, 300.0f * s);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
    ImGui::BeginChild("##list", ImVec2(0.0f, listH), ImGuiChildFlags_None, ImGuiWindowFlags_None);
    if (rows.empty()) {
        Caption(filter[0] ? f.T("没有符合搜索条件的部件", "No parts match this search") :
                            f.T("当前启用的插件没有提供适用部件", "No applicable parts in enabled plugins"));
    } else {
        ImGuiListClipper clip;
        clip.Begin(static_cast<int>(rows.size()), rowH);
        while (clip.Step()) {
            for (int i = clip.DisplayStart; i < clip.DisplayEnd; ++i) {
                const auto* o = &pool[rows[static_cast<std::size_t>(i)]];
                const bool sel = (o->pluginName == ioPlugin && o->localFormID == ioFid);
                ImGui::PushID(i);
                const std::string title = o->displayName.empty() ? o->editorID : o->displayName;
                if (OptionRow(s, "##e", title, o->pluginName, sel)) {
                    if (!sel) {
                        if (stageUndo) f.sess.PushUndo(undoSnap);
                        ioPlugin = o->pluginName;
                        ioFid = o->localFormID;
                        ioEditorId = o->editorID;
                        picked = true;
                    }
                }
                if (ImGui::IsItemHovered()) ImGui::SetItemTooltip("%s\n%s", o->editorID.c_str(), o->pluginName.c_str());
                ImGui::PopID();
            }
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopID();
    return picked;
}

inline void FacialHairColorSection(StudioFrame& f, const metahead_fw::ActorCustomizationState& undo) {
    const float s = f.s;
    auto& st = f.st;
    static constexpr Swatch kFacial[5] = {
        { "纯黑",   "Jet black",  0.118f, 0.108f, 0.102f },
        { "深灰黑", "Charcoal",   0.155f, 0.155f, 0.165f },
        { "深褐棕", "Dark brown", 0.175f, 0.128f, 0.095f },
        { "栗棕色", "Chestnut",   0.245f, 0.145f, 0.100f },
        { "银灰色", "Silver",     0.420f, 0.425f, 0.440f }
    };
    SectionTitle(s, f.T("眉毛与胡须颜色", "Brow & beard colour"));
    if (ToggleRow(s, "##fhc", f.T("单独设置颜色", "Use a separate colour"), f.T("关闭时眉毛跟随当前发色，胡须使用自身底色", "When off, brows follow hair and beards use their own colour"),
                  &st.customFacialHairColorEnabled))
    {
        f.sess.PushUndo(undo);
        f.Edit();
    }
    if (st.customFacialHairColorEnabled) {
        Gap(s, 2.0f);
        if (SwatchRow(s, "##fsw", kFacial, 5, st.facialHairColorRGB, f.en, f.ColorUndo(undo))) f.Edit();
        Gap(s, 6.0f);
    }
    if (st.eyebrowMode == 0u || st.beardMode == 0u) {
        f.Slider(undo, { "bSilv", f.T("花白比例", "Grey ratio"), "0%", "100%", 0.0f, 1.0f, 0.0f, "%.2f",
                         f.T("逐根混入银白毛发", "Mixes in individual grey fibres") },
                 &st.beardSilverRatio);
    }
}

inline void DrawHairFitControls(StudioFrame& f,const metahead_fw::ActorCustomizationState& undo) {
    auto& st=f.st;
    const float s=f.s;
    const auto& snap=f.snap;
    if (SectionTitle(s, f.T("贴合与防穿模", "Fit & anti-clip"),
                     f.T("三维缩放、偏移与颅骨表面防穿模自修", "3-axis scale, offset & cranial anti-clip"),
                     st.hairMode == 0u ? f.T("恢复作者贴合", "Restore authored fit") : f.T("复位", "Reset")))
    {
        f.sess.PushUndo(undo);
        st.ResetHairFit();
        f.Edit();
    }
    {
        const float availW = ImGui::GetContentRegionAvail().x;
        const float gapW = 8.0f * s;
        const float halfW = std::max(80.0f * s, std::floor((availW - gapW) * 0.5f));
        const BtnKind dragKind = f.sess.hairViewportDragMode ? BtnKind::Primary : BtnKind::Secondary;
        if (Button(s, "##hairDragMode",
                   f.sess.hairViewportDragMode
                       ? f.T("正在直拖调发（点击退出）", "Stage hair drag ON (click to exit)")
                       : f.T("鼠标直拖调发（左侧画面拖拽）", "Direct mouse-drag hair on stage"),
                   dragKind, ImVec2(availW, 0.0f)))
        {
            f.sess.hairViewportDragMode = !f.sess.hairViewportDragMode;
            f.sess.SetToast(f.sess.hairViewportDragMode
                ? f.T("已开启直拖调发：左键平移上下左右 · 右键前后与俯仰 · Shift+滚轮缩放",
                      "Stage hair drag ON: L-drag X/Z · R-drag Y/Pitch · Shift+Wheel scale")
                : f.T("已恢复常规镜头与转头拖拽", "Restored camera & head drag"));
        }
        Gap(s, 4.0f);
        if (Button(s, "##hfExpand", f.T("增加头皮留隙", "Increase scalp clearance"), BtnKind::Secondary, ImVec2(halfW, 0.0f))) {
            f.sess.PushUndo(undo);
            st.hairSkullPushOut = std::clamp(st.hairSkullPushOut + 0.28f, 0.0f, 2.50f);
            f.Edit();
            f.sess.SetToast(f.T("已增加内层发片与头皮的间距", "Increased inner scalp clearance"));
        }
        ImGui::SameLine(0.0f, gapW);
        if (Button(s, "##hfTighten", f.T("减少头皮留隙", "Reduce scalp clearance"), BtnKind::Secondary, ImVec2(halfW, 0.0f))) {
            f.sess.PushUndo(undo);
            st.hairSkullPushOut = std::clamp(st.hairSkullPushOut - 0.28f, 0.0f, 2.50f);
            f.Edit();
            f.sess.SetToast(f.T("已减少内层留隙", "Reduced inner scalp clearance"));
        }
        Gap(s, 4.0f);
    }
    {
        const float availW = ImGui::GetContentRegionAvail().x;
        const float gapW = 8.0f * s;
        const float halfW = std::max(80.0f * s, std::floor((availW - gapW) * 0.5f));
        if (st.hairMode==1u || (st.hairMode==0u && !st.selectedModularHairKey.empty())) {
            if (Button(s, "##hfAuto", f.T("智能匹配头型", "Auto-fit skull"), BtnKind::Secondary, ImVec2(halfW, 0.0f))) {
                if (f.bridge.PushHairFitFromRender(metahead_fw::HairFitCommand::measure,snap,st)) f.sess.fitUndo=st;
            }
            ImGui::SameLine(0.0f, gapW);
        }
        if (st.metaHeadEnabled && Button(s, "##hfSaveDef", f.T("存为这组默认", "Save this pairing"), BtnKind::Secondary, ImVec2(halfW, 0.0f))) {
            f.bridge.PushHairFitFromRender(metahead_fw::HairFitCommand::save,snap,st);
        }
        if (st.metaHeadEnabled && st.hairMode==1 &&
            Button(s,"##loadStyleFit",f.T("采用已保存的贴合","Apply saved fit"),BtnKind::Secondary)) {
            if (f.bridge.PushHairFitFromRender(metahead_fw::HairFitCommand::load,snap,st)) f.sess.fitUndo=st;
        }
        if (st.metaHeadEnabled && st.hairMode==1 && snap.legacyFitAvailable &&
            Button(s,"##hfLegacy",f.T("试用旧版贴合", "Try legacy fit"),BtnKind::Secondary)) {
            if (f.bridge.PushHairFitFromRender(metahead_fw::HairFitCommand::importLegacy,snap,st)) f.sess.fitUndo=st;
        }
        Gap(s, 4.0f);
    }
    const float defPush = 0.f;
    f.Slider(undo, { "hfSkullPush", f.T("防穿模外推", "Anti-clip push"), "0", "+2.5", 0.0f, 2.50f, defPush, "%.2f",
                     f.T("沿实时颅骨表面法向外推深入皮肤的内层发片，保持外层蓬松度", "Pushes penetrating inner scalp/bangs cleanly outside the live cranial surface") },
             &st.hairSkullPushOut);
    f.Slider(undo, { "hfScale",  f.T("整体缩放", "Uniform scale"), f.T("收小", "Smaller"), f.T("放大", "Larger"), 0.70f, 1.35f, 1.0f, "%.2f", nullptr }, &st.hairFitScale);
    f.Slider(undo, { "hfScaleX", f.T("左右宽度", "Width X"),       f.T("收窄", "Narrow"),  f.T("加宽", "Wide"),   0.70f, 1.35f, 1.0f, "%.2f", nullptr }, &st.hairFitScaleX);
    f.Slider(undo, { "hfScaleY", f.T("前后深度", "Depth Y"),       f.T("收浅", "Shallow"), f.T("加深", "Deep"),   0.70f, 1.35f, 1.0f, "%.2f", nullptr }, &st.hairFitScaleY);
    f.Slider(undo, { "hfScaleZ", f.T("顶部高度", "Height Z"),      f.T("压平", "Flat"),    f.T("增高", "Tall"),   0.70f, 1.35f, 1.0f, "%.2f", nullptr }, &st.hairFitScaleZ);
    f.Slider(undo, { "hfOffX",   f.T("左右偏移", "Offset X"),      f.T("偏左", "Left"),    f.T("偏右", "Right"),  -5.0f, 5.0f,  0.0f, "%+.2f", nullptr }, &st.hairFitOffsetX);
    f.Slider(undo, { "hfOffY",   f.T("前后偏移", "Offset Y"),      f.T("靠后", "Back"),    f.T("靠前", "Forward"),-6.0f, 6.0f,  0.0f, "%+.2f", nullptr }, &st.hairFitOffsetY);
    f.Slider(undo, { "hfOffZ",   f.T("高低偏移", "Offset Z"),      f.T("压低", "Lower"),   f.T("抬高", "Higher"), -6.0f, 6.0f,  0.0f, "%+.2f", nullptr }, &st.hairFitOffsetZ);
    f.Slider(undo, { "hfPitch",  f.T("俯仰倾角", "Pitch angle"),   f.T("前倾", "Fwd"),     f.T("后仰", "Back"),  -25.0f, 25.0f, 0.0f, "%+.1f", nullptr }, &st.hairFitPitchDeg);
    f.Slider(undo, { "hfYaw", f.T("水平转向", "Yaw"), f.T("向左", "Left"), f.T("向右", "Right"), -45.f, 45.f, 0.f, "%+.1f",
                     f.T("绕头顶的竖轴转动整顶发型", "Turn the hairstyle around the vertical axis") }, &st.hairFitYawDeg);
    f.Slider(undo, { "hfRoll", f.T("左右侧倾", "Roll"), f.T("左倾", "Left"), f.T("右倾", "Right"), -30.f, 30.f, 0.f, "%+.1f",
                     f.T("绕前后轴倾斜整顶发型", "Tilt the hairstyle around the front-to-back axis") }, &st.hairFitRollDeg);
}

inline void DrawExternalBrowFit(StudioFrame& f,const metahead_fw::ActorCustomizationState& undo) {
    auto& fit=f.st.browFit;
    SectionTitle(f.s,f.T("眉毛贴合","Brow placement"));
    if (Button(f.s,"##resetBrowFit",f.T("恢复眉毛原始位置与大小","Reset brow placement"),BtnKind::Secondary)) {
        f.sess.PushUndo(undo);
        fit={};
        f.Edit();
    }
    f.Slider(undo,{"bf_scale",f.T("整体大小","Overall size"),"","",0.6f,1.5f,1.0f,"%.2f",nullptr},&fit.scale);
    f.Slider(undo,{"bf_width",f.T("左右宽度","Width"),"","",0.65f,1.45f,1.0f,"%.2f",nullptr},&fit.width);
    f.Slider(undo,{"bf_depth",f.T("前后厚度","Depth"),"","",0.65f,1.45f,1.0f,"%.2f",nullptr},&fit.depth);
    f.Slider(undo,{"bf_height",f.T("上下高度","Height"),"","",0.65f,1.45f,1.0f,"%.2f",nullptr},&fit.height);
    f.Slider(undo,{"bf_x",f.T("左右偏移","Move sideways"),"","",-2.0f,2.0f,0.0f,"%+.2f",nullptr},&fit.x);
    f.Slider(undo,{"bf_y",f.T("前后偏移","Move forward or back"),"","",-2.0f,2.0f,0.0f,"%+.2f",nullptr},&fit.y);
    f.Slider(undo,{"bf_z",f.T("上下偏移","Move up or down"),"","",-2.0f,2.0f,0.0f,"%+.2f",nullptr},&fit.z);
    f.Slider(undo,{"bf_pitch",f.T("俯仰倾角","Pitch"),"","",-30.0f,30.0f,0.0f,"%+.1f",nullptr},&fit.pitch);
    f.Slider(undo,{"bf_yaw",f.T("水平转向","Yaw"),"","",-30.0f,30.0f,0.0f,"%+.1f",nullptr},&fit.yaw);
    f.Slider(undo,{"bf_roll",f.T("左右侧倾","Roll"),"","",-30.0f,30.0f,0.0f,"%+.1f",nullptr},&fit.roll);
}

inline void DrawOriginalGrooms(StudioFrame& f) {
    using State=metahead_fw::ActorCustomizationState;
    auto& st=f.st;
    const State before=st;
    const char* categories[]={f.T("发型","Hair"),f.T("眉毛","Brows"),f.T("胡须","Beard")};
    const int previous=f.sess.groomSubTab==3 ? 2 : std::min(f.sess.groomSubTab,1);
    const int hit=Segmented(f.s,"##originalKind",categories,3,previous,ImGui::GetContentRegionAvail().x);
    const int selected=hit>=0 ? hit : previous;
    f.sess.groomSubTab=selected==2 ? 3 : selected;
    const auto bit=selected==0 ? State::originalHair : selected==1 ? State::originalBrow : State::originalBeard;
    const auto& pool=selected==0 ? f.snap.ExternalHairs() : selected==1 ? f.snap.ExternalEyebrows() : f.snap.ExternalBeards();
    auto& plugin=selected==0 ? st.externalHairPlugin : selected==1 ? st.externalEyebrowPlugin : st.externalBeardPlugin;
    auto& id=selected==0 ? st.externalHairLocalFormID : selected==1 ? st.externalEyebrowLocalFormID : st.externalBeardLocalFormID;
    auto& editor=selected==0 ? st.externalHairEditorID : selected==1 ? st.externalEyebrowEditorID : st.externalBeardEditorID;
    auto& filter=selected==0 ? f.sess.externalHairFilterBuf : selected==1 ? f.sess.externalEyebrowFilterBuf : f.sess.externalBeardFilterBuf;
    const bool active=(st.originalPartMask&bit)!=0;
    std::string chosen=active ? plugin : "", ed=active ? editor : "";
    std::uint32_t local=active ? id : 0;
    Caption(f.T("保留原脸。列表列出原版及你已启用模组的部件。不同头型、发际线和骨骼会影响贴合，可先试戴，再点匹配。",
                "Keep the original face. Parts come from the game and enabled mods. Head shape, hairlines and rigs may differ. Try a style first, then fit it."));
    if (selected==0) Caption(f.T("占用头部装备栏的假发请在游戏物品栏穿戴。","Equip armor-slot wigs in the game inventory."));
    if (active && Button(f.s,"##origPartReset",f.T("恢复角色原有的这项部件","Restore actor's original part"),BtnKind::Secondary)) {
        st.originalPartMask &= ~bit;
        f.RequestHead(st,before);
        return;
    }
    if (ExternalGroomList(f,"##originalParts",f.T("搜索名称或来源插件","Search name or plugin"),filter,pool,chosen,local,ed,before,selected!=2,false)) {
        plugin=chosen;id=local;editor=ed;
        st.packId.clear();
        st.originalPartMask|=bit;
        if (selected==0) {st.hairMode=1;st.ResetHairFit();}
        else if (selected==1) {st.eyebrowMode=1;st.browFit={};}
        else st.beardMode=1;
        st.SyncHairFlags();
        f.RequestHead(st,before);
        return;
    }
    if (selected==0 && active) DrawHairFitControls(f,before);
    if (selected==1 && active) DrawExternalBrowFit(f,before);
}

inline void DrawTabGrooms(StudioFrame& f) {
    const float s = f.s;
    const auto& snap = f.snap;
    auto& st = f.st;
    TabIntro(f, f.T("毛发", "Grooms"),
             f.T("选择 MetaHead 可以混搭头模包提供的部件。「原版与模组」会列出游戏自带以及你当前启用的其他模组提供的发型、眉毛和胡须。",
                 "Mix parts from installed MetaHead packs, or choose Game and mods to use hairstyles, brows and beards from the game and your enabled mods."));
    if (!f.isPackEquipped) {
        if (!f.actor.canEditOriginalParts) {
            Caption(f.T("原脸换件适用于成年的人类、精灵、兽人及兼容人形角色。","Original-face parts work on adult humanoid actors, including elves and orcs."));
            return;
        }
        DrawOriginalGrooms(f);
        return;
    }
    Caption(f.T("其他模组的头型、发际线和骨骼可能不同。外部发型可先试戴，点「匹配」后才会调整。",
                "Other mods may use a different head shape, hairline or rig. Try the external style first, then choose Fit to adjust it."));

    Gap(s, 8.0f);
    if (Button(s,"##packGrooms",f.T("采用本头模的默认毛发","Use this head pack's grooms"),BtnKind::Secondary)) {
        for (const auto& card : snap.Cards()) if (card.meta.packId==st.packId) {
            auto next=st;
            const auto& pack=card.meta;
            next.selectedModularHairKey=pack.defaultEquippedHairKey;
            next.selectedModularEyebrowKey=pack.defaultEquippedEyebrowKey;
            next.selectedModularEyelashKey=pack.defaultEquippedEyelashKey;
            next.selectedModularBeardKey=pack.defaultEquippedBeardKey;
            next.hairMode=next.selectedModularHairKey.empty() ? 2u : 0u;
            next.eyebrowMode=next.selectedModularEyebrowKey.empty() ? 2u : 0u;
            next.eyelashMode=next.selectedModularEyelashKey.empty() ? 1u : 0u;
            next.beardMode=next.selectedModularBeardKey.empty() ? 2u : 0u;
            next.SyncHairFlags();
            f.RequestHead(next,st);
            break;
        }
    }
    const char* subs[5] = { f.T("发型", "Hair"), f.T("眉毛", "Brows"), f.T("睫毛", "Lashes"), f.T("胡须", "Beard"), f.T("头饰", "Headgear") };
    const int hit = Segmented(s, "##groomSub", subs, 5, f.sess.groomSubTab, ImGui::GetContentRegionAvail().x);
    if (hit >= 0) f.sess.groomSubTab = hit;

    const metahead_fw::ActorCustomizationState undo = st;
    if (f.sess.browsingExternalTab!=f.sess.groomSubTab) f.sess.browsingExternalTab=-1;
    // Browsing changes only the displayed source. The actor keeps the confirmed
    // appearance until a specific row is selected and the game acknowledges it.
    auto showSource = [&](const char* id, const char* const* labels, std::uint32_t applied) {
        const int shown = f.sess.browsingExternalTab >= 0 ? 1 : static_cast<int>(applied);
        const int clicked = Segmented(s, id, labels, 3, shown, ImGui::GetContentRegionAvail().x);
        if (clicked == 1) f.sess.browsingExternalTab = f.sess.groomSubTab;
        else if (clicked >= 0) f.sess.browsingExternalTab = -1;
        return clicked;
    };
    auto externalList = [&](const char* id, int tab) {
        auto next = st;
        auto& mode = tab == 0 ? next.hairMode : tab == 1 ? next.eyebrowMode : next.beardMode;
        auto& plugin = tab == 0 ? next.externalHairPlugin : tab == 1 ? next.externalEyebrowPlugin : next.externalBeardPlugin;
        auto& local = tab == 0 ? next.externalHairLocalFormID : tab == 1 ? next.externalEyebrowLocalFormID : next.externalBeardLocalFormID;
        auto& editor = tab == 0 ? next.externalHairEditorID : tab == 1 ? next.externalEyebrowEditorID : next.externalBeardEditorID;
        auto& filter = tab == 0 ? f.sess.externalHairFilterBuf : tab == 1 ? f.sess.externalEyebrowFilterBuf : f.sess.externalBeardFilterBuf;
        const auto& pool = tab == 0 ? snap.ExternalHairs() : tab == 1 ? snap.ExternalEyebrows() : snap.ExternalBeards();
        if (mode != 1) { plugin.clear(); local = 0; editor.clear(); }
        if (ExternalGroomList(f, id, f.T("搜索部件名、来源插件名或 EditorID", "Search name, EditorID or plugin"),
                              filter, pool, plugin, local, editor, st, tab != 3, false)) {
            mode = 1;
            if (tab == 0) next.ResetHairFit();
            if (tab == 1) next.browFit={};
            next.SyncHairFlags();
            f.RequestHead(next, st);
        }
    };
    auto selectModule=[&](const auto& pool,std::string& key) {
        auto found=std::find_if(pool.begin(),pool.end(),[&](const auto& item){return item.groomKey==key;});
        if (found==pool.end()) found=std::find_if(pool.begin(),pool.end(),[&](const auto& item){return item.ownerPackId==st.packId;});
        if (found==pool.end()) found=pool.begin();
        if (found!=pool.end()) { key=found->groomKey; return true; }
        f.sess.SetToast(f.T("已安装的头模包没有这类 3D 部件","No installed head pack supplies this 3D part"));
        return false;
    };
    if (f.sess.groomSubTab == 0) {
        SectionTitle(s, f.T("来源", "Source"));
        const char* modes[3] = { f.T("MetaHead 模块", "MetaHead"), f.T("原版与模组", "Game and mods"), f.T("不显示头发", "None") };
        const int m = showSource("##hm", modes, st.hairMode);
        if (m >= 0 && m != 1 && static_cast<std::uint32_t>(m) != st.hairMode) {
            auto next = st;
            if (m==0 && !selectModule(snap.ModularHairs(),next.selectedModularHairKey)) return;
            next.hairMode = static_cast<std::uint32_t>(m);
            next.SyncHairFlags();
            if (m != 2) next.ResetHairFit();
            const bool loadFit = (m != 2 && !metahead_fw::SameHairFitTarget(undo, next));
            f.RequestHead(next, undo, metahead_fw::StudioHistoryAction::edit, loadFit);
        }
        const auto shownMode = f.sess.browsingExternalTab >= 0 ? 1u : st.hairMode;
        if (shownMode == 0u) {
            const auto& styles=snap.ModularHairs();
            const auto selected=std::find_if(styles.begin(),styles.end(),[&](const auto& entry){
                return entry.groomKey==snap.activeState.selectedModularHairKey;
            });
            const char* variant="";
            if (snap.activeState.hairMode==0 && selected!=styles.end() && selected->staticFallbackLocalFormID) {
                variant=snap.telemetry.fsmpActive ? f.T(" · 物理模型"," · Physics model") :
                                                    f.T(" · 静态模型"," · Static model");
            }
            char sub[80]{};
            std::snprintf(sub,sizeof(sub),f.T("%d 款%s","%d%s"),static_cast<int>(styles.size()),variant);
            SectionTitle(s, f.T("发型", "Hairstyle"), sub);
            auto next = st;
            if (ModularGroomList(f, "##mh", snap.ModularHairs(), next.selectedModularHairKey, undo, false)) {
                next.ResetHairFit();
                const bool loadFit = !metahead_fw::SameHairFitTarget(undo, next);
                f.RequestHead(next, undo, metahead_fw::StudioHistoryAction::edit, loadFit);
            }
        } else if (shownMode == 1u) {
            SectionTitle(s, f.T("原版和已启用模组中的发型", "Game and enabled mod hairstyles"));
            externalList("##eh", 0);
        } else {
            Gap(s, 6.0f);
            Caption(f.T("头发已隐藏，适合光头造型、佩戴假发或全覆式头盔。", "Hair hidden — for bald looks, wigs or full helmets."));
        }

        if (st.hairMode != 2u) {
            static constexpr Swatch kHair[5] = {
                { "纯黑",   "Espresso", 0.128f, 0.118f, 0.112f },
                { "深棕",   "Mocha",    0.160f, 0.120f, 0.092f },
                { "红棕",   "Auburn",   0.228f, 0.122f, 0.084f },
                { "冷灰黑", "Ash",      0.138f, 0.144f, 0.160f },
                { "浅金棕", "Blonde",   0.420f, 0.325f, 0.210f }
            };
            SectionTitle(s, f.T("发色", "Colour"));
            if (ToggleRow(s, "##hc", f.T("自定义发色", "Custom colour"), f.T("关闭时使用头模默认发色", "When off, uses the pack's default tint"),
                          &st.customHairColorEnabled))
            {
                f.sess.PushUndo(undo);
                f.Edit();
            }
            if (st.customHairColorEnabled) {
                Gap(s, 2.0f);
                if (SwatchRow(s, "##hsw", kHair, 5, st.hairColorRGB, f.en, f.ColorUndo(undo))) f.Edit();
                Gap(s, 6.0f);
            }
            if (st.hairMode == 0u) {
                f.Slider(undo, { "hRootD", f.T("发根加深", "Root depth"), f.T("浅", "Light"), f.T("深", "Deep"), 0.0f, 1.0f, 0.36f, "%.2f",
                                 f.T("控制发根区域暗度过渡", "Controls root darkening gradient") },
                         &st.hairRootDarkening);
                f.Slider(undo, { "hSilv", f.T("白发比例", "Grey ratio"), "0%", "100%", 0.0f, 1.0f, 0.0f, "%.2f",
                                 f.T("逐根混入银白发丝", "Mixes in individual grey strands") },
                         &st.hairSilverRatio);
            }
            DrawHairFitControls(f,undo);
        }
    } else if (f.sess.groomSubTab == 1) {
        SectionTitle(s, f.T("来源", "Source"));
        const char* modes[3] = { f.T("MetaHead 3D", "MetaHead 3D"), f.T("原版与模组", "Game and mods"), f.T("无眉毛", "None") };
        const int m = showSource("##bm", modes, st.eyebrowMode);
        if (m >= 0 && m != 1 && static_cast<std::uint32_t>(m) != st.eyebrowMode) {
            auto next = st;
            if (m==0 && !selectModule(snap.ModularEyebrows(),next.selectedModularEyebrowKey)) return;
            next.eyebrowMode = static_cast<std::uint32_t>(m);
            next.SyncHairFlags();
            f.RequestHead(next, undo);
        }
        const auto shownMode = f.sess.browsingExternalTab >= 0 ? 1u : st.eyebrowMode;
        if (shownMode == 0u) {
            SectionTitle(s, f.T("眉形", "Brow style"));
            auto next = st;
            if (ModularGroomList(f, "##mb", snap.ModularEyebrows(), next.selectedModularEyebrowKey, undo, false)) {
                f.RequestHead(next, undo);
            }
            f.Slider(undo, { "grBrowRoot", f.T("眉根加深", "Brow root depth"), f.T("浅", "Soft"), f.T("深", "Deep"), 0.0f, metahead_fw::kMaxBrowRootDarkening, metahead_fw::kDefaultBrowRootDarkening, "%.2f",
                             f.T("加深眉毛根部，保留眉梢的透光感", "Deepens eyebrow roots while keeping the tips light") },
                     &st.browRootDarkening);
            f.Slider(undo, { "grBrowAlpha", f.T("眉毛不透明度", "Brow opacity"), f.T("极浅", "Sheer"), f.T("浓厚", "Dense"), 0.05f, 3.50f, metahead_fw::kDefaultBrowAlphaScale, "%.2f",
                             f.T("控制眉毛整体透肤浓度，可从极浅淡眉调节至高密浓眉", "Controls overall eyebrow density from ultra-sheer to rich full coverage") },
                     &st.browAlphaScale);
        } else if (shownMode == 1u) {
            SectionTitle(s, f.T("原版和已启用模组中的眉毛", "Game and enabled mod brows"));
            externalList("##eb", 1);
            if (st.eyebrowMode==1u) DrawExternalBrowFit(f,undo);
        }
        FacialHairColorSection(f, undo);
    } else if (f.sess.groomSubTab == 2) {
        SectionTitle(s, f.T("来源", "Source"));
        const char* modes[2] = { f.T("MetaHead 3D 睫毛", "MetaHead 3D"), f.T("无睫毛", "None") };
        const int m = Segmented(s, "##lm", modes, 2, static_cast<int>(st.eyelashMode), ImGui::GetContentRegionAvail().x);
        if (m >= 0 && static_cast<std::uint32_t>(m) != st.eyelashMode) {
            auto next = st;
            if (m==0 && !selectModule(snap.ModularEyelashes(),next.selectedModularEyelashKey)) return;
            next.eyelashMode = static_cast<std::uint32_t>(m);
            next.SyncHairFlags();
            f.RequestHead(next, undo);
        }
        if (st.eyelashMode == 0u) {
            SectionTitle(s, f.T("睫毛款式", "Lash style"));
            auto next = st;
            if (ModularGroomList(f, "##ml", snap.ModularEyelashes(), next.selectedModularEyelashKey, undo, false)) {
                f.RequestHead(next, undo);
            }
        }
    } else if (f.sess.groomSubTab == 3) {
        SectionTitle(s, f.T("来源", "Source"));
        const char* modes[3] = { f.T("MetaHead 3D", "MetaHead 3D"), f.T("原版与模组", "Game and mods"), f.T("无胡须", "Clean shaven") };
        const int m = showSource("##fm", modes, st.beardMode);
        if (m >= 0 && m != 1 && static_cast<std::uint32_t>(m) != st.beardMode) {
            auto next = st;
            if (m==0 && !selectModule(snap.ModularBeards(),next.selectedModularBeardKey)) return;
            next.beardMode = static_cast<std::uint32_t>(m);
            next.SyncHairFlags();
            f.RequestHead(next, undo);
        }
        const auto shownMode = f.sess.browsingExternalTab >= 0 ? 1u : st.beardMode;
        if (shownMode == 0u) {
            SectionTitle(s, f.T("胡须款式", "Beard style"));
            auto next = st;
            if (ModularGroomList(f, "##mbd", snap.ModularBeards(), next.selectedModularBeardKey, undo, false)) {
                f.RequestHead(next, undo);
            }
            f.Slider(undo, { "bRootD", f.T("胡须根部加深", "Beard root depth"), f.T("浅", "Soft"), f.T("深", "Deep"), 0.0f, 1.0f, 0.34f, "%.2f",
                             f.T("控制胡须根部暗度过渡", "Controls shadow depth at the beard roots") },
                     &st.beardRootDarkening);
            f.Slider(undo, { "grBeardAlpha", f.T("胡须不透明度", "Beard opacity"), f.T("极浅", "Sheer"), f.T("浓厚", "Dense"), 0.05f, 3.50f, 1.00f, "%.2f",
                             f.T("控制胡须整体透肤浓度，可从胡茬浅影调节至浓密络腮胡", "Controls overall beard density from light stubble to rich full beard") },
                     &st.beardAlphaScale);
        } else if (shownMode == 1u) {
            SectionTitle(s, f.T("原版和已启用模组中的胡须", "Game and enabled mod beards"));
            externalList("##ebd", 3);
        }
        FacialHairColorSection(f, undo);
    } else {
        SectionTitle(s, f.T("戴头盔时的头发", "Hair under helmets"));
        const char* rules[3] = { f.T("自动", "Auto"), f.T("始终显示", "Always show"), f.T("始终隐藏", "Always hide") };
        const int r = Segmented(s, "##helm", rules, 3, static_cast<int>(st.helmetHairPolicy), ImGui::GetContentRegionAvail().x);
        if (r >= 0 && static_cast<std::uint32_t>(r) != st.helmetHairPolicy) {
            f.sess.PushUndo(undo);
            st.helmetHairPolicy = static_cast<std::uint32_t>(r);
            f.Edit();
        }
        Gap(s, 4.0f);
        Caption(f.T("自动：全覆式头盔会隐藏头发；头环、皇冠和耳饰保留头发。", "Auto: full helmets hide hair; circlets, crowns and earrings keep it."));
        if (SectionTitle(s, f.T("头饰跟随", "Accessory fit"), nullptr, f.T("复位", "Reset"))) {
            f.sess.PushUndo(undo);
            st.helmetHairPolicy = 0u;
            st.accessoryAutoTrackHead = true;
            st.accessoryFitScale = 1.0f;
            st.accessoryFitOffsetX = 0.0f;
            st.accessoryFitOffsetY = 0.0f;
            st.accessoryFitOffsetZ = 0.0f;
            st.accessoryFitPitchDeg = 0.0f;
            f.Edit(true);
            f.sess.SetToast(f.T("已复位头饰位置", "Accessory fit reset"));
        }
        if (ToggleRow(s, "##acc", f.T("头饰跟随 Meta 头部", "Accessories follow the head"),
                      f.T("耳环、头环、面具随头部转动并贴合新的头型", "Earrings, circlets and masks follow the head and its new shape"),
                      &st.accessoryAutoTrackHead))
        {
            f.sess.PushUndo(undo);
            f.Edit();
        }
        if (st.accessoryAutoTrackHead) {
            f.Slider(undo, { "accScale", f.T("大小", "Scale"), f.T("收小", "Smaller"), f.T("放大", "Larger"), 0.80f, 1.25f, 1.0f, "%.2f", nullptr }, &st.accessoryFitScale);
            f.Slider(undo, { "accOffX", f.T("左右", "Left / right"), f.T("偏左", "Left"), f.T("偏右", "Right"), -3.0f, 3.0f, 0.0f, "%+.2f", nullptr }, &st.accessoryFitOffsetX);
            f.Slider(undo, { "accOffY", f.T("前后", "Back / forward"), f.T("靠后", "Back"), f.T("靠前", "Forward"), -3.0f, 3.0f, 0.0f, "%+.2f", nullptr }, &st.accessoryFitOffsetY);
            f.Slider(undo, { "accOffZ", f.T("高低", "Down / up"), f.T("压低", "Down"), f.T("抬高", "Up"), -4.0f, 4.0f, 0.0f, "%+.2f", nullptr }, &st.accessoryFitOffsetZ);
            f.Slider(undo, { "accPitch", f.T("俯仰", "Pitch"), f.T("低头", "Down"), f.T("仰起", "Up"), -15.0f, 15.0f, 0.0f, "%+.1f\xC2\xB0", nullptr }, &st.accessoryFitPitchDeg);
        }
    }
    Gap(s, 12.0f);
}

inline void DrawTabSculpt(StudioFrame& f) {
    const float s = f.s;
    auto& st = f.st;
    TabIntro(f, f.T("塑形", "Sculpt"),
             f.T("调整头模轮廓。双击滑块恢复该项默认值。",
                 "Adjust the head shape. Double-click a slider to restore its own default."));
    if (!f.isPackEquipped) {
        Gap(s, 6.0f);
        if (Callout(s, "##noPack", f.T("当前是原版头部", "Original head in use"),
                    f.T("塑形只作用于 Meta 头部，请先在「头模」中换上一套头模。", "Sculpting applies to MetaHeads only. Equip a head pack first."),
                    theme::kBone, f.T("去选择头模", "Choose a head")))
        {
            f.sess.activeNavTab = kTabHeads;
        }
        return;
    }
    Gap(s, 8.0f);
    const char* groups[6] = { f.T("全部", "All"), f.T("头颈", "Head"), f.T("脸型", "Face"), f.T("眼眉", "Eyes"), f.T("鼻部", "Nose"), f.T("唇耳", "Lips / Ears") };
    const int g = Segmented(s, "##sg", groups, 6, f.sess.sculptFilterGroup, ImGui::GetContentRegionAvail().x);
    if (g >= 0) f.sess.sculptFilterGroup = g;

    const bool proportionChanged = !st.autoProportionEnabled;
    const bool collarChanged = std::abs(st.collarAntiClipTuck) > .003f;
    const bool muscleChanged = std::abs(st.neckMuscleStrength - 1.f) > .003f;
    const bool inclinationChanged = std::abs(st.neckInclinationDeg) > .003f;
    const int neckChanges = int(proportionChanged) + int(collarChanged) + int(muscleChanged) + int(inclinationChanged);
    const bool earChanged = std::abs(st.earApertureDeg) > .003f;
    int totalMod = neckChanges + int(earChanged);
    for (std::size_t i = 0; i < metahead_fw::kChannelMeta.size(); ++i) {
        if (std::abs(st.sculptWeights[metahead_fw::kChannelMeta[i].index]) > 0.004f) ++totalMod;
    }
    Gap(s, 8.0f);
    {
        char lbl[64]{};
        std::snprintf(lbl, sizeof(lbl), f.T("仅显示已修改（%d）", "Modified only (%d)"), totalMod);
        if (Chip(s, "##onlyMod", lbl, f.sess.sculptOnlyModified)) f.sess.sculptOnlyModified = !f.sess.sculptOnlyModified;
        const char* rstAll = f.T("全部复位", "Reset all");
        const float bw = detail::TextSize(rstAll, detail::BodyPx()).x + 28.0f * s;
        ImGui::SameLine();
        ImGui::SetCursorPosX(ImGui::GetWindowContentRegionMax().x - bw);
        if (Button(s, "##rstAll", rstAll, BtnKind::Ghost, ImVec2(bw, std::round(28.0f * s)), totalMod == 0)) {
            f.sess.PushUndo(st);
            st.sculptWeights.fill(0.0f);
            st.earApertureDeg = 0.f;
            st.ResetNeckControls();
            f.Edit();
            f.sess.SetToast(f.T("已恢复全部塑形默认值", "All sculpt sliders reset"));
        }
    }

    const metahead_fw::ActorCustomizationState undo = st;
    for (std::uint32_t grp = 0; grp <= 4u; ++grp) {
        if (f.sess.sculptFilterGroup != 0 && static_cast<std::uint32_t>(f.sess.sculptFilterGroup - 1) != grp) continue;
        int nMod = grp == 0u ? neckChanges : int(grp == 4u && earChanged);
        for (const auto& cm : metahead_fw::kChannelMeta) {
            if (cm.groupIndex == grp && std::abs(st.sculptWeights[cm.index]) > 0.004f) ++nMod;
        }
        if (f.sess.sculptOnlyModified && nMod == 0) continue;
        ImGui::PushID(static_cast<int>(grp));
        char sub[48]{};
        if (nMod > 0) std::snprintf(sub, sizeof(sub), f.T("已调整 %d 项", "%d changed"), nMod);
        if (SectionTitle(s, f.en ? metahead_fw::kSculptGroupTitlesEn[grp] : metahead_fw::kSculptGroupTitlesZh[grp],
                         nMod > 0 ? sub : nullptr, nMod > 0 ? f.T("复位", "Reset") : nullptr))
        {
            f.sess.PushUndo(undo);
            for (const auto& cm : metahead_fw::kChannelMeta) {
                if (cm.groupIndex == grp) st.sculptWeights[cm.index] = 0.0f;
            }
            if (grp == 0u) st.ResetNeckControls();
            if (grp == 4u) st.earApertureDeg = 0.f;
            f.Edit();
        }
        if (grp == 0u) {
            if ((!f.sess.sculptOnlyModified || proportionChanged) && ToggleRow(s, "##autoProp", f.T("沿用原角色头颈比例", "Match original head and neck"),
                          st.hasCapturedOrigHeadMetrics && st.origHeadMetrics.neckLength>0.f
                              ? f.T("已测量原角色的头部大小、颈长和颈围。下方滑块可在此基础上微调。", "Original head size, neck length and neck girth measured. The sliders adjust this fit.")
                              : f.T("按可用尺寸匹配原角色。尚未测得原颈长，可用下方滑块调整。", "Matches available original measurements. Original neck length is unavailable. Use the sliders to adjust."),
                          &st.autoProportionEnabled))
            {
                f.sess.PushUndo(undo);
                f.Edit();
            }
            if (!f.sess.sculptOnlyModified || collarChanged) f.Slider(undo, { "collarTuck", f.T("衣领防穿模收束", "Collar anti-clip"),
                             f.T("关闭", "Off"), f.T("强力收束", "Strong"), 0.0f, 2.0f, 0.0f, "%.2f",
                             f.T("穿戴高领服装或盔甲时向内收束下颈壁（默认 0.00 保持完整自然颈形，仅在穿透高领时调高）",
                                 "Tucks covered lower-neck skin inward for tight high-collar outfits (default 0.00 preserves full natural neck contour)") },
                     &st.collarAntiClipTuck);
            if (!f.sess.sculptOnlyModified || inclinationChanged) {
                ImGui::BeginDisabled(!st.geometryEngineEnabled);
                f.Slider(undo, { "neckInclination", f.T("颈部前后倾", "Neck inclination"),
                    f.T("后倾", "Backward"), f.T("前倾", "Forward"), -10.f, 10.f, 0.f, "%+.1f°",
                    f.T("以当前身体的领口为基准，前后调整头部的位置。双击恢复自动接颈。",
                        "Adjusts head carriage relative to the fitted collar. Double-click to restore the automatic fit.") },
                    &st.neckInclinationDeg);
                ImGui::EndDisabled();
            }
            if (!f.sess.sculptOnlyModified || muscleChanged) {
                const auto& cards=f.snap.Cards();
                const auto card=std::find_if(cards.begin(),cards.end(),[&](const auto& c){return c.meta.packId==st.packId;});
                const bool supported=card!=cards.end() && card->hasNeckMusclePsd;
                ImGui::BeginDisabled(!supported || !st.geometryEngineEnabled);
                f.Slider(undo, { "neckMus", f.T("颈肌动态强度", "Dynamic neck muscles"),
                             f.T("关闭", "Off"), f.T("显著", "Strong"), 0.0f, 2.0f, 1.0f, "%.2f",
                             f.T("左键拖动画面让角色转头，再调节强度观察颈肌起伏。正视时颈肌放松。双击恢复 1.00。",
                                 "Drag the portrait to turn the head, then adjust strength to compare neck muscle relief. Muscles relax at rest. Double-click to restore 1.00.") },
                     &st.neckMuscleStrength);
                ImGui::EndDisabled();
                if (!supported) Caption(f.T("这款头模没有动态颈肌数据。","This head pack has no dynamic neck muscle data."));
                else if (!st.geometryEngineEnabled) Caption(f.T("在设置的高级选项中开启几何引擎后即可调整。","Enable the geometry engine in advanced settings to adjust this control."));
                else if (f.snap.poseLocked) Caption(f.T("当前动作控制头部。动作结束后可预览转头。","The current animation controls the head. Turn preview resumes when it ends."));
                else Caption(f.T("正视时调节会短暂转头，随后回正。左键拖动画面可保持角度对照。",
                                 "Adjusting from neutral briefly turns the head. Drag the portrait to hold a comparison angle."));
            }
        }
        if (grp == 4u && (!f.sess.sculptOnlyModified || earChanged)) {
            const auto& cards = f.snap.Cards();
            const auto card = std::find_if(cards.begin(), cards.end(), [&](const auto& c){ return c.meta.packId == st.packId; });
            const bool ready = card != cards.end() && card->hasEarAperture && st.geometryEngineEnabled;
            ImGui::BeginDisabled(!ready);
            f.Slider(undo, { "earAperture", f.T("耳廓开合", "Ear opening"),
                     f.T("向外张", "Open"), f.T("向内收", "Tuck"),
                     agy_m3::kEarOpenLimit, agy_m3::kEarCloseLimit, 0.f, "%+.1f°",
                     f.T("正值让耳廓更贴近头侧，负值向外张。双击恢复这颗头的默认耳形。",
                         "Positive angles tuck the ears toward the head. Negative angles open them. Double-click to restore this head's neutral ears.") },
                     &st.earApertureDeg);
            ImGui::EndDisabled();
        }
        for (std::size_t i = 0; i < metahead_fw::kChannelMeta.size(); ++i) {
            const auto& cm = metahead_fw::kChannelMeta[i];
            if (cm.groupIndex != grp) continue;
            if (f.sess.sculptOnlyModified && std::abs(st.sculptWeights[cm.index]) <= 0.004f) continue;
            const auto& ce = metahead_fw::kChannelMetaEn[i];
            f.Slider(undo, { cm.id, f.en ? ce.label : cm.labelZh, f.en ? ce.poleNeg : cm.poleNegZh, f.en ? ce.polePos : cm.polePosZh,
                             cm.minVal, cm.maxVal, 0.0f, "%+.2f", nullptr },
                     &st.sculptWeights[cm.index]);
        }
        ImGui::PopID();
    }
    if (f.sess.sculptOnlyModified && totalMod == 0) {
        Gap(s, 10.0f);
        Caption(f.T("还没有修改任何塑形参数。", "No sculpt sliders have been changed yet."));
    }
    Gap(s, 12.0f);
}

inline void DrawTabSkin(StudioFrame& f) {
    const float s = f.s;
    const auto& snap = f.snap;
    auto& st = f.st;
    TabIntro(f, f.T("肤色与妆容", "Skin & makeup"),
             f.T("头部肤色会自动匹配角色身体；彩妆在素颜底肤上分层叠加，保留真实毛孔。",
                 "Head skin automatically matches the body; makeup layers over the bare skin and keeps pores visible."));

    metahead_fw::PackRegistryEntry def{};
    bool hasDef = false;
    const metahead_fw::StudioPackCardView* card = nullptr;
    for (const auto& c : snap.Cards()) {
        if (c.meta.packId == st.packId) { def = c.meta; hasDef = true; card = &c; break; }
    }
    const metahead_fw::ActorCustomizationState undo = st;

    if (!f.isPackEquipped) {
        if (Callout(s,"##makeupNoHead",f.T("当前是原版头部","Original head in use"),
                f.T("先在头模页装配一个 Meta 头部，再调整肤色和妆容。","Equip a Meta head before editing its skin and makeup."),
                theme::kBone,f.T("去选择头模","Choose a head"))) f.sess.activeNavTab=kTabHeads;
        return;
    }
    const char* pages[] = {f.T("肤色","Skin"),f.T("唇颊","Lips/cheeks"),f.T("眼眉","Eyes/brows"),
                           f.T("修容","Contour"),f.T("图层","Layers")};
    const int page=Segmented(s,"##mkSub",pages,5,f.sess.skinSubTab,ImGui::GetContentRegionAvail().x);
    if (page>=0) f.sess.skinSubTab=page;
    Gap(s,6.f);
    if (f.sess.skinSubTab==0) {
        if (SectionTitle(s, f.T("肤色", "Skin"), nullptr, f.T("重新匹配", "Re-match")) && f.HeavyActionAllowed(0.8)) {
            f.Edit(true);
            f.sess.SetToast(f.T("已请求重新匹配身体肤色与接颈", "Body colour and collar refresh requested"));
        }
        if (ToggleRow(s, "##autoSkin", f.T("自动匹配身体肤色", "Match body skin automatically"),
                      f.T("开启时跟随身体，关闭时使用头模本色。两种模式都可以化妆。", "Choose body-matched or authored face colour. Makeup works with either."),
                      &st.autoSkinEnabled))
        {
            f.sess.PushUndo(undo);
            f.Edit(true);
        }
        f.Slider(undo, { "skinBias", f.T("面部明暗", "Face brightness"), f.T("偏暗", "Darker"), f.T("偏亮", "Brighter"), -0.35f, 0.35f, 0.0f, "%+.3f",
                         f.T("在身体肤色匹配结果上微调面部明暗", "Offsets the matched face brightness") },
                 &st.skinLightnessBias);

    }
    SectionTitle(s, f.T("彩妆", "Makeup"));
    {
        const float gap = std::round(8.0f * s);
        const float bw = std::floor((ImGui::GetContentRegionAvail().x - gap) * 0.5f);
        bool anyCustom = false;
        for (const auto& csl : st.customMakeupSlots) {
            if (!csl.textureId.empty() && csl.strength > 0.02f) anyCustom = true;
        }
        const bool bare = st.lipTintStrength < 0.02f && st.eyeshadowStrength < 0.02f && st.eyelinerStrength < 0.02f &&
                          st.blushStrength < 0.02f && st.noseContourStrength < 0.02f && st.faceContourStrength < 0.02f &&
                          st.underEyeStrength < 0.02f && st.highlightStrength < 0.02f && st.browOpacity < 0.02f && std::abs(st.lipGlossBoost-1.f)<.01f &&
                          (st.builtinDecalSlot == 0u || st.builtinDecalAlpha < 0.02f) && !anyCustom;
        if (Button(s, "##bare", bare ? f.T("无妆（当前）", "Bare skin (current)") : f.T("清除妆容", "Clear makeup"), BtnKind::Secondary, ImVec2(bw, 0))) {
            f.sess.PushUndo(undo);
            st.ClearMakeupToBareSkin();
            f.Edit();
            f.sess.SetToast(f.T("已清除全部妆容参数", "Makeup cleared"));
        }
        ImGui::SameLine(0.0f, gap);
        if (Button(s, "##defMk", f.T("头模默认妆容", "Pack default"), BtnKind::Secondary, ImVec2(bw, 0))) {
            f.sess.PushUndo(undo);
            if (hasDef) {
                st.ResetMakeupToPackDefaults(def);
            } else {
                st.ClearMakeupToBareSkin();
                st.lipTintStrength = 0.68f; st.eyeshadowStrength = 0.56f; st.eyelinerStrength = 0.76f; st.blushStrength = 0.34f; st.lipGlossBoost = 1.25f;
            }
            f.Edit();
            const bool defIsBare = hasDef && def.defaultBrowOpacity < .02f && (def.defaultDecalSlot == 0 || def.defaultDecalAlpha < .02f) && def.defaultLipTintStrength < 0.02f && def.defaultEyeshadowStrength < 0.02f &&
                                   def.defaultEyelinerStrength < 0.02f && def.defaultBlushStrength < 0.02f && std::abs(def.defaultLipGlossBoost-1.f)<.01f;
            f.sess.SetToast(defIsBare ? f.T("已恢复头模默认（无妆素颜）", "Pack default (bare skin) restored")
                                      : f.T("已恢复头模默认妆容", "Pack default makeup restored"));
        }
        Gap(s, 6.0f);
    }

    auto makeupRow = [&](const char* sliderId, const char* colId, const char* label, float* strength, float maxS, float defS, float autoOn, float rgb[3], const char* helpTxt = nullptr) {
        ImGui::PushID(sliderId);
        const float dot = std::round(24.0f * s);
        const float W = ImGui::GetContentRegionAvail().x;
        const ImVec2 p0 = ImGui::GetCursorScreenPos();
        const float wSl = W - dot - 12.0f * s;
        ImGui::BeginGroup();
        ImGui::PushItemWidth(wSl);
        ImGuiWindow* win = ImGui::GetCurrentWindow();
        const float savedMax = win->WorkRect.Max.x;
        const float savedCMax = win->ContentRegionRect.Max.x;
        win->WorkRect.Max.x = p0.x + wSl;
        win->ContentRegionRect.Max.x = p0.x + wSl;
        const float oldStrength=*strength;
        f.Slider(undo, { sliderId, label, f.T("淡", "Light"), f.T("浓", "Strong"), 0.0f, maxS, defS, "%.2f", helpTxt }, strength);
        if(rgb==st.browTintRGB && *strength>0 && *strength!=oldStrength && st.browStyle>=4u) st.browStyle=0u;
        win->WorkRect.Max.x = savedMax;
        win->ContentRegionRect.Max.x = savedCMax;
        ImGui::PopItemWidth();
        ImGui::EndGroup();
        const ImVec2 after = ImGui::GetCursorScreenPos();
        ImGui::SetCursorScreenPos(ImVec2(p0.x + W - dot, p0.y + (36.0f * s - dot) * 0.5f));
        auto undoFn = f.ColorUndo(undo);
        if (ColorDot(s, colId, rgb, dot, undoFn, f.T("点击调色", "Pick colour"))) {
            if (*strength < 0.05f) *strength = autoOn;
            if (rgb == st.browTintRGB) { st.browTintStrength=1.f; if(st.browStyle>=4u) st.browStyle=0u; }
            f.Edit();
        }
        ImGui::SetCursorScreenPos(after);
        ImGui::Dummy(ImVec2(W, 0.0f));
        ImGui::PopID();
    };

    const float dLip = hasDef ? def.defaultLipTintStrength : 0.68f;
    const float dSh  = hasDef ? def.defaultEyeshadowStrength : 0.56f;
    const float dLn  = hasDef ? def.defaultEyelinerStrength : 0.76f;
    const float dBl  = hasDef ? def.defaultBlushStrength : 0.34f;
    const float dGl  = hasDef ? def.defaultLipGlossBoost : 1.25f;

    if (f.sess.skinSubTab == 1) {
        // 1. Lips (`0..4.0` + 4 styles + gloss)
        makeupRow("mkLipStr", "##mkLipCol", f.T("唇彩浓度", "Lip tint"), &st.lipTintStrength, 4.00f, dLip, 0.80f, st.lipTintRGB);
        if (card && card->hasMakeupStyles) {
            const char* lipStyles[4] = { f.T("全涂", "Full"), f.T("内侧渐变", "Gradient"), f.T("唇峰强调", "Cupid"), f.T("边缘扩涂", "Overline") };
            const int ls = Segmented(s, "##mkLipSty", lipStyles, 4, static_cast<int>(st.lipStyle), ImGui::GetContentRegionAvail().x, std::round(28.0f * s));
            if (ls >= 0 && static_cast<std::uint32_t>(ls) != st.lipStyle) {
                f.sess.PushUndo(undo);
                st.lipStyle = static_cast<std::uint32_t>(ls);
                if (st.lipTintStrength < 0.05f) st.lipTintStrength = std::max(dLip, 0.75f);
                f.Edit();
            }
        }
        f.Slider(undo, { "lipGloss", f.T("唇部光泽", "Lip gloss"), f.T("哑光", "Matte"), f.T("亮面", "Glossy"), 0.10f, 3.50f, dGl, "%.2f", nullptr }, &st.lipGlossBoost);
        Gap(s, 4.0f);

        // 4. Blush (`0..4.0` + 4 styles)
        makeupRow("mkBlushStr", "##mkBlushCol", f.T("腮红浓度", "Blush"), &st.blushStrength, 4.00f, dBl, 0.65f, st.blushRGB);
        if (card && card->hasMakeupStyles) {
            const char* blStyles[4] = { f.T("颧部居中", "Center"), f.T("眼下横向", "Under-eye"), f.T("颧侧斜向", "Angled"), f.T("鼻梁横扫", "Across-nose") };
            const int bl = Segmented(s, "##mkBlushSty", blStyles, 4, static_cast<int>(st.blushStyle), ImGui::GetContentRegionAvail().x, std::round(28.0f * s));
            if (bl >= 0 && static_cast<std::uint32_t>(bl) != st.blushStyle) {
                f.sess.PushUndo(undo);
                st.blushStyle = static_cast<std::uint32_t>(bl);
                if (st.blushStrength < 0.05f) st.blushStrength = std::max(dBl, 0.60f);
                f.Edit();
            }
        }
        Gap(s, 4.0f);

    } else if (f.sess.skinSubTab == 2) {
        // 2. Eyeshadow (`0..4.0` + 4 styles + shimmer)
        makeupRow("mkEyeShStr", "##mkEyeShCol", f.T("眼影浓度", "Eyeshadow"), &st.eyeshadowStrength, 4.00f, dSh, 0.80f, st.eyeshadowRGB);
        if (card && card->hasMakeupStyles) {
            const char* esStyles[4] = { f.T("基础晕染", "Classic"), f.T("眼窝截断", "Cut-crease"), f.T("外眼角加深", "Outer-V"), f.T("烟熏晕染", "Smokey") };
            const int es = Segmented(s, "##mkEyeShSty", esStyles, 4, static_cast<int>(st.eyeshadowStyle), ImGui::GetContentRegionAvail().x, std::round(28.0f * s));
            if (es >= 0 && static_cast<std::uint32_t>(es) != st.eyeshadowStyle) {
                f.sess.PushUndo(undo);
                st.eyeshadowStyle = static_cast<std::uint32_t>(es);
                if (st.eyeshadowStrength < 0.05f) st.eyeshadowStrength = std::max(dSh, 0.75f);
                f.Edit();
            }
        }
        if (f.Slider(undo, { "mkEyeShim", f.T("眼影光泽", "Lid shimmer"), f.T("哑光", "Matte"), f.T("珠光", "Shimmer"), 0.0f, 3.00f, 0.0f, "%.2f", nullptr }, &st.eyeshadowShimmer) && st.eyeshadowShimmer > 0 && st.eyeshadowStrength < .05f) {
            st.eyeshadowStrength = .75f; f.Edit();
        }
        Gap(s, 4.0f);

        // 3. Eyeliner (`0..4.0` + 4 styles, full RGB color support)
        makeupRow("mkEyeLnStr", "##mkEyeLnCol", f.T("眼线浓度", "Eyeliner"), &st.eyelinerStrength, 4.00f, dLn, 0.90f, st.eyelinerRGB,
                  f.T("支持黑色、深棕及白色等自定义颜色眼线", "Supports dark inks as well as white, gold and custom coloured liners"));
        if (card && card->hasMakeupStyles) {
            const char* lnStyles[4] = { f.T("标准外延", "Wing"), f.T("内眼线", "Tight"), f.T("全包眼线", "Full"), f.T("下睑加深", "Lower") };
            const int ln = Segmented(s, "##mkEyeLnSty", lnStyles, 4, static_cast<int>(st.eyelinerStyle), ImGui::GetContentRegionAvail().x, std::round(28.0f * s));
            if (ln >= 0 && static_cast<std::uint32_t>(ln) != st.eyelinerStyle) {
                f.sess.PushUndo(undo);
                st.eyelinerStyle = static_cast<std::uint32_t>(ln);
                if (st.eyelinerStrength < 0.05f) st.eyelinerStrength = std::max(dLn, 0.85f);
                f.Edit();
            }
            if (st.eyelinerStyle == 2u)
                f.Slider(undo, { "mkLowerLiner", f.T("下眼线浓淡", "Lower lash line"), f.T("只画上睑", "Upper only"), f.T("完整包围", "Full surround"),
                                 0.0f, 1.0f, hasDef ? def.defaultLowerLinerWeight : 1.0f, "%.2f", nullptr }, &st.lowerLinerWeight);
        }
        Gap(s, 4.0f);

        // 5. Optional 2D Brow Powder Overlay (`0..1.5` + 4 styles)
        if (card && card->hasBrowPowder) makeupRow("mkBrowOp", "##mkBrowCol", f.T("2D 眉粉底色", "Brow powder"), &st.browOpacity, 1.50f, 0.0f, 0.70f, st.browTintRGB,
                  f.T("在 3D 眉毛下方叠加柔和眉粉，或在关闭 3D 眉毛时单独使用", "Soft brow powder under 3D brows, or standalone 2D brows when 3D brows are off"));
        if (card && card->hasBrowPowder && st.browOpacity > 0.01f) {

            const char* brStyles[4] = { f.T("细弯眉", "Arched"), f.T("平直眉", "Straight"), f.T("上扬眉", "Angled"), f.T("标准眉", "Natural") };
            const int br = Segmented(s, "##mkBrowSty", brStyles, 4, static_cast<int>(std::min(st.browStyle, 3u)), ImGui::GetContentRegionAvail().x, std::round(28.0f * s));
            if (br >= 0 && static_cast<std::uint32_t>(br) != st.browStyle) {
                f.sess.PushUndo(undo);
                st.browStyle = static_cast<std::uint32_t>(br);
                f.Edit();
            }
        }
        const float dEyeCube = hasDef ? def.defaultEyeCubemapScale : 0.50f;
        if (SectionTitle(s, f.T("眼睛颜色与光学", "Eye colour & optics"), nullptr, f.T("复位", "Reset"))) {
            f.sess.PushUndo(undo);
            st.customEyeColorEnabled = false;
            st.eyeColorRGB[0] = 0.36f; st.eyeColorRGB[1] = 0.23f; st.eyeColorRGB[2] = 0.14f;
            st.eyeBrightness = 1.00f;
            st.scleraBrightness = 1.00f;
            st.eyeCubemapScale = dEyeCube;
            f.Edit();
        }
        {
            static constexpr Swatch kEyeSwatches[7] = {
                { "深棕",   "Chestnut", 0.36f, 0.23f, 0.14f },
                { "琥珀金", "Amber",    0.70f, 0.46f, 0.15f },
                { "翡翠绿", "Emerald",  0.16f, 0.52f, 0.30f },
                { "冰川蓝", "Glacier",  0.24f, 0.52f, 0.78f },
                { "银灰",   "Silver",   0.54f, 0.58f, 0.64f },
                { "紫罗兰", "Violet",   0.48f, 0.26f, 0.68f },
                { "绯红",   "Crimson",  0.68f, 0.14f, 0.16f }
            };
            if (ToggleRow(s, "##ec", f.T("自定义眼睛颜色", "Custom eye colour"),
                          f.T("关闭时使用头模默认虹膜颜色；开启后保留真实虹膜纹理与眼白", "When off, uses the pack's default iris colour; preserves real iris fibres and sclera"),
                          &st.customEyeColorEnabled))
            {
                f.sess.PushUndo(undo);
                f.Edit();
            }
            if (st.customEyeColorEnabled) {
                Gap(s, 2.0f);
                if (SwatchRow(s, "##esw", kEyeSwatches, 7, st.eyeColorRGB, f.en, f.ColorUndo(undo))) f.Edit();
                Gap(s, 6.0f);
            }
        }
        f.Slider(undo, { "eyeBr", f.T("虹膜亮度", "Iris brightness"), f.T("低", "Low"), f.T("高", "High"), 0.50f, 2.20f, 1.00f, "%.2f",
                         f.T("仅作用于当前角色 Meta 头部虹膜", "Affects MetaHead iris brightness only") },
                 &st.eyeBrightness);
        f.Slider(undo, { "eyeSclBr", f.T("巩膜亮度", "Sclera brightness"), f.T("低", "Low"), f.T("高", "High"), 0.55f, 1.45f, 1.00f, "%.2f",
                         f.T("调节眼白明暗以适配 ENB / 社区着色器 / 原版光照", "Adjusts sclera brightness across ENB, Community Shaders and Vanilla lighting") },
                 &st.scleraBrightness);
        f.Slider(undo, { "eyeCube", f.T("角膜反射强度", "Corneal reflection"), f.T("低", "Low"), f.T("高", "High"), 0.05f, 1.45f, dEyeCube, "%.2f",
                         f.T("调节角膜高光与环境反射强度", "Strength of corneal catchlight and environment reflection") },
                 &st.eyeCubemapScale);

    } else if (f.sess.skinSubTab == 3) {
        if (!card || !card->hasFaceContour) {
            ImGui::TextWrapped("%s",f.T("这款头包未提供修容遮罩，可在「纹饰」页加载自己的贴图。","This head has no contour masks. Custom overlays are available under Markings."));
            return;
        }
        Caption(f.T("基于面部三维结构的阴影修容与高光叠加，保留皮肤毛孔细节与颈部过渡。",
                    "3D-structure-guided contour & highlight layering that preserves pores and neck-seam continuity."));
        Gap(s, 4.0f);
        makeupRow("mkNoseStr", "##mkNoseCol", f.T("鼻根与鼻梁阴影", "Nose contour"), &st.noseContourStrength, 4.00f, 0.0f, 0.95f, st.noseContourRGB,
                  f.T("沿鼻根与鼻梁两侧晕染，中央鼻梁保留亮部", "Blend into the root and sidewalls while keeping the bridge crest clear"));
        makeupRow("mkFaceCtStr", "##mkFaceCtCol", f.T("颊侧与下颌阴影", "Face contour"), &st.faceContourStrength, 4.00f, 0.0f, 0.90f, st.faceContourRGB,
                  f.T("沿颧骨下方斜向晕染，到下颊逐渐减淡", "Sweep below the cheekbone, fading towards the lower cheek"));
        makeupRow("mkUnderEyeStr", "##mkUnderEyeCol", f.T("下睑结构阴影", "Under-eye shadow"), &st.underEyeStrength, 4.00f, 0.0f, 0.85f, st.underEyeRGB,
                  f.T("下眼睑沟槽与外眼角下方阴影加深", "Lower-lid crease and outer lower-canthus shadow"));
        makeupRow("mkHiLightStr", "##mkHiLightCol", f.T("面部高光强度", "Highlight"), &st.highlightStrength, 4.00f, 0.0f, 0.95f, st.highlightRGB,
                  f.T("沿鼻梁正面轻柔提亮", "Soft highlight along the bridge crest"));
        if (f.Slider(undo, { "mkHiGloss", f.T("高光反射度", "Highlight sheen"), f.T("柔光", "Satin"), f.T("亮面", "Glossy"), 0.0f, 3.00f, 0.75f, "%.2f", nullptr }, &st.highlightGloss) && st.highlightGloss > 0 && st.highlightStrength < .05f) {
            st.highlightStrength = .75f; f.Edit();
        }

    } else if (f.sess.skinSubTab == 4) {
        if (!snap.customMakeupReady) f.bridge.PushReloadCustomMakeupFromRender(false);
        SectionTitle(s, f.T("内置面部纹饰", "Built-in markings"));
        if (!card || !card->hasBuiltinMarkings) {
            ImGui::TextWrapped("%s",f.T("这款头包未提供内置纹饰，可在下方使用自己的妆容贴图。","This head has no built-in markings. You can add custom makeup below."));
        } else {
            const char* decStyles[4] = { f.T("无", "None"), f.T("额间纹饰", "Forehead"), f.T("面部战纹", "Warpaint"), f.T("颊侧纹饰", "Cheek mark") };
            const int ds = Segmented(s, "##mkDecalSty", decStyles, 4, static_cast<int>(std::min(st.builtinDecalSlot, 3u)), ImGui::GetContentRegionAvail().x, std::round(28.0f * s));
            if (ds >= 0 && static_cast<std::uint32_t>(ds) != st.builtinDecalSlot) {
                f.sess.PushUndo(undo);
                st.builtinDecalSlot = static_cast<std::uint32_t>(ds);
                if (ds > 0 && st.builtinDecalAlpha < 0.05f) st.builtinDecalAlpha = 0.92f;
                f.Edit();
            }
        }
        if (card && card->hasBuiltinMarkings && st.builtinDecalSlot > 0u) {
            f.Slider(undo, { "mkDecalAlpha", f.T("纹饰不透明度", "Marking opacity"), f.T("低", "Low"), f.T("高", "Full"), 0.0f, 1.00f, 0.92f, "%.2f", nullptr }, &st.builtinDecalAlpha);
        }
        SectionTitle(s,f.T("自定义妆容图层","Custom makeup layers"));
        Caption(f.T("先选图层，再选下方的妆容试戴。可叠加 4 层。自己的 PNG 或 DDS 放入 Data\\textures\\MetaHeadMakeup 或 MetaHeadUser\\CustomMakeup 后，点击「刷新图层库」。",
                    "Layer up to 4 custom .png / .dds makeup textures from Data\\textures\\MetaHeadMakeup or MetaHeadUser\\CustomMakeup."));
        Gap(s, 4.0f);
        {
            const float gap = std::round(8.0f * s);
            const float bw = std::floor((ImGui::GetContentRegionAvail().x - gap) * 0.5f);
            if (Button(s, "##cmReload", f.T("刷新图层库", "Reload library"), BtnKind::Secondary, ImVec2(bw, 0)) && f.HeavyActionAllowed(0.4)) {
                f.bridge.PushReloadCustomMakeupFromRender();
                f.sess.SetToast(f.T("正在刷新自定义妆容图层库…", "Reloading the custom makeup library…"));
            }
            ImGui::SameLine(0.0f, gap);
            if (Button(s, "##cmExportUv", f.T("导出 UV 参考图", "Export UV guide"), BtnKind::Secondary, ImVec2(bw, 0)) && f.HeavyActionAllowed(0.6)) {
                f.bridge.PushExportUvTemplateFromRender();
                f.sess.SetToast(f.T("正在导出 2048px UV 参考图…", "Exporting the 2048px UV guide…"));
            }
        }
        Gap(s, 6.0f);
        {
            const char* slotNames[4] = {
                f.T("图层 1", "Layer 1"),
                f.T("图层 2", "Layer 2"),
                f.T("图层 3", "Layer 3"),
                f.T("图层 4", "Layer 4")
            };
            const int selSlot = Segmented(s, "##cmSlot", slotNames, 4, std::clamp(f.sess.activeCustomSlot, 0, 3), ImGui::GetContentRegionAvail().x);
            if (selSlot >= 0) f.sess.activeCustomSlot = selSlot;
        }
        Gap(s, 6.0f);
        auto& sl = st.customMakeupSlots[static_cast<std::size_t>(std::clamp(f.sess.activeCustomSlot, 0, 3))];
        {
            const char* modeNames[4] = {
                f.T("Alpha 染色", "Tint mask"),
                f.T("RGBA 原色", "Full RGBA"),
                f.T("正片叠底阴影", "Multiply"),
                f.T("叠加提亮", "Highlight")
            };
            const int pm = Segmented(s, "##cmMode", modeNames, 4, static_cast<int>(std::min(sl.blendMode, 3u)), ImGui::GetContentRegionAvail().x, std::round(28.0f * s));
            if (pm >= 0 && static_cast<std::uint32_t>(pm) != sl.blendMode) {
                f.sess.PushUndo(undo);
                sl.blendMode = static_cast<std::uint32_t>(pm);
                f.Edit();
            }
        }
        Gap(s, 4.0f);
        ImGui::BeginDisabled(sl.textureId.empty());
        makeupRow("cmSlotStr", "##cmSlotCol", f.T("图层强度", "Layer strength"), &sl.strength, 4.00f, 1.00f, 1.00f, sl.tintRGB);
        f.Slider(undo, { "cmSlotGloss", f.T("图层光泽", "Layer gloss"), f.T("哑光", "Matte"), f.T("亮面", "Glossy"), -0.50f, 3.00f, 0.0f, "%+.2f", nullptr }, &sl.glossBoost);
        ImGui::EndDisabled();
        Gap(s, 4.0f);

        if (OptionRow(s, "##cmNone", f.T("无（关闭当前图层）", "None (disable this layer)"), "", sl.textureId.empty())) {
            if (!sl.textureId.empty()) {
                f.sess.PushUndo(undo);
                sl.textureId.clear();
                sl.strength = 0.0f;
                f.Edit();
            }
        }
        if (!snap.customMakeupReady && snap.CustomMakeupCatalog().empty()) {
            Caption(f.T("正在读取妆容图层…","Loading makeup layers…"));
        } else if (snap.CustomMakeupCatalog().empty()) {
            Caption(f.T("当前目录暂无自定义贴图，可点击上方「导出 UV 参考图」制作。",
                        "No custom makeup textures found yet. Click \"Export UV guide\" above to create one."));
        } else {
            for (std::size_t ci = 0; ci < snap.CustomMakeupCatalog().size(); ++ci) {
                const auto& item = snap.CustomMakeupCatalog()[ci];
                const bool isSel = metahead_fw::MultiPackRegistry::EqualsCI(sl.textureId, item.id);
                char rowId[32]{};
                std::snprintf(rowId, sizeof(rowId), "##cmItem%zu", ci);
                const std::string& label = f.en ? item.displayNameEn : item.displayNameZh;
                if (OptionRow(s, rowId, label, item.id, isSel)) {
                    f.sess.PushUndo(undo);
                    sl.textureId  = item.id;
                    sl.blendMode  = std::min(item.defaultMode, 3u);
                    sl.strength   = std::clamp(item.defaultStrength, 0.15f, 4.00f);
                    sl.glossBoost = std::clamp(item.defaultGlossBoost, -0.50f, 3.00f);
                    for (int k = 0; k < 3; ++k) sl.tintRGB[k] = std::clamp(item.defaultTintRGB[k], 0.0f, 1.0f);
                    f.Edit();
                }
            }
        }
    }

    if (f.sess.skinSubTab != 4) return;
    SectionTitle(s, f.T("战纹与纹身", "Warpaint & tattoos"));
    Caption(f.T("自动读取角色已装备的原版战纹与 RaceMenu 纹身，并投影到 Meta 头部上。", "Equipped warpaint and RaceMenu overlays are read automatically and projected onto the MetaHead."));
    Gap(s, 4.0f);
    f.Slider(undo, { "cnFe", f.T("跨颈过渡", "Neck blend"), f.T("锐利", "Crisp"), f.T("柔和", "Soft"), 0.15f, 0.90f, 0.52f, "%.2f",
                     f.T("身体纹身延伸到脖子时的过渡柔和度", "Softness where body tattoos cross the neck seam") },
             &st.bodyTatFeather);
    Gap(s, 12.0f);
}

inline void DrawTabLight(StudioFrame& f) {
    const float s = f.s;
    TabIntro(f, f.T("光影", "Lighting"),
             f.T("主光、辅光和轮廓光跟随当前角色，灯光也会照到衣服和近处物体。",
                 "The key, fill and rim lights follow this character and can also illuminate clothing and nearby objects."));
    auto& lc = f.sess.workingLightCfg;
    ImGui::PushID(static_cast<int>(f.snap.activeFid));
    ImGui::PushID(static_cast<int>(f.snap.studioSession));
    bool dirty = false;
    const int cur = lc.enabled ? lc.presetIndex : metahead_fw::StudioLightConfig::kPresetOff;

    SectionTitle(s, f.T("预设", "Presets"));
    const char* names[6] = { f.T("柔光", "Soft"), f.T("暖调肖像", "Warm portrait"), f.T("冷调电影", "Cool cinema"),
                             f.T("伦勃朗", "Rembrandt"), f.T("平光验色", "Flat check"), f.T("仅环境光", "Game light") };
    const float gap = std::round(10.0f * s);
    const float tw = std::floor((ImGui::GetContentRegionAvail().x - gap * 2.0f) / 3.0f);
    const float th = std::round(74.0f * s);
    for (int i = 0; i < 6; ++i) {
        if (i % 3 != 0) ImGui::SameLine(0.0f, gap);
        else if (i > 0) Gap(s, 2.0f);
        metahead_fw::StudioLightConfig pv{};
        pv.ApplyPreset(i);
        char id[16]{};
        std::snprintf(id, sizeof(id), "##lp%d", i);
        if (LightTile(s, id, names[i], pv, cur == i, tw, th)) {
            lc.ApplyPreset(i);
            dirty = true;
        }
    }

    if (ToggleRow(s,"##keepActorLight",f.T("关闭工作台后，灯光继续跟随此角色","Keep lights on this character after closing Studio"),
        f.T("游戏中灯随角色转身，设置随存档保存。关闭此项仅保留编辑预览。选择「仅环境光」可立即关灯。",
            "In game, lights turn with this character. The setting is saved. Turn it off for preview only, or choose Game light to switch lights off now."),&lc.keepInGame)) {
        if (lc.keepInGame && !lc.enabled) lc.ResumeLighting();
        dirty=true;
    }
    if (lc.enabled && f.snap.lightCfg.enabled) {
        if (f.snap.sceneLightsUnavailable) {
            ImGui::TextWrapped("%s",f.T("当前游戏版本缺少场景灯所需的地址库条目。","The address library for this game version is missing scene-light entries."));
        } else if (f.snap.awaitingSceneLights) {
            ImGui::TextWrapped("%s",f.T("正在等待游戏将灯光加入当前场景。","Waiting for the game to register the lights in this scene."));
        }
    }
    const bool presetChanged=dirty;
    SectionTitle(s, f.T("强度", "Intensity"));
    if (f.LightSlider({ "keyInt", f.T("主光", "Key"), f.T("弱", "Low"), f.T("强", "High"), 0.0f, 2.8f, lc.kComfortKey, "%.2f", nullptr }, &lc.intensity)) { lc.enabled = true; dirty = true; }
    if (f.LightSlider({ "fillInt", f.T("辅光", "Fill"), f.T("弱", "Low"), f.T("强", "High"), 0.0f, 2.0f, lc.kComfortFill, "%.2f", nullptr }, &lc.fillIntensity)) { lc.enabled = true; dirty = true; }
    if (f.LightSlider({ "rimInt", f.T("轮廓光", "Rim"), f.T("弱", "Low"), f.T("强", "High"), 0.0f, 2.4f, lc.kComfortRim, "%.2f", nullptr }, &lc.rimIntensity)) { lc.enabled = true; dirty = true; }

    SectionTitle(s, f.T("主光方向", "Key direction"));
    if (f.LightSlider({ "keyAzim", f.T("水平角度", "Angle"), f.T("偏右", "Right"), f.T("偏左", "Left"), -180.0f, 180.0f, 38.0f, "%+.0f\xC2\xB0", nullptr }, &lc.keyAzimuthDeg)) { lc.enabled = true; dirty = true; }
    if (f.LightSlider({ "keyElev", f.T("仰角", "Elevation"), f.T("低", "Low"), f.T("高", "High"), -85.0f, 85.0f, 16.0f, "%+.0f\xC2\xB0", nullptr }, &lc.keyElevation)) { lc.enabled = true; dirty = true; }

    SectionTitle(s, f.T("颜色", "Colour"));
    {
        const float dot = std::round(26.0f * s);
        const char* labels[3] = { f.T("主光", "Key"), f.T("辅光", "Fill"), f.T("轮廓光", "Rim") };
        float* cols[3] = { lc.colorRGB, lc.fillColorRGB, lc.rimColorRGB };
        const float colW = std::floor(ImGui::GetContentRegionAvail().x / 3.0f);
        const ImVec2 base = ImGui::GetCursorScreenPos();
        for (int i = 0; i < 3; ++i) {
            ImGui::SetCursorScreenPos(ImVec2(base.x + colW * static_cast<float>(i), base.y));
            char id[16]{};
            std::snprintf(id, sizeof(id), "##lc%d", i);
            if (ColorDot(s, id, cols[i], dot, nullptr, labels[i])) { lc.enabled = true; dirty = true; }
            const float px = detail::BodyPx() * 0.88f;
            const ImVec2 ls = detail::TextSize(labels[i], px);
            detail::Text(ImGui::GetWindowDrawList(), ImVec2(base.x + colW * static_cast<float>(i) + dot + 10.0f * s, base.y + (dot - ls.y) * 0.5f), theme::kText2, labels[i], px);
        }
        ImGui::SetCursorScreenPos(ImVec2(base.x, base.y + dot + 4.0f * s));
        ImGui::Dummy(ImVec2(1.0f, 0.0f));
    }
    if (dirty) {
        if (!presetChanged) lc.presetIndex=-1;
        if (const auto request=f.bridge.PushLightConfigFromRender(lc,f.snap)) f.sess.lastLightRequest=request;
    }
    ImGui::PopID();
    ImGui::PopID();
    Gap(s, 12.0f);
}

inline void DrawTabSystem(StudioFrame& f) {
    const float s = f.s;
    const auto& snap = f.snap;
    auto& st = f.st;
    auto& sess = f.sess;
    ImGuiIO& io = ImGui::GetIO();
    TabIntro(f, f.T("设置", "Settings"), f.T("呼出热键、界面语言、手柄操作与高级引擎选项。", "Studio hotkey, UI language, controller input and advanced engine options."));

    if (!snap.extensionActions.empty()) {
        SectionTitle(s, f.T("扩展工具", "Extension tools"));
        for (const auto& [token,label]:snap.extensionActions) {
            const std::string id="##extension"+std::to_string(token);
            if (Button(s,id.c_str(),label.c_str(),BtnKind::Secondary))
                f.bridge.PushExtensionAction(token,snap.activeFid,snap.studioSession);
        }
    }
    // Hotkey
    SectionTitle(s, f.T("呼出热键", "Studio hotkey"));
    {
        bool capturing = f.bridge.IsHotkeyCaptureActive() && !f.bridge.IsCapturingDiagnosticKey();
        if (f.bridge.IsHotkeyCaptureActive()) {
            if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
                f.bridge.SetHotkeyCaptureFromRender(false);
                capturing = false;
                sess.SetToast(f.T("已取消录制", "Recording cancelled"));
            } else {
                for (int ki = static_cast<int>(ImGuiKey_NamedKey_BEGIN); ki < static_cast<int>(ImGuiKey_NamedKey_END); ++ki) {
                    const ImGuiKey key = static_cast<ImGuiKey>(ki);
                    if (!ImGui::IsKeyPressed(key, false)) continue;
                    std::uint32_t dik = 0u, vk = 0u;
                    if (metahead_fw::MapImGuiKeyToDikAndVk(key, dik, vk)) {
                        metahead_fw::StudioHotkeyBinding hk{};
                        hk.dik = dik;
                        hk.vk = vk;
                        hk.shift = io.KeyShift;
                        hk.ctrl = io.KeyCtrl;
                        hk.alt = io.KeyAlt;
                        if (!metahead_fw::IsAllowedStudioHotkey(hk)) {
                            sess.SetToast(f.T("F5 和 F9 用于快速存读档。请选择其他键，或加上组合键。",
                                              "F5 and F9 are reserved for saves. Choose another key or add a modifier."));
                            break;
                        }
                        f.bridge.PushCapturedKey(hk);
                        capturing = false;
                        break;
                    }
                }
            }
        }
        const std::string cur = metahead_fw::FormatStudioHotkeyLabel(snap.studioHotkey);
        const float px = detail::BodyPx();
        const ImVec2 ks = detail::TextSize(cur.c_str(), px);
        const float kh = std::round(34.0f * s);
        const float kw = std::max(kh * 1.4f, ks.x + 28.0f * s);
        const ImVec2 p0 = ImGui::GetCursorScreenPos();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(ImVec2(p0.x, p0.y + 2.0f * s), ImVec2(p0.x + kw, p0.y + kh + 2.0f * s), IM_COL32(0, 0, 0, 80), 8.0f * s);
        dl->AddRectFilled(p0, ImVec2(p0.x + kw, p0.y + kh), IM_COL32(40, 40, 44, 255), 8.0f * s);
        dl->AddRect(p0, ImVec2(p0.x + kw, p0.y + kh), theme::kLineStrong, 8.0f * s, 0, 1.0f);
        detail::Text(dl, ImVec2(p0.x + (kw - ks.x) * 0.5f, p0.y + (kh - ks.y) * 0.5f), theme::kText, cur.c_str(), px);
        ImGui::Dummy(ImVec2(kw, kh));
        ImGui::SameLine(0.0f, 10.0f * s);
        const char* recordLabel = f.T("录制新热键", "Record hotkey");
        const char* captureLabel = f.T("请按下新键…", "Press a key…");
        const char* recLbl = capturing ? captureLabel : recordLabel;
        const float recordWidth = std::ceil(std::max(detail::TextSize(recordLabel,px).x,detail::TextSize(captureLabel,px).x) + 30.f*s);
        if (Button(s, "##recHk", recLbl, capturing ? BtnKind::Primary : BtnKind::Secondary, ImVec2(recordWidth, kh))) {
            f.bridge.SetHotkeyCaptureFromRender(!capturing);
        }
        const char* resetLabel = f.T("恢复 F2", "Reset to F2");
        const float rightSpace=ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x - ImGui::GetItemRectMax().x;
        if (rightSpace >= detail::TextSize(resetLabel,px).x + 36.f*s) ImGui::SameLine(0.0f,6.f*s);
        if (Button(s, "##rstHk", resetLabel, BtnKind::Ghost, ImVec2(0, kh))) {
            const metahead_fw::StudioHotkeyBinding defHk{ 0x3Cu, 0x71u, false, false, false };
            f.bridge.PushHotkeyChangeFromRender(defHk);
            f.bridge.SetHotkeyCaptureFromRender(false);
        }
        if (capturing) Caption(f.T("按 Esc 可取消录制。","Press Esc to cancel recording."));
        Gap(s, 4.0f);
        Caption(f.T("支持 Ctrl / Shift / Alt 组合键；会自动避开 F5 / F9 快速存读档。", "Ctrl / Shift / Alt combinations supported; bare F5 / F9 are blocked to protect quicksave / quickload."));
    }

    SectionTitle(s,f.T("本地诊断","Local diagnostics"));
    const bool recording=snap.telemetry.diagRecordingActive;
    if (Button(s,"##diagCap",recording ? f.T("停止并保存录制","Stop and save recording") : f.T("开始录制诊断","Start recording diagnostics"),
        BtnKind::Secondary) && f.HeavyActionAllowed(.3)) f.bridge.PushTriggerDiagCaptureFromRender();
    Caption(f.T("仅在录制期间写入本机。记录游戏中的角色、镜头和渲染状态。下次启动时关闭。","During recording only, character, camera and rendering diagnostics are written locally. Recording is off at every launch."));
    if (!snap.telemetry.lastDiagPath.empty()) Caption(snap.telemetry.lastDiagPath.c_str());
    const std::string binding=snap.diagnosticKey.dik ? metahead_fw::FormatStudioHotkeyLabel(snap.diagnosticKey) : f.T("未绑定","Unbound");
    Caption((std::string(f.T("诊断快捷键  ","Recording shortcut  "))+binding).c_str());
    if (Button(s,"##diagKey",f.bridge.IsCapturingDiagnosticKey() ? f.T("请按下新键…","Press a key…") : f.T("设置诊断快捷键","Set recording shortcut"),BtnKind::Secondary))
    {
        if (f.bridge.IsCapturingDiagnosticKey()) f.bridge.SetHotkeyCaptureFromRender(false);
        else f.bridge.CaptureDiagnosticKey();
    }
    if (snap.diagnosticKey.dik) {
        ImGui::SameLine();
        if (Button(s,"##diagUnbind",f.T("解除绑定","Unbind"),BtnKind::Ghost)) { f.bridge.SetHotkeyCaptureFromRender(false); f.bridge.SetDiagnosticKeyFromRender({0,0}); }
    }
    // Language & Controller
    SectionTitle(s, f.T("界面语言与输入", "Language & Input"));
    {
        if (sess.chineseFontAvailable) {
            const char* langs[2] = { "简体中文", "English" };
            const int l = Segmented(s, "##lang", langs, 2, sess.langEn ? 1 : 0, std::min(ImGui::GetContentRegionAvail().x, 260.0f * s));
            if (l >= 0) sess.langEn = (l == 1);
        } else { Caption("English (Chinese font unavailable)"); }
    }
    Gap(s, 4.0f);
    ToggleRow(s, "##padGuide", f.T("显示手柄操作说明", "Show controller guide"),
              f.T("自动沿用整合包原生鼠标指针，支持手柄完整操控", "Uses the modpack's native cursor with full gamepad support"),
              &sess.showGamepadGuide);
    if (sess.showGamepadGuide) {
        Caption(f.T("MetaHead Studio界面内退出/返回：B\n"
                    "左摇杆：移动指针  ·  A：点击/拖拽  ·  LB/RB：切换顶部 6 栏  ·  十字键上下：滚动面板\n"
                    "十字键左右：微调悬停滑条 / 切换子栏  ·  右摇杆：环绕或转头(L3切换)  ·  LT/RT：缩放  ·  R3：切机位  ·  X：复位  ·  按住Y：对比原版",
                    "In Studio: B to close or go back\n"
                    "Left Stick: cursor  ·  A: click/drag  ·  LB/RB: switch 6 tabs  ·  D-Pad Up/Down: scroll\n"
                    "D-Pad Left/Right: fine-step hovered slider / sub-tab  ·  Right Stick: orbit/head (L3)  ·  LT/RT: zoom  ·  R3: framing  ·  X: reset  ·  Hold Y: compare"));
    }

    // Advanced
    SectionTitle(s, f.T("高级", "Advanced"));
    ToggleRow(s, "##adv", f.T("显示高级选项", "Show advanced options"), f.T("引擎开关与运行状态，一般无需调整", "Engine switches and runtime status; normally left alone"), &sess.showAdvanced);
    if (sess.showAdvanced) {
        const metahead_fw::ActorCustomizationState undo = st;
        if (ToggleRow(s, "##geo", f.T("实时接颈与塑形引擎", "Live neck seam & sculpt engine"), f.T("关闭后头部使用静态网格，仅用于排查问题", "Off = static head mesh (troubleshooting only)"), &st.geometryEngineEnabled)) {
            sess.PushUndo(undo);
            f.Edit(true);
        }
        if (ToggleRow(s, "##cerv", f.T("颈椎联动转头", "Shared neck rotation"), f.T("转头时由颈部分担一部分角度，避免拧脖子", "The neck shares part of head turns to avoid twisting"), &st.cervicalPoiseEnabled)) {
            sess.PushUndo(undo);
            f.Edit();
        }
        if (st.cervicalPoiseEnabled) {
            f.Slider(undo, { "cervStr", f.T("联动强度", "Strength"), f.T("原版", "Vanilla"), f.T("自然", "Natural"), 0.0f, 1.0f, 0.45f, "%.2f", nullptr }, &st.cervicalPoiseStrength);
        }
        if (ToggleRow(s, "##anti", f.T("表情防穿模保护", "Expression anti-clip guard"), f.T("限制大幅表情与眨眼叠加时的眼皮、嘴部穿模", "Limits eyelid / mouth clipping when strong expressions stack"), &st.antiClipEnabled)) {
            sess.PushUndo(undo);
            f.Edit();
        }
        Gap(s, 6.0f);
        char tel[320]{};
        std::snprintf(tel, sizeof(tel), f.T("运行状态：贴图合成 %.2f ms · 几何 %.2f ms · Studio 帧 %.1f ms（峰值 %.0f ms）· 身体网格 %s · FSMP %s",
                                            "Runtime: skin compose %.2f ms · geometry %.2f ms · Studio frame %.1f ms (peak %.0f ms) · body mesh %s · FSMP %s"),
                      snap.telemetry.lastGpuSubmitMs, snap.telemetry.lastCpuGeomUs * 0.001,
                      snap.telemetry.lastStudioFrameMs, snap.telemetry.maxStudioFrameMs,
                      snap.telemetry.lastBodyMeshName.c_str(), snap.telemetry.fsmpActive ? f.T("已检测到", "detected") : f.T("未检测到", "not found"));
        Caption(tel);
    }

    // About / Author Credit
    SectionTitle(s, f.T("关于", "About"));
    {
        const float W = ImGui::GetContentRegionAvail().x;
        const float h = std::round(44.0f * s);
        const ImVec2 p0 = ImGui::GetCursorScreenPos();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(p0, ImVec2(p0.x + W, p0.y + h), theme::kSurface, 9.0f * s);
        dl->AddRect(p0, ImVec2(p0.x + W, p0.y + h), theme::kLine, 9.0f * s, 0, 1.0f);
        const char* creditL = "MetaHead Studio " MHS_PRODUCT_VERSION_STRING;
        const char* creditR = f.T("@爱伦提卡 制作", "@Alantica193");
        const float px = detail::BodyPx();
        const ImVec2 sl = detail::TextSize(creditL, px);
        const ImVec2 sr = detail::TextSize(creditR, px);
        detail::Text(dl, ImVec2(p0.x + 14.0f * s, p0.y + (h - sl.y) * 0.5f), theme::kText2, creditL, px);
        detail::Text(dl, ImVec2(p0.x + W - sr.x - 14.0f * s, p0.y + (h - sr.y) * 0.5f), theme::kBone, creditR, px);
        ImGui::Dummy(ImVec2(W, h));
    }
    Gap(s, 12.0f);
}

// ============================================================================
// Zone 3 — Inspector panel (rail + header + body + footer)
// ============================================================================
inline void DrawInspector(StudioFrame& f) {
    const float s = f.s;
    const auto& snap = f.snap;
    auto& sess = f.sess;
    auto& st = f.st;

    const float railW = std::round(72.0f * s);
    const float headerH = std::round(98.0f * s);
    const float footerH = std::round(60.0f * s);
    const float padX = std::round(20.0f * s);

    ImGui::SetNextWindowPos(ImVec2(f.panelX, f.panelY), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(f.panelW, f.panelH), ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0, 0, 0, 0));
    const ImGuiWindowFlags fl = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                                ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                                ImGuiWindowFlags_NoSavedSettings;
    ImGui::Begin("##MetaHeadStudioPanel", nullptr, fl);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 P0(f.panelX, f.panelY);
    const ImVec2 P1(f.panelX + f.panelW, f.panelY + f.panelH);
    const float R = 16.0f * s;
    sess.testHooks.panel.min = P0;
    sess.testHooks.panel.max = P1;
    sess.testHooks.panel.valid = true;

    // Panel shell
    dl->AddRectFilled(ImVec2(P0.x + 2.0f * s, P0.y + 6.0f * s), ImVec2(P1.x + 2.0f * s, P1.y + 6.0f * s), IM_COL32(0, 0, 0, 60), R);
    dl->AddRectFilled(P0, P1, theme::kPanel, R);
    dl->AddRectFilled(P0, ImVec2(P0.x + railW, P1.y), theme::kRail, R, ImDrawFlags_RoundCornersLeft);
    dl->AddLine(ImVec2(P0.x + railW, P0.y), ImVec2(P0.x + railW, P1.y), theme::kLine, 1.0f);
    dl->AddRect(P0, P1, theme::kLine, R, 0, 1.0f);

    // ---- Rail ----
    {
        ImFont* tf = sess.fontTitle ? sess.fontTitle : ImGui::GetFont();
        const float mpx = detail::BodyPx() * 1.05f;
        const ImVec2 mc(P0.x + railW * 0.5f, P0.y + 34.0f * s);
        dl->AddCircle(mc, 17.0f * s, theme::WithAlpha(theme::kBone, 0.55f), 32, 1.2f * s);
        const ImVec2 ms = detail::TextSize("MH", mpx, tf);
        detail::Text(dl, ImVec2(mc.x - ms.x * 0.5f, mc.y - ms.y * 0.5f), theme::kBone, "MH", mpx, tf);

        const Icon icons[kTabCount] = { Icon::Head, Icon::Hair, Icon::Sculpt, Icon::Makeup, Icon::Light, Icon::Gear };
        const char* labels[kTabCount] = { f.T("头模", "Heads"), f.T("毛发", "Grooms"), f.T("塑形", "Sculpt"),
                                          f.T("妆容", "Skin"), f.T("光影", "Light"), f.T("设置", "Settings") };
        const float itemH = std::round(64.0f * s);
        float y = P0.y + 72.0f * s;
        for (int i = 0; i < kTabCount; ++i) {
            char id[16]{};
            std::snprintf(id, sizeof(id), "##nav%d", i);
            if (RailItem(s, id, icons[i], labels[i], sess.activeNavTab == i, ImVec2(P0.x, y), railW, itemH)) sess.activeNavTab = i;
            y += itemH + 2.0f * s;
        }
        // Language quick toggle at the bottom of the rail
        const float lw = railW - 20.0f * s;
        ImGui::SetCursorScreenPos(ImVec2(P0.x + 10.0f * s, P1.y - 44.0f * s));
        if (sess.chineseFontAvailable && Chip(s, "##langQuick", sess.langEn ? "EN" : "\xE4\xB8\xAD", false, std::round(28.0f * s), false, lw)) sess.langEn = !sess.langEn;
        if (sess.chineseFontAvailable && ImGui::IsItemHovered()) ImGui::SetItemTooltip("%s", f.T("切换界面语言", "Switch language"));
    }

    const float cx0 = P0.x + railW;
    const float cw = f.panelW - railW;

    // ---- Header ----
    {
        const float bpx = detail::BodyPx();
        const float cpx = bpx * 0.80f;
        const float ib = std::round(32.0f * s);
        // Right-aligned actions: undo · redo · close
        const float ax = P1.x - padX + 6.0f * s;
        ImGui::SetCursorScreenPos(ImVec2(ax - ib, P0.y + 14.0f * s));
        const std::string hk = metahead_fw::FormatStudioHotkeyLabel(snap.studioHotkey);
        const std::string closeTip = std::string(f.T("关闭 Studio（", "Close Studio (")) + hk + f.T("）", ")");
        if (IconButton(s, "##close", Icon::Close, closeTip.c_str(), false, ib)) f.bridge.RequestCloseFromRender();
        ImGui::SetCursorScreenPos(ImVec2(ax - ib * 2.0f - 10.0f * s, P0.y + 14.0f * s));
        if (IconButton(s, "##redo", Icon::Redo, f.T("重做", "Redo"), sess.redoStack.empty() || sess.pendingRequest != 0, ib) && !sess.redoStack.empty() && !sess.pendingRequest) {
            const auto target = sess.redoStack.back();
            if (metahead_fw::SameStudioHeadParts(target, st)) {
                sess.undoStack.push_back(st);
                st = target;
                sess.redoStack.pop_back();
                f.Edit();
                sess.SetToast(f.T("已重做", "Redone"));
            } else if (f.HeavyActionAllowed(0.25)) {
                f.RequestHead(target,st,metahead_fw::StudioHistoryAction::redo);
            }
        }
        ImGui::SetCursorScreenPos(ImVec2(ax - ib * 3.0f - 12.0f * s, P0.y + 14.0f * s));
        if (IconButton(s, "##undo", Icon::Undo, f.T("撤销", "Undo"), sess.undoStack.empty() || sess.pendingRequest != 0, ib) && !sess.undoStack.empty() && !sess.pendingRequest) {
            const auto target = sess.undoStack.back();
            if (metahead_fw::SameStudioHeadParts(target, st)) {
                sess.redoStack.push_back(st);
                st = target;
                sess.undoStack.pop_back();
                f.Edit();
                sess.SetToast(f.T("已撤销", "Undone"));
            } else if (f.HeavyActionAllowed(0.25)) {
                f.RequestHead(target,st,metahead_fw::StudioHistoryAction::undo);
            }
        }

        const float tx = cx0 + padX;
        const float maxTextW = cw - padX * 2.0f - ib * 3.0f - 24.0f * s;
        const char* badge = f.actor.isPlayer ? f.T("玩家", "PLAYER")
                          : ((snap.activeFid != 0 && (snap.activeFid == snap.femaleShowcaseRefFid || snap.activeFid == snap.maleShowcaseRefFid))
                              ? f.T("展示模特", "SHOWCASE") : "NPC");
        char eyebrow[96]{};
        std::snprintf(eyebrow, sizeof(eyebrow), "METAHEAD STUDIO  \xC2\xB7  %s", badge);
        detail::Text(dl, ImVec2(tx, P0.y + 18.0f * s), theme::kText3, eyebrow, cpx);

        const std::string name = f.actor.displayName.empty() ? std::string(f.T("未选择角色", "No actor")) : f.actor.displayName;
        ImFont* tf = (sess.fontTitle && detail::FontCovers(sess.fontTitle, name.c_str())) ? sess.fontTitle : ImGui::GetFont();
        const float tpx = bpx * 1.40f;
        const std::string nm = detail::Ellipsize(name, maxTextW, tpx, tf);
        detail::Text(dl, ImVec2(tx, P0.y + 36.0f * s), theme::kText, nm.c_str(), tpx, tf);

        // Meta line: race · gender · status pill
        std::string meta = f.actor.raceName;
        if (!meta.empty()) meta += "  \xC2\xB7  ";
        meta += (f.actor.genderCode == "male") ? f.T("男性", "Male") : f.T("女性", "Female");
        const float my = P0.y + 70.0f * s;
        const ImVec2 mts = detail::TextSize(meta.c_str(), cpx);
        detail::Text(dl, ImVec2(tx, my), theme::kText2, meta.c_str(), cpx);
        const bool meta_on = st.metaHeadEnabled && (f.actor.hasMetaHead || f.actor.canEquipMetaHead) && !st.packId.empty();
        const std::string pill = meta_on ? f.PackName(st.packId) : std::string(f.T("原版头部", "Original head"));
        const std::string pillT = detail::Ellipsize(pill, std::max(60.0f * s, maxTextW - mts.x - 40.0f * s), cpx);
        const ImVec2 ps = detail::TextSize(pillT.c_str(), cpx);
        const ImVec2 q0(tx + mts.x + 12.0f * s, my - 3.0f * s);
        const ImVec2 q1(q0.x + ps.x + 24.0f * s, my + ps.y + 3.0f * s);
        dl->AddRectFilled(q0, q1, meta_on ? theme::kBoneSoft : theme::kSurfaceHi, (q1.y - q0.y) * 0.5f);
        dl->AddCircleFilled(ImVec2(q0.x + 9.0f * s, (q0.y + q1.y) * 0.5f), 2.8f * s, meta_on ? theme::kBone : theme::kText3, 12);
        detail::Text(dl, ImVec2(q0.x + 17.0f * s, my), meta_on ? theme::kBone : theme::kText2, pillT.c_str(), cpx);

        dl->AddLine(ImVec2(cx0, P0.y + headerH), ImVec2(P1.x, P0.y + headerH), theme::kLine, 1.0f);
    }

    // ---- Pinned Notice Banner (never scrolls out of sight while browsing long lists) + Body ----
    {
        const std::string& vfsWarn = f.en ? snap.vfsWarningEn : snap.vfsWarningZh;
        if (vfsWarn != sess.lastSeenVfsWarn) {
            sess.lastSeenVfsWarn = vfsWarn;
            sess.dismissedVfsWarn.clear();
        }
        float bodyTopY = P0.y + headerH + 1.0f;
        if (snap.preserveCamera) {
            ImGui::SetCursorScreenPos(ImVec2(cx0 + padX, bodyTopY + 5.0f*s));
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + std::max(1.f,cw - 2.0f*padX));
            ImGui::TextUnformatted(f.T("兼容模式保留游戏镜头。可在左上角选择角色，关闭后移除兼容补丁可恢复人像镜头。",
                "Compatibility mode keeps your game camera. Choose a character at the top left. Remove the compatibility patch to restore portrait controls."));
            detail::HookItem("##preserveCamera");
            ImGui::PopTextWrapPos();
            bodyTopY=ImGui::GetItemRectMax().y + 6.f*s;
        } else if (snap.poseLocked) {
            ImGui::SetCursorScreenPos(ImVec2(cx0 + padX, bodyTopY + 5.0f*s));
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + std::max(1.f,cw - 2.0f*padX));
            ImGui::TextUnformatted(snap.leftDragTurnsHead
                ? f.T("当前剧情动作或姿势需要保持头部朝向。可按住右键拖动，环绕查看。", "This pose controls the head. Hold the right button and drag to orbit.")
                : f.T("当前剧情动作或姿势需要保持头部朝向。可按住左键拖动，环绕查看。", "This pose controls the head. Hold the left button and drag to orbit."));
            detail::HookItem(snap.leftDragTurnsHead ? "##poseLockedRightOrbit" : "##poseLockedLeftOrbit");
            ImGui::PopTextWrapPos();
            bodyTopY = ImGui::GetItemRectMax().y + 6.0f*s;
        }
        if (!vfsWarn.empty() && vfsWarn != sess.dismissedVfsWarn) {
            ImGui::SetCursorScreenPos(ImVec2(cx0, bodyTopY));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(padX, 6.0f * s));
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f * s, 4.0f * s));
            ImGui::BeginChild("##StudioNoticeBar", ImVec2(cw - 2.0f, 0.0f),
                              ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding,
                              ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar);
            if (Callout(s, "##vfs", f.T("提示信息", "Notice"), vfsWarn.c_str(), theme::kEmber, f.T("知道了", "Dismiss"))) {
                sess.dismissedVfsWarn = vfsWarn;
            }
            ImGui::EndChild();
            ImGui::PopStyleVar(2);
            const float usedBottomY = ImGui::GetItemRectMax().y;
            const float maxNoticeBottomY = P1.y - footerH - std::round(140.0f * s);
            bodyTopY = std::clamp(usedBottomY, P0.y + headerH + 1.0f, std::max(P0.y + headerH + 1.0f, maxNoticeBottomY));
        }

        ImGui::SetCursorScreenPos(ImVec2(cx0, bodyTopY));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(padX, 4.0f * s));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f * s, 6.0f * s));
        ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, std::round(13.0f * s));
        ImGui::PushStyleVar(ImGuiStyleVar_GrabMinSize, std::round(24.0f * s));
        const float bodyH = std::max(80.0f * s, (P1.y - footerH) - bodyTopY - 1.0f);
        ImGui::BeginChild("##StudioTabBody", ImVec2(cw - 2.0f, bodyH), ImGuiChildFlags_AlwaysUseWindowPadding,
                          ImGuiWindowFlags_NoBackground);
        switch (sess.activeNavTab) {
            case kTabHeads:  DrawTabHeads(f);  break;
            case kTabGrooms: DrawTabGrooms(f); break;
            case kTabSculpt: DrawTabSculpt(f); break;
            case kTabSkin:   DrawTabSkin(f);   break;
            case kTabLight:  DrawTabLight(f);  break;
            default:         DrawTabSystem(f); break;
        }
        ImGui::EndChild();
        ImGui::PopStyleVar(4);
    }

    // ---- Footer ----
    {
        const float fy = P1.y - footerH;
        dl->AddLine(ImVec2(cx0, fy), ImVec2(P1.x, fy), theme::kLine, 1.0f);
        const float bh = std::round(34.0f * s);
        const char* doneLbl = f.T("完成", "Done");
        const char* rstLbl = f.T("恢复默认", "Defaults");
        const float wDone = detail::TextSize(doneLbl, detail::BodyPx()).x + 40.0f * s;
        const float wRst = detail::TextSize(rstLbl, detail::BodyPx()).x + 28.0f * s;
        ImGui::SetCursorScreenPos(ImVec2(P1.x - padX - wDone, fy + (footerH - bh) * 0.5f));
        if (Button(s, "##done", doneLbl, BtnKind::Primary, ImVec2(wDone, bh))) f.bridge.RequestCloseFromRender();
        ImGui::SetCursorScreenPos(ImVec2(P1.x - padX - wDone - 8.0f * s - wRst, fy + (footerH - bh) * 0.5f));
        if (Button(s, "##rstDef", rstLbl, BtnKind::Ghost, ImVec2(wRst, bh), !f.isPackEquipped) && f.HeavyActionAllowed()) {
            sess.PushUndo(st);
            for (const auto& c : snap.Cards()) {
                if (c.meta.packId == st.packId) {
                    const bool keep = st.metaHeadEnabled;
                    st.ApplyPackDefaults(c.meta, true);
                    st.metaHeadEnabled = keep;
                    break;
                }
            }
            st.sculptWeights.fill(0.0f);
            st.skinLightnessBias = 0.0f;
            st.helmetHairPolicy = 0u;
            st.accessoryAutoTrackHead = true;
            st.accessoryFitScale = 1.0f;
            st.accessoryFitOffsetX = 0.0f;
            st.accessoryFitOffsetY = 0.0f;
            st.accessoryFitOffsetZ = 0.0f;
            st.accessoryFitPitchDeg = 0.0f;
            f.Edit(true);
            sess.SetToast(f.T("已恢复当前头模的全部默认参数（可撤销）", "All pack defaults restored (undoable)"));
        }
        if (ImGui::IsItemHovered()) ImGui::SetItemTooltip("%s", f.T("把当前头模的所有参数恢复为默认值，可用撤销找回", "Restore every parameter of the current pack; undo is available"));

        const double now = ImGui::GetTime();
        if (!sess.toastMessage.empty() && now < sess.toastExpireTime) {
            const float a = static_cast<float>(std::clamp((sess.toastExpireTime - now) / 0.4, 0.0, 1.0));
            const float cpx = detail::BodyPx() * 0.86f;
            const float maxW = std::max(40.0f * s, f.panelW - railW - padX * 2.0f - wDone - wRst - 24.0f * s);
            const std::string t = detail::Ellipsize(sess.toastMessage, maxW - 16.0f * s, cpx);
            const ImVec2 ts = detail::TextSize(t.c_str(), cpx);
            const float ty = fy + (footerH - ts.y) * 0.5f;
            dl->AddCircleFilled(ImVec2(cx0 + padX + 3.0f * s, ty + ts.y * 0.5f), 3.0f * s, theme::WithAlpha(theme::kBone, a), 12);
            detail::Text(dl, ImVec2(cx0 + padX + 14.0f * s, ty), theme::WithAlpha(theme::kText2, a), t.c_str(), cpx);
            if (ImGui::IsMouseHoveringRect(ImVec2(cx0 + padX, fy + 4.0f * s), ImVec2(cx0 + padX + maxW, P1.y - 4.0f * s))) {
                ImGui::BeginTooltip();
                ImGui::PushTextWrapPos(std::round(420.0f * s));
                ImGui::TextUnformatted(sess.toastMessage.c_str());
                ImGui::PopTextWrapPos();
                ImGui::EndTooltip();
            }
        }
    }

    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
}

// ============================================================================
// Entry point (called every frame by the host on the Render thread)
// ============================================================================
inline void DrawLuxuryStudioAtelier(
    float displayW,
    float displayH,
    LuxuryUiSession& sess,
    metahead_fw::StudioUiStateBridge& bridge,
    const fs::path& userPresetDir,
    float uiScaleOverride = 0.0f,
    std::shared_ptr<const metahead_fw::StudioUiSnapshot> snapPtr={})
{
    const float s = (uiScaleOverride > 0.50f) ? std::clamp(uiScaleOverride, 0.75f, 2.50f)
                                              : std::clamp(displayH / 1080.0f, 0.80f, 2.25f);
    if (std::abs(sess.uiScale - s) > 0.005f) {
        sess.uiScale = s;
        ApplyLuxuryAtelierStyle(ImGui::GetStyle(), s);
    }
    ImGuiIO& io = ImGui::GetIO();
    io.FontGlobalScale = s / std::max(0.25f, sess.fontBakeScale);

    // Per-frame widget hit-rect registry (render thread only)
    sess.testHooks.named.clear();
    detail::ActiveHooks() = sess.recordTestBounds ? &sess.testHooks : nullptr;
    detail::ActiveSession() = &sess;

    if (sess.pendingTabDelta != 0) {
        sess.activeNavTab = ((sess.activeNavTab + sess.pendingTabDelta) % kTabCount + kTabCount) % kTabCount;
        sess.pendingTabDelta = 0;
    }
    sess.activeNavTab = std::clamp(sess.activeNavTab, 0, kTabCount - 1);

    if (!snapPtr) snapPtr = bridge.ReadSnapshotPtrForRender();
    const metahead_fw::StudioUiSnapshot fallbackEmptySnap{};
    const metahead_fw::StudioUiSnapshot& snap = snapPtr ? *snapPtr : fallbackEmptySnap;

    if (!ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId) && !ImGui::IsAnyItemActive()) {
        sess.colorPopupUndoCaptured = false;
    }
    // Safety self-heal: if mouse button 0 was released while a slider scrolled out of clip or switched sub-tabs,
    // `IsItemDeactivated()` on that widget never ran — unconditionally finalize & clear drag locks so left-stage dragging never gets stuck!
    if (!io.MouseDown[0] && !ImGui::IsAnyItemActive()) {
        if (sess.isDraggingAnyWidget) {
            sess.PushUndo(sess.dragStartSnapshot);
            sess.isDraggingAnyWidget = false;
        }
        sess.isDraggingLight = false;
    }

    // Re-bind working copy when the actor or main-thread revision changes
    const bool switched=sess.boundFid!=snap.activeFid || sess.boundStudioSession!=snap.studioSession;
    const bool headAckArrived = !switched && snap.headActionSerial != sess.lastHeadActionSerial;
    if (snap.activeFid != 0 && (switched || headAckArrived || sess.boundRevision != snap.stateRevision)) {
        const bool interacting = !switched && !headAckArrived && (sess.isDraggingAnyWidget || ImGui::IsAnyItemActive() || sess.colorPopupUndoCaptured);
        const bool caughtUp = switched || headAckArrived || snap.stateEditRequest >= sess.lastStateEditRequest;
        sess.boundFid = snap.activeFid;
        sess.boundStudioSession = snap.studioSession;
        if (!interacting && caughtUp) {
            sess.boundRevision=snap.stateRevision;
            sess.workingState=snap.activeState;
            if (headAckArrived && snap.stateEditRequest > sess.lastStateEditRequest) {
                sess.lastStateEditRequest = snap.stateEditRequest;
            } else if (headAckArrived) {
                sess.lastStateEditRequest = snap.stateEditRequest;
            }
        }
        if (switched) {
            sess.lastStateEditRequest = 0;
            sess.browsingExternalTab=-1;
            sess.fitUndo.reset();
            static_cast<metahead_fw::StudioEditHistory&>(sess)={};
            sess.isDraggingAnyWidget = false;
            sess.colorPopupUndoCaptured = false;
            if (sess.holdComparePrev) {
                sess.holdComparePrev = false;
                // Main thread ends the previous target preview before retargeting.
            }
        }
    }
    if (switched) { sess.lastLightRequest=0; sess.isDraggingLight=false; }
    if (switched || !sess.hasWorkingLight || (snap.lightRequest>=sess.lastLightRequest && !sess.isDraggingLight && !ImGui::IsAnyItemActive())) {
        sess.workingLightCfg = snap.lightCfg;
        sess.hasWorkingLight = true;
    }

    metahead_fw::StudioActorSummary actor{};
    for (const auto& a : snap.roster) {
        if (a.formID == snap.activeFid) { actor = a; break; }
    }
    if (actor.formID == 0) {
        actor = (snap.activeFid == snap.frontNpcActor.formID && snap.frontNpcActor.formID != 0) ? snap.frontNpcActor : snap.playerActor;
    }

    StudioFrame f{ sess, bridge, snap, userPresetDir, s, sess.langEn, actor, sess.workingState };
    if (!switched && sess.lastMaterialPending && !snap.activeMaterialPending && snap.activeState.metaHeadEnabled &&
        snap.headActionSerial==sess.lastHeadActionSerial) {
        sess.SetToast(f.T("角色材质同步已完成","Actor materials synchronized"));
    }
    sess.lastMaterialPending=snap.activeMaterialPending;
    if (snap.fitNoticeSerial!=sess.lastFitNoticeSerial) {
        sess.lastFitNoticeSerial=snap.fitNoticeSerial;
        if (!switched && snap.fitNoticeActor==snap.activeFid) {
            using Cmd=metahead_fw::HairFitCommand;
            if (sess.fitUndo && snap.fitSucceeded && snap.fitNotice!=Cmd::save &&
                metahead_fw::SameHairFitTarget(*sess.fitUndo,snap.activeState)) sess.RecordEdit(*sess.fitUndo);
            switch (snap.fitNotice) {
                case Cmd::measure: sess.SetToast(snap.fitSucceeded ? f.T("已匹配额前发际线并检查发根穿入","Forehead hairline and scalp clearance fitted") :
                    f.T("可测的发根太少，已保留当前贴合","Insufficient cap data; current fit kept")); break;
                case Cmd::save: sess.SetToast(snap.fitSucceeded ? f.T("已保存这颗头与这款发型的组合","Saved this head and hairstyle pairing") :
                    f.T("未能写入个人贴合目录","Could not write the fit profile")); break;
                case Cmd::load: sess.SetToast(snap.fitSucceeded ? f.T("已载入这组贴合","Saved fit applied") :
                    f.T("尚无可用的贴合记录","No saved fit for this pairing")); break;
                case Cmd::importLegacy: sess.SetToast(snap.fitSucceeded ? f.T("已载入旧贴合。满意后可存为这组默认","Legacy fit loaded. Save this pairing to keep it") :
                    f.T("旧贴合不可用，已保留当前设置","Could not read the legacy fit; current settings kept")); break;
                default:break;
            }
        }
        sess.fitUndo.reset();
    }
    if (snap.portraitSerial!=sess.lastPortraitSerial) {
        sess.lastPortraitSerial=snap.portraitSerial;
        if (!switched) sess.SetToast(snap.portraitUpdated ? f.T("画廊肖像已更新","Gallery portrait updated") :
            f.T("未能更新肖像。请检查画面及个人肖像目录。","Could not update the portrait. Check the scene and portrait directory."));
    }
    if (snap.headActionSerial!=sess.lastHeadActionSerial) {
        sess.lastHeadActionSerial=snap.headActionSerial;
        if (snap.headActionActor==snap.activeFid && sess.FinishHead(snap.headActionRequest,snap.headActionResult!=3)) {
            if (snap.headActionResult!=3) sess.browsingExternalTab=-1;
            sess.lastStateEditRequest = snap.stateEditRequest;
            sess.workingState=snap.activeState;
            sess.boundRevision=snap.stateRevision;
            if (snap.headActionResult==3) {
                const auto& why=f.en ? snap.headActionDetailEn : snap.headActionDetailZh;
                sess.dismissedVfsWarn.clear();
                sess.SetToast(why.empty() ? f.T("装配未完成，已保留先前外观","Head change failed. Previous appearance retained.") : why, 6.5);
            } else if (snap.headActionResult==4) {
                sess.SetToast(f.T("头模已装配，材质同步待完成","Head equipped. Material synchronization pending."));
            } else if (sess.pendingAction==metahead_fw::StudioHistoryAction::undo) {
                sess.SetToast(f.T("已撤销","Undone"));
            } else if (sess.pendingAction==metahead_fw::StudioHistoryAction::redo) {
                sess.SetToast(f.T("已重做","Redone"));
            } else {
                sess.SetToast(snap.activeState.originalPartMask ? f.T("已更新原脸部件","Original-face parts updated") : snap.headActionResult==2 ? f.T("已恢复角色原貌","Original appearance restored") :
                    f.T("头模已装配","Head equipped"));
            }
        }
    }
    f.isPackEquipped = f.st.metaHeadEnabled && (actor.hasMetaHead || actor.canEquipMetaHead);
    f.displayW = displayW;
    f.displayH = displayH;
    f.margin = std::round(18.0f * s);
    f.panelW = std::clamp(std::round(displayW * 0.30f), std::round(520.0f * s), std::round(600.0f * s));
    f.panelH = std::max(480.0f * s, displayH - f.margin * 2.0f);
    f.panelX = displayW - f.panelW - f.margin;
    f.panelY = f.margin;
    f.stageCenterX = f.panelX * 0.5f;
    bridge.PushStageLayoutFromRender(f.stageCenterX / std::max(1.0f, displayW));

    // Auto-exit direct hair drag mode if user leaves the Hair sub-tab or disables hair
    if (sess.hairViewportDragMode &&
        (sess.activeNavTab != kTabGrooms || sess.groomSubTab != 0 || (!f.isPackEquipped && !(f.st.originalPartMask&1u)) || f.st.hairMode == 2u))
    {
        sess.hairViewportDragMode = false;
        sess.hairStageDragUndoArmed = false;
    }

    // Do NOT wrap all 3 Studio windows in ImGui::BeginDisabled(pendingRequest != 0):
    // that dims Style.Alpha to 0.60 and kills hover highlights across the entire UI
    // for 1..N frames on every head/groom click, causing whole-interface strobe flicker.
    // `f.RequestHead` and `PushStateEditFromRender` already guard against concurrent requests.
    DrawTargetBar(f);
    if (!snap.preserveCamera) DrawStageDock(f);
    DrawInspector(f);

    if (sess.hairViewportDragMode) {
        const char* badgeTxt = f.T("直拖调发模式 · 左键: 上下左右平移  |  右键: 前后与俯仰  |  Shift+滚轮: 缩放",
                                   "Direct Hair Fit · L-Drag: Move X/Z  |  R-Drag: Move Y & Pitch  |  Shift+Wheel: Scale");
        ImFont* bf = sess.fontBody ? sess.fontBody : ImGui::GetFont();
        const float bpx = detail::BodyPx();
        const ImVec2 tsz = detail::TextSize(badgeTxt, bpx, bf);
        const float padX = 14.0f * s, padY = 7.0f * s;
        const ImVec2 bMin(std::round(f.stageCenterX - tsz.x * 0.5f - padX), std::round(f.margin + 46.0f * s));
        const ImVec2 bMax(std::round(f.stageCenterX + tsz.x * 0.5f + padX), std::round(bMin.y + tsz.y + padY * 2.0f));
        ImDrawList* fg = ImGui::GetForegroundDrawList();
        fg->AddRectFilled(bMin, bMax, theme::kFloat, 999.0f);
        fg->AddRect(bMin, bMax, theme::kEmber, 999.0f, 0, 1.0f);
        fg->AddText(bf, bpx, ImVec2(bMin.x + padX, bMin.y + padY), theme::kBone, badgeTxt);
    }

    // Open-stage viewport interaction — evaluated AFTER every window & popup was submitted.
    // CRITICAL IMGUI INVARIANT (imgui.cpp `IsWindowHovered`): without `AllowWhenBlockedByActiveItem`
    // it returns false on the very mouse-down frame a button sets `g.ActiveId`. Always combine
    // `HoveredWindow != nullptr` + `AllowWhenBlockedByActiveItem | AllowWhenBlockedByPopup` +
    // `!ActiveIdIsJustActivated`, otherwise target-bar / dock buttons get cancelled on mouse-down.
    {
        const ImGuiContext* g = ImGui::GetCurrentContext();
        const bool overWindow = (g && g->HoveredWindow != nullptr) ||
                                ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem |
                                                       ImGuiHoveredFlags_AllowWhenBlockedByPopup) ||
                                ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId);
        const bool inStage = io.MousePos.x >= 0.0f && io.MousePos.x < f.panelX - 8.0f * s && !overWindow;

        if (sess.stageDragButton >= 0 && sess.stageDragButton < 3 && !io.MouseDown[sess.stageDragButton]) {
            sess.stageDragButton = -1;
        }
        if (sess.isDraggingAnyWidget || sess.isDraggingLight || ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) {
            sess.stageDragButton = -1;
        }

        if (inStage && g && g->ActiveId != 0 && !g->ActiveIdIsJustActivated && !sess.isDraggingAnyWidget && !sess.isDraggingLight &&
            (ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsMouseClicked(ImGuiMouseButton_Right) || ImGui::IsMouseClicked(ImGuiMouseButton_Middle)))
        {
            ImGui::ClearActiveID();
        }
        if (inStage && !sess.isDraggingAnyWidget && !sess.isDraggingLight && !ImGui::IsAnyItemActive() && sess.stageDragButton < 0) {
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left))        sess.stageDragButton = 0;
            else if (ImGui::IsMouseClicked(ImGuiMouseButton_Right))  sess.stageDragButton = 1;
            else if (ImGui::IsMouseClicked(ImGuiMouseButton_Middle)) sess.stageDragButton = 2;
        }

        const bool onStage = (sess.stageDragButton >= 0) ||
                             (inStage && !sess.isDraggingAnyWidget && !sess.isDraggingLight && !ImGui::IsAnyItemActive());
        if (sess.stageDragButton < 0) {
            sess.hairStageDragUndoArmed = false;
        }
        if (onStage) {
            const float inv = 1.0f / std::max(0.75f, s);
            const bool lDrag = (sess.stageDragButton == 0) ? io.MouseDown[0] : ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.0f);
            const bool rDrag = (sess.stageDragButton == 1) ? io.MouseDown[1] : ImGui::IsMouseDragging(ImGuiMouseButton_Right, 0.0f);
            const bool mDrag = (sess.stageDragButton == 2) ? io.MouseDown[2] : ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 0.0f);
            if (!sess.pendingRequest && sess.hairViewportDragMode && (f.isPackEquipped || (f.st.originalPartMask&1u)) && f.st.hairMode != 2u) {
                if ((lDrag || rDrag) && !sess.hairStageDragUndoArmed) {
                    sess.PushUndo(f.st);
                    sess.hairStageDragUndoArmed = true;
                }
                if (lDrag && (std::abs(io.MouseDelta.x) > 0.0f || std::abs(io.MouseDelta.y) > 0.0f)) {
                    f.st.hairFitOffsetX = std::clamp(f.st.hairFitOffsetX + io.MouseDelta.x * 0.011f * inv, -5.0f, 5.0f);
                    f.st.hairFitOffsetZ = std::clamp(f.st.hairFitOffsetZ - io.MouseDelta.y * 0.011f * inv, -6.0f, 6.0f);
                    f.stateEdited = true;
                }
                if (rDrag && (std::abs(io.MouseDelta.x) > 0.0f || std::abs(io.MouseDelta.y) > 0.0f)) {
                    f.st.hairFitOffsetY  = std::clamp(f.st.hairFitOffsetY - io.MouseDelta.y * 0.012f * inv, -6.0f, 6.0f);
                    f.st.hairFitPitchDeg = std::clamp(f.st.hairFitPitchDeg + io.MouseDelta.x * 0.075f * inv, -25.0f, 25.0f);
                    f.stateEdited = true;
                }
                float dZoom = 0.0f, dPanR = 0.0f, dPanU = 0.0f;
                if (mDrag) {
                    dPanR = -io.MouseDelta.x * 0.072f * inv;
                    dPanU = io.MouseDelta.y * 0.072f * inv;
                }
                if (inStage && std::abs(io.MouseWheel) > 1e-4f) {
                    if (io.KeyShift) {
                        sess.PushUndo(f.st);
                        f.st.hairFitScale = std::clamp(f.st.hairFitScale + io.MouseWheel * 0.015f, 0.70f, 1.35f);
                        f.stateEdited = true;
                    } else {
                        dZoom = -io.MouseWheel * 5.8f;
                    }
                }
                if (dZoom != 0.0f || dPanR != 0.0f || dPanU != 0.0f) {
                    bridge.AccumulateCameraDragFromRender(0.0f, 0.0f, dZoom, dPanR, dPanU);
                }
            } else {
                const bool turnHead = snap.leftDragTurnsHead ? lDrag : rDrag;
                const bool orbit = snap.leftDragTurnsHead ? rDrag : lDrag;
                if (turnHead && (std::abs(io.MouseDelta.x) > 0.0f || std::abs(io.MouseDelta.y) > 0.0f)) {
                    bridge.AccumulateHeadPoseDragFromRender(io.MouseDelta.x * 0.0062f * inv, -io.MouseDelta.y * 0.0046f * inv);
                }
                float dYaw = 0.0f, dPitch = 0.0f, dZoom = 0.0f, dPanR = 0.0f, dPanU = 0.0f;
                if (orbit) {
                    dYaw = io.MouseDelta.x * 0.0056f * inv;
                    dPitch = io.MouseDelta.y * 0.0042f * inv;
                }
                if (mDrag) {
                    dPanR = -io.MouseDelta.x * 0.072f * inv;
                    dPanU = io.MouseDelta.y * 0.072f * inv;
                }
                if (inStage && std::abs(io.MouseWheel) > 1e-4f) dZoom = -io.MouseWheel * 5.8f;
                if (dYaw != 0.0f || dPitch != 0.0f || dZoom != 0.0f || dPanR != 0.0f || dPanU != 0.0f) {
                    bridge.AccumulateCameraDragFromRender(dYaw, dPitch, dZoom, dPanR, dPanU);
                }
            }
        }
    }

    if (sess.pendingPadToggleDragMode) {
        sess.pendingPadToggleDragMode = false;
        bridge.PushLeftDragModeFromRender(!snap.leftDragTurnsHead);
    }
    if (sess.pendingPadCycleCameraPreset) {
        sess.pendingPadCycleCameraPreset = false;
        bridge.PushCameraPresetFromRender((snap.cameraPreset + 1) % 4);
    }
    if (sess.pendingPadStepDelta != 0) {
        const int stepDir = (sess.pendingPadStepDelta > 0) ? 1 : -1;
        if (sess.activeNavTab == kTabGrooms) {
            sess.groomSubTab = (sess.groomSubTab + 5 + stepDir) % 5;
        } else if (sess.activeNavTab == kTabSculpt) {
            sess.sculptFilterGroup = (sess.sculptFilterGroup + 6 + stepDir) % 6;
        } else if (sess.activeNavTab == kTabSkin) {
            sess.skinSubTab = (sess.skinSubTab + 5 + stepDir) % 5;
        }
        sess.pendingPadStepDelta = 0;
    }
    if (sess.pendingPadResetHovered) {
        sess.pendingPadResetHovered = false;
        bridge.PushCameraPresetFromRender(99);
        bridge.PushResetHeadPoseFromRender();
        sess.SetToast(f.T("已复位镜头与头部朝向", "Camera and head pose reset"));
    }

    if (f.stateEdited && snap.activeFid != 0 && !sess.pendingRequest) {
        if (metahead_fw::SameStudioHeadParts(snap.activeState,f.st)) {
            const auto req = bridge.PushStateEditFromRender(snap.activeFid,f.st,f.forceFull,snap.headActionSerial,snap.studioSession);
            if (req) sess.lastStateEditRequest = req;
        } else {
            const auto& before=sess.frameUndo ? *sess.frameUndo : snap.activeState;
            const bool changedHair=f.st.hairMode!=2 && !metahead_fw::SameHairFitTarget(before,f.st);
            f.RequestHead(f.st,before,metahead_fw::StudioHistoryAction::edit,changedHair);
            sess.workingState=snap.activeState;
        }
    }
    sess.CompleteFrame();

    detail::ActiveSession() = nullptr;
    detail::ActiveHooks() = nullptr;
}

} // namespace metahead_ui
