#pragma once

// Each invocation starts a new process. The caller installs a real FOMOD option
// and supplies isolated game and LocalAppData roots (including read-only cases).
inline int replayStudioShortcuts(const fs::path& game,const fs::path& userRoot,std::wstring_view action) {
    using namespace metahead_fw;
    const auto plugins=game/"Data/SKSE/Plugins";
    std::string option;
    check(ReadSmallTextFile(plugins/"MetaHeadStudioInstall.ini",512,option),"installed FOMOD option");
    StudioSettingsPaths paths{plugins/"MetaHeadUser/StudioSettings.ini",StudioUserSettingsFile(userRoot,game)};
    FrameworkConfig cfg;
    cfg.ApplyInstallOptions(option);
    const bool resolved=cfg.ResolveUserHotkey(paths);
    const StudioHotkeyBinding open{0x42,0x77,false,true,false}, diag{0x44,0x79,true,false,true};
    using Edit=FrameworkConfig::ShortcutEdit;
    StudioUiStateBridge bridge;
    if (action==L"edit" || action==L"fail") {
        const auto oldOpen=cfg.ToHotkeyBinding(), oldDiag=cfg.diagnosticKey;
        bridge.SetHotkeyCaptureFromRender(true);
        check(bridge.PushCapturedKey(open),"record Studio binding");
        bridge.CaptureDiagnosticKey();
        check(bridge.PushCapturedKey(diag) && !bridge.PushCapturedKey(diag),"only the armed recorder consumes the key");
        bridge.RequestCloseFromRender();
        const auto batch=bridge.DrainCommandsOnMain(true);
        check(batch.requestCloseStudio,"close with pending bindings");
        const auto result=cfg.CommitShortcutEdit(batch,paths);
        if (action==L"fail")
            check(result==Edit::failed && cfg.ToHotkeyBinding()==oldOpen && cfg.diagnosticKey==oldDiag,"failed save changed the live keys");
        else check(resolved && result==Edit::saved && cfg.ToHotkeyBinding()==open && cfg.diagnosticKey==diag,"combined commit");
        check(cfg.CommitShortcutEdit(bridge.DrainCommandsOnMain(),paths)==Edit::none,"close applied twice");
    } else if (action==L"conflict") {
        bridge.SetDiagnosticKeyFromRender(cfg.ToHotkeyBinding());
        check(cfg.CommitShortcutEdit(bridge.DrainCommandsOnMain(),paths)==Edit::conflict,"duplicate shortcut accepted");
        bridge.CaptureDiagnosticKey();
        bridge.SetHotkeyCaptureFromRender(false);
        check(!bridge.PushCapturedKey(diag) && cfg.CommitShortcutEdit(bridge.DrainCommandsOnMain(),paths)==Edit::none,
              "cancelled recording submitted a shortcut");
    } else if (action==L"reset") {
        bridge.PushHotkeyChangeFromRender({});
        bridge.SetDiagnosticKeyFromRender({0,0});
        check(cfg.CommitShortcutEdit(bridge.DrainCommandsOnMain(),paths)==Edit::saved,"reset and unbind");
    } else check(action==L"read" && resolved,"unresolved installer settings");
    struct Key {
        unsigned code;
        int GetDevice() const { return 1; }
        bool IsDown() const { return true; }
        unsigned GetIDCode() const { return code; }
    };
    using Gameplay=FrameworkConfig::GameplayShortcut;
    using Studio=FrameworkConfig::StudioShortcut;
    const auto binding=cfg.ToHotkeyBinding();
    const auto gameplay=[&](auto k){return cfg.GameplayButton(Key{k.dik},1,k.ctrl,k.alt,k.shift);};
    const auto studio=[&](auto k){return cfg.StudioKey(k.dik,true,k.ctrl,k.alt,k.shift,false);};
    check(gameplay(binding)==Gameplay::OpenStudio && studio(binding)==Studio::Close,"saved Studio shortcut routing");
    if (cfg.diagnosticKey.dik)
        check(gameplay(cfg.diagnosticKey)==Gameplay::Capture && studio(cfg.diagnosticKey)==Studio::Capture,
              "saved recording shortcut routing");
    std::cout<<cfg.uiLanguage<<' '<<FormatStudioHotkeyLabel(binding)<<' '
             <<(cfg.diagnosticKey.dik ? FormatStudioHotkeyLabel(cfg.diagnosticKey) : "unbound")<<'\n';
    return 0;
}
