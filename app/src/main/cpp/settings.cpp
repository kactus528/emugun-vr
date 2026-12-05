#include "settings.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>

void Settings::load(const std::string& path) {
    FILE* f = std::fopen(path.c_str(), "r");
    if (!f) return;
    char line[256];
    while (std::fgets(line, sizeof(line), f)) {
        char* eq = std::strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        const char* k = line;
        const char* v = eq + 1;
        int i = std::atoi(v);
        float fl = (float)std::atof(v);
        if (!std::strcmp(k, "player2Gun")) player2Gun = i;
        else if (!std::strcmp(k, "crosshair")) crosshair = i;
        else if (!std::strcmp(k, "laser")) laser = i;
        else if (!std::strcmp(k, "gunAngleDeg")) gunAngleDeg = i;
        else if (!std::strcmp(k, "gunconAdjustX")) gunconAdjustX = i;
        else if (!std::strcmp(k, "gunconAdjustY")) gunconAdjustY = i;
        else if (!std::strcmp(k, "physicalDuck")) physicalDuck = i;
        else if (!std::strcmp(k, "duckDepthCm")) duckDepthCm = i;
        else if (!std::strcmp(k, "coverButton")) coverButton = i;
        else if (!std::strcmp(k, "coverHoldToHide")) coverHoldToHide = i;
        else if (!std::strcmp(k, "tvDistance")) tvDistance = fl;
        else if (!std::strcmp(k, "tvSize")) tvSize = i;
        else if (!std::strcmp(k, "scanlines")) scanlines = i;
        else if (!std::strcmp(k, "refreshRate")) refreshRate = i;
        else if (!std::strcmp(k, "stickMove")) stickMove = i;
        else if (!std::strcmp(k, "moveSpeed")) moveSpeed = fl;
        else if (!std::strcmp(k, "snapTurnDeg")) snapTurnDeg = i;
    }
    std::fclose(f);
}

void Settings::save(const std::string& path) const {
    FILE* f = std::fopen(path.c_str(), "w");
    if (!f) return;
    std::fprintf(f, "player2Gun=%d\ncrosshair=%d\nlaser=%d\ngunAngleDeg=%d\n", player2Gun, crosshair, laser, gunAngleDeg);
    std::fprintf(f, "gunconAdjustX=%d\ngunconAdjustY=%d\n", gunconAdjustX, gunconAdjustY);
    std::fprintf(f, "physicalDuck=%d\nduckDepthCm=%d\ncoverButton=%d\ncoverHoldToHide=%d\n", physicalDuck,
                 duckDepthCm, coverButton, coverHoldToHide);
    std::fprintf(f, "tvDistance=%.2f\ntvSize=%d\nscanlines=%d\nrefreshRate=%d\n", tvDistance, tvSize, scanlines,
                 refreshRate);
    std::fprintf(f, "stickMove=%d\nmoveSpeed=%.2f\nsnapTurnDeg=%d\n", stickMove, moveSpeed, snapTurnDeg);
    std::fclose(f);
}
