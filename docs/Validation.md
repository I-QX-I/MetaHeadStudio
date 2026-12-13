# Head pack checks · 头包检查

[English](#english) · [中文](#中文) · [Framework builds / 框架构建](Build.md) · [SDK](Extensions-v4.md)

## English

Use a source checkout and Python 3.12 x64 for these checks. Players can install the [release ZIPs](https://github.com/I-QX-I/MetaHeadStudio/releases/tag/v1.00-3.5.50) directly. Authors who only want to convert a DCC export can use the [portable tool](Converter.md).

### Check a /7 manifest

From the repository root in PowerShell, create an isolated environment once. The last command reads the manifest in place. It also accepts an unpacked pack root or a `pack.json` inside the pack's ID folder.

```powershell
py -3.12 -m venv .venv
./.venv/Scripts/python.exe -m pip install -r requirements-dev.txt
./.venv/Scripts/python.exe tools/check_head.py 'D:\Heads\River.zip'
```

This checks one manifest, its UTF-8 encoding and structure, duplicate keys, the folder ID, required features and the minimum framework version against this checkout. It does not open the NIF, TRI or texture assets. Legacy /6 packs remain supported in the game. This author command targets /7.

### Check the unpacked assets

Extract the [standard data](https://github.com/I-QX-I/MetaHeadStudio/releases/download/converter-1.0.1/MetaHead-Standard-Data-1.0.1.zip) at the repository root. Verify that `assets/standard/standard-files.json` exists. Alternatively, set `MHS_STANDARD` to the directory containing that file. Unpack a **single** trusted head pack to its own directory, with `SKSE` and `meshes` directly inside.

```powershell
./.venv/Scripts/python.exe tools/check_head.py 'D:\Heads\River' --full
```

For physics XML, supply a local copy of the FSMP validator schema matching the authored XML. The public archive excludes the external XSD. If it is absent, the check stops with an error. You can also place it at `tools/schemas/hdtSMP64.xsd` in your local checkout.

```powershell
./.venv/Scripts/python.exe tools/check_head.py 'D:\Heads\River' --full --fsmp-schema 'D:\SDK\FSMP\hdtSMP64.xsd'
```

A successful full check prints **PASS assets** and exits with code zero. It checks part references, mesh data, expressions, textures and any linked physics XML. Next, verify hair motion, lighting, neck fit, dialogue, reverting appearance and reloading a separate save in the game.

## 中文

玩家可以直接[下载安装包](https://github.com/I-QX-I/MetaHeadStudio/releases/tag/v1.00-3.5.50)。只想把自己的 DCC 导出转换为头包时，可用[便携转换器](Converter.md)。以下命令供头包作者在源码根目录的 PowerShell 中使用，需要 Python 3.12 x64。

### 快速检查清单

```powershell
py -3.12 -m venv .venv
./.venv/Scripts/python.exe -m pip install -r requirements-dev.txt
./.venv/Scripts/python.exe tools/check_head.py 'D:\头模\示例.zip'
```

前两行只需准备一次。最后一行也接受单个头包解压后的根目录，或位于头包 ID 文件夹里的 `pack.json`。它检查 /7 清单格式、编码、重复键、目录 ID、必需功能和当前源码的框架版本。显示 **PASS manifest** 代表清单通过，模型、贴图和物理还需另测。游戏运行时保留 /6 兼容。

### 完整检查资源

将[标准数据](https://github.com/I-QX-I/MetaHeadStudio/releases/download/converter-1.0.1/MetaHead-Standard-Data-1.0.1.zip)解压到仓库根目录，确认存在 `assets/standard/standard-files.json`。也可将 `MHS_STANDARD` 指向含此文件的目录。单独解压一个可信头包，指定直接包含 `SKSE` 和 `meshes` 的文件夹。

```powershell
./.venv/Scripts/python.exe tools/check_head.py 'D:\头模\示例' --full
```

头发含物理 XML 时，还需提供与该 XML 匹配的 FSMP 校验文件。公开源码不附带这个外部文件，缺少时完整检查会报错。可以临时指定路径，也可在本地放入 `tools/schemas/hdtSMP64.xsd`。

```powershell
./.venv/Scripts/python.exe tools/check_head.py 'D:\头模\示例' --full --fsmp-schema 'D:\SDK\FSMP\hdtSMP64.xsd'
```

看到 **PASS assets** 且退出码为零，说明部件引用、模型、表情、贴图和相关物理 XML 已通过离线检查。仍需进游戏查看发型物理、光照、接颈、对话表情、恢复原貌和存读档。

## Public test coverage · 公开测试范围

| Check / 检查 | Evidence / 能确认的内容 |
| --- | --- |
| [Public checks](https://github.com/I-QX-I/MetaHeadStudio/actions/workflows/public-checks.yml) | Windows builds of the DNA compiler, converter UI and C/C++ clients. Documentation links, schema checks, diagnostic replay, pinned release digests, default manifests and V1–V4 calls against the published DLL. Windows 工具编译、文档与协议、诊断回放、发布包校验及成品 DLL 接口调用。 |
| [Native build](Build.md) | Rebuild the game plugin and run renderer and controller tests with a prepared SDK. 自备依赖重新编译游戏插件，执行绘制与交互回归。 |
| [Game session](Studio-3.5.50.md) | Each mod list, camera takeover, appearance, physics, frame times and actual save recovery require in-game checks. 实机兼容性、观感、性能和真正的存档恢复均需在游戏中确认。 |

The public workflow tests the published DLL. Rebuilding the entire SKSE runtime requires the separate C++ SDK. 公开工作流调用已发布的 DLL，完整编译运行时还需要独立的 C++ 依赖。
