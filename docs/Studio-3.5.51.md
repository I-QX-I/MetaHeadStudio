# MetaHead Studio 1.01 · 框架 3.5.51

## 启动兼容性

1.01 移除了游戏数据加载、界面预热和工作台打开时的窗口过程接管。工作台通过 SKSE 接收输入，按帧检查前台窗口。切出或换窗后，待打开的请求会取消，回到游戏后请重新按快捷键。个别环境下系统指针可能短暂出现。

曾报告启动闪退的一位 Skyrim SE 1.5.97 玩家确认 NoWndProc T1 可以进入游戏。1.01 沿用了这项改动。该反馈只覆盖这一套环境，尚无法据此确定具体冲突来源。

**已安装 T1 或旧 DLL 补丁**　请先退出游戏，停用旧补丁。保留 1.00 基础框架，单独安装 1.01 DLL 补丁并让它覆盖基础框架。全新安装请用完整包。默认头包无需重装。

**复测**　保留原整合包和存档，先验证能到主菜单，再从独立测试档进入场景。打开工作台，切到桌面再切回，检查鼠标、按键与关闭后的控制。如果仍然闪退，请记录是主菜单前、读档中、进入场景后还是打开工作台时，并保留同次完整崩溃日志和 skse64.log。分享前遮住个人路径。

## 安装与更新

在测试用 MO2 配置里启用框架和需要的头包，勾选 MetaHeadStudioParts.esp。已有 1.00 和头包时可以只把 DLL 更新补丁排在旧框架后面。核对最终生效的 MetaHeadFramework.dll 只有一份。不要同时安装整包和 DLL 补丁。使用与游戏版本匹配的 SKSE 和 Address Library，从 SKSE 启动，等人物和镜头稳定后按选好的热键。默认是 F2。

切换跑步、冲刺或视角时，如果按了打开键，工作台会等待相关操作结束，最长 2.5 秒。单按 Shift 没有新增功能。场景不稳定、进入其他菜单、暂停失效或绘制长时间中断时会放弃预览。进入工作台后，仍然可以在左上角选择角色。默认通过游戏准星选人，使用第三人称选取插件时，目标可能不同于插件浮标。

## 有冲突时怎么用

1. 如果切换视角、结束冲刺或编辑 NPC 后玩家消失，先退出游戏。在框架后启用可选的「保留游戏镜头」补丁，重启游戏后以第三人称打开。这个模式保持现有镜头和玩家模型可见性，不运行人像转头和预览动画，也暂停框架的可选颈姿修正。默认先选玩家，左上角可选附近 NPC。工作台仍会暂停游戏。原先保存的视角、头包和灯光设置不会因此重置。
2. 如果按快捷键闪退，可以先启用「普通镜头诊断」复现一次，或用「保留游戏镜头并诊断」对照。如果怀疑功能扩展，单独试「停用工作台扩展」补丁。它暂停工作台的第三方按钮、事件和原生接口请求，不能阻止其他 SKSE 插件自身加载。四种设置补丁使用同一个 INI，一次选一个。退出后到 %LOCALAPPDATA%\MetaHead Studio\Settings 的游戏子目录看 StudioOpen.txt。每次尝试都会覆盖上一次记录，请在重试前留存。文件仅含框架和游戏版本、兼容选项、相对系统时间及步骤名称。最后一步只代表执行进度。另附同次崩溃日志更有用。工作台设置页里的详细诊断是另外一个手动功能，可能包括角色信息。
3. 如果连主菜单都进不去，先检查 skse64.log 里实际加载的 DLL、游戏版本和对应地址库。打开阶段追踪不会记录进主菜单前的故障。说明问题时请写明发生在启动、按键打开、选头还是关闭，是否安装镜头、动作、HUD 或物理模组，以及 Shift 绑定的功能。
4. 回退到上一版时先退出游戏，停用可选补丁、示例扩展和新版框架，恢复原来的框架和头包。优先用测试前的存档。永久卸载全部框架前按原说明恢复角色原貌并另存。不要删除存档旁的 SKSE 配套文件。

## Compatibility notes

Studio 1.01 leaves the game’s window procedure untouched at startup and while editing. It uses SKSE events and checks window focus each frame while active. A focus change cancels a queued open request. Press the shortcut again after returning. The system cursor may appear briefly on some setups.

A player on 1.5.97 who had reported a startup crash could enter the game with NoWndProc T1. The release includes the same change. The specific cause on that installation remains unconfirmed.

Disable older overlays and T1 before installing 1.01. Keep existing head packs. Verify startup, load a separate test save, then open Studio and switch out and back. If a crash persists, note the exact stage and share the full crash report and skse64.log from the same run with personal paths redacted.

Choose either the full framework or the DLL overlay for an existing 1.00 install. Leave your head packs enabled. Start from a separate save. The default hotkey is F2. Release sprint, run and POV first. Studio uses the game's active crosshair target by default. Nearby characters remain available in the top-left roster.

If your character disappears or a camera mod takes over, try the optional Preserve Game Camera overlay after the framework. Open in third person. It keeps your camera, starts on the player, skips model hiding, portrait animation and optional cervical adjustment. The portrait controls are unavailable in this mode. Pick other characters from the roster.

The Disable Studio Extensions overlay pauses third-party Studio buttons, event delivery and native API requests. Third-party DLLs still load through SKSE. Test with one settings overlay at a time.

Only the trace overlays create StudioOpen.txt, under %LOCALAPPDATA%\MetaHead Studio\Settings\<installation>. Save the file before retrying. It shows the last stage reached and cannot establish the cause of a native crash. Include a crash log from the same attempt if available. For crashes before the main menu, check skse64.log. Remove the overlay to restore normal behavior.

This build passed offline checks. Live compatibility with individual mod lists still needs in-game confirmation.

## 手动设置

常规设置仍在 SKSE\Plugins\MetaHeadFramework.ini。可单独用 SKSE\Plugins\MetaHeadStudioCompatibility.ini 覆盖下面四项。没有覆盖文件时，使用框架 INI 的值。修改后要重新启动游戏。

```ini
[MetaHeadStudio]
PreserveGameCamera=false
EnableBTPSIntegration=false
TraceStudioOpen=false
EnableStudioExtensions=true
```

PreserveGameCamera 保留游戏视角。EnableBTPSIntegration 启用旧版 Better Third Person Selection 适配器，它依赖特定接口布局，未知版本请保持关闭。保留游戏镜头时不会调用该适配器。TraceStudioOpen 仅记录打开过程。EnableStudioExtensions 控制通过 MetaHead Studio 原生接口提供的第三方功能。将它设为 false 不会停用原有 Papyrus 接口或其他模组自己的逻辑。
