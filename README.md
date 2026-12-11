# MetaHead Studio

[简体中文](README.zh-CN.md) · [Downloads](https://github.com/I-QX-I/MetaHeadStudio/releases) · [Build and conversion guide](docs/Build.md)

MetaHead Studio lets you change the head of your player character or a nearby NPC in **Skyrim Special Edition for Windows**. Choose a head, adjust the face, try a hairstyle and compare the result with the original character in the same scene. You can restore each character separately.

## Playing

1. Install SKSE64 and Address Library for your game executable and storefront. Install the Microsoft Visual C++ x64 runtime. Faster HDT-SMP is optional for supported hair physics.
2. Install the framework and at least one compatible head pack using Mod Organizer 2. Enable the framework plugin and your chosen packs. Choose the interface language and shortcut in the installer.
3. Launch through SKSE. Open Studio with the shortcut you selected, pick a character and choose a head. You can change the shortcut under Settings.
4. Hold the comparison control for a temporary preview. Choose **Original Head** to restore the selected character. Finish editing and save in game.

The in-game tools cover facial sculpting, ear angle, hair placement and color, eyes, makeup layers, portrait lighting and thumbnails. The runtime adapts the neck and skin to the receiving character. Check the result with your own body, lighting and outfit combination.

## Converting a head

Start with your completed MetaHuman DCC export, its maps and a square PNG portrait. The [converter](creator/convert.py) builds and checks an independent head pack for MO2. **The matching MetaHead standard data kit is required separately.** The source archive alone is insufficient for conversion. See the [setup and example command](docs/Build.md#convert-a-completed-export).

## Developing extensions

- [Native API](include/MetaHeadStudio/API.h) and [C, C++ and Papyrus examples](examples/sdk)
- [Papyrus declarations](assets/papyrus/MetaHeadStudio.psc)
- [Pack format](tools/schemas/metahead-pack-7.schema.json) and [expression channels](tools/schemas/metahead-channels-1.json)
- [Runtime](src/metahead-framework) and [offline tests](tests)

Product **1.00** · Framework **3.5.49** · Pack format **metahead-pack/7**. Product, framework and pack versions are tracked independently.

## License

The project's original source files are covered by the [Mozilla Public License 2.0](LICENSE).

This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.

[Third-party components](docs/Third-party%20notices.txt) retain their own licenses. The code license does not grant rights to game assets, character data or artwork.
