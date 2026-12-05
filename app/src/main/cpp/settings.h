#pragma once
#include <string>

struct Settings {
    std::string netLastIp;        // last address joined
    // Folders (chosen in the headset on first launch)
    std::string gamesDir;
    std::string biosDir;      // empty = built-in HLE BIOS only
    // Guns
    bool player2Gun = false;
    bool crosshair = true;
    bool laser = false;
    int gunAngleDeg = 0;
    int gunconAdjustX = 0;        // fine trim, percent of screen width
    int gunconAdjustY = 0;
    // Aim calibration per renderer [0 classic, 1 HD]: sent = scale * aimed + offset (screen units -1..1)
    float calScaleX[2] = {1, 1}, calOffX[2] = {0, 0};
    float calScaleY[2] = {1, 1}, calOffY[2] = {0, 0};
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
