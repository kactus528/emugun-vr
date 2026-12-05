#include "room.h"
#include <cmath>

bool Rect3::hit(const Vec3& o, const Vec3& d, float& t, float& u, float& v, bool allowOutside) const {
    float denom = dot(d, normal);
    if (denom > -1e-4f) return false;  // parallel or hitting the back side
    t = dot(center - o, normal) / denom;
    if (t <= 0) return false;
    Vec3 p = o + d * t - center;
    u = dot(p, right) / hw;
    v = dot(p, up) / hh;
    if (allowOutside) return true;
    return std::fabs(u) <= 1 && std::fabs(v) <= 1;
}

static Rect3 makeRect(Vec3 c, Vec3 right, Vec3 up, float hw, float hh) {
    Rect3 r;
    r.center = c;
    r.right = normalize(right);
    r.up = normalize(up);
    r.normal = normalize(cross(r.right, r.up));
    r.hw = hw;
    r.hh = hh;
    return r;
}

static void quadFromRect(MeshBuilder& b, const Rect3& r, Color c, float emissive) {
    b.quad(r.center, r.right * r.hw, r.up * r.hh, c, emissive);
}

void Room::init() {
    MeshBuilder q;
    q.quad({0, 0, 0}, {0.5f, 0, 0}, {0, 0.5f, 0}, {1, 1, 1}, 1);
    unitQuad.upload(q.v, q.idx);
    MeshBuilder bx;
    bx.box({0, 0, 0}, {0.5f, 0.5f, 0.5f}, {1, 1, 1}, 1);
    unitBox.upload(bx.v, bx.idx);
    buildGun(gunMesh[0], srgb(0x2b3442), srgb(0x5fa8ff));
    buildGun(gunMesh[1], srgb(0x8c2f1e), srgb(0xffb347));
}

// Original chunky pistol, barrel along -Z, origin at the aim point of the controller.
void Room::buildGun(Mesh& m, Color body, Color accent) {
    MeshBuilder b;
    Color dark = scaleColor(body, 0.55f);
    b.boxShaded({0, 0.012f, -0.10f}, {0.018f, 0.022f, 0.13f}, body);       // slide/barrel
    b.boxShaded({0, 0.012f, -0.235f}, {0.014f, 0.016f, 0.008f}, dark);     // muzzle
    b.boxShaded({0, 0.038f, -0.03f}, {0.006f, 0.006f, 0.05f}, accent);     // top rib
    b.boxShaded({0, -0.035f, 0.035f}, {0.016f, 0.055f, 0.022f}, dark);     // grip
    b.boxShaded({0, -0.02f, -0.025f}, {0.004f, 0.012f, 0.004f}, accent);   // trigger
    b.boxShaded({0, -0.035f, -0.025f}, {0.012f, 0.003f, 0.028f}, dark);    // trigger guard
    b.box({0.0185f, 0.012f, -0.12f}, {0.001f, 0.006f, 0.06f}, accent, 1);  // glowing stripe
    b.box({-0.0185f, 0.012f, -0.12f}, {0.001f, 0.006f, 0.06f}, accent, 1);
    m.upload(b.v, b.idx);
}

