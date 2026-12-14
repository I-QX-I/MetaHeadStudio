<h1 align="center">MetaHead Studio</h1>
<p align="center">
  <a href="README.md">English</a> · <strong>简体中文</strong> · <a href="https://github.com/I-QX-I/MetaHeadStudio/releases/tag/v3.5.50">下载 3.5.50</a> · <a href="https://github.com/I-QX-I/MetaHeadStudio/releases/tag/v1.00">上一版本</a> · <a href="https://github.com/I-QX-I/MetaHeadStudio/issues/new/choose">反馈问题</a>
</p>

在 **《上古卷轴 5》特别版** 里，给自己和附近的 NPC 换上新头模。你可以调整五官、试戴发型、修改妆容、给人物补光，随时与原貌对比。框架会根据角色现有的身体适配颈部和皮肤，每个角色都能单独恢复原貌。

<p align="center">
  <a href="https://github.com/I-QX-I/MetaHeadStudio/releases/download/v3.5.50/MetaHead-Female-1.0.11.zip"><img src="docs/images/default-female.png" width="38%" alt="默认女性头模，棕红色短发"></a>
  <a href="https://github.com/I-QX-I/MetaHeadStudio/releases/download/v3.5.50/MetaHead-Male-1.0.14.zip"><img src="docs/images/default-male.png" width="38%" alt="默认男性头模，偏分短发与短须"></a>
  <br>
  <sub>默认头模预览 · 点击图片下载对应的 MO2 头包</sub>
</p>

## 我要下载哪一个？

**框架 3.5.50** 重点改进了镜头与按键异常恢复、兼容设置及第三方扩展接口。离线检查已通过，建议用独立存档在自己的整合包里先试。可查阅[本版说明和校验文件](https://github.com/I-QX-I/MetaHeadStudio/releases/tag/v3.5.50)，或使用[上一版本](https://github.com/I-QX-I/MetaHeadStudio/releases/tag/v1.00)。

| 你的情况 | 下载内容 |
| --- | --- |
| 第一次安装 | [3.5.50 完整框架](https://github.com/I-QX-I/MetaHeadStudio/releases/download/v3.5.50/MetaHeadStudio-1.00-Framework-3.5.50.zip) 和至少一个兼容头包 |
| 已装 1.00，想保留原配置 | [只更新 DLL](https://github.com/I-QX-I/MetaHeadStudio/releases/download/v3.5.50/MetaHeadStudio-3.5.50-DLL-only.zip)，作为独立模组排在原框架后面 |
| 想试试默认头模 | [默认女性 1.0.11](https://github.com/I-QX-I/MetaHeadStudio/releases/download/v3.5.50/MetaHead-Female-1.0.11.zip) · [默认男性 1.0.14](https://github.com/I-QX-I/MetaHeadStudio/releases/download/v3.5.50/MetaHead-Male-1.0.14.zip) |
| 想导入自己的 MetaHuman 角色 | [转换器 1.0.1 便携版](https://github.com/I-QX-I/MetaHeadStudio/releases/download/converter-1.0.1/MetaHead-Converter-1.0.1-Windows-x64.zip) · [导出要求和用法](docs/Converter.md) |
| 想做功能插件 | [开发包 · SDK V4](https://github.com/I-QX-I/MetaHeadStudio/releases/download/v3.5.50/MetaHeadStudio-Developer-Kit-3.5.50.zip) · [接口与扩展示例](docs/Extensions-v4.md) · [源码编译指南](docs/Build.md) |

已装 3.5.50 预发布版的用户可以继续使用，运行时 DLL 和两个默认头包完全相同，无需重装。

完整框架和 DLL 更新补丁二选一。GitHub 的 **Code → Download ZIP** 提供源代码，玩家直接下载上表的安装包即可。

## 第一次进游戏

1. 准备 Windows x64 和《上古卷轴 5》特别版。按游戏程序版本和商店选择匹配的 SKSE64、Address Library，并安装 Microsoft Visual C++ x64 运行库。支持物理的发型可选装 Faster HDT-SMP。
2. 用 Mod Organizer 2 安装 ZIP，启用 **MetaHeadStudioParts.esp** 和选好的头包。完整框架安装时可选语言和呼出键，老用户可沿用原快捷键。
3. 从 SKSE64 启动，等人物和镜头稳定后按快捷键，默认是 **F2**。对着 NPC 可以编辑对方，移开准星可以编辑自己，也可以从左上角选择附近角色。
4. 点击头模预览，按住「对比原版」暂看原貌。选择「原版头部」可恢复当前角色。编辑完点「完成」，另存新档后读回检查。

**人物消失或镜头异常** 时，可先用[保留游戏镜头补丁](https://github.com/I-QX-I/MetaHeadStudio/releases/download/v3.5.50/Optional-PreserveCamera.zip)，在第三人称下打开。**按键后闪退** 时，请看[诊断和恢复指南](docs/Studio-3.5.50.md)。可选设置补丁一次启用一个。[反馈问题](https://github.com/I-QX-I/MetaHeadStudio/issues/new/choose)时请附上版本号和最短复现步骤。

## 制作头包与开发功能插件

[![自动检查](https://github.com/I-QX-I/MetaHeadStudio/actions/workflows/public-checks.yml/badge.svg)](https://github.com/I-QX-I/MetaHeadStudio/actions/workflows/public-checks.yml)

| 方向 | 入口 |
| --- | --- |
| SKSE 功能插件 | [C 接口](include/MetaHeadStudio/API.h) · [C 和 C++ 示例](examples/sdk) · [V4 事件](docs/Extensions-v4.md)。保留 V1 至 V3 接口。 |
| Papyrus 脚本 | [函数声明](assets/papyrus/MetaHeadStudio.psc) · [示例脚本](examples/sdk/papyrus/MHSAuthorDemo.psc) |
| 第三方头包 | [头包 /7 格式](tools/schemas/metahead-pack-7.schema.json) · [表情通道](tools/schemas/metahead-channels-1.json) · [检查自己的头包](docs/Validation.md)。运行时兼容 /6。 |
| 框架维护 | [DLL 源码](src/metahead-framework) · [离线测试](tests) · [验收范围](docs/Validation.md) · [参与贡献](CONTRIBUTING.md) |

产品 **1.00** · 框架 **3.5.50** · 转换器 **1.0.1**。各组件独立编号。

[更新记录](CHANGELOG.md) · [社区行为准则](CODE_OF_CONDUCT.md) · [校验下载与反馈敏感问题](SECURITY.md)

## 许可与鸣谢

项目自有源代码采用 [Mozilla Public License 2.0](LICENSE)。[第三方组件](docs/Third-party%20notices.txt)和[转换器依赖](docs/Converter-Notices.txt)沿用各自许可。源码许可不授予游戏、美术作品、头包或角色数据的使用权。
