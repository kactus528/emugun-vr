// Small math + GLES3 helpers.
#pragma once
#include <GLES3/gl3.h>
#include <cmath>
#include <cstdint>
#include <vector>

struct Vec2 { float x = 0, y = 0; };

struct Vec3 {
    float x = 0, y = 0, z = 0;
    Vec3() = default;
    constexpr Vec3(float x_, float y_, float z_) : x(x_), y(y_), z(z_) {}
    Vec3 operator+(const Vec3& o) const { return {x + o.x, y + o.y, z + o.z}; }
    Vec3 operator-(const Vec3& o) const { return {x - o.x, y - o.y, z - o.z}; }
    Vec3 operator*(float s) const { return {x * s, y * s, z * s}; }
    Vec3 operator-() const { return {-x, -y, -z}; }
    Vec3& operator+=(const Vec3& o) { x += o.x; y += o.y; z += o.z; return *this; }
};
inline float dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3 cross(const Vec3& a, const Vec3& b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
inline float length(const Vec3& v) { return std::sqrt(dot(v, v)); }
inline Vec3 normalize(const Vec3& v) { float l = length(v); return l > 1e-6f ? v * (1.0f / l) : Vec3(0, 0, 0); }

struct Quat {
    float x = 0, y = 0, z = 0, w = 1;
    static Quat axisAngle(const Vec3& axis, float rad) {
        Vec3 a = normalize(axis);
        float s = std::sin(rad * 0.5f);
        return {a.x * s, a.y * s, a.z * s, std::cos(rad * 0.5f)};
    }
    Quat operator*(const Quat& q) const {
        return {w * q.x + x * q.w + y * q.z - z * q.y,
                w * q.y - x * q.z + y * q.w + z * q.x,
                w * q.z + x * q.y - y * q.x + z * q.w,
                w * q.w - x * q.x - y * q.y - z * q.z};
    }
    Quat conj() const { return {-x, -y, -z, w}; }
    Vec3 rotate(const Vec3& v) const {
        Vec3 u{x, y, z};
        Vec3 t = cross(u, v) * 2.0f;
        return v + t * w + cross(u, t);
    }
};

struct Pose {
    Quat q;
    Vec3 p;
    Vec3 apply(const Vec3& v) const { return q.rotate(v) + p; }
    Pose inverse() const { Quat iq = q.conj(); return {iq, iq.rotate(-p)}; }
    Pose operator*(const Pose& o) const { return {q * o.q, q.rotate(o.p) + p}; }  // this ∘ o
};

struct Mat4 {
    float m[16];  // column-major
    static Mat4 identity() {
        Mat4 r{};
        r.m[0] = r.m[5] = r.m[10] = r.m[15] = 1;
        return r;
    }
    Mat4 operator*(const Mat4& b) const {
        Mat4 r{};
        for (int c = 0; c < 4; ++c)
            for (int rr = 0; rr < 4; ++rr) {
                float s = 0;
                for (int k = 0; k < 4; ++k) s += m[k * 4 + rr] * b.m[c * 4 + k];
                r.m[c * 4 + rr] = s;
            }
        return r;
    }
    static Mat4 fromPose(const Pose& p, const Vec3& scale = {1, 1, 1}) {
        const Quat& q = p.q;
        float xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z;
        float xy = q.x * q.y, xz = q.x * q.z, yz = q.y * q.z;
        float wx = q.w * q.x, wy = q.w * q.y, wz = q.w * q.z;
        Mat4 r{};
        r.m[0] = (1 - 2 * (yy + zz)) * scale.x; r.m[1] = 2 * (xy + wz) * scale.x;       r.m[2] = 2 * (xz - wy) * scale.x;
        r.m[4] = 2 * (xy - wz) * scale.y;       r.m[5] = (1 - 2 * (xx + zz)) * scale.y; r.m[6] = 2 * (yz + wx) * scale.y;
        r.m[8] = 2 * (xz + wy) * scale.z;       r.m[9] = 2 * (yz - wx) * scale.z;       r.m[10] = (1 - 2 * (xx + yy)) * scale.z;
        r.m[12] = p.p.x; r.m[13] = p.p.y; r.m[14] = p.p.z; r.m[15] = 1;
        return r;
    }
    // Asymmetric GL projection from OpenXR field-of-view angles.
    static Mat4 projection(float angleLeft, float angleRight, float angleUp, float angleDown, float nearZ, float farZ) {
        float l = std::tan(angleLeft), r = std::tan(angleRight);
        float u = std::tan(angleUp), d = std::tan(angleDown);
        float w = r - l, h = u - d;
        Mat4 m{};
        m.m[0] = 2 / w;
        m.m[5] = 2 / h;
        m.m[8] = (r + l) / w;
        m.m[9] = (u + d) / h;
        m.m[10] = -(farZ + nearZ) / (farZ - nearZ);
        m.m[11] = -1;
        m.m[14] = -(2 * farZ * nearZ) / (farZ - nearZ);
        return m;
    }
};

// sRGB hex color -> linear floats (the swapchain is sRGB-encoded).
struct Color { float r, g, b; };
Color srgb(uint32_t hex);
inline Color scaleColor(Color c, float s) { return {c.r * s, c.g * s, c.b * s}; }

struct Vertex {
    float px, py, pz;
    float nx, ny, nz;
    float r, g, b;
    float emissive;  // 1 = unlit
    float u, v;
};

struct Mesh {
    GLuint vao = 0, vbo = 0, ibo = 0;
    GLsizei count = 0;
    void upload(const std::vector<Vertex>& v, const std::vector<uint32_t>& idx);
    void draw() const;
    void destroy();
};

// Accumulates geometry; every primitive is placed with an optional transform.
struct MeshBuilder {
    std::vector<Vertex> v;
    std::vector<uint32_t> idx;
    Pose xf;  // applied to everything added
    void quad(Vec3 c, Vec3 right, Vec3 up, Color col, float emissive = 0,
              Vec2 uv0 = {0, 0}, Vec2 uv1 = {1, 1});
    // Axis-aligned (in the builder transform) box: center, half-extents.
    void box(Vec3 c, Vec3 half, Color col, float emissive = 0);
    // Box with per-face shading variation for a chunky low-poly look.
    void boxShaded(Vec3 c, Vec3 half, Color col);
    void cylinderY(Vec3 base, float radius, float height, int segs, Color col, float emissive = 0);
};

struct Shader {
    GLuint prog = 0;
    GLint uMVP = -1, uModel = -1, uTex = -1, uUseTex = -1, uTint = -1, uLightPos = -1,
          uLightCol = -1, uAmbient = -1, uScreenMode = -1, uScanlines = -1, uLines = -1, uUvScale = -1,
          uScreenLight = -1, uScreenLightPos = -1, uSwizzle = -1, uDecode = -1, uFilter = -1,
          uTexSize = -1, uSrcScale = -1;
    bool build();
};

GLuint compileProgram(const char* vs, const char* fs);
GLuint makeTexture(int w, int h, bool srgb, bool linearFilter);
void uploadTextureRGBA(GLuint tex, int w, int h, const void* rgba);
