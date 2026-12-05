// The retro bedroom: static geometry, the TV screen, the game shelf and the guns.
#pragma once
#include "gfx.h"
#include "settings.h"
#include <string>
#include <vector>

// A flat rectangle that rays can hit. All vectors in room space.
struct Rect3 {
    Vec3 center, right, up, normal;  // right/up/normal are unit vectors
    float hw = 0, hh = 0;            // half sizes in meters
    // Ray hit: returns true and t, u (-1..1 across), v (-1..1 up) when inside.
    bool hit(const Vec3& o, const Vec3& d, float& t, float& u, float& v, bool allowOutside = false) const;
};

struct CaseSlot {
    Rect3 rect;
    int gameIndex;  // into the library
    int cell;       // label atlas cell
};

class Room {
public:
    static constexpr int kShelfCols = 5, kShelfRows = 4, kPerPage = kShelfCols * kShelfRows;
    static constexpr int kAtlasCols = 5, kAtlasRows = 4, kCell = 256;

    void init();
    void build(const Settings& s);           // static room + TV, call when TV settings change
    void buildShelf(int firstGame, int count);  // case meshes for the current page

    Rect3 screen;                // emulator picture
    Rect3 marquee;               // hovered title sign above the shelf
    Rect3 pagePrev, pageNext;    // shelf page buttons
    std::vector<CaseSlot> cases;
    Vec3 lampPos, screenLightPos;

    Mesh staticMesh, casesMesh, caseBodyMesh, gunMesh[2], screenQuad, marqueeQuad, prevQuad, nextQuad;
    Mesh unitQuad;   // 1x1 quad in XY plane facing +Z (crosshair, panels)
    Mesh unitBox;    // 1x1x1 box (laser beam, highlights)

private:
    void buildGun(Mesh& m, Color body, Color accent);
};
