#pragma once
#include <string>

struct Settings {
    // Folders (chosen in the headset on first launch)
    std::string gamesDir;
    std::string biosDir;      // empty = built-in HLE BIOS only
    // Guns
    bool player2Gun = false;
    bool crosshair = true;
    bool laser = false;
    int gunAngleDeg = 0;
    int gunconAdjustX = 0;
    int gunconAdjustY = 0;
    // Cover / pedal (Time Crisis)
    bool physicalDuck = false;
    int duckDepthCm = 22;
    int coverButton = 0;          // 0 = GunCon A, 1 = GunCon B
    bool coverHoldToHide = true;
    // Floating screen, relative to the recentered home position (meters / degrees)
    float screenX = 0, screenY = 1.35f, screenZ = -2.4f, screenYaw = 0;
    float screenWidth = 2.0f;
    bool scanlines = false;
    bool smoothPicture = true;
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
