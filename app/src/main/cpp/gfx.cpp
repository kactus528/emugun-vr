#include "gfx.h"
#include "log.h"

static float srgbToLinear(float c) {
    return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

Color srgb(uint32_t hex) {
    return {srgbToLinear(((hex >> 16) & 0xFF) / 255.0f),
            srgbToLinear(((hex >> 8) & 0xFF) / 255.0f),
            srgbToLinear((hex & 0xFF) / 255.0f)};
}

void Mesh::upload(const std::vector<Vertex>& v, const std::vector<uint32_t>& idx) {
    if (!vao) {
        glGenVertexArrays(1, &vao);
        glGenBuffers(1, &vbo);
        glGenBuffers(1, &ibo);
    }
    glBindVertexArray(vao);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, v.size() * sizeof(Vertex), v.data(), GL_STATIC_DRAW);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ibo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, idx.size() * sizeof(uint32_t), idx.data(), GL_STATIC_DRAW);
    const GLsizei stride = sizeof(Vertex);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, (void*)offsetof(Vertex, px));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, stride, (void*)offsetof(Vertex, nx));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, stride, (void*)offsetof(Vertex, r));
    glEnableVertexAttribArray(3);
    glVertexAttribPointer(3, 2, GL_FLOAT, GL_FALSE, stride, (void*)offsetof(Vertex, u));
    glBindVertexArray(0);
    count = (GLsizei)idx.size();
}

void Mesh::draw() const {
    if (!count) return;
    glBindVertexArray(vao);
    glDrawElements(GL_TRIANGLES, count, GL_UNSIGNED_INT, nullptr);
    glBindVertexArray(0);
}

void Mesh::destroy() {
    if (vao) {
        glDeleteVertexArrays(1, &vao);
        glDeleteBuffers(1, &vbo);
        glDeleteBuffers(1, &ibo);
    }
    vao = vbo = ibo = 0;
    count = 0;
}

void MeshBuilder::quad(Vec3 c, Vec3 right, Vec3 up, Color col, float emissive, Vec2 uv0, Vec2 uv1) {
    Vec3 n = normalize(cross(right, up));
    Vec3 corners[4] = {c - right - up, c + right - up, c + right + up, c - right + up};
    Vec2 uvs[4] = {{uv0.x, uv1.y}, {uv1.x, uv1.y}, {uv1.x, uv0.y}, {uv0.x, uv0.y}};
    uint32_t base = (uint32_t)v.size();
    Vec3 wn = xf.q.rotate(n);
    for (int i = 0; i < 4; ++i) {
        Vec3 p = xf.apply(corners[i]);
        v.push_back({p.x, p.y, p.z, wn.x, wn.y, wn.z, col.r, col.g, col.b, emissive, uvs[i].x, uvs[i].y});
    }
    uint32_t q[6] = {0, 1, 2, 0, 2, 3};
    for (uint32_t i : q) idx.push_back(base + i);
}

void MeshBuilder::box(Vec3 c, Vec3 h, Color col, float emissive) {
    quad(c + Vec3(0, 0, h.z), {h.x, 0, 0}, {0, h.y, 0}, col, emissive);    // +Z
    quad(c - Vec3(0, 0, h.z), {-h.x, 0, 0}, {0, h.y, 0}, col, emissive);   // -Z
    quad(c + Vec3(h.x, 0, 0), {0, 0, -h.z}, {0, h.y, 0}, col, emissive);   // +X
    quad(c - Vec3(h.x, 0, 0), {0, 0, h.z}, {0, h.y, 0}, col, emissive);    // -X
    quad(c + Vec3(0, h.y, 0), {h.x, 0, 0}, {0, 0, -h.z}, col, emissive);   // +Y
    quad(c - Vec3(0, h.y, 0), {h.x, 0, 0}, {0, 0, h.z}, col, emissive);    // -Y
}

void MeshBuilder::boxShaded(Vec3 c, Vec3 h, Color col) {
    // Slight per-face value shift gives definition even in flat light.
    quad(c + Vec3(0, 0, h.z), {h.x, 0, 0}, {0, h.y, 0}, col);
    quad(c - Vec3(0, 0, h.z), {-h.x, 0, 0}, {0, h.y, 0}, scaleColor(col, 0.8f));
    quad(c + Vec3(h.x, 0, 0), {0, 0, -h.z}, {0, h.y, 0}, scaleColor(col, 0.9f));
    quad(c - Vec3(h.x, 0, 0), {0, 0, h.z}, {0, h.y, 0}, scaleColor(col, 0.9f));
    quad(c + Vec3(0, h.y, 0), {h.x, 0, 0}, {0, 0, -h.z}, scaleColor(col, 1.1f));
    quad(c - Vec3(0, h.y, 0), {h.x, 0, 0}, {0, 0, h.z}, scaleColor(col, 0.7f));
}

