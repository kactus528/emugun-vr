#include "upscale.h"
#include "gfx.h"
#include "log.h"
#include <algorithm>

namespace {
struct Filter { const char* name; const char* preset; };
// AdvMAME2x is the same rule set as Scale2x/EPX (shown under its own name for people who know it).
const Filter kFilters[] = {
    {"Off", nullptr},
    {"xBR", "xbr/xbr-lv2.glslp"},
    {"xBRZ", "xbrz/xbrz-freescale.glslp"},
    {"Super xBR", "xbr/super-xbr-3p-smoother.glslp"},
    {"HQ2x", "hqx/hq2x.glslp"},
    {"HQ3x", "hqx/hq3x.glslp"},
    {"HQ4x", "hqx/hq4x.glslp"},
    {"Scale2x", "scalenx/scale2x.glslp"},
    {"Scale3x", "scalenx/scale3x.glslp"},
    {"Scale4x", "emugun/scale4x.glslp"},
    {"AdvMAME2x", "scalenx/scale2x.glslp"},
    {"EPX", "scalenx/epx.glslp"},
    {"Eagle", "emugun/eagle.glslp"},
    {"Super Eagle", "eagle/super-eagle.glslp"},
    {"2xSaI", "emugun/2xsai.slangp"},
    {"Super 2xSaI", "emugun/super-2xsai.slangp"},
    {"MMPX", "scalenx/mmpx.glslp"},
    {"SABR", "sabr/sabr.glslp"},
    {"DDT", "ddt/ddt.glslp"},
    {"OmniScale", "omniscale/omniscale.glslp"},
    {"ScaleFX", "scalefx/scalefx.glslp"},
    {"ScaleFX Hybrid", "scalefx/scalefx-hybrid.glslp"},
    {"Reverse AA", "anti-aliasing/reverse-aa.glslp"},
    {"Fast Bilateral", "denoisers/fast-bilateral.glslp"},
    {"Anime4K", "emugun/anime4k.slangp"},
};
const int kCount = sizeof(kFilters) / sizeof(kFilters[0]);

// Converts the game frame to plain RGBA8 holding sRGB-encoded values: what RetroArch shaders expect.
const char* kPrepVS = R"(#version 300 es
void main() {
    vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)";
const char* kPrepFS = R"(#version 300 es
precision highp float;
uniform sampler2D uSrc;
uniform int uSwz;
uniform int uEnc;
out vec4 fragColor;
void main() {
    vec3 c = texelFetch(uSrc, ivec2(gl_FragCoord.xy), 0).rgb;
    if (uSwz == 1) c = c.bgr;
    if (uEnc == 1) c = mix(c * 12.92, 1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055, step(vec3(0.0031308), c));
    fragColor = vec4(c, 1.0);
}
)";
}  // namespace

int upscalerCount() { return kCount; }
const char* upscalerName(int idx) { return idx >= 0 && idx < kCount ? kFilters[idx].name : "?"; }

void UpscalePipeline::prep(GLuint src, int w, int h, bool swizzle, bool srgbTex) {
    if (!prepProg_) prepProg_ = compileProgram(kPrepVS, kPrepFS);
    if (!vao_) glGenVertexArrays(1, &vao_);
    if (!prepTex_ || prepW_ != w || prepH_ != h) {
        if (prepTex_) { glDeleteTextures(1, &prepTex_); glDeleteFramebuffers(1, &prepFbo_); }
        glGenTextures(1, &prepTex_);
        glBindTexture(GL_TEXTURE_2D, prepTex_);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, w, h);
        glGenFramebuffers(1, &prepFbo_);
        glBindFramebuffer(GL_FRAMEBUFFER, prepFbo_);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, prepTex_, 0);
        prepW_ = w;
        prepH_ = h;
    }
    glBindFramebuffer(GL_FRAMEBUFFER, prepFbo_);
    glViewport(0, 0, w, h);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glUseProgram(prepProg_);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, src);
    glUniform1i(glGetUniformLocation(prepProg_, "uSrc"), 0);
    glUniform1i(glGetUniformLocation(prepProg_, "uSwz"), swizzle ? 1 : 0);
    glUniform1i(glGetUniformLocation(prepProg_, "uEnc"), srgbTex ? 1 : 0);
    glBindVertexArray(vao_);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindVertexArray(0);
}

bool UpscalePipeline::run(int idx, GLuint src, int w, int h, bool swizzle, bool srgbTex) {
    if (idx <= 0 || idx >= kCount || !src || w <= 0 || h <= 0 || idx == failedIdx_ || !reader_) return false;
    if (loadedIdx_ != idx) {
        std::string err;
        std::string path = std::string("shaders/") + kFilters[idx].preset;
        if (!preset_.load(reader_, path, err)) {
            LOGE("filter %s failed: %s", kFilters[idx].name, err.c_str());
            preset_.destroy();
            failedIdx_ = idx;
            loadedIdx_ = 0;
            return false;
        }
        loadedIdx_ = idx;
    }
    prep(src, w, h, swizzle, srgbTex);
    int ow = 0, oh = 0;
    out_ = preset_.run(prepTex_, w, h, ow, oh);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    if (!out_) return false;
    outW_ = ow;
    outH_ = oh;
    scale_ = (float)oh / (float)h;
    return true;
}
