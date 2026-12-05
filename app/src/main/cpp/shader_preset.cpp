// RetroArch shader preset runtime for GLES3. Written for EmuGun VR (GPLv3).
#include "shader_preset.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <regex>
#include <set>
#include <sstream>

#ifdef __ANDROID__
#include "log.h"
#else
#include <cstdio>
#define LOGI(...) (std::printf(__VA_ARGS__), std::printf("\n"))
#define LOGE(...) (std::printf(__VA_ARGS__), std::printf("\n"))
#endif

// ---- paths & preset parsing ------------------------------------------------------

std::string joinPath(const std::string& dir, const std::string& rel) {
    std::vector<std::string> parts;
    auto push = [&](const std::string& s) {
        std::stringstream ss(s);
        std::string p;
        while (std::getline(ss, p, '/')) {
            if (p.empty() || p == ".") continue;
            if (p == "..") { if (!parts.empty()) parts.pop_back(); }
            else parts.push_back(p);
        }
    };
    if (rel.empty() || rel[0] != '/') push(dir);
    push(rel);
    std::string out;
    for (auto& p : parts) out += (out.empty() ? "" : "/") + p;
    return out;
}

static std::string dirOf(const std::string& p) {
    size_t s = p.find_last_of('/');
    return s == std::string::npos ? "" : p.substr(0, s);
}

static std::string trim(std::string s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == ';')) s.pop_back();
    size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
    s = s.substr(i);
    if (s.size() >= 2 && s.front() == '"' && s.back() == '"') s = s.substr(1, s.size() - 2);
    return s;
}

static bool truthy(const std::string& v) { return v == "true" || v == "1"; }

bool parsePreset(const AssetReader& rd, const std::string& path, PresetDesc& out, std::string& err) {
    std::string text;
    if (!rd(path, text)) { err = "can't read " + path; return false; }
    std::map<std::string, std::string> kv;
    std::stringstream ss(text);
    std::string line;
    while (std::getline(ss, line)) {
        size_t hash = line.find('#');
        if (hash != std::string::npos) line = line.substr(0, hash);
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        kv[trim(line.substr(0, eq))] = trim(line.substr(eq + 1));
    }
    int n = std::atoi(kv["shaders"].c_str());
    if (n <= 0) { err = "no passes in " + path; return false; }
    std::string dir = dirOf(path);
    bool slangPreset = path.size() > 6 && path.compare(path.size() - 6, 6, "slangp") == 0;
    auto get = [&](const std::string& k, std::string& v) {
        auto it = kv.find(k);
        if (it == kv.end()) return false;
        v = it->second;
        return true;
    };
    auto scaleType = [](const std::string& v) { return v == "absolute" ? 1 : v == "viewport" ? 2 : 0; };
    for (int i = 0; i < n; ++i) {
        std::string I = std::to_string(i), v;
        PassMeta p;
        if (!get("shader" + I, v)) { err = "missing shader" + I; return false; }
        p.path = joinPath(dir, v);
        p.slang = slangPreset || (p.path.size() > 6 && p.path.compare(p.path.size() - 6, 6, ".slang") == 0);
        if (get("filter_linear" + I, v)) p.linear = truthy(v);
        if (get("float_framebuffer" + I, v)) p.floatFb = truthy(v);
        if (get("srgb_framebuffer" + I, v)) p.srgbFb = truthy(v);
        if (get("alias" + I, v)) p.alias = v;
        if (get("scale_type" + I, v)) p.scaleTypeX = p.scaleTypeY = scaleType(v);
        if (get("scale_type_x" + I, v)) p.scaleTypeX = scaleType(v);
        if (get("scale_type_y" + I, v)) p.scaleTypeY = scaleType(v);
        if (get("scale" + I, v)) p.scaleX = p.scaleY = (float)std::atof(v.c_str());
        if (get("scale_x" + I, v)) p.scaleX = (float)std::atof(v.c_str());
        if (get("scale_y" + I, v)) p.scaleY = (float)std::atof(v.c_str());
        out.passes.push_back(p);
    }
    std::string list;
    if (get("textures", list)) {
        std::stringstream ls(list);
        std::string name;
        while (std::getline(ls, name, ';')) {
            name = trim(name);
            if (name.empty()) continue;
            PresetDesc::Lut l;
            l.name = name;
            std::string p;
            if (get(name, p)) l.path = joinPath(dir, p);
            std::string lin;
            if (get(name + "_linear", lin)) l.linear = truthy(lin);
            out.luts.push_back(l);
        }
    }
    if (get("parameters", list)) {
        std::stringstream ls(list);
        std::string name;
        while (std::getline(ls, name, ';')) {
            name = trim(name);
            std::string v;
            if (!name.empty() && get(name, v)) out.params[name] = (float)std::atof(v.c_str());
        }
    }
    return true;
}