void MeshBuilder::cylinderY(Vec3 base, float radius, float height, int segs, Color col, float emissive) {
    const float tau = 6.2831853f;
    for (int i = 0; i < segs; ++i) {
        float a0 = tau * i / segs, a1 = tau * (i + 1) / segs;
        float am = (a0 + a1) * 0.5f;
        Vec3 mid = base + Vec3(std::cos(am) * radius * std::cos(tau / segs / 2), height * 0.5f,
                               std::sin(am) * radius * std::cos(tau / segs / 2));
        Vec3 p0 = base + Vec3(std::cos(a0) * radius, height * 0.5f, std::sin(a0) * radius);
        Vec3 p1 = base + Vec3(std::cos(a1) * radius, height * 0.5f, std::sin(a1) * radius);
        Vec3 right = (p0 - p1) * 0.5f;
        (void)mid;
        quad((p0 + p1) * 0.5f, right, {0, height * 0.5f, 0}, col, emissive);
        // Top cap triangle fan as degenerate quads.
        Vec3 top = base + Vec3(0, height, 0);
        Vec3 t0 = p0 + Vec3(0, height * 0.5f, 0), t1 = p1 + Vec3(0, height * 0.5f, 0);
        uint32_t b = (uint32_t)v.size();
        Vec3 n = xf.q.rotate(Vec3(0, 1, 0));
        for (Vec3 p : {top, t1, t0}) {
            Vec3 w = xf.apply(p);
            v.push_back({w.x, w.y, w.z, n.x, n.y, n.z, col.r, col.g, col.b, emissive, 0, 0});
        }
        idx.push_back(b); idx.push_back(b + 1); idx.push_back(b + 2);
    }
}

GLuint compileProgram(const char* vsSrc, const char* fsSrc) {
    auto compile = [](GLenum type, const char* src) -> GLuint {
        GLuint s = glCreateShader(type);
        glShaderSource(s, 1, &src, nullptr);
        glCompileShader(s);
        GLint ok = 0;
        glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
        if (!ok) {
            char log[2048];
            glGetShaderInfoLog(s, sizeof(log), nullptr, log);
            LOGE("shader compile failed: %s", log);
        }
        return s;
    };
    GLuint vs = compile(GL_VERTEX_SHADER, vsSrc);
    GLuint fs = compile(GL_FRAGMENT_SHADER, fsSrc);
    GLuint p = glCreateProgram();
    glAttachShader(p, vs);
    glAttachShader(p, fs);
    glBindAttribLocation(p, 0, "aPos");
    glBindAttribLocation(p, 1, "aNormal");
    glBindAttribLocation(p, 2, "aColor");
    glBindAttribLocation(p, 3, "aUv");
    glLinkProgram(p);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[2048];
        glGetProgramInfoLog(p, sizeof(log), nullptr, log);
        LOGE("program link failed: %s", log);
    }
    glDeleteShader(vs);
    glDeleteShader(fs);
    return p;
}

static const char* kVS = R"(#version 300 es
in vec3 aPos;
in vec3 aNormal;
in vec4 aColor;
in vec2 aUv;
uniform mat4 uMVP;
uniform mat4 uModel;
out vec3 vWorld;
out vec3 vNormal;
out vec4 vColor;
out vec2 vUv;
void main() {
    vec4 w = uModel * vec4(aPos, 1.0);
    vWorld = w.xyz;
    vNormal = mat3(uModel) * aNormal;
    vColor = aColor;
    vUv = aUv;
    gl_Position = uMVP * vec4(aPos, 1.0);
}
)";

static const char* kFS = R"(#version 300 es
precision highp float;
in vec3 vWorld;
in vec3 vNormal;
in vec4 vColor;
in vec2 vUv;
uniform sampler2D uTex;
uniform int uUseTex;       // 0 none, 1 multiply
uniform int uScreenMode;   // 1 = emulator picture
uniform int uSwizzle;      // 1 = texture holds BGRX bytes
uniform int uDecode;       // 1 = texture holds sRGB-encoded values in a linear format
uniform int uFilter;       // 0 smooth, 1 sharp pixels, 2 sharpen, 3 CRT
uniform vec2 uTexSize;     // texture size in texels
uniform float uSrcScale;   // texels per original console pixel (HD renders > 1)
uniform float uScanlines;  // 0..1 strength
uniform float uLines;      // console picture height in lines
uniform vec2 uUvScale;
uniform vec4 uTint;        // rgb add, a = mix to tint
uniform vec3 uLightPos;
uniform vec3 uLightCol;
uniform vec3 uAmbient;
uniform vec3 uScreenLight;
uniform vec3 uScreenLightPos;
out vec4 fragColor;

vec3 fetchPic(vec2 uv, vec2 dx, vec2 dy) {
    vec3 c = textureGrad(uTex, uv, dx, dy).rgb;
    if (uSwizzle == 1) c = c.bgr;
    if (uDecode == 1) c = mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(vec3(0.04045), c));
    return c;
}

