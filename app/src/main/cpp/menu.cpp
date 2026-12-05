#include "menu.h"
#include <cmath>

static constexpr int kMaxRows = 22;
static constexpr float kPixelSize = 0.00095f;  // meters per texel

void Menu::init() {
    texH_ = kHeaderH + kMaxRows * kRowH + 48;
    canvas_ = Canvas(kWidth, texH_);
    tex_ = makeTexture(kWidth, texH_, true, true);
}

void Menu::place(const Vec3& headPos, const Vec3& headForward) {
    Vec3 f = normalize(Vec3(headForward.x, 0, headForward.z));
    if (length(f) < 0.1f) f = Vec3(0, 0, -1);
    float hw = kWidth * kPixelSize / 2, hh = texH_ * kPixelSize / 2;
    Vec3 c = headPos + f * 0.85f;
    c.y = headPos.y - 0.12f;
    rect.center = c;
    rect.normal = -f;
    rect.up = Vec3(0, 1, 0);
    rect.right = normalize(cross(rect.up, rect.normal));
    rect.hw = hw;
    rect.hh = hh;
    MeshBuilder b;
    b.quad(rect.center, rect.right * hw, rect.up * hh, {1, 1, 1}, 1);
    quad.upload(b.v, b.idx);
}

int Menu::pick(const Vec3& o, const Vec3& d, int& side, float& tHit) const {
    float t, u, v;
    if (!open || !rect.hit(o, d, t, u, v)) return -1;
    tHit = t;
    float py = (1 - v) * 0.5f * texH_;  // texel row from top
    float px = (u + 1) * 0.5f * kWidth;
    int row = (int)std::floor((py - kHeaderH) / kRowH);
    if (py < kHeaderH || row < 0 || row >= (int)items.size()) return -1;
    side = px < kWidth * 0.62f ? -1 : 1;
    return row;
}

void Menu::activate(int row, int side) {
    if (row < 0 || row >= (int)items.size()) return;
    auto& it = items[row];
    if (it.change) it.change(it.value ? side : 0);
    dirty_ = true;
}

void Menu::redraw() {
    std::vector<std::string> vals;
    for (auto& it : items) vals.push_back(it.value ? it.value() : std::string());
    if (!dirty_ && vals == lastValues_ && hovered == lastHovered_) return;
    dirty_ = false;
    lastValues_ = vals;
    lastHovered_ = hovered;

    Canvas& c = canvas_;
    c.clear(0x161a26);
    c.fillRect(0, 0, kWidth, kHeaderH, 0x24304a);
    c.text(20, 18, "EMUGUN VR", 3, 0xffc857, true);
    c.text(kWidth - 8 * 2 * 13 - 16, 26, "MENU = close", 2, 0x9fb3d9);
    for (size_t i = 0; i < items.size() && (int)i < kMaxRows; ++i) {
        int y = kHeaderH + (int)i * kRowH;
        bool hov = (int)i == hovered;
        c.fillRect(8, y + 3, kWidth - 16, kRowH - 6, hov ? 0x34476e : (i % 2 ? 0x1c2233 : 0x1f2638));
        c.text(20, y + 14, items[i].label, 2, hov ? 0xffffff : 0xd5dcef);
        if (items[i].value) {
            std::string v = "< " + vals[i] + " >";
            c.text(kWidth - 20 - Canvas::textWidth(v, 2), y + 14, v, 2, 0xffc857);
        }
    }
    int fy = kHeaderH + (int)std::min<size_t>(items.size(), kMaxRows) * kRowH + 10;
    if (!footer.empty()) c.text(20, fy, footer, 2, 0x8fa0c0);
    uploadTextureRGBA(tex_, kWidth, texH_, c.px.data());
}