void Room::build(const Settings& s) {
    MeshBuilder b;
    const float sizes[3] = {0.80f, 1.08f, 1.36f};
    const float sw = sizes[s.tvSize < 0 ? 0 : s.tvSize > 2 ? 2 : s.tvSize];
    const float sh = sw * 0.75f;
    const float dist = s.tvDistance;
    const float screenY = 1.22f;
    const float front = -(dist + 0.75f);
    const float back = 1.6f, left = -1.75f, right = 2.1f, ceil = 2.6f;

    // Floor: carpet tiles with subtle variation.
    Color carpetA = srgb(0x3a2f4a), carpetB = srgb(0x342a43);
    const float tile = 0.5f;
    for (float x = left; x < right - 1e-3f; x += tile)
        for (float z = front; z < back - 1e-3f; z += tile) {
            float x1 = std::fmin(x + tile, right), z1 = std::fmin(z + tile, back);
            bool alt = ((int)std::floor(x / tile) + (int)std::floor(z / tile)) & 1;
            b.quad({(x + x1) / 2, 0, (z + z1) / 2}, {(x1 - x) / 2, 0, 0}, {0, 0, -(z1 - z) / 2},
                   alt ? carpetA : carpetB);
        }
    // Rug under the player.
    b.quad({0, 0.004f, -0.3f}, {0.9f, 0, 0}, {0, 0, -0.7f}, srgb(0x7a3b2e));
    b.quad({0, 0.005f, -0.3f}, {0.8f, 0, 0}, {0, 0, -0.6f}, srgb(0xc98a3c));
    b.quad({0, 0.006f, -0.3f}, {0.7f, 0, 0}, {0, 0, -0.5f}, srgb(0x2f5d62));

    // Walls with a darker lower panel and baseboard.
    Color wall = srgb(0x5d6f8c), wallLow = srgb(0x3e4a63), board = srgb(0x2a2230);
    float cx = (left + right) / 2, cz = (front + back) / 2;
    float hwx = (right - left) / 2, hwz = (back - front) / 2;
    auto wallPanel = [&](Vec3 c, Vec3 r, float halfW, Vec3 inward) {
        Vec3 rr = normalize(r);
        // upper
        b.quad(c + Vec3(0, (ceil + 0.9f) / 2, 0), rr * halfW, {0, (ceil - 0.9f) / 2, 0}, wall);
        b.quad(c + Vec3(0, 0.45f, 0) + inward * 0.002f, rr * halfW, {0, 0.45f, 0}, wallLow);
        b.quad(c + Vec3(0, 0.9f, 0) + inward * 0.004f, rr * halfW, {0, 0.012f, 0}, board);
        b.quad(c + Vec3(0, 0.05f, 0) + inward * 0.004f, rr * halfW, {0, 0.05f, 0}, board);
    };
    wallPanel({cx, 0, front}, {1, 0, 0}, hwx, {0, 0, 1});      // front (faces +z)
    wallPanel({cx, 0, back}, {-1, 0, 0}, hwx, {0, 0, -1});     // back
    wallPanel({left, 0, cz}, {0, 0, -1}, hwz, {1, 0, 0});      // left
    wallPanel({right, 0, cz}, {0, 0, 1}, hwz, {-1, 0, 0});     // right
    b.quad({cx, ceil, cz}, {hwx, 0, 0}, {0, 0, hwz}, srgb(0x2c2f3d));
    // Ceiling light (dim, emissive)
    b.quad({0, ceil - 0.01f, -0.8f}, {0.25f, 0, 0}, {0, 0, 0.25f}, srgb(0x6b6455), 1);

    // ---- TV stand + CRT -------------------------------------------------
    float screenZ = -dist;
    float bodyD = sw * 0.62f;
    float bezel = 0.07f;
    float bodyW = sw / 2 + bezel + 0.02f, bodyH = sh / 2 + bezel + 0.03f;
    float bodyCZ = screenZ - bodyD / 2 - 0.01f;
    float standTop = screenY - bodyH;
    Color plastic = srgb(0x2a2a2e), plasticHi = srgb(0x3a3a40), wood = srgb(0x6b4a33);
    b.boxShaded({0, standTop / 2, bodyCZ}, {bodyW + 0.45f, standTop / 2, bodyD / 2 + 0.06f}, wood);
    b.boxShaded({0, standTop * 0.5f, bodyCZ + bodyD / 2 + 0.061f}, {bodyW + 0.38f, standTop * 0.38f, 0.002f},
                scaleColor(wood, 0.7f));  // doors
    // CRT body: front bezel box and tapered back.
    b.boxShaded({0, screenY, screenZ - 0.05f}, {bodyW, bodyH, 0.05f}, plasticHi);
    b.boxShaded({0, screenY + 0.01f, screenZ - 0.1f - bodyD * 0.35f}, {bodyW * 0.85f, bodyH * 0.85f, bodyD * 0.35f},
                plastic);
    // Inner bezel lip around the glass.
    b.box({0, screenY, screenZ - 0.003f}, {sw / 2 + 0.012f, sh / 2 + 0.012f, 0.004f}, srgb(0x111114));
    // Speaker grille + power LED under the screen.
    for (int i = 0; i < 6; ++i)
        b.quad({-sw * 0.3f + i * 0.02f, screenY - sh / 2 - bezel * 0.55f, screenZ + 0.0015f}, {0.006f, 0, 0},
               {0, 0.018f, 0}, srgb(0x18181b));
    b.quad({sw * 0.4f, screenY - sh / 2 - bezel * 0.55f, screenZ + 0.0015f}, {0.008f, 0, 0}, {0, 0.008f, 0},
           srgb(0x3dff6a), 1);

    screen = makeRect({0, screenY, screenZ + 0.001f}, {1, 0, 0}, {0, 1, 0}, sw / 2, sh / 2);
    screenLightPos = Vec3(0, screenY, screenZ + 0.4f);
    {
        MeshBuilder sq;
        sq.quad({0, 0, 0}, {screen.hw, 0, 0}, {0, screen.hh, 0}, {1, 1, 1}, 1);
        sq.xf = Pose();
        // Store in room space directly.
        for (auto& vtx : sq.v) { vtx.px += screen.center.x; vtx.py += screen.center.y; vtx.pz += screen.center.z; }
        screenQuad.upload(sq.v, sq.idx);
    }

    // Console on the stand, to the right of the TV: an original grey box design.
    float conX = bodyW + 0.22f, conZ = bodyCZ + 0.08f;
    b.boxShaded({conX, standTop + 0.035f, conZ}, {0.14f, 0.035f, 0.12f}, srgb(0x8d8f96));
    b.box({conX - 0.02f, standTop + 0.071f, conZ}, {0.09f, 0.002f, 0.09f}, srgb(0x6f7178));  // lid
    b.box({conX + 0.1f, standTop + 0.04f, conZ + 0.121f}, {0.012f, 0.006f, 0.002f}, srgb(0x37e05b), 1);
    // Cables to the two guns' docks
    b.box({conX - 0.06f, standTop + 0.02f, conZ + 0.121f}, {0.012f, 0.01f, 0.002f}, srgb(0x5fa8ff), 1);
    b.box({conX - 0.02f, standTop + 0.02f, conZ + 0.121f}, {0.012f, 0.01f, 0.002f}, srgb(0xffb347), 1);

    // ---- Shelf on the left wall, facing +x -----------------------------
    const float shelfX = left + 0.17f, shelfZ = -0.85f;
    const float shelfW = 1.25f, shelfD = 0.17f;
    const float rowY[kShelfRows] = {1.62f, 1.27f, 0.92f, 0.57f};
    Color shelfWood = srgb(0x7b5636);
    b.boxShaded({shelfX - shelfD / 2 + 0.01f, 1.0f, shelfZ}, {0.01f, 1.0f, shelfW / 2}, scaleColor(shelfWood, 0.6f));
    b.boxShaded({shelfX, 1.0f, shelfZ - shelfW / 2 - 0.015f}, {shelfD / 2, 1.0f, 0.015f}, shelfWood);
    b.boxShaded({shelfX, 1.0f, shelfZ + shelfW / 2 + 0.015f}, {shelfD / 2, 1.0f, 0.015f}, shelfWood);
    for (int r = 0; r < kShelfRows; ++r)
        b.boxShaded({shelfX, rowY[r] - 0.125f, shelfZ}, {shelfD / 2, 0.012f, shelfW / 2}, shelfWood);
    b.boxShaded({shelfX, 2.0f, shelfZ}, {shelfD / 2, 0.012f, shelfW / 2 + 0.03f}, shelfWood);
    b.boxShaded({shelfX, 0.11f, shelfZ}, {shelfD / 2, 0.11f, shelfW / 2}, scaleColor(shelfWood, 0.8f));

    marquee = makeRect({left + 0.02f, 2.22f, shelfZ}, {0, 0, -1}, {0, 1, 0}, 0.6f, 0.11f);
    b.box({left + 0.012f, 2.22f, shelfZ}, {0.01f, 0.13f, 0.63f}, srgb(0x1a1a22));
    pagePrev = makeRect({shelfX + shelfD / 2 + 0.002f, 2.06f, shelfZ + 0.52f}, {0, 0, -1}, {0, 1, 0}, 0.06f, 0.04f);
    pageNext = makeRect({shelfX + shelfD / 2 + 0.002f, 2.06f, shelfZ - 0.52f}, {0, 0, -1}, {0, 1, 0}, 0.06f, 0.04f);
    auto rectMesh = [](Mesh& m, const Rect3& r) {
        MeshBuilder mb;
        mb.quad(r.center, r.right * r.hw, r.up * r.hh, {1, 1, 1}, 1);
        m.upload(mb.v, mb.idx);
    };
    rectMesh(marqueeQuad, marquee);
    rectMesh(prevQuad, pagePrev);
    rectMesh(nextQuad, pageNext);

    // Case slots (geometry is built per page in buildShelf).
    cases.clear();
    for (int r = 0; r < kShelfRows; ++r)
        for (int c = 0; c < kShelfCols; ++c) {
            float z = shelfZ + shelfW / 2 - 0.13f - c * 0.245f;
            Rect3 rc = makeRect({shelfX + 0.03f, rowY[r] - 0.003f, z}, {0, 0, -1}, {0, 1, 0}, 0.105f, 0.105f);
            cases.push_back({rc, -1, r * kShelfCols + c});
        }

    // ---- Decor -----------------------------------------------------------
    // Window on the right wall: night sky with a moon.
    Rect3 win = makeRect({right - 0.005f, 1.55f, -0.6f}, {0, 0, 1}, {0, 1, 0}, 0.55f, 0.45f);
    b.box({right - 0.01f, 1.55f, -0.6f}, {0.02f, 0.5f, 0.6f}, srgb(0xd9d2c3));
    quadFromRect(b, win, srgb(0x0c1633), 1);
    for (int i = 0; i < 4; ++i) {
        float yy = 1.55f - 0.45f + 0.9f * (i + 0.5f) / 4;
        b.quad(win.center + Vec3(-0.002f, yy - 1.55f, 0), {0, 0, 0.55f}, {0, 0.45f / 4, 0},
               srgb(i == 0 ? 0x1e2c57 : i == 1 ? 0x18244a : i == 2 ? 0x131d3e : 0x0e1733), 1);
    }
    b.quad(win.center + Vec3(-0.004f, 0.2f, 0.25f), {0, 0, 0.07f}, {0, 0.07f, 0}, srgb(0xf3edd2), 1);
    b.box({right - 0.03f, 1.55f, -0.6f}, {0.01f, 0.46f, 0.012f}, srgb(0xd9d2c3));  // mullion
    b.box({right - 0.03f, 1.55f, -0.6f}, {0.01f, 0.012f, 0.56f}, srgb(0xd9d2c3));

    // Floor lamp in the back-right corner.
    lampPos = Vec3(right - 0.45f, 1.65f, back - 0.5f);
    b.cylinderY({lampPos.x, 0, lampPos.z}, 0.16f, 0.03f, 10, srgb(0x222226));
    b.box({lampPos.x, 0.8f, lampPos.z}, {0.015f, 0.8f, 0.015f}, srgb(0x222226));
    b.cylinderY({lampPos.x, 1.5f, lampPos.z}, 0.2f, 0.28f, 12, srgb(0xffcf8a), 1);

    // Original posters: geometric "sunset grid" and "triangle burst".
    {
        Vec3 pc(right - 0.006f, 1.55f, 0.85f);
        b.quad(pc, {0, 0, 0.32f}, {0, 0.42f, 0}, srgb(0x1b1035), 1);
        for (int i = 0; i < 5; ++i)
            b.quad(pc + Vec3(-0.001f, 0.05f + i * 0.045f, 0), {0, 0, 0.18f - i * 0.03f}, {0, 0.018f, 0},
                   srgb(i % 2 ? 0xff7a59 : 0xffc857), 1);
        for (int i = 0; i < 6; ++i)
            b.quad(pc + Vec3(-0.001f, -0.25f + i * 0.04f, 0), {0, 0, 0.3f}, {0, 0.003f, 0}, srgb(0xd14fff), 1);
    }
    {
        Vec3 pc(0.95f, 1.75f, back - 0.006f);
        b.quad(pc, {-0.35f, 0, 0}, {0, 0.25f, 0}, srgb(0x0f2f2f), 1);
        for (int i = 0; i < 7; ++i)
            b.quad(pc + Vec3(-0.25f + i * 0.08f, 0, -0.001f), {-0.025f, 0, 0}, {0, 0.05f + 0.025f * (i % 4), 0},
                   srgb(i % 3 == 0 ? 0x3de0c8 : i % 3 == 1 ? 0xf2f25a : 0xff5a8a), 1);
    }
    // Door on the back wall.
    b.boxShaded({-0.9f, 1.0f, back - 0.02f}, {0.42f, 1.0f, 0.02f}, srgb(0x5a4030));
    b.box({-0.6f, 1.0f, back - 0.045f}, {0.02f, 0.02f, 0.008f}, srgb(0xc9a45c));

    staticMesh.upload(b.v, b.idx);
}