vec3 screenColor() {
    vec2 uv = vUv * uUvScale;
    vec2 dx = dFdx(uv), dy = dFdy(uv);
    vec2 p = uv * uTexSize;
    vec2 fw = max(fwidth(p), vec2(1e-4));
    vec2 suv = uv;
    if (uFilter == 1 || uFilter == 3) {
        // Crisp pixel edges, blended across exactly one screen pixel so they never shimmer.
        vec2 pp = p / uSrcScale - 0.5;
        vec2 cell = floor(pp);
        vec2 f = clamp((fract(pp) - 0.5) / (fw / uSrcScale) + 0.5, 0.0, 1.0);
        suv = (cell + f + 0.5) * uSrcScale / uTexSize;
    }
    vec3 c = fetchPic(suv, dx, dy);
    if (uFilter == 2) {
        // Unsharp mask at one console pixel radius.
        vec2 o = uSrcScale / uTexSize;
        vec3 blur = 0.25 * (fetchPic(uv + vec2(o.x, 0.0), dx, dy) + fetchPic(uv - vec2(o.x, 0.0), dx, dy) +
                            fetchPic(uv + vec2(0.0, o.y), dx, dy) + fetchPic(uv - vec2(0.0, o.y), dx, dy));
        c = clamp(c + (c - blur) * 0.8, 0.0, 1.0);
    }
    float lines = uScanlines;
    if (uFilter == 3) {
        lines = max(lines, 0.8);
        // Soft RGB phosphor mask in console-pixel space, faded out when too fine to resolve.
        float px = p.x / uSrcScale * 3.0;
        float aaM = clamp(1.4 - fwidth(px) * 1.6, 0.0, 1.0);
        float k = mod(floor(px), 3.0);
        vec3 mask = k < 0.5 ? vec3(1.0, 0.75, 0.75) : (k < 1.5 ? vec3(0.75, 1.0, 0.75) : vec3(0.75, 0.75, 1.0));
        c *= mix(vec3(1.0), mask * 1.2, 0.5 * aaM);
    }
    if (lines > 0.0) {
        float y = vUv.y * uLines;
        float aa = clamp(1.6 - fwidth(y) * 2.2, 0.0, 1.0);
        float l = 0.5 + 0.5 * cos(y * 6.2831853);
        c *= 1.0 - lines * 0.3 * l * aa;
        if (uFilter == 3) c *= 1.0 + 0.15 * aa;
    }
    return c;
}

void main() {
    vec3 base = vColor.rgb;
    float alpha = 1.0;
    if (uScreenMode == 1) {
        fragColor = vec4(screenColor(), 1.0);
        return;
    }
    if (uUseTex == 1) {
        vec4 t = texture(uTex, vUv);
        base *= t.rgb;
        alpha = t.a;
    }
    vec3 col;
    if (vColor.a > 0.5) {
        col = base;
    } else {
        vec3 n = normalize(vNormal);
        vec3 L = uLightPos - vWorld;
        float d = length(L);
        float lam = max(dot(n, L / d), 0.0);
        float att = 1.0 / (1.0 + 0.35 * d * d);
        vec3 S = uScreenLightPos - vWorld;
        float sd = length(S);
        float slam = max(dot(n, S / sd), 0.0) / (1.0 + 1.2 * sd * sd);
        float hemi = 0.6 + 0.4 * n.y;
        col = base * (uAmbient * hemi + uLightCol * lam * att + uScreenLight * slam);
    }
    col = mix(col, uTint.rgb, uTint.a);
    fragColor = vec4(col, alpha);
}
)";

bool Shader::build() {
    prog = compileProgram(kVS, kFS);
    uMVP = glGetUniformLocation(prog, "uMVP");
    uModel = glGetUniformLocation(prog, "uModel");
    uTex = glGetUniformLocation(prog, "uTex");
    uUseTex = glGetUniformLocation(prog, "uUseTex");
    uTint = glGetUniformLocation(prog, "uTint");
    uLightPos = glGetUniformLocation(prog, "uLightPos");
    uLightCol = glGetUniformLocation(prog, "uLightCol");
    uAmbient = glGetUniformLocation(prog, "uAmbient");
    uScreenMode = glGetUniformLocation(prog, "uScreenMode");
    uScanlines = glGetUniformLocation(prog, "uScanlines");
    uLines = glGetUniformLocation(prog, "uLines");
    uSwizzle = glGetUniformLocation(prog, "uSwizzle");
    uDecode = glGetUniformLocation(prog, "uDecode");
    uFilter = glGetUniformLocation(prog, "uFilter");
    uTexSize = glGetUniformLocation(prog, "uTexSize");
    uSrcScale = glGetUniformLocation(prog, "uSrcScale");
    uUvScale = glGetUniformLocation(prog, "uUvScale");
    uScreenLight = glGetUniformLocation(prog, "uScreenLight");
    uScreenLightPos = glGetUniformLocation(prog, "uScreenLightPos");
    return prog != 0;
}

GLuint makeTexture(int w, int h, bool srgbFormat, bool linearFilter) {
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexStorage2D(GL_TEXTURE_2D, 1, srgbFormat ? GL_SRGB8_ALPHA8 : GL_RGBA8, w, h);
    GLint f = linearFilter ? GL_LINEAR : GL_NEAREST;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, f);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, f);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return t;
}

void uploadTextureRGBA(GLuint tex, int w, int h, const void* rgba) {
    glBindTexture(GL_TEXTURE_2D, tex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
}
