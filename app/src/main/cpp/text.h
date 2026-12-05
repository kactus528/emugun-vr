// CPU-side RGBA canvas with an 8x8 bitmap font, uploaded to GL textures.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

struct Canvas {
    int w = 0, h = 0;
    std::vector<uint32_t> px;  // RGBA8 little-endian (R in low byte)
    Canvas() = default;
    Canvas(int w_, int h_) : w(w_), h(h_), px((size_t)w_ * h_, 0xFF000000u) {}
    static uint32_t rgba(uint32_t hexRGB, uint8_t a = 255) {
        return (uint32_t)a << 24 | (hexRGB & 0xFF) << 16 | (hexRGB & 0xFF00) | (hexRGB >> 16 & 0xFF);
    }
    void clear(uint32_t hexRGB);
    void fillRect(int x, int y, int rw, int rh, uint32_t hexRGB);
    void frameRect(int x, int y, int rw, int rh, int t, uint32_t hexRGB);
    // Draws text at integer scale; returns x after the last glyph.
    int text(int x, int y, const std::string& s, int scale, uint32_t hexRGB, bool shadow = false);
    static int textWidth(const std::string& s, int scale) { return (int)s.size() * 8 * scale; }
    // Word-wraps into lines of at most maxChars characters.
    static std::vector<std::string> wrap(const std::string& s, int maxChars, int maxLines);
};