void Room::buildShelf(int firstGame, int count) {
    MeshBuilder b, body;
    for (auto& cs : cases) {
        int gi = firstGame + cs.cell;
        cs.gameIndex = gi < count ? gi : -1;
        if (cs.gameIndex < 0) continue;
        const Rect3& r = cs.rect;
        // Case body (behind the face), then the label face with atlas UVs.
        Vec3 back = r.center - r.normal * 0.012f;
        body.quad(back, r.right * r.hw, r.up * r.hh, srgb(0x111111));
        body.quad(back + r.up * r.hh, r.right * r.hw, r.normal * 0.012f, srgb(0x2a2a2a));
        body.quad(back + r.right * r.hw, r.normal * -0.012f, r.up * r.hh, srgb(0x1a1a1a));
        body.quad(back - r.right * r.hw, r.normal * 0.012f, r.up * r.hh, srgb(0x1a1a1a));
        int col = cs.cell % kAtlasCols, row = cs.cell / kAtlasCols;
        Vec2 uv0{(float)col / kAtlasCols, (float)row / kAtlasRows};
        Vec2 uv1{(float)(col + 1) / kAtlasCols, (float)(row + 1) / kAtlasRows};
        b.quad(r.center, r.right * r.hw, r.up * r.hh, {1, 1, 1}, 1, uv0, uv1);
    }
    casesMesh.upload(b.v, b.idx);
    caseBodyMesh.upload(body.v, body.idx);
}
