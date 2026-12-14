# Release history · 更新记录

Framework, head packs and converter are versioned separately. 框架、头包和转换器独立编号。

## [MetaHead Studio 1.01 · Framework 3.5.51 · 2026-12-14](https://github.com/I-QX-I/MetaHeadStudio/releases/tag/v1.01)

- **Startup compatibility.** Studio no longer replaces the game’s window procedure. A Skyrim SE 1.5.97 player who reported a startup crash confirmed that the NoWndProc T1 build let them enter the game. The exact cause in that mod list remains unconfirmed.
- **Input.** After a focus change or window replacement, Studio discards stale input and cancels any queued opening gesture. Input continues through SKSE.
- **Upgrade.** Disable older DLL overlays, including T1. Keep the 1.00 base and install the [1.01 DLL overlay](https://github.com/I-QX-I/MetaHeadStudio/releases/download/v1.01/MetaHeadStudio-1.01-3.5.51-DLL-only.zip) after it, or use the [full package](https://github.com/I-QX-I/MetaHeadStudio/releases/download/v1.01/MetaHeadStudio-1.01-Framework-3.5.51.zip). Existing packs, save format and SDK V4 are unchanged.
- **启动兼容性。** 工作台不再替换游戏窗口过程。此前反馈进游戏闪退的 1.5.97 玩家已确认 NoWndProc T1 可以进入游戏。原整合包中的具体冲突原因尚未确定。
- **输入与升级。** 失焦或窗口更换时清除旧输入，取消等待中的打开请求。升级前请停用旧 DLL 补丁和 T1。现有头包、存档格式和 SDK V4 保持不变。[安装与回退](docs/Studio-3.5.51.md)

## [Framework 3.5.50 · 2026-12-14](https://github.com/I-QX-I/MetaHeadStudio/releases/tag/v3.5.50)

- [Developer kit / 开发包](https://github.com/I-QX-I/MetaHeadStudio/releases/download/v3.5.50/MetaHeadStudio-Developer-Kit-3.5.50.zip) includes SDK V4, a head pack checker and the DNA compiler. 内含 V4 接口、头包检查工具及 DNA 编译器。
- The 3.5.50 preview and this release have identical runtime DLLs and default packs. 运行时 DLL 和默认头包与 3.5.50 预发布版一致，已安装者无需重装。
- Wait for held controls, game pause and submitted UI rendering before the portrait preview. Restore preview visibility when the camera changes hands. 开台等待操作键释放、暂停生效和绘制提交，镜头被接管时恢复预览修改过的可见性。
- Add optional camera preservation, opening trace and extension switches. Default targeting follows the game's crosshair. 新增保留游戏镜头、开台追踪与扩展开关，默认按原生准星选择目标。
- Isolate malformed manifests and add V4 Studio events while retaining V1–V3. 异常清单独立处理，V4 新增工作台事件，兼容旧接口。
- Default female 1.0.11 and male 1.0.14 are standalone downloads. 默认男女头模分别下载，已有头包可以继续使用。

Offline verification includes the published binaries. Camera conflicts and the two reported symptoms still need in-game confirmation. 成品 DLL 已通过离线验证，人物消失、开台闪退和镜头冲突仍需在相关整合包中实机确认。

[Upgrade and rollback / 升级与回退](docs/Studio-3.5.50.md) · [SDK V4](docs/Extensions-v4.md)

## [Converter 1.0.1 · 便携转换器](https://github.com/I-QX-I/MetaHeadStudio/releases/tag/converter-1.0.1)

Portable Windows conversion from a completed DCC export, plus a separate data archive for source builds. Windows 便携版可直接读取完整 DCC 导出。开发者可单独下载标准数据。

## [Studio 1.00 · Framework 3.5.49](https://github.com/I-QX-I/MetaHeadStudio/releases/tag/v1.00)

Previous framework, default female 1.0.5 and male 1.0.6. This release retains the original developer kit for reference. 保留上一版框架、默认女性 1.0.5、默认男性 1.0.6 和旧版开发包，供复现与回退使用。
