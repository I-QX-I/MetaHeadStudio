# Build and conversion guide / 构建与转换指南

[Public checks without a game installation / 无游戏环境的公开测试](../CONTRIBUTING.md) · [Validate an existing pack / 验收已有头包](Validation.md)

## Native build

Use Windows x64, Visual Studio Build Tools with Desktop development with C++, MSVC with C++23 support, the Windows SDK, CMake 3.24+ and Ninja. The script uses the CMake and Ninja tools installed with Visual Studio. The DNA compiler uses AVX2.

在首次配置前，将 MHS_SDK 指向准备好的 64 位 Release 依赖目录。更换依赖时使用新的构建目录。依赖目录结构如下。

```text
commonlibsse-ng/
  include/
  extern/openvr/headers/
  lib/CommonLibSSE.lib
imgui/
  imgui.cpp, imgui_draw.cpp, imgui_tables.cpp, imgui_widgets.cpp, headers
  backends/imgui_impl_dx11.cpp and headers
vcpkg/
  include/
  lib/fmt.lib
  lib/spdlog.lib
```

Use multi-runtime CommonLibSSE-NG, Dear ImGui (tested with 1.90.7) and matching x64 libraries. Include their dependencies, including the headers for DirectXTK, fmt, spdlog, xbyak, RapidJSON, mmio and binary_io. The CMake configuration caches the SDK directory. Start in a new build directory when switching SDKs.

```powershell
$env:MHS_SDK = 'D:\SDK\cpp-sdk'
./tools/build-native.ps1 -Targets @('MetaHeadFramework','agy_dna_compiler','runtime_acceptance','sdk_client_acceptance')
./build/native/bin/sdk_client_acceptance.exe (Resolve-Path ./build/native/bin/MetaHeadFramework.dll).Path
```

To build just the standalone DNA compiler with the Visual Studio generator, run the following from the repository root. 仅编译 DNA 工具时可单独构建，省去游戏插件的 SDK 依赖。

```powershell
cmake -S src/agy-dna-compiler -B build/dna -A x64
cmake --build build/dna --config Release
$env:METAHEAD_NATIVE_BIN = (Resolve-Path build/dna/Release).Path
```

### MetaHead Studio 1.01 · Framework 3.5.51

Before building this version, check the DX11 backend in your local SDK. If its failed index-buffer Map returns immediately after a successful vertex-buffer Map, apply [the small cleanup patch](imgui-dx11-map-release.patch) in the SDK root. Skip it when the equivalent Unmap is already present. The patch targets the tested ImGui layout. Inspect any context mismatches for other versions. Use an isolated copy of the SDK for testing.

在本地 SDK 副本中检查 imgui/backends/imgui_impl_dx11.cpp。如果索引缓冲区映射失败时直接返回、没有释放这次映射的顶点缓冲区，先在 SDK 根目录应用上面的补丁。已有相同清理逻辑时可跳过。扩展实例与测试使用以下命令，需 Python 3 和上面列出的本地依赖。测试使用离线 D3D11 和进程内接口。实机验证见[安装说明](Studio-3.5.51.md)和[扩展协议](Extensions-v4.md)。

```powershell
./tools/build-native.ps1 -Targets @('MetaHeadFramework','MetaHeadStudioInspector','runtime_acceptance','sdk_client_acceptance')
./build/native/bin/sdk_client_acceptance.exe (Resolve-Path ./build/native/bin/MetaHeadFramework.dll).Path
python tests/extension_abi.py ./build/native/bin/MetaHeadFramework.dll
./build/native/bin/runtime_acceptance.exe --studio-render-recovery
./build/native/bin/runtime_acceptance.exe --studio-visibility
./build/native/bin/runtime_acceptance.exe --studio-clicks
```

## Convert a completed export

**[Windows portable converter](https://github.com/I-QX-I/MetaHeadStudio/releases/download/converter-1.0.1/MetaHead-Converter-1.0.1-Windows-x64.zip)** · [中文与英文操作指南 / Quick start](Converter.md)

For a source build, use this revision or later, a compatible Python x64 environment, the compiled agy_dna_compiler.exe and DirectXTex texconv.exe. [Extract the standard data ZIP](https://github.com/I-QX-I/MetaHeadStudio/releases/download/converter-1.0.1/MetaHead-Standard-Data-1.0.1.zip) at the repository root so that assets/standard/standard-files.json exists. Leave MHS_STANDARD unset for this layout or point it at the directory containing that file. The standalone data ZIP requires the updated converter. The older 1.00 developer archive predates the new collar tables.

源码用户请使用本次更新后的转换程序。将[标准数据包](https://github.com/I-QX-I/MetaHeadStudio/releases/download/converter-1.0.1/MetaHead-Standard-Data-1.0.1.zip)解压到仓库根目录，确认存在 assets/standard/standard-files.json。默认路径无需设置 MHS_STANDARD。另放目录时，将它指向该清单所在文件夹。旧版 1.00 开发包不能直接读取新版颈口数据。使用便携版时无需这些配置。

The portable launcher can be rebuilt using tools/build-converter-ui.ps1 on Windows with the .NET Framework C# compiler. Its source is tools/Converter.cs. Bundled component versions and licenses are listed in [Converter Notices](Converter-Notices.txt).

Prepare a DCC folder containing head.dna (DNA v2.5) and the complete Maps directory. Keep the exported filenames, including Head_Basecolor.png, Head_Normal.png, Head_SRMF.png, Eyes_Color.png, Eyes_Normal.png, Eyelashes_Color.png, Teeth_Color.png and Teeth_Normal.png. Supply a square PNG for the selection card.

```powershell
py -3.12 -m venv .venv
./.venv/Scripts/python.exe -m pip install -r requirements.txt
$env:MHS_STANDARD = 'D:\SDK\standard'
$env:TEXCONV = 'D:\SDK\texconv.exe'
./.venv/Scripts/python.exe creator/convert.py D:\Example\DCC D:\Example\River.zip --id river-head --prefix River --gender female --name River --author Example --portrait D:\Example\portrait.png
```

Choose a new ZIP filename, a unique lowercase ASCII ID (2–40 characters) and a unique ASCII node prefix beginning with a letter (2–12 characters). Use male or female for gender. METAHEAD_NATIVE_BIN defaults to build/native/bin. The converter checks the manifest, part references, morphs and expression channel alignment before writing the archive.

准备完整的 DCC 目录和正方形 PNG 肖像。保留贴图原文件名，为每颗头指定独立的 ID 和节点前缀，性别填 male 或 female。输出文件必须尚不存在。工具会在写出 ZIP 前检查清单、部件引用、变形和表情通道。

## Check the result / 验收

Install the ZIP in a separate MO2 profile with the framework. Compare the original and converted character under ambient and side lighting. Inspect the nose, back of the head, ears and collar. Check blinking, speech, head turns, clothing changes, save and reload, and restoring the original head.

在独立 MO2 配置里安装框架与转换结果。分别用环境光和侧光检查鼻部、后脑、耳廓、颈口，再复核眨眼、说话、转头、换装、存读档和恢复原版。离线检查无法确认实机观感。
