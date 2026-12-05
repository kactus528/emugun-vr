#pragma once
#include <string>

struct Settings {
    // Guns
    bool player2Gun = false;      // left controller is a second GunCon
    bool crosshair = true;
    bool laser = false;
    int gunAngleDeg = 0;          // extra downward pitch of the aim ray/model
    int gunconAdjustX = 0;        // core option, percent of screen
    int gunconAdjustY = 0;
    // Cover / pedal (Time Crisis)
    bool physicalDuck = false;     // turn on for Time Crisis-style cover games
    int duckDepthCm = 22;
    int coverButton = 0;          // 0 = GunCon A, 1 = GunCon B
    bool coverHoldToHide = true;  // holding cover button / ducking means "hidden"
    // Screen
    float tvDistance = 2.0f;      // meters from the player spot to the screen
    int tvSize = 1;               // 0 small, 1 medium, 2 large
    bool scanlines = true;
    int refreshRate = 72;
    // Comfort: movement is always player-driven and off by default.
    bool stickMove = false;
    float moveSpeed = 1.0f;       // m/s
    int snapTurnDeg = 0;          // 0 = off, else 30 / 45

    void load(const std::string& path);
    void save(const std::string& path) const;
};
