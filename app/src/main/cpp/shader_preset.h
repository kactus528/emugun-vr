// Loads and runs RetroArch-format shader presets (.glslp with GLSL passes, .slangp with
// Vulkan-GLSL "slang" passes) on OpenGL ES 3. Used for the picture upscalers.
#pragma once
#include <GLES3/gl3.h>
#include <functional>
#include <map>
#include <string>
#include <vector>

using AssetReader = std::function<bool(const std::string& path, std::string& data)>;

struct PassMeta {
    std::string path;
    bool slang = false;
    int scaleTypeX = -1, scaleTypeY = -1;  // -1 unset, 0 source, 1 absolute, 2 viewport
    float scaleX = 1, scaleY = 1;
    bool linear = false, floatFb = false, srgbFb = false;
    std::string alias;
};

struct PresetDesc {
    std::vector<PassMeta> passes;
    struct Lut { std::string name, path; bool linear = false; };
    std::vector<Lut> luts;
    std::map<std::string, float> params;  // preset overrides
};

// ---- pure text processing (no GL; unit-testable on a desktop) ----
std::string joinPath(const std::string& dir, const std::string& rel);
bool parsePreset(const AssetReader& rd, const std::string& path, PresetDesc& out, std::string& err);
// Produces GLSL ES 3.00 vertex/fragment sources for one pass, plus parameter defaults.
bool buildPassSources(const AssetReader& rd, PassMeta& pass, std::string& vs, std::string& fs,
                      std::map<std::string, float>& paramDefaults, std::string& err, bool paramUniforms = true);

// ---- GL runtime ----
class ShaderPreset {
public:
    bool load(const AssetReader& rd, const std::string& presetPath, std::string& err);
    // src: RGBA8 texture holding the picture (sRGB-encoded values, top row first).
    // Returns the output texture (RGBA8, mipmapped) and its size.
    GLuint run(GLuint src, int w, int h, int& outW, int& outH);
    void destroy();

private:
    struct Pass {
        PassMeta meta;
        GLuint prog = 0;
        GLuint tex = 0, fbo = 0;
        int w = 0, h = 0, levels = 1;
        GLenum fmt = 0;
    };
    struct Lut { std::string name; GLuint tex = 0; int w = 0, h = 0; bool linear = false; };
    std::vector<Pass> passes_;
    std::vector<Lut> luts_;
    std::map<std::string, float> params_;
    GLuint vao_ = 0, vbo_ = 0;
    unsigned frame_ = 0;
    bool halfFloat_ = false;
};
