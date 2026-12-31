# P4U2 NativeRes

Native-resolution rendering and even sprite pixels for **Persona 4 Arena Ultimax** (Steam, PC).

> Unofficial fan-made mod. Not affiliated with or endorsed by Atlus, SEGA or Arc System Works. It contains no game files, and you need your own copy of the game.

## What it does

- **Renders at your resolution.** Whatever resolution you pick, the game draws a 1920x1080 image and stretches it to fill the screen. NativeRes makes it render at the resolution chosen in the game's settings, such as 2560x1440 or 3840x2160.
- **Evens out the character sprites' pixels.** The game draws its 2D sprites so that some sprite pixels end up wider than others. By default NativeRes draws them pixel-perfect: as they would look at the game's native 720p, scaled by a whole number.
- **Has an in-game menu.** Press **F9** and use the mouse. Sprite styles change right away.

## Install

1. Download `P4U2_NativeRes_v1.0.zip` from this repository's Releases page.
2. Copy `d3d9.dll` and `P4U2_nativeres.ini` into the game folder, next to `P4U2.exe`. In Steam: right-click the game > Manage > Browse local files.
3. In the game's settings, pick your monitor's resolution, then restart the game.

To uninstall, delete those two files. NativeRes changes no game files.

The DLL isn't signed, so Windows or an antivirus may warn about it. You can also build it yourself from this source.

## Settings

Change these in the menu or in `P4U2_nativeres.ini`. The render size and turning the mod off need "Save settings" and a restart.

| Setting | Meaning |
|---|---|
| `Enabled` | 1 = on, 0 = turn the whole mod off |
| `RenderWidth`, `RenderHeight` | Force a render size; 0 = use the game's setting |
| `SpriteFilter` | 0 = off (the game's own look)<br>1 = sharp: even pixels, edges antialiased<br>2 = smooth: fully blended, softer<br>3 = xBR: outlines redrawn as clean lines<br>4 = pixel-perfect (default) |
| `PixelScale` | Pixel-perfect block size; 0 = automatic |
| `MenuKey` | Menu key as a Windows virtual-key code; 120 = F9, 0 = no menu |

Pixel-perfect is exact at 2560x1440 (2x) and 3840x2160 (3x). At 1920x1080 it looks like the original game, so try sharp or xBR there.

## Known limits

- Use only one `d3d9.dll` mod at a time. That includes ReShade's d3d9 version.
- The resolution fix applies when the chosen resolution is larger than 1920x1080 in at least one direction and smaller in neither.
- If the graphics card has no room for the larger size, the game runs at its own size, and the log says so.
- Pixel-perfect and xBR apply to characters and personas. Shadows, effects and portraits get "sharp" instead.
- The sprite fix recognises the game's shaders by fingerprint. If a game update changes them, those sprites are left as they are.

If something looks wrong, try `SpriteFilter=0`, then `Enabled=0`, and include `P4U2_nativeres.log` from the game folder in your report.

## Privacy and safety

- The mod is entirely local: it has no network code and sends nothing. The game itself still goes online as usual.
- It reads its own ini and the resolution in the game's settings file, and writes only its log and, when you save, its ini.
- It doesn't touch the game's window. The only keys it looks at are the menu key, and the mouse button while the menu is open.
- Its settings and the addresses it depends on are kept in read-only memory, and it never makes memory writable and executable at once. That guards against accidental changes, not against malware on your PC.
- `build.bat` runs `check_dll.py`, which fails the build if the DLL imports anything beyond `KERNEL32` and `USER32`, contains network library names or build-machine paths, or lacks ASLR, DEP or Control Flow Guard.

## Building

You need Visual Studio 2022 with the "Desktop development with C++" workload, Python 3, and `d3dx9_43.dll` (DirectX June 2010 runtime, installed with the game). Run `build.bat` to get `d3d9.dll`. [BUILDING.txt](BUILDING.txt) explains what each file does.

## Licence

NativeRes is released under the [MIT licence](LICENSE). It includes two works by others, also under the MIT licence: [Dear ImGui](https://github.com/ocornut/imgui) by Omar Cornut (the menu) and code adapted from Hyllian's xBR-lv2 shader (the xBR sprite mode). Their notices are in [THIRD_PARTY_NOTICES.txt](THIRD_PARTY_NOTICES.txt); keep that file with any copy you share.
