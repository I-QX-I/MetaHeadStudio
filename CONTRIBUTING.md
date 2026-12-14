# Contributing · 参与贡献

[Problem reports / 反馈问题](https://github.com/I-QX-I/MetaHeadStudio/issues/new/choose) · [Build guide / 编译指南](docs/Build.md) · [Pack checks / 头包验收](docs/Validation.md)

[Community guidelines / 社区行为准则](CODE_OF_CONDUCT.md) · [Sensitive reports / 敏感问题](SECURITY.md)

## Start with the smallest reproducible case

Use a separate MO2 profile and a disposable save. Report the game version and store, SKSE and Address Library versions, active framework DLL and the steps that trigger the problem. A crash before the main menu needs different evidence from a crash after pressing F2. For camera issues, include what Shift is bound to and whether Studio had been opened in that session.

Issues are public. Remove user names, local paths and unrelated plugin details from logs. Keep private saves, DNA, unpublished art, SDK dependencies and access tokens out of issues and commits.

## Test a change

Run commands from the repository root in PowerShell. Use [the native guide](docs/Build.md) if you change the SKSE runtime. The smaller build below tests the public clients and DNA compiler without a game installation.

```powershell
py -3.12 -m venv .venv
./.venv/Scripts/python.exe -m pip install -r requirements-dev.txt
./.venv/Scripts/python.exe tests/public_contract.py
./.venv/Scripts/python.exe tests/flight_recording.py
cmake -S tests/public -B build/public -A x64
cmake --build build/public --config Release
./tools/build-converter-ui.ps1 -OutputDirectory build/public/ui
```

To test against the pinned 1.01 release (framework 3.5.51), the next command downloads the public assets, verifies the pinned SHA-256 list and loads the verified DLL in a separate test process. For offline use replace `--download` with `--assets 'D:\Release'` pointing at all ten ZIPs and SHA256SUMS.txt.

```powershell
./.venv/Scripts/python.exe tests/public_release.py --download --client build/public/Release/sdk_client_acceptance.exe
```

Keep each pull request focused. Describe the affected versions, behavior before and after, tests run and any remaining in-game checks. Preserve previous API table layouts and save readers. Document new capabilities and handling for a missing dependency. Keep the two README files and applicable examples in sync.

## 中文

使用独立 MO2 配置和测试档。提交问题时写明游戏版本及商店、SKSE、地址库、实际生效的框架 DLL 版本和复现步骤。注明闪退发生在主菜单前、读档时还是按键后。镜头问题请说明 Shift 的绑定及本次游玩是否打开过工作台。

反馈和拉取请求是公开的。请先去掉日志中的用户名、路径及无关模组细节。私人存档、DNA、未公开素材、第三方 SDK 和访问令牌请留在本地。

在仓库根目录依次运行上面的命令。第一组命令检查公开协议、诊断记录和工具编译。第二组会下载发布附件、核对固定的 SHA-256 清单，并在测试进程加载已验证的 DLL。离线时可将 `--download` 换为 `--assets 'D:\Release'`，目录里应有 10 个 ZIP 和 SHA256SUMS.txt。修改运行时后还需按[完整编译指南](docs/Build.md)重建 DLL。

每个拉取请求集中处理一个问题。写清影响版本、改动前后的表现、已做测试和待实机核验的部分。保留旧版接口布局和存档读取能力，记录新功能的前置条件与缺失时的行为，同时更新中英文说明。
