# MetaHead Studio

[English](README.md) · [下载](https://github.com/I-QX-I/MetaHeadStudio/releases) · [构建与转换](docs/Build.md)

MetaHead Studio 让你在 Windows 版《上古卷轴 5》特别版里为玩家和附近的 NPC 更换头模。你可以在同一场景下调整五官、耳廓开合、发型贴合与发色，搭配眼睛和分层妆容，设置人像灯光并拍摄缩略图。每个角色都能单独恢复原貌。

## 在游戏中使用

1. 安装与游戏版本和商店匹配的 SKSE64、Address Library，以及 Microsoft Visual C++ x64 运行库。支持物理的发型可选装 Faster HDT-SMP。
2. 用 MO2 安装框架和至少一个兼容头包，启用框架插件与所选头包。在安装器里选择界面语言和呼出快捷键。
3. 通过 SKSE 启动游戏，按自己选的快捷键打开工作台。选择玩家或附近角色，点击头模卡片即可预览。快捷键可以在「设置」里重新录制。
4. 按住「对比原版」暂看原貌。选择「原版头部」可恢复当前角色。编辑完点「完成」，再在游戏里存档。

框架会根据角色的身体调整接颈和皮肤。请在自己的整合环境中复核换装、不同光照和读档后的效果。

## 转换自己的头包

准备已完成的 MetaHuman DCC 导出目录、配套贴图和正方形 PNG 肖像。[转换工具](creator/convert.py) 会构建并检查独立的 MO2 头包。**还需要单独准备匹配的 MetaHead 标准数据包**，只下载仓库源码无法完成转换。环境变量和命令见[构建与转换指南](docs/Build.md)。

## 开发接口

- [原生接口](include/MetaHeadStudio/API.h)与 [C、C++、Papyrus 示例](examples/sdk)
- [Papyrus 声明](assets/papyrus/MetaHeadStudio.psc)
- [头包格式](tools/schemas/metahead-pack-7.schema.json)与[表情通道](tools/schemas/metahead-channels-1.json)
- [框架源码](src/metahead-framework)与[离线测试](tests)

产品版本 **1.00**，框架版本 **3.5.49**，头包协议 **metahead-pack/7**。三者独立编号。

项目自有源码使用 [MPL 2.0](LICENSE)。[第三方组件](docs/Third-party%20notices.txt)沿用各自许可。源码许可不授予游戏资源、角色数据或美术作品的使用权。
