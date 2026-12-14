<h1 align="center">MetaHead Studio</h1>
<p align="center">
  <strong>English</strong> · <a href="README.zh-CN.md">简体中文</a> · <a href="https://github.com/I-QX-I/MetaHeadStudio/releases/tag/v1.01">Download 1.01</a> · <a href="https://github.com/I-QX-I/MetaHeadStudio/releases/tag/v3.5.50">Previous version</a> · <a href="https://github.com/I-QX-I/MetaHeadStudio/issues/new/choose">Get help</a>
</p>

Give your player or a nearby NPC a new head in **Skyrim Special Edition**. Try a hairstyle, adjust facial features, makeup and portrait lighting, then compare the result with the original character. Each character keeps a separate appearance. The framework adapts the neck and skin to the receiving character.

<p align="center">
  <a href="https://github.com/I-QX-I/MetaHeadStudio/releases/download/v1.01/MetaHead-Female-1.0.11.zip"><img src="docs/images/default-female.png" width="38%" alt="Default female head with a short auburn bob"></a>
  <a href="https://github.com/I-QX-I/MetaHeadStudio/releases/download/v1.01/MetaHead-Male-1.0.14.zip"><img src="docs/images/default-male.png" width="38%" alt="Default male head with swept hair and a short beard"></a>
  <br>
  <sub>Default head pack previews · Select a portrait to download its MO2 ZIP</sub>
</p>

## Choose your download

**1.01** improves startup compatibility. Studio leaves the game’s window procedure untouched and clears pending input when focus changes. [Release notes and checksums](https://github.com/I-QX-I/MetaHeadStudio/releases/tag/v1.01) · [Previous release 1.00](https://github.com/I-QX-I/MetaHeadStudio/releases/tag/v3.5.50)

| What you want to do | Download |
| --- | --- |
| Install for the first time | [Full framework 1.01](https://github.com/I-QX-I/MetaHeadStudio/releases/download/v1.01/MetaHeadStudio-1.01-Framework-3.5.51.zip) and at least one head pack |
| Upgrade an existing 1.00 installation | [DLL-only overlay](https://github.com/I-QX-I/MetaHeadStudio/releases/download/v1.01/MetaHeadStudio-1.01-3.5.51-DLL-only.zip) after your current framework |
| Add the default heads | [Female 1.0.11](https://github.com/I-QX-I/MetaHeadStudio/releases/download/v1.01/MetaHead-Female-1.0.11.zip) · [Male 1.0.14](https://github.com/I-QX-I/MetaHeadStudio/releases/download/v1.01/MetaHead-Male-1.0.14.zip) |
| Convert your own MetaHuman DCC export | [Portable converter 1.0.1](https://github.com/I-QX-I/MetaHeadStudio/releases/download/converter-1.0.1/MetaHead-Converter-1.0.1-Windows-x64.zip) · [Required files](docs/Converter.md) |
| Develop an integration | [Developer kit · SDK V4](https://github.com/I-QX-I/MetaHeadStudio/releases/download/v1.01/MetaHeadStudio-1.01-Developer-Kit-3.5.51.zip) · [API and examples](docs/Extensions-v4.md) · [Source build](docs/Build.md) |

Upgrading from 1.00 or NoWndProc T1? Keep the base framework, disable any older DLL overlay and let the 1.01 overlay win the file conflict. Keep your existing head packs and settings.

Use one framework option. The **Code → Download ZIP** button gives you source files. Players only need the release packages above.

## First session

1. Use Windows x64, Skyrim Special Edition and the SKSE64 and Address Library builds matching your executable and storefront. Install the Microsoft Visual C++ x64 runtime. Faster HDT-SMP is optional for supported hair physics.
2. Install the ZIPs in Mod Organizer 2. Enable **MetaHeadStudioParts.esp** and the packs you want. Choose the installer language and shortcut. Existing users can keep their previous shortcut.
3. Launch through SKSE64. Let the camera settle, then press **F2** by default. Aim at an NPC to start with them, or select a nearby character in the top-left roster. Clear the crosshair to start on yourself.
4. Choose a head. Hold the comparison button to preview the original. Select **Original Head** to restore that character. Finish editing, save in a new slot and check again after loading.

**For a missing body or a camera conflict**, try [Preserve Camera](https://github.com/I-QX-I/MetaHeadStudio/releases/download/v1.01/Optional-PreserveCamera.zip) in third person. **For a crash at game startup or when opening Studio**, see [the trace and recovery guide](docs/Studio-3.5.51.md). Use one optional settings overlay at a time. [Report a problem](https://github.com/I-QX-I/MetaHeadStudio/issues/new/choose) with your versions and the shortest steps that reproduce it.

## Build and extend

[![Public checks](https://github.com/I-QX-I/MetaHeadStudio/actions/workflows/public-checks.yml/badge.svg)](https://github.com/I-QX-I/MetaHeadStudio/actions/workflows/public-checks.yml)

| Interface | Current contract |
| --- | --- |
| Native SKSE plugins | [C header](include/MetaHeadStudio/API.h) · [C and C++ examples](examples/sdk) · [V4 events](docs/Extensions-v4.md). V1–V3 remain available. |
| Papyrus | [Declarations](assets/papyrus/MetaHeadStudio.psc) · [Example script](examples/sdk/papyrus/MHSAuthorDemo.psc) |
| Independent head packs | [Pack /7 schema](tools/schemas/metahead-pack-7.schema.json) · [Expression channels](tools/schemas/metahead-channels-1.json) · [Validate a pack](docs/Validation.md). The runtime also reads /6. |
| Framework source | [Runtime](src/metahead-framework) · [Offline tests](tests) · [Test coverage](docs/Validation.md) · [Contributing](CONTRIBUTING.md) |

Product **1.01** · Framework **3.5.51** · Converter **1.0.1**. The components have independent version numbers.

[Release history](CHANGELOG.md) · [Community guidelines](CODE_OF_CONDUCT.md) · [Verify downloads and report sensitive issues](SECURITY.md)

## License and credits

Original source code is covered by the [Mozilla Public License 2.0](LICENSE). [Third-party components](docs/Third-party%20notices.txt) and [converter dependencies](docs/Converter-Notices.txt) retain their respective licenses. The code license does not grant rights to the game, artwork, head packs or character data.
