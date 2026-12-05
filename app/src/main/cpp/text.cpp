#include "text.h"
#include "font8x8_basic.h"

void Canvas::clear(uint32_t hexRGB) {
    uint32_t c = rgba(hexRGB);
    for (auto& p : px) p = c;
}

void Canvas::fillRect(int x, int y, int rw, int rh, uint32_t hexRGB) {
    uint32_t c = rgba(hexRGB);
    for (int j = y < 0 ? 0 : y; j < y + rh && j < h; ++j)
        for (int i = x < 0 ? 0 : x; i < x + rw && i < w; ++i) px[(size_t)j * w + i] = c;
}

void Canvas::frameRect(int x, int y, int rw, int rh, int t, uint32_t hexRGB) {
    fillRect(x, y, rw, t, hexRGB);
    fillRect(x, y + rh - t, rw, t, hexRGB);
    fillRect(x, y, t, rh, hexRGB);
    fillRect(x + rw - t, y, t, rh, hexRGB);
}

int Canvas::text(int x, int y, const std::string& s, int scale, uint32_t hexRGB, bool shadow) {
    if (shadow) text(x + scale, y + scale, s, scale, 0x000000, false);
    uint32_t c = rgba(hexRGB);
    for (unsigned char ch : s) {
        if (ch >= 128) ch = '?';
        const unsigned char* g = font8x8_basic[ch];
        for (int row = 0; row < 8; ++row)
            for (int col = 0; col < 8; ++col) {
                if (!(g[row] >> col & 1)) continue;
                for (int sy = 0; sy < scale; ++sy)
                    for (int sx = 0; sx < scale; ++sx) {
                        int X = x + col * scale + sx, Y = y + row * scale + sy;
                        if (X >= 0 && Y >= 0 && X < w && Y < h) px[(size_t)Y * w + X] = c;
                    }
            }
        x += 8 * scale;
    }
    return x;
}

std::vector<std::string> Canvas::wrap(const std::string& s, int maxChars, int maxLines) {
    std::vector<std::string> lines;
    std::string cur, word;
    auto flushWord = [&]() {
        while ((int)word.size() > maxChars) {
            if (!cur.empty()) { lines.push_back(cur); cur.clear(); }
            lines.push_back(word.substr(0, maxChars));
            word = word.substr(maxChars);
        }
        if (word.empty()) return;
        if (cur.empty()) cur = word;
        else if ((int)(cur.size() + 1 + word.size()) <= maxChars) cur += " " + word;
        else { lines.push_back(cur); cur = word; }
        word.clear();
    };
    for (char c : s) {
        if (c == ' ') flushWord();
        else word += c;
    }
    flushWord();
    if (!cur.empty()) lines.push_back(cur);
    if ((int)lines.size() > maxLines) {
        lines.resize(maxLines);
        std::string& last = lines.back();
        if ((int)last.size() > maxChars - 2) last = last.substr(0, maxChars - 2);
        last += "..";
    }
    return lines;
}