// ---- shader source conversion ------------------------------------------------------

static void collectParams(const std::string& src, std::map<std::string, float>& defs) {
    static const std::regex re(R"(#pragma\s+parameter\s+(\w+)\s+"[^"]*"\s+([-+0-9.eE]+))");
    for (auto it = std::sregex_iterator(src.begin(), src.end(), re); it != std::sregex_iterator(); ++it)
        if (!defs.count((*it)[1].str())) defs[(*it)[1].str()] = (float)std::atof((*it)[2].str().c_str());
}

static std::string dropLines(const std::string& src, const std::regex& re) {
    std::stringstream in(src), out;
    std::string line;
    while (std::getline(in, line))
        if (!std::regex_search(line, re)) out << line << "\n";
    return out.str();
}

static std::string resolveIncludes(const AssetReader& rd, const std::string& path, int depth, std::string& err) {
    std::string src;
    if (!rd(path, src)) { err = "can't read " + path; return ""; }
    if (depth > 4) return src;
    static const std::regex inc(R"re(^\s*#include\s+"([^"]+)")re");
    std::stringstream in(src), out;
    std::string line;
    std::smatch m;
    while (std::getline(in, line)) {
        if (std::regex_search(line, m, inc)) out << resolveIncludes(rd, joinPath(dirOf(path), m[1].str()), depth + 1, err) << "\n";
        else out << line << "\n";
    }
    return out.str();
}

// GLES: use high precision everywhere (Quest GPUs support it; HQx/xBR need it).
static std::string highp(std::string s) {
    s = std::regex_replace(s, std::regex(R"(\bmediump\b)"), "highp");
    s = std::regex_replace(s, std::regex(R"(\blowp\b)"), "highp");
    return s;
}

static bool convertGlsl(const std::string& src, std::string& vs, std::string& fs, bool paramUniforms) {
    std::string body = dropLines(src, std::regex(R"(^\s*#version)"));
    body = highp(body);
    std::string head = paramUniforms ? "#version 300 es\n#define PARAMETER_UNIFORM\n" : "#version 300 es\n";
    vs = head + "#define VERTEX\n" + body;
    fs = head + "#define FRAGMENT\nprecision highp float;\n" + body;
    return true;
}

// Vulkan-GLSL ("slang") -> GLSL ES 3.00.
static bool convertSlang(const std::string& src, PassMeta& pass, std::string& vs, std::string& fs, std::string& err) {
    std::string s = dropLines(src, std::regex(R"(^\s*#version)"));
    std::smatch m;
    if (std::regex_search(s, m, std::regex(R"(#pragma\s+name\s+(\w+))")) && pass.alias.empty()) pass.alias = m[1].str();
    if (std::regex_search(s, m, std::regex(R"(#pragma\s+format\s+(\w+))"))) {
        std::string f = m[1].str();
        if (f.find("SFLOAT") != std::string::npos) pass.floatFb = true;
        if (f.find("SRGB") != std::string::npos) pass.srgbFb = true;
    }
    s = dropLines(s, std::regex(R"(#pragma\s+(name|format))"));

    // Uniform blocks / push constants -> plain uniforms; "block." prefixes removed.
    static const std::regex block(R"(layout\s*\([^)]*\)\s*uniform\s+\w+\s*\{([^}]*)\}\s*(\w+)\s*;)");
    std::set<std::string> declared;
    std::string out;
    std::vector<std::string> instances;
    auto begin = s.cbegin();
    while (std::regex_search(begin, s.cend(), m, block)) {
        out.append(begin, m[0].first);
        std::stringstream members(m[1].str());
        std::string decl, uniforms;
        while (std::getline(members, decl, ';')) {
            // "type a, b, c" declares several members.
            std::smatch dm;
            if (std::regex_search(decl, dm, std::regex(R"(^\s*(\w+)\s+([\w\s,]+?)\s*$)"))) {
                std::stringstream names(dm[2].str());
                std::string name;
                while (std::getline(names, name, ',')) {
                    name = trim(name);
                    if (!name.empty() && declared.insert(name).second) uniforms += "uniform " + dm[1].str() + " " + name + ";\n";
                }
            }
        }
        out += uniforms;
        instances.push_back(m[2].str());
        begin = m[0].second;
    }
    out.append(begin, s.cend());
    for (auto& inst : instances) out = std::regex_replace(out, std::regex("\\b" + inst + "\\."), "");
    out = std::regex_replace(out, std::regex(R"(layout\s*\(\s*set\s*=\s*\d+\s*,\s*binding\s*=\s*\d+\s*\)\s*uniform)"), "uniform");
    out = highp(out);
    // Scalar swizzles (Vulkan GLSL allows "0.0.xxx"; GLSL ES doesn't).
    out = std::regex_replace(out, std::regex(R"((\b\d+\.\d*)\.(xx|yy|rr)\b)"), "vec2($1)");
    out = std::regex_replace(out, std::regex(R"((\b\d+\.\d*)\.(xxx|yyy|rrr)\b)"), "vec3($1)");
    out = std::regex_replace(out, std::regex(R"((\b\d+\.\d*)\.(xxxx|yyyy|rrrr)\b)"), "vec4($1)");

    size_t pv = out.find("#pragma stage vertex"), pf = out.find("#pragma stage fragment");
    if (pv == std::string::npos || pf == std::string::npos) { err = "slang pass without stages: " + pass.path; return false; }
    size_t first = std::min(pv, pf);
    std::string shared = out.substr(0, first);
    std::string vpart = pv < pf ? out.substr(pv, pf - pv) : out.substr(pv);
    std::string fpart = pf < pv ? out.substr(pf, pv - pf) : out.substr(pf);
    vpart = dropLines(vpart, std::regex(R"(#pragma\s+stage)"));
    fpart = dropLines(fpart, std::regex(R"(#pragma\s+stage)"));
    // GLSL ES 3.00 only allows layout(location) on vertex inputs and fragment outputs.
    vpart = std::regex_replace(vpart, std::regex(R"(layout\s*\(\s*location\s*=\s*\d+\s*\)\s*out\b)"), "out");
    fpart = std::regex_replace(fpart, std::regex(R"(layout\s*\(\s*location\s*=\s*\d+\s*\)\s*in\b)"), "in");
    const char* head = "#version 300 es\nprecision highp float;\nprecision highp int;\n";
    vs = std::string(head) + shared + vpart;
    fs = std::string(head) + shared + fpart;
    return true;
}

bool buildPassSources(const AssetReader& rd, PassMeta& pass, std::string& vs, std::string& fs,
                      std::map<std::string, float>& paramDefaults, std::string& err, bool paramUniforms) {
    std::string src = resolveIncludes(rd, pass.path, 0, err);
    if (src.empty()) return false;
    collectParams(src, paramDefaults);
    return pass.slang ? convertSlang(src, pass, vs, fs, err) : convertGlsl(src, vs, fs, paramUniforms);
}

#ifndef SHADER_PRESET_NO_GL  // (host tools only parse and convert)
// ---- GL runtime ----------------------------------------------------------------------

static GLuint compile(GLenum type, const std::string& src, const std::string& what, std::string& err) {
    GLuint s = glCreateShader(type);
    const char* p = src.c_str();
    glShaderSource(s, 1, &p, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[2048] = {};
        glGetShaderInfoLog(s, sizeof(log), nullptr, log);
        err = what + ": " + log;
        LOGE("shader %s failed: %s", what.c_str(), log);
        glDeleteShader(s);
        return 0;
    }
    return s;
}

bool ShaderPreset::load(const AssetReader& rd, const std::string& presetPath, std::string& err) {
    destroy();
    PresetDesc d;
    if (!parsePreset(rd, presetPath, d, err)) return false;
    std::map<std::string, float> defaults;
    const char* ext = (const char*)glGetString(GL_EXTENSIONS);
    halfFloat_ = ext && (std::strstr(ext, "GL_EXT_color_buffer_half_float") || std::strstr(ext, "GL_EXT_color_buffer_float"));
    for (auto& pm : d.passes) {
        Pass p;
        p.meta = pm;
        std::string vs, fs;
        if (!buildPassSources(rd, p.meta, vs, fs, defaults, err)) return false;
        GLuint v = compile(GL_VERTEX_SHADER, vs, p.meta.path + " (vertex)", err);
        GLuint f = v ? compile(GL_FRAGMENT_SHADER, fs, p.meta.path + " (fragment)", err) : 0;
        if (!v || !f) return false;
        p.prog = glCreateProgram();
        glAttachShader(p.prog, v);
        glAttachShader(p.prog, f);
        glLinkProgram(p.prog);
        glDeleteShader(v);
        glDeleteShader(f);
        GLint ok = 0;
        glGetProgramiv(p.prog, GL_LINK_STATUS, &ok);
        if (!ok) {
            char log[2048] = {};
            glGetProgramInfoLog(p.prog, sizeof(log), nullptr, log);
            err = p.meta.path + " (link): " + log;
            LOGE("%s", err.c_str());
            return false;
        }
        passes_.push_back(p);
    }
    params_ = defaults;
    for (auto& kv : d.params) params_[kv.first] = kv.second;

    for (auto& l : d.luts) {
        // LUT images ship pre-decoded next to the original: <name>.png.rgba = u32 w, u32 h, RGBA8.
        std::string raw;
        if (!rd(l.path + ".rgba", raw) || raw.size() < 8) { err = "missing lookup texture " + l.path; return false; }
        uint32_t w, h;
        std::memcpy(&w, raw.data(), 4);
        std::memcpy(&h, raw.data() + 4, 4);
        if (raw.size() < 8 + (size_t)w * h * 4) { err = "bad lookup texture " + l.path; return false; }
        Lut t;
        t.name = l.name;
        t.w = (int)w;
        t.h = (int)h;
        t.linear = l.linear;
        glGenTextures(1, &t.tex);
        glBindTexture(GL_TEXTURE_2D, t.tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, (GLsizei)w, (GLsizei)h, 0, GL_RGBA, GL_UNSIGNED_BYTE, raw.data() + 8);
        GLint f = l.linear ? GL_LINEAR : GL_NEAREST;
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, f);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, f);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        luts_.push_back(t);
    }

    // Full-screen quad: position (x, y, 0, 1), texcoord (x, y, 0, 0), colour (1,1,1,1).
    const float quad[] = {0, 0, 0, 1, 0, 0, 0, 0, 1, 1, 1, 1,
                          1, 0, 0, 1, 1, 0, 0, 0, 1, 1, 1, 1,
                          0, 1, 0, 1, 0, 1, 0, 0, 1, 1, 1, 1,
                          1, 1, 0, 1, 1, 1, 0, 0, 1, 1, 1, 1};
    glGenVertexArrays(1, &vao_);
    glGenBuffers(1, &vbo_);
    glBindVertexArray(vao_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
    glBindVertexArray(0);
    LOGI("loaded shader preset %s (%zu passes)", presetPath.c_str(), passes_.size());
    return true;
}

void ShaderPreset::destroy() {
    for (auto& p : passes_) {
        if (p.prog) glDeleteProgram(p.prog);
        if (p.tex) glDeleteTextures(1, &p.tex);
        if (p.fbo) glDeleteFramebuffers(1, &p.fbo);
    }
    for (auto& l : luts_) glDeleteTextures(1, &l.tex);
    if (vao_) glDeleteVertexArrays(1, &vao_);
    if (vbo_) glDeleteBuffers(1, &vbo_);
    passes_.clear();
    luts_.clear();
    vao_ = vbo_ = 0;
}

GLuint ShaderPreset::run(GLuint src, int w, int h, int& outW, int& outH) {
    if (passes_.empty()) return 0;
    const int maxDim = 2048;
    // "viewport" sized passes render at 4x the console picture (the app scales the result).
    int vpW = std::min(w * 4, maxDim), vpH = std::min(h * 4, maxDim);
    static const float mvp[16] = {2, 0, 0, 0, 0, 2, 0, 0, 0, 0, 1, 0, -1, -1, 0, 1};

    GLuint inTex = src;
    int inW = w, inH = h;
    for (size_t i = 0; i < passes_.size(); ++i) {
        Pass& p = passes_[i];
        bool last = i + 1 == passes_.size();
        auto dim = [&](int type, float scale, int in, int vp) {
            if (type < 0) type = last ? 2 : 0;
            return type == 1 ? scale : type == 2 ? vp * scale : in * scale;
        };
        float fw = dim(p.meta.scaleTypeX, p.meta.scaleX, inW, vpW);
        float fh = dim(p.meta.scaleTypeY, p.meta.scaleY, inH, vpH);
        float shrink = std::min(1.0f, (float)maxDim / std::max(fw, fh));  // keep the aspect when capping
        int ow = std::max(1, (int)std::lround(fw * shrink));
        int oh = std::max(1, (int)std::lround(fh * shrink));
        GLenum fmt = p.meta.srgbFb ? GL_SRGB8_ALPHA8 : (p.meta.floatFb && halfFloat_) ? GL_RGBA16F : GL_RGBA8;
        if (!p.tex || p.w != ow || p.h != oh || p.fmt != fmt) {
            if (p.tex) { glDeleteTextures(1, &p.tex); glDeleteFramebuffers(1, &p.fbo); }
            glGenTextures(1, &p.tex);
            glBindTexture(GL_TEXTURE_2D, p.tex);
            p.levels = 1;
            if (last) for (int m = std::max(ow, oh); m > 1; m >>= 1) ++p.levels;
            glTexStorage2D(GL_TEXTURE_2D, p.levels, fmt, ow, oh);
            glGenFramebuffers(1, &p.fbo);
            glBindFramebuffer(GL_FRAMEBUFFER, p.fbo);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, p.tex, 0);
            p.w = ow;
            p.h = oh;
            p.fmt = fmt;
        }
        glBindFramebuffer(GL_FRAMEBUFFER, p.fbo);
        glViewport(0, 0, ow, oh);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_BLEND);
        glDisable(GL_CULL_FACE);
        glDisable(GL_SCISSOR_TEST);
        glUseProgram(p.prog);

        // Inputs available to this pass.
        struct Tex { GLuint tex; int w, h; bool linear; };
        std::map<std::string, Tex> samplers;
        std::map<std::string, std::pair<int, int>> sizes;  // name -> (w,h) for *Size uniforms
        Tex source{inTex, inW, inH, p.meta.linear};
        Tex orig{src, w, h, false};
        samplers["Texture"] = samplers["Source"] = source;
        samplers["OrigTexture"] = samplers["Original"] = orig;
        samplers["decal"] = source;
        samplers["PassPrev" + std::to_string(i + 1) + "Texture"] = orig;  // PassPrev1 = previous pass
        for (size_t k = 0; k < i; ++k) {
            Tex t{passes_[k].tex, passes_[k].w, passes_[k].h, false};
            samplers["Pass" + std::to_string(k + 1) + "Texture"] = t;
            samplers["PassOutput" + std::to_string(k)] = t;
            samplers["PassPrev" + std::to_string(i - k) + "Texture"] = t;
            if (!passes_[k].meta.alias.empty()) {
                samplers[passes_[k].meta.alias] = t;
                samplers[passes_[k].meta.alias + "Texture"] = t;
            }
        }
        for (auto& l : luts_) samplers[l.name] = {l.tex, l.w, l.h, l.linear};

        GLint count = 0;
        glGetProgramiv(p.prog, GL_ACTIVE_UNIFORMS, &count);
        int unit = 0;
        for (GLint u = 0; u < count; ++u) {
            char nameBuf[128];
            GLint size;
            GLenum type;
            glGetActiveUniform(p.prog, (GLuint)u, sizeof(nameBuf), nullptr, &size, &type, nameBuf);
            std::string name = nameBuf;
            GLint loc = glGetUniformLocation(p.prog, nameBuf);
            if (loc < 0) continue;
            auto vec = [&](float x, float y) {
                if (type == GL_FLOAT_VEC4) glUniform4f(loc, x, y, 1.0f / x, 1.0f / y);
                else if (type == GL_FLOAT_VEC2) glUniform2f(loc, x, y);
            };
            if (type == GL_SAMPLER_2D) {
                auto it = samplers.find(name);
                Tex t = it != samplers.end() ? it->second : source;
                glActiveTexture(GL_TEXTURE0 + unit);
                glBindTexture(GL_TEXTURE_2D, t.tex);
                GLint f = t.linear ? GL_LINEAR : GL_NEAREST;
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, f);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, f);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                glUniform1i(loc, unit++);
            } else if (name == "MVPMatrix" || name == "MVP") {
                glUniformMatrix4fv(loc, 1, GL_FALSE, mvp);
            } else if (name == "FrameCount") {
                if (type == GL_UNSIGNED_INT) glUniform1ui(loc, frame_);
                else glUniform1i(loc, (GLint)frame_);
            } else if (name == "FrameDirection") {
                glUniform1i(loc, 1);
            } else if (name == "OutputSize" || name == "FinalViewportSize") {
                vec((float)ow, (float)oh);
            } else if (name == "TextureSize" || name == "InputSize" || name == "SourceSize") {
                vec((float)inW, (float)inH);
            } else if (name == "OrigTextureSize" || name == "OrigInputSize" || name == "OriginalSize") {
                vec((float)w, (float)h);
            } else if (type == GL_FLOAT && params_.count(name)) {
                glUniform1f(loc, params_[name]);
            } else {
                // <name>Size / <name>TextureSize / <name>InputSize / PassOutputSizeN for passes, aliases and LUTs.
                std::string base = name;
                for (const char* suf : {"TextureSize", "InputSize", "Size"}) {
                    size_t n = std::strlen(suf);
                    if (base.size() > n && base.compare(base.size() - n, n, suf) == 0) {
                        base = base.substr(0, base.size() - n);
                        break;
                    }
                }
                if (base.rfind("PassOutput", 0) == 0) base = "PassOutput" + base.substr(10);
                auto it = samplers.find(base);
                if (it == samplers.end()) it = samplers.find(base + "Texture");
                if (it != samplers.end()) vec((float)it->second.w, (float)it->second.h);
            }
        }

        glBindVertexArray(vao_);
        glBindBuffer(GL_ARRAY_BUFFER, vbo_);
        const GLsizei stride = 12 * sizeof(float);
        auto attr = [&](const char* n, int offsetFloats) {
            GLint a = glGetAttribLocation(p.prog, n);
            if (a < 0) return;
            glEnableVertexAttribArray((GLuint)a);
            glVertexAttribPointer((GLuint)a, 4, GL_FLOAT, GL_FALSE, stride, (void*)(offsetFloats * sizeof(float)));
        };
        attr("VertexCoord", 0);
        attr("Position", 0);
        attr("TexCoord", 4);
        attr("COLOR", 8);
        attr("Color", 8);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        glBindVertexArray(0);

        inTex = p.tex;
        inW = ow;
        inH = oh;
    }
    glActiveTexture(GL_TEXTURE0);
    Pass& lastPass = passes_.back();
    glBindTexture(GL_TEXTURE_2D, lastPass.tex);
    if (lastPass.levels > 1) glGenerateMipmap(GL_TEXTURE_2D);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    ++frame_;
    outW = lastPass.w;
    outH = lastPass.h;
    return lastPass.tex;
}
#endif  // SHADER_PRESET_NO_GL
