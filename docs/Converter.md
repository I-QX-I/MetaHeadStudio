# MetaHead Converter 1.0.1

[Download 1.0.1 / 下载便携版](https://github.com/I-QX-I/MetaHeadStudio/releases/download/converter-1.0.1/MetaHead-Converter-1.0.1-Windows-x64.zip) · [Validate a head pack / 检查头包](Validation.md)

## 中文

适用于 Windows 10/11 x64、支持 AVX2 的处理器。窗口使用系统的 .NET Framework 4.8。便携版已带编译器、标准数据、Python 环境和贴图工具。转换在本机完成，无需安装游戏或联网。

1. 将整个 ZIP 解压到较短的可写路径，例如 `D:\MetaHead`。双击 **MetaHead Converter.exe**。
2. 选择已完成的 MetaHuman DCC 导出中的 `head.dna` 和一张正方形 PNG 肖像。支持 DNA v2.5 和与本包匹配的标准拓扑。请将下面列出的贴图保留在同级 Maps 目录。
3. 输入角色名、作者，选择女性或男性。新头包可用自动生成的 ID。更新已用本工具转换的角色时，填回原来的 ID，以保持节点前缀一致。
4. 点「选择保存位置并转换」，选择一个新的 ZIP 文件名。看到「完成」后，用 MO2 安装生成的 ZIP，配合 MetaHead Studio 框架使用。转换工具本身放在游戏目录外。

若有报错，请先看窗口末尾的提示，检查缺件、肖像尺寸和导出版本。请勿混合不同版本的标准数据。输入目录保持不变。

## English

For Windows 10/11 x64 with AVX2 and .NET Framework 4.8 for the window. The portable package contains the compiler, standard data, Python runtime and texture tools. Conversion runs locally and works offline without an installed game.

1. Extract the complete ZIP into a short writable path such as `D:\MetaHead`. Run **MetaHead Converter.exe**.
2. Select `head.dna` from a completed MetaHuman DCC export and a square PNG portrait. Use DNA v2.5 with the matching standard topology. Keep the Maps folder next to the DNA file.
3. Enter a display name and author, then select female or male. The generated ID is suitable for a new pack. Reuse the same ID for updates made with this tool so that the node prefix stays stable.
4. Click **Save as MO2 ZIP** and choose a new filename. Wait for **Ready for MO2**. Install the generated ZIP alongside the MetaHead Studio framework in MO2. Keep the converter outside the game directory.

If conversion fails, read the last lines of the log. Check the listed files, portrait size and export version. Keep all standard data files from the same release. The converter leaves the input export intact.

## 输入目录 / Input folder

```text
DCC/
  head.dna
  Maps/
    Head_Basecolor.png
    Head_Normal.png
    Head_SRMF.png
    Eyes_Color.png
    Eyes_Normal.png
    Eyelashes_Color.png
    Teeth_Color.png
    Teeth_Normal.png
```

## 可选命令行 / Optional command line

```powershell
./runtime/python.exe -B -X utf8 -u creator/convert.py D:\Example\DCC D:\Example\River.zip --id river-head --prefix River --gender female --name River --author Example --portrait D:\Example\portrait.png
```

[Source and license / 源码与许可](https://github.com/I-QX-I/MetaHeadStudio/tree/converter-1.0.1) · [Game framework / 游戏框架](https://github.com/I-QX-I/MetaHeadStudio/releases/tag/v1.00-3.5.50)
