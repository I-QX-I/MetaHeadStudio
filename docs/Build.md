# Build and conversion guide / 构建与转换指南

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

## Convert a completed export

Use Python 3.12 x64, the compiled agy_dna_compiler.exe, DirectXTex texconv.exe and a matching MetaHead standard data kit. The kit supplies the registered topology and binding tables, mesh templates, body references and material lookup maps. It is a separate dependency and is not included in this repository or the player packs. Set MHS_STANDARD to the kit root containing topology/dna-binding.npz, carrier, body-fixtures and materials.

使用 Python 3.12 x64 和上一步的编译器。请将 TEXCONV 指向 DirectXTex 的 texconv.exe，将 MHS_STANDARD 指向匹配的标准数据根目录。该目录需要拓扑与绑定表、网格模板、身体参考和材质映射表。仓库和玩家安装包均不含这套数据。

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
