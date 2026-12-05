// Shared geometry: hit-testable rectangles, gun models, unit primitives, optional floor grid.
#pragma once
#include "gfx.h"

// A flat rectangle rays can hit. right/up/normal are unit vectors; normal faces the viewer.
struct Rect3 {
    Vec3 center, right, up, normal;
    float hw = 0, hh = 0;  // half sizes in meters
    // Ray hit: t along d, u (-1..1 across), v (-1..1 up).
    bool hit(const Vec3& o, const Vec3& d, float& t, float& u, float& v) const;
    static Rect3 facing(const Vec3& center, const Vec3& towardViewer, float hw, float hh);
};

// Model matrix from an orthonormal basis plus scale.
Mat4 basisMat(const Vec3& c, const Vec3& r, const Vec3& u, const Vec3& n, float sx, float sy, float sz);

class Scene {
public:
    void init();
    Mesh unitQuad;   // 1x1 in XY, facing +Z, UV v=0 at top
    Mesh unitBox;    // 1x1x1
    Mesh gunMesh[2];
    Mesh grid;       // faint floor grid around the origin

private:
    void buildGun(Mesh& m, Color body, Color accent);
};
