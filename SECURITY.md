# Reporting sensitive issues · 敏感问题反馈

For routine compatibility issues, including a crash with a particular mod list, start with the [diagnostic guide](docs/Studio-3.5.50.md) and [public issue forms](https://github.com/I-QX-I/MetaHeadStudio/issues/new/choose).

If the report involves private data or a suspected security flaw, keep the details private. Use **Report a vulnerability** if available. Otherwise, request a private contact channel in a brief issue giving only the component and version. Do not post personal data, unredacted logs, private links, credentials, or files that reproduce a security flaw.

## Check a release file

Compare a downloaded ZIP with the corresponding entry in the same release's [SHA256SUMS.txt](https://github.com/I-QX-I/MetaHeadStudio/releases/download/v1.00-3.5.50/SHA256SUMS.txt). For example, run the following command from the download directory in PowerShell.

```powershell
Get-FileHash -Algorithm SHA256 -LiteralPath '.\MetaHeadStudio-1.00-Framework-3.5.50.zip'
```

A digest matches one file to the published checksum. Choose trusted sources for native plugins. A Studio extension shares the game process. Disabling Studio events does not stop SKSE from loading another DLL. To remove an extension from a test, quit the game and disable its own mod before restarting.

## 中文

常见闪退或整合包冲突请先查阅[诊断指南](docs/Studio-3.5.50.md)，通过[公开表单](https://github.com/I-QX-I/MetaHeadStudio/issues/new/choose)提交。

涉及隐私或疑似安全缺陷时，请保留细节。若仓库提供 **Report a vulnerability**，可用该入口私下反馈。若无此入口，可公开写明组件与版本，请求私下联系渠道。不要公开个人资料、未经处理的日志、私人链接、凭据或能触发安全问题的文件。

在下载目录打开 PowerShell，运行上面的命令，将 ZIP 的 SHA-256 与同一发布页的校验文件对照。原生插件和游戏共用进程，建议只安装来源可信的插件。需要完全排除某个扩展时，请先退出游戏，在模组管理器里停用对应模组后再启动。
