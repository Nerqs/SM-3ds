# Super Metroid 3DS

**English** · [Português (Brasil)](README.pt-BR.md)

A native Nintendo 3DS port of **Super Metroid**. The touch screen is drawn in the game's own style, with a live map,
coloured doors, Samus's equipment and a menu. It comes in two builds: a full one for the New 3DS and a lighter one
for the Old 3DS and 2DS.

This is a fork of [tinaut1986/sm-3ds](https://github.com/tinaut1986/sm-3ds), which runs
[snesrev's C reimplementation](https://github.com/snesrev/sm) of the game.

**The ROM is not included.** You need your own copy of Super Metroid (Japan / USA).

<p align="center">
  <img src="docs/screenshots/en-play-map.png" width="400" alt="Wide top screen in the Landing Site, with the live map and the HUD on the bottom screen">
  <img src="docs/screenshots/en-play-samus.png" width="400" alt="A Crateria cave on the top screen, with Samus's equipment on the bottom screen">
</p>

<sub>These pictures are rendered on a PC by the port's own code (bottom screen) and renderer (top screen), at 2x.
They are not photos of a console.</sub>

---

## Two builds

| | New 3DS (`-new`) | Old 3DS (`-old`) |
|---|---|---|
| Made for | New 3DS, New 3DS XL, New 2DS XL | Old 3DS, 3DS XL, 2DS (it also runs on a New) |
| CPU | 804 MHz mode | 268 MHz, like the original console |
| ZL, ZR, C-stick | weapons and shortcuts | not used (the Old has none) |
| HUD by default | on the bottom screen | on the top screen (the bottom screen redraws less) |
| Settings file | `config.ini` | `config-old.ini` |
| Saves and save states | shared: both builds use the same files | |

The two builds are separate apps in the HOME Menu, "Super Metroid 3DS New" and "Super Metroid 3DS Old". Each has
its own title ID, so neither replaces the other or tinaut1986's app.

## What this fork adds

- **A bottom screen in the game's style:** three tabs, MAP, SAMUS and MENU, with the game's own graphics and colours.
- **Map:**
  - Samus's position in real time.
  - Coloured doors and rooms drawn in their real shape, not just as rectangles.
  - Zoom, and the items still to find (shown in full with SPOILERS on).
  - Scrolling with the buttons while the game is paused.
- **HUD on the bottom screen** (or on top, as in the original). An optional layout puts the weapons in a column on the
  right, each icon as big as the missile's.
- **Save states** are listed in the order they were made. Overwriting one keeps its place and number.
- **Wide screen:** extra rows above and below in PIXEL PERFECT. A few pieces of scenery are drawn where the game's room
  had nothing to show; this is drawing only, and collision, the map and saves are unchanged.
- **A light build for the Old 3DS** (see above).

Everything else comes from tinaut1986's port: stereoscopic 3D with depth per layer, the 400x240 WIDE view, modern
controls, RetroAchievements and translations. See [docs/README-upstream.md](docs/README-upstream.md).

| | | |
|:---:|:---:|:---:|
| ![Title screen: Samus's face and MENU](docs/screenshots/title-face.png) | ![Map zoomed in, with door colours](docs/screenshots/en-map-zoom.png) | ![Weapons in a column on the right](docs/screenshots/en-hud-right.png) |
| Title screen | Map, zoom 2X | HUD on the right |
| ![Save states list](docs/screenshots/en-states.png) | ![MENU tab](docs/screenshots/en-menu.png) | |
| Save states | MENU | |

## Download

Get the latest version from the [Releases page](https://github.com/Nerqs/SM-3ds/releases/latest). Each release has
four files:

- `SuperMetroid3DS-new.cia` and `SuperMetroid3DS-new.3dsx`: New 3DS / New 2DS XL.
- `SuperMetroid3DS-old.cia` and `SuperMetroid3DS-old.3dsx`: Old 3DS / 3DS XL / 2DS.

## Install

You need a 3DS with custom firmware (Luma3DS), plus FBI to install a `.cia`.

**With the camera:** in FBI, open Remote Install > Scan QR Code and point it at the code for your console. It downloads
and installs the latest version.

| New 3DS / New 2DS | Old 3DS / 3DS XL / 2DS |
| :---: | :---: |
| <img src="docs/qr/new.png" width="220" alt="QR code of the New version"> | <img src="docs/qr/old.png" width="220" alt="QR code of the Old version"> |

1. Install the `.cia` for your console with FBI. Or copy the `.3dsx` to `sdmc:/3ds/` and open it from the Homebrew
   Launcher.
2. Copy your ROM to this folder on the SD card (if it is missing, the game creates it the first time it starts):

   ```
   sdmc:/3ds/Super Metroid 3DS/
   ```

   - Any file name ending in `.smc` or `.sfc` works.
   - Only the **Japan / USA** release is accepted. Its headerless SHA-1 is `da957f0d63d14cb441d215462904c4fa8519c613`.
   - A 512-byte copier header is removed automatically.
   - PAL and patched ROMs are refused, with an error screen showing the expected hash.
3. The sound needs your console's DSP firmware (`sdmc:/3ds/dspfirm.cdc`). If it is missing, the game offers to
   extract it from the console itself; without it, the game runs silent.

Saves, save states and settings are kept in the same folder as the ROM.

## Controls

- **D-pad / Circle Pad:** move.
- **START:** pause. While paused, the buttons scroll the map on the bottom screen.
- **Touch screen:** switches tabs and works each one.
- **During the intro:** START offers to skip it, to Ceres station or straight to planet Zebes.
- **Two schemes,** chosen in MENU -> CONTROLS, where every button can be remapped:
  - **MODERN:** B runs, L aims diagonally, R + X / Y / B fires missiles, super missiles or the special weapon, and Y
    rolls into the morph ball. On the New 3DS, a weapon can go on ZL or ZR.
  - **CLASSIC:** the SNES layout.
- **SAMUS tab:**
  - Tap a weapon to select it.
  - Hold an item or beam for half a second to turn it on or off without pausing.
  - Tap the reserve tank to switch between AUTO and MANUAL.

## Options worth knowing

- **MENU -> CONTROLS:** the scheme, the buttons, AUTO BOMB JUMP and AUTO RUN.
- **MENU -> PLAY:** the charge beam pulling in drops, HEAVY PHYSICS and REDUX.
- **MENU -> SCREEN:** WIDE or ORIGINAL view, PIXEL PERFECT (the default: SCALED stretches the picture unevenly) or
  SCALED, where the HUD goes (HUD), and HUD LAYOUT (weapons on the right).
- **MENU -> SOUND:** volume up to 400 %, with separate levels for music and effects.
- **MENU -> GENERAL:** language, SPOILERS for the map and the items window, updates.
- **MENU -> SAVE STATES:** as many save states as you like, each with a picture.

## Known limits

- The **Old 3DS build has not been tried on an Old 3DS** yet. On a New 2DS XL with its fast mode off (268 MHz) it runs
  at about 60 fps, map page included, but that is only an approximation: memory and graphics are not the same.
  Reports from Old 3DS players are welcome.
- With WIDE, some rooms still show **black margins** where the game has nothing to draw.
- The self-updater is off in local builds. The builds made by this repository's Actions follow its releases.
- This is a fan project, **not affiliated with or endorsed by Nintendo**.

## Building

### GitHub Actions

[.github/workflows/build.yml](.github/workflows/build.yml) runs on every push and builds both versions as `.3dsx` and
`.cia` (saved as the run's artifact). A `vX.Y.Z` tag also publishes a GitHub Release with the four files; the
consoles' updater follows these releases. The last number of the version can be 15 at most (a `.cia` limit).

### Windows

1. Install [devkitPro](https://devkitpro.org/wiki/Getting_Started) with the `3ds-dev` group. Then, in devkitPro's
   MSYS2 shell, run `pacman -S 3ds-curl 3ds-mbedtls 3ds-zlib`.
2. To make the `.cia` files, install WSL: packing uses the Linux tools in `tools/bin`. Without WSL, only the `.3dsx`
   files are made.
3. In PowerShell, in the project folder:

   ```powershell
   .\build-all.ps1 -Version v1.1.4
   ```

   The files go to `dist\`. Add `-Repo owner/name` to turn the updater on in a local build.

### make

```sh
make -j FULL_NATIVE=1 3dsx               # New 3DS build
make -j FULL_NATIVE=1 OLD3DS=1 3dsx      # Old 3DS build
make -j FULL_NATIVE=1 OLD3DS=1 cia       # .cia (Linux; on Windows use build-all.ps1)
```

No ROM is needed to build, and none must ever be committed (the workflow refuses to build if it finds one).

## Credits and licences

- [Nerqs](https://github.com/Nerqs): this fork (the game-style bottom screen, the map, the Old 3DS build).
- [snesrev](https://github.com/snesrev/sm): the C reimplementation of the game (`sm/`, MIT, `sm/LICENSE.txt`).
- [tinaut1986](https://github.com/tinaut1986/sm-3ds): the 3DS port this fork is built on (MIT).
- [Charles Averill](https://github.com/CharlesAverill/sm-3ds): the first skeleton of the 3DS port.
- [kyannon/super-metroid-ds](https://github.com/kyannon/super-metroid-ds): the idea for the bottom screen's design.
- [rcheevos](https://github.com/RetroAchievements/rcheevos): the RetroAchievements library (MIT).
- [Super Metroid Redux](https://github.com/ShadowOne333/Super-Metroid-Redux) (ShadowOne333): the HEAVY PHYSICS values.

Super Metroid is © Nintendo. This project contains no game data. The code is under the MIT licence (`LICENSE`), plus
the licences in `sm/` and `third_party/`.
