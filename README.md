# EmuGun VR

Play light gun games from emulated consoles on a Meta Quest 2 (or newer). You stand in a retro bedroom in front of a CRT TV, pick a game off the shelf, and shoot with your Touch controller as the gun.

Version 1 supports PlayStation GunCon games such as Time Crisis, Point Blank and Elemental Gearbolt. It uses the PCSX ReARMed libretro core.

## Install

1. Download `EmuGunVR.apk` from the latest [Release](../../releases).
2. Sideload it with SideQuest, or run `adb install -r EmuGunVR.apk`.
3. On the Quest, open **Library → Unknown Sources → EmuGun VR**. Run it once so it creates its folders.

## Add your games and BIOS

Use your own dumps of games and BIOS. Nothing is bundled with the app.

In SideQuest's file browser (or with `adb push`), copy them to these folders:

| What | Folder on the Quest |
|---|---|
| Games (`.cue`+`.bin`, `.chd`, `.pbp`, `.m3u`) | `Android/data/com.kactus528.emugunvr/files/games/` |
| PS1 BIOS (e.g. `scph5501.bin`) | `Android/data/com.kactus528.emugunvr/files/bios/` |
| Memory cards (created automatically) | `Android/data/com.kactus528.emugunvr/files/saves/` |

After copying, open the menu and choose **Rescan games folder**. You can also restart the app. If there's no BIOS, the core uses its built-in HLE BIOS. Most games run with it, but a real BIOS is more compatible.

## Controls

| Action | Control |
|---|---|
| Shoot | Right trigger |
| Reload | Shoot off-screen, or squeeze the right grip |
| GunCon A / B | A / B buttons |
| Pick a game | Point at a case on the shelf (to your left) and squeeze grip |
| Shelf pages | Point at the ◀ ▶ plaques above the shelf |
| Menu | Left controller **Menu** button |
| Player 2 gun | Turn on **2nd gun (left hand)** in the menu. Trigger / X / Y on the left controller |

**Time Crisis-style cover.** Turn on **Duck to take cover** in the menu. When you duck, the app presses the cover button. Stand normally and choose **Set standing height** first. If the game does the opposite of what you expect, change **Ducking presses it**.

**Aiming.** Use **Gun angle** to change how the barrel points relative to your controller. If a game's shots land off target even after its own calibration screen, adjust **Aim trim X / Y**.

## Comfort

The room never moves or rotates by itself. Movement is off by default.

- **Stick movement** (left stick) has an adjustable speed.
- **Snap turn** (right stick) can be off, 30° or 45°.
- **Recenter room here** puts the TV in front of wherever you're standing.
- **TV distance** and **TV size** bring the screen to you, so you don't have to walk to it.

## Building

GitHub Actions builds every push to `main` (see `.github/workflows/build.yml`). The build:

1. Downloads the libretro cores listed in `cores.txt`.
2. Builds the native OpenXR app with the NDK.
3. Publishes the APK as a release.

### Adding another system

All libretro cores receive light gun input the same way, so a new system needs two small changes:

1. Add the core's name to `cores.txt`. For example, `genesis_plus_gx` for Mega Drive and Sega CD (Menacer and Justifier), `fceumm` for the NES Zapper, `snes9x` for the Super Scope, or `fbneo` for arcade gun games.
2. Add an entry to `knownCores()` in `app/src/main/cpp/library.cpp` with the core's file extensions and its light gun device id.

## Code layout

| File | What it does |
|---|---|
| `main.cpp` | App loop, gun aiming, shelf, menu wiring, rendering |
| `xr_app.*` | OpenXR session, swapchains, controller input |
| `retro_host.*` | libretro frontend on its own thread, with audio pacing |
| `room.*` | Room geometry, TV, shelf and gun models |
| `input_frame.h` | Per-frame gun input. This is where online play would hook in |

## Licenses

- `third_party/libretro.h`: MIT (the RetroArch team).
- `third_party/font8x8_basic.h`: public domain.
- PCSX ReARMed is GPLv2. It ships as a separate `.so` that the app loads at runtime, and its source is at <https://github.com/libretro/pcsx_rearmed>.
