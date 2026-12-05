// Eagle 2x - written for EmuGun VR from the algorithm's published description.
// Copyright (C) 2026 EmuGun VR contributors. License: GPLv3 (see LICENSE).
// Each output corner takes the diagonal neighbour when that neighbour and the two pixels
// beside it (horizontal and vertical) all match; otherwise it keeps the centre pixel.
#if defined(VERTEX)
#if __VERSION__ >= 130
#define COMPAT_VARYING out
#define COMPAT_ATTRIBUTE in
#define COMPAT_TEXTURE texture
#else
#define COMPAT_VARYING varying
#define COMPAT_ATTRIBUTE attribute
#define COMPAT_TEXTURE texture2D
#endif
COMPAT_ATTRIBUTE vec4 VertexCoord;
COMPAT_ATTRIBUTE vec4 TexCoord;
COMPAT_VARYING vec2 vTex;
uniform mat4 MVPMatrix;
void main() {
    gl_Position = MVPMatrix * VertexCoord;
    vTex = TexCoord.xy;
}
#elif defined(FRAGMENT)
#if __VERSION__ >= 130
#define COMPAT_VARYING out
#define COMPAT_ATTRIBUTE in
#define COMPAT_TEXTURE texture
#else
#define COMPAT_VARYING varying
#define COMPAT_ATTRIBUTE attribute
#define COMPAT_TEXTURE texture2D
#endif
#if __VERSION__ >= 130
#undef COMPAT_VARYING
#define COMPAT_VARYING in
out vec4 FragColor;
#else
#define FragColor gl_FragColor
#endif
COMPAT_VARYING vec2 vTex;
uniform sampler2D Texture;
uniform vec2 TextureSize;
bool same(vec3 a, vec3 b) { return dot(abs(a - b), vec3(1.0)) < 0.015; }
void main() {
    vec2 p = vTex * TextureSize;
    vec2 f = fract(p);
    vec2 base = (floor(p) + 0.5) / TextureSize;
    vec2 dx = vec2(f.x < 0.5 ? -1.0 : 1.0, 0.0) / TextureSize;
    vec2 dy = vec2(0.0, f.y < 0.5 ? -1.0 : 1.0) / TextureSize;
    vec3 E = COMPAT_TEXTURE(Texture, base).rgb;
    vec3 side = COMPAT_TEXTURE(Texture, base + dx).rgb;
    vec3 vert = COMPAT_TEXTURE(Texture, base + dy).rgb;
    vec3 diag = COMPAT_TEXTURE(Texture, base + dx + dy).rgb;
    FragColor = vec4((same(side, vert) && same(vert, diag)) ? diag : E, 1.0);
}
#endif
