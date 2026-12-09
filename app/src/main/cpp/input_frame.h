// One frame of light gun input for both ports.
// The emulator only ever sees inputs through this struct, one per emulated frame,
// which is what online play needs later: exchange InputFrames between headsets
// (lockstep with a small input delay, or rollback using core save states).
#pragma once
#include <cstdint>

struct GunState {
    int16_t x = 0, y = 0;      // libretro light gun coords, -32767..32767, +y down
    bool offscreen = true;
    bool trigger = false;
    bool reload = false;       // off-screen shot
    bool auxA = false;         // GunCon A
    bool auxB = false;         // GunCon B
    bool start = false;
    uint16_t pad = 0;          // this player's gamepad: libretro RETRO_DEVICE_ID_JOYPAD_* bits
};

struct InputFrame {
    GunState gun[2];
};
