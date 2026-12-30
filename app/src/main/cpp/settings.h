#pragma once
#include <string>
#include <vector>

struct Settings {
    std::string netLastIp;        // last address joined
    // Folders (chosen in the headset on first launch)
    std::vector<std::string> gamesDirs;  // every folder scanned for games
    std::vector<std::string> biosDirs;  // empty = built-in HLE BIOS only (plus the app's own bios folder)
    // Guns
    bool player2Gun = false;
    bool crosshair = true;
    bool laser = false;
    int gunAngleDeg = 0;
    int gunconAdjustX = 0;        // fine trim, percent of screen width
    int gunconAdjustY = 0;
    // Aim calibration per profile: 0 PS1 Classic, 1 PS1 HD, 2 NES, 3 Master System, 4 Genesis, 5 Sega CD,
    // 6 Saturn. sent = scale * aimed + offset (screen units -1..1)
    static constexpr int kProfiles = 7;
    float calScaleX[kProfiles] = {1, 1, 1, 1, 1, 1, 1}, calOffX[kProfiles] = {};
    float calScaleY[kProfiles] = {1, 1, 1, 1, 1, 1, 1}, calOffY[kProfiles] = {};
    bool calDone[kProfiles] = {};  // calibrated at least once (else it's offered when a game starts)
    // Left controller as a gamepad: 0 = only for games that need one (e.g. Policenauts), 1 = always, 2 = never
    int leftPad = 0;
    // Show the emulator's own crosshair (where the game really sees the shot; not on PS1).
    bool emuCrosshair = false;
    // Saturn CPU cache emulation: false = the emulator's per-game choice (Policenauts gets the
    // accurate, CPU-heavy "full" mode), true = always the lighter "data only" mode.
    bool saturnFastCache = false;
    // Game list
    bool showAllGames = false;    // false = light gun games only
    int libTab = 0;               // System shown in the game list
    // Cover / pedal (Time Crisis)
    bool physicalDuck = false;
    int duckDepthCm = 22;
    int coverButton = 0;          // 0 = GunCon A, 1 = GunCon B
    bool coverHoldToHide = true;
    // Floating screen, relative to the recentered home position (meters / degrees)
    float screenX = 0, screenY = 1.35f, screenZ = -2.4f, screenYaw = 0;
    float screenWidth = 2.0f;
    // Picture
    int renderer = 1;             // 0 = Classic (PCSX ReARMed, software), 1 = HD (SwanStation, GPU)
    int resScale = 3;             // HD: 1-5x internal resolution; Classic: 1 or 2
    bool pgxp = true;             // HD: fixes wobbly polygons and warping textures
    int texFilter = 0;            // HD: 0 off, 1 bilinear, 2 JINC2, 3 xBR
    bool trueColor = true;        // no dithering / colour banding
    int msaa = 1;                 // HD: 1 (off), 2, 4
    int upscaler = 0;             // Upscaler enum (pixel-art scalers on the native picture)
    int screenFilter = 0;         // 0 smooth, 1 sharp pixels, 2 sharpen, 3 CRT
    int hdCrop = 0;               // HD: 0 overscan, 1 none, 2 borders
    bool scanlines = false;
    bool floorGrid = false;
    int refreshRate = 0;          // 0 = auto (120 Hz when available: each game frame shows exactly twice)
    // Comfort: movement is always player-driven and off by default.
    bool stickMove = false;
    float moveSpeed = 1.0f;
    int snapTurnDeg = 0;

    void resetScreen() { screenX = 0; screenY = 1.35f; screenZ = -2.4f; screenYaw = 0; screenWidth = 2.0f; }
    void load(const std::string& path);
    void save(const std::string& path) const;
};
