// Pixel-art upscalers and picture filters, run on the console's native-resolution picture once
// per game frame. Each filter is an original RetroArch shader preset shipped in assets/shaders
// (see NOTICE for authors and licenses) and run by ShaderPreset.
#pragma once
#include <GLES3/gl3.h>
#include <string>
#include "shader_preset.h"

int upscalerCount();                 // including "Off" at index 0
const char* upscalerName(int idx);

class UpscalePipeline {
public:
    void setReader(AssetReader rd) { reader_ = std::move(rd); }
    // src: the game frame. swizzle = BGRX bytes; srgbTex = texture format decodes sRGB on sampling.
    // Returns false if the filter is off or failed (caller then samples src directly).
    bool run(int idx, GLuint src, int w, int h, bool swizzle, bool srgbTex);
    bool failed(int idx) const { return idx == failedIdx_; }
    GLuint output() const { return out_; }  // RGBA8 holding sRGB-encoded values
    int outW() const { return outW_; }
    int outH() const { return outH_; }
    float scale() const { return scale_; }

private:
    void prep(GLuint src, int w, int h, bool swizzle, bool srgbTex);
    AssetReader reader_;
    ShaderPreset preset_;
    int loadedIdx_ = 0, failedIdx_ = -1;
    GLuint prepProg_ = 0, prepTex_ = 0, prepFbo_ = 0, vao_ = 0;
    int prepW_ = 0, prepH_ = 0;
    GLuint out_ = 0;
    int outW_ = 0, outH_ = 0;
    float scale_ = 1;
};
