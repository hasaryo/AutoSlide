# AutoSlide

SKSE plugin for Skyrim SE (`1.5.97`), AE (`1.6.x`, `1.7.x`) and VR (`1.4.15`) that runs your BodySlide builds when the game starts. Install an armor, start the game, done.

## Features
- Builds the body and armor your load order uses, with morphs for RaceMenu, OBody NG and BodyGen.
- Auto-Conform: armor without BodySlide files gets morphs from your installed body.
- Works with and without OBody NG. Without it, armor is built in the shape of the body you already have.
- Only new or changed outfits are built after the first start.
- Mod Organizer 2: everything goes into one output mod. Vortex and manual installs: replaced meshes are backed up first.

Settings are explained in [AutoSlide.ini](dist/Data/SKSE/Plugins/AutoSlide.ini).

## Requirements
- SKSE64 / SKSEVR and Address Library (or VR Address Library)
- RaceMenu
- A body mod with BodySlide files, such as CBBE, 3BA, BHUNP, UBE or HIMBO
- Recommended: OBody NG

## Building from Source
Needs [XMake](https://xmake.io) 3.0+ and Visual Studio with C++23.

```bat
git clone https://github.com/hasaryo/AutoSlide.git
cd AutoSlide
```

The libraries it uses go into `refs\`:
```bat
git clone https://github.com/ousnius/BodySlide-and-Outfit-Studio.git refs/BodySlide-and-Outfit-Studio
git -C refs/BodySlide-and-Outfit-Studio checkout 5be671dd6e15007cd2955805c299f4ff89480cf8
git clone https://github.com/alandtse/CommonLibSSE-NG.git refs/CommonLibSSE-NG
git -C refs/CommonLibSSE-NG checkout 98f770bff0b3ea4e3be5be4a12b2cf385c270554
git clone https://github.com/ousnius/nifly.git refs/nifly
git -C refs/nifly checkout 108d7d6168aae5dbbc4bd7169b70fbdc8fa5f515
git clone https://github.com/Ryan-rsm-McKenzie/bsa.git refs/bsa
git -C refs/bsa checkout 2c7280d5c9199f90b7338d70425181029c9bb2f2
```

Then build:
```bat
xmake build AutoSlide
```

Run the tests:
```bat
xmake build autoslide-tests
xmake run autoslide-tests
```

Build and package into `final\` as `.zip` and `.7z` (needs [7-Zip](https://www.7-zip.org)):
```bat
powershell -ExecutionPolicy Bypass -File scripts\package.ps1
```

## Credits

| Project | License | Used for |
|---|---|---|
| [BodySlide and Outfit Studio](https://github.com/ousnius/BodySlide-and-Outfit-Studio) by ousnius, Caliente and contributors | GPL-3.0 | Code in `src/bodyslide` is ported from it and modified (batch build, sliders, presets, morph files, conforming) |
| [OBody NG](https://github.com/Aietos/OBody-NG) by Aietos and contributors | GPL-3.0 | `src/plugin/SKEE.h` is adapted from it |
| [Dynamic Armor Variants Extended](https://github.com/PenguinToast/DynamicArmorVariants-Extended) by PenguinToast and contributors | GPL-3.0 | Reference for refreshing actors safely |
| [nifly](https://github.com/ousnius/nifly) by ousnius and contributors | GPL-3.0 | Reading and writing NIF files |
| [CommonLibSSE-NG](https://github.com/alandtse/CommonLibSSE-NG) | GPL-3.0 with exceptions | SKSE plugin library |
| [bsa](https://github.com/Ryan-rsm-McKenzie/bsa) by Ryan McKenzie | MIT | Reading BSA archives |

RaceMenu and SKEE are by Expired. AutoSlide talks to them through their public interface.

## License
Copyright (C) 2026 hasaryo

[GPL-3.0-or-later](LICENSE). Ported files keep their original copyright notices.
