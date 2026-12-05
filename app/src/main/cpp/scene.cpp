#include "scene.h"
#include <cmath>

bool Rect3::hit(const Vec3& o, const Vec3& d, float& t, float& u, float& v) const {
    float denom = dot(d, normal);
    if (denom > -1e-4f) return false;  // parallel or from behind
    t = dot(center - o, normal) / denom;
    if (t <= 0) return false;
    Vec3 p = o + d * t - center;
    u = dot(p, right) / hw;
    v = dot(p, up) / hh;
    return std::fabs(u) <= 1 && std::fabs(v) <= 1;
}

Rect3 Rect3::facing(const Vec3& c, const Vec3& towardViewer, float hw, float hh) {
    Rect3 r;
    Vec3 n = normalize(Vec3(towardViewer.x, 0, towardViewer.z));
    if (length(n) < 0.1f) n = Vec3(0, 0, 1);
    r.center = c;
    r.normal = n;
    r.up = Vec3(0, 1, 0);
    r.right = normalize(cross(r.up, r.normal));
    r.hw = hw;
    r.hh = hh;
    return r;
}

Mat4 basisMat(const Vec3& c, const Vec3& r, const Vec3& u, const Vec3& n, float sx, float sy, float sz) {
    Mat4 m = Mat4::identity();
    m.m[0] = r.x * sx; m.m[1] = r.y * sx; m.m[2] = r.z * sx;
    m.m[4] = u.x * sy; m.m[5] = u.y * sy; m.m[6] = u.z * sy;
    m.m[8] = n.x * sz; m.m[9] = n.y * sz; m.m[10] = n.z * sz;
    m.m[12] = c.x; m.m[13] = c.y; m.m[14] = c.z;
    return m;
}

void Scene::init() {
    MeshBuilder q;
    q.quad({0, 0, 0}, {0.5f, 0, 0}, {0, 0.5f, 0}, {1, 1, 1}, 1);
    unitQuad.upload(q.v, q.idx);
    MeshBuilder bx;
    bx.box({0, 0, 0}, {0.5f, 0.5f, 0.5f}, {1, 1, 1}, 1);
    unitBox.upload(bx.v, bx.idx);
    buildGun(gunMesh[0], srgb(0x2b3442), srgb(0x5fa8ff));
    buildGun(gunMesh[1], srgb(0x8c2f1e), srgb(0xffb347));

    MeshBuilder g;
    Color line = srgb(0x12233a);
    const int n = 6;
    for (int i = -n; i <= n; ++i) {
        g.quad({(float)i, 0, 0}, {0.004f, 0, 0}, {0, 0, -(float)n}, line, 1);
        g.quad({0, 0, (float)i}, {(float)n, 0, 0}, {0, 0, -0.004f}, line, 1);
    }
    grid.upload(g.v, g.idx);
}

// Original chunky pistol, barrel along -Z, origin at the controller's aim point.
void Scene::buildGun(Mesh& m, Color body, Color accent) {
    MeshBuilder b;
    Color dark = scaleColor(body, 0.55f);
    b.boxShaded({0, 0.012f, -0.10f}, {0.018f, 0.022f, 0.13f}, body);
    b.boxShaded({0, 0.012f, -0.235f}, {0.014f, 0.016f, 0.008f}, dark);
    b.boxShaded({0, 0.038f, -0.03f}, {0.006f, 0.006f, 0.05f}, accent);
    b.boxShaded({0, -0.035f, 0.035f}, {0.016f, 0.055f, 0.022f}, dark);
    b.boxShaded({0, -0.02f, -0.025f}, {0.004f, 0.012f, 0.004f}, accent);
    b.boxShaded({0, -0.035f, -0.025f}, {0.012f, 0.003f, 0.028f}, dark);
    b.box({0.0185f, 0.012f, -0.12f}, {0.001f, 0.006f, 0.06f}, accent, 1);
    b.box({-0.0185f, 0.012f, -0.12f}, {0.001f, 0.006f, 0.06f}, accent, 1);
    m.upload(b.v, b.idx);
}
