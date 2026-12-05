# EmuGun VR

Play light gun games from emulated consoles on a Meta Quest 2 (or newer). The game plays on a big screen floating in the dark, which you can move and resize. Your Touch controller is the gun.

Version 1 supports PlayStation GunCon games such as Time Crisis, Point Blank and Elemental Gearbolt. It has two PS1 renderers:

- **HD:** SwanStation, drawn on the headset's GPU. It needs a real BIOS.
- **Classic:** PCSX ReARMed in software. It also works with the built-in BIOS.

## Install

1. Download `EmuGunVR.apk` from the latest [Release](../../releases).
2. Sideload it with SideQuest, or run `adb install -r EmuGunVR.apk`. If you installed build 1 or 2, uninstall it once first. From build 3 on, new builds install over old ones and keep your settings.
3. On the Quest, open **Library → Unknown Sources → EmuGun VR**.

## First launch: pick your folders

Use your own dumps of games and BIOS. Nothing is bundled with the app.

1. Allow storage access when the Quest asks. (If you miss the prompt, go to Quest **Settings → Apps → EmuGun VR → Permissions**.)
2. Browse to your **games** folder and choose **USE THIS FOLDER**. Supported formats are `.cue`+`.bin`, `.chd`, `.pbp` and `.m3u`, and subfolders are scanned too.
3. Browse to your **BIOS** folder (for example one holding `scph5501.bin`), or choose **Skip** to use the built-in HLE BIOS.
4. Pick a game from the list.

You can change either folder later in the menu.

## Controls

| Action | Control |
|---|---|
| Shoot | Right trigger |
| Reload | Shoot off-screen, or squeeze the right grip |
| GunCon A / B | A / B buttons |
| Menu (and close any panel) | Left controller **Menu** button |
| Choose a game | Menu → **Choose game** |
| Player 2 gun | Turn on **2nd gun (left hand)** in the menu. Trigger / X / Y on the left controller |

**Time Crisis-style cover.** Turn on **Duck to take cover** in the menu. When you duck, the app presses the cover button. Stand normally and choose **Set standing height** first. If the game does the opposite of what you expect, change **Ducking presses it**.

**Aiming.** Use **Gun angle** to change how the barrel points relative to your controller.

If shots drift off target toward the edges, choose **Calibrate aim** from the menu during a game. A panel above the screen walks you through it with live checks, and two outlined corners show where to do it. The right gun is never used for calibration; it stays with the game.
1. Aim the right gun at one of the outlined corners and hold it still.
2. Point the **left controller** at the *game's* cursor (or the mark your last shot left).
3. Press the **left trigger**. That corner turns green.
4. Do the other corner. The correction is then saved automatically.

The correction is saved separately for HD and Classic. **Aim trim X / Y** are fine nudges on top of it.

## The screen

- **Screen distance / size / height** adjust it in steps.
- **Move screen** grabs the screen with the right-hand pointer. While moving it:
  - point where you want it,
  - push the right stick to move it nearer or farther,
  - push the left stick to resize it,
  - pull the trigger to drop it.
- **Recenter** puts the screen back in front of you.
- **Scanlines** are off by default. When on, they fade out automatically if they're too fine to see, so they don't shimmer.

## Picture quality

| Setting | What it does |
|---|---|
| **Renderer** | **HD** renders the 3D on the GPU at higher resolution. **Classic** is the original software renderer. If the HD renderer isn't available or there's no BIOS, the app falls back to Classic. |
| **Resolution** | HD: 1×–5× (240p up to 1200p). Classic: 1× or 2×. 3× is a good balance on a Quest 2. |
| **Fix wobbly 3D** (HD) | PGXP: stops polygons jittering and textures warping. |
| **Texture smoothing** (HD) | Off, Bilinear, JINC2 or xBR, applied to the game's textures as they're drawn. |
| **True color** | Removes the PS1's dithering pattern and colour banding. |
| **Anti-aliasing** (HD) | 2× or 4× MSAA for smoother polygon edges. |
| **Screen filter** | **Smooth**; **Sharp pixels** (crisp but anti-aliased); **Sharpen**; **CRT** (phosphor mask + scanlines). |

- **Refresh rate: Auto** uses 120 Hz when the headset supports it. Games run at 60 frames per second, so at 120 Hz every game frame is shown exactly twice, which removes judder. Emulation is timed to the display.

## Online play

Online play works like old ZSNES netplay. Both headsets run the same emulator on the exact same game, and only each frame's gun input is sent between them. Player 1 hosts and player 2 joins.

1. **Both players:** install the same build, and have the identical game dump (file names can differ) and the same BIOS.
2. **Player 1:** open the menu, choose **Online play… → Host a game**, and wait for player 2.
3. **Player 2:** open the menu, choose **Online play… → Join a game…**, type player 1's address on the keypad, then choose **Join**.
4. **Player 1:** once player 2 has joined, pick a game. Player 2's headset finds its matching copy automatically, and both start together.

Each player sees the other's crosshair on screen. Online games use a blank memory card, so both sides start identical.

- **Same home network:** use the address shown under **This headset:** in the Online play panel.
- **Over the internet:** player 1 forwards **UDP port 7845** on their router to the headset's local address. Player 2 then enters player 1's public IP, which you can find by searching "what is my ip" in the Quest browser.
- **Input delay** is set automatically from the ping: about 2 frames on a home network, more over the internet.
- **If the games ever drift apart**, a warning appears. Pick the game again to restart the match.

## Comfort

Nothing moves or rotates by itself. Movement is off by default.

- **Stick movement** (left stick) has an adjustable speed.
- **Snap turn** (right stick) can be off, 30° or 45°.
- **Floor grid** is optional and helps if pure black feels floaty.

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
| `main.cpp` | App loop, gun aiming, screen placement, panels, rendering |
| `panel.*` | World-locked list panels (menu, game list, folder picker) |
| `storage.*` | Storage permission and folder listing |
| `xr_app.*` | OpenXR session, swapchains, controller input |
| `retro_host.*` | libretro frontend on its own thread, with audio pacing |
| `scene.*` | Gun models, primitives, floor grid |
| `input_frame.h` | Per-frame gun input. This is where online play would hook in |

## Licenses

- `third_party/libretro.h`: MIT (the RetroArch team).
- `third_party/font8x8_basic.h`: public domain.
- PCSX ReARMed is GPLv2. It ships as a separate `.so` that the app loads at runtime, and its source is at <https://github.com/libretro/pcsx_rearmed>.
