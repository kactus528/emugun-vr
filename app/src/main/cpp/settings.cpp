#include "settings.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

void Settings::load(const std::string& path) {
    FILE* f = std::fopen(path.c_str(), "r");
    if (!f) return;
    char line[1024];
    while (std::fgets(line, sizeof(line), f)) {
        size_t len = std::strlen(line);
        while (len && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = 0;
        char* eq = std::strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        const std::string k = line, v = eq + 1;
        int i = std::atoi(v.c_str());
        float fl = (float)std::atof(v.c_str());
        if (k == "gamesDir") {
            if (!v.empty() && std::find(gamesDirs.begin(), gamesDirs.end(), v) == gamesDirs.end()) gamesDirs.push_back(v);
        }
        else if (k == "biosDir") {  // one per line; older versions wrote a single one
            if (!v.empty() && std::find(biosDirs.begin(), biosDirs.end(), v) == biosDirs.end()) biosDirs.push_back(v);
        }
        else if (k == "netLastIp") netLastIp = v;
        else if (k == "player2Gun") player2Gun = i;
        else if (k == "crosshair") crosshair = i;
        else if (k == "laser") laser = i;
        else if (k == "gunAngleDeg") gunAngleDeg = i;
        else if (k == "gunconAdjustX") gunconAdjustX = i;
        else if (k == "gunconAdjustY") gunconAdjustY = i;
        else if (k.rfind("cal", 0) == 0 && k.size() > 4) {
            int r = k.back() - '0';
            if (r < 0 || r >= kProfiles) continue;
            std::string n = k.substr(0, k.size() - 1);
            if (n == "calScaleX") calScaleX[r] = fl;
            else if (n == "calOffX") calOffX[r] = fl;
            else if (n == "calScaleY") calScaleY[r] = fl;
            else if (n == "calOffY") calOffY[r] = fl;
            else if (n == "calDone") calDone[r] = i;
        }
        else if (k == "physicalDuck") physicalDuck = i;
        else if (k == "duckDepthCm") duckDepthCm = i;
        else if (k == "coverButton") coverButton = i;
        else if (k == "coverHoldToHide") coverHoldToHide = i;
        else if (k == "screenX") screenX = fl;
        else if (k == "screenY") screenY = fl;
        else if (k == "screenZ") screenZ = fl;
        else if (k == "screenYaw") screenYaw = fl;
        else if (k == "screenWidth") screenWidth = fl;
        else if (k == "scanlines2") scanlines = i;
        else if (k == "renderer") renderer = i;
        else if (k == "resScale") resScale = i;
        else if (k == "pgxp") pgxp = i;
        else if (k == "texFilter") texFilter = i;
        else if (k == "trueColor") trueColor = i;
        else if (k == "msaa") msaa = i;
        else if (k == "screenFilter") screenFilter = i;
        else if (k == "upscaler") upscaler = i;
        else if (k == "hdCrop") hdCrop = i;
        else if (k == "showAllGames") showAllGames = i;
        else if (k == "libTab") libTab = i;
        else if (k == "floorGrid") floorGrid = i;
        else if (k == "refreshRate2") refreshRate = i;
        else if (k == "stickMove") stickMove = i;
        else if (k == "leftPad") leftPad = i;
        else if (k == "emuCrosshair") emuCrosshair = i;
        else if (k == "saturnFastCache") saturnFastCache = i;
        else if (k == "moveSpeed") moveSpeed = fl;
        else if (k == "snapTurnDeg") snapTurnDeg = i;
    }
    std::fclose(f);
}

void Settings::save(const std::string& path) const {
    std::string tmp = path + ".tmp";
    FILE* f = std::fopen(tmp.c_str(), "w");
    if (!f) return;
    for (auto& d : gamesDirs) std::fprintf(f, "gamesDir=%s\n", d.c_str());
    for (auto& d : biosDirs) std::fprintf(f, "biosDir=%s\n", d.c_str());
    std::fprintf(f, "netLastIp=%s\n", netLastIp.c_str());
    std::fprintf(f, "player2Gun=%d\ncrosshair=%d\nlaser=%d\ngunAngleDeg=%d\n", player2Gun, crosshair, laser, gunAngleDeg);
    std::fprintf(f, "gunconAdjustX=%d\ngunconAdjustY=%d\n", gunconAdjustX, gunconAdjustY);
    for (int r = 0; r < kProfiles; ++r)
        std::fprintf(f, "calScaleX%d=%.5f\ncalOffX%d=%.5f\ncalScaleY%d=%.5f\ncalOffY%d=%.5f\n", r, calScaleX[r], r,
                     calOffX[r], r, calScaleY[r], r, calOffY[r]);
    for (int r = 0; r < kProfiles; ++r) {
        // Older settings files: a saved correction means it was calibrated.
        bool done = calDone[r] || calScaleX[r] != 1 || calScaleY[r] != 1 || calOffX[r] != 0 || calOffY[r] != 0;
        std::fprintf(f, "calDone%d=%d\n", r, (int)done);
    }
    std::fprintf(f, "physicalDuck=%d\nduckDepthCm=%d\ncoverButton=%d\ncoverHoldToHide=%d\n", physicalDuck,
                 duckDepthCm, coverButton, coverHoldToHide);
    std::fprintf(f, "screenX=%.3f\nscreenY=%.3f\nscreenZ=%.3f\nscreenYaw=%.2f\nscreenWidth=%.2f\n", screenX, screenY,
                 screenZ, screenYaw, screenWidth);
    std::fprintf(f, "renderer=%d\nresScale=%d\npgxp=%d\ntexFilter=%d\ntrueColor=%d\nmsaa=%d\nscreenFilter=%d\n",
                 renderer, resScale, pgxp, texFilter, trueColor, msaa, screenFilter);
    std::fprintf(f, "upscaler=%d\n", upscaler);
    std::fprintf(f, "hdCrop=%d\nshowAllGames=%d\nlibTab=%d\n", hdCrop, showAllGames, libTab);
    std::fprintf(f, "scanlines2=%d\nfloorGrid=%d\nrefreshRate2=%d\n", scanlines, floorGrid, refreshRate);
    std::fprintf(f, "stickMove=%d\nmoveSpeed=%.2f\nsnapTurnDeg=%d\nleftPad=%d\nemuCrosshair=%d\nsaturnFastCache=%d\n", stickMove, moveSpeed, snapTurnDeg, leftPad,
                 (int)emuCrosshair, (int)saturnFastCache);
    std::fclose(f);
    std::rename(tmp.c_str(), path.c_str());
}
