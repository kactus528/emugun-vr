#include "panel.h"
#include <algorithm>
#include <cmath>

static constexpr float kPixelSize = 0.00085f;  // meters per texel

void Panel::init(int rowsPerPage, bool withTabs) {
    rows_ = rowsPerPage;
    withTabs_ = withTabs;
    texH_ = headerH() + rows_ * kRowH + kFooterH;
    canvas_ = Canvas(kWidth, texH_);
    tex_ = makeTexture(kWidth, texH_, true, true);
}

void Panel::setItems(std::vector<PanelItem> items) {
    items_ = std::move(items);
    page_ = 0;
    hovered = -1;
    dirty_ = true;
}

int Panel::perPage() const { return paged() ? rows_ - 1 : rows_; }
int Panel::pageCount() const { return std::max(1, ((int)items_.size() + perPage() - 1) / perPage()); }
int Panel::visibleRows() const {
    int n = std::min(perPage(), (int)items_.size() - page_ * perPage());
    return paged() ? n + 1 : n;  // + navigation row
}

void Panel::placeInFront(const Vec3& headPos, const Vec3& headForward, float dist, float side) {
    Vec3 f = normalize(Vec3(headForward.x, 0, headForward.z));
    if (length(f) < 0.1f) f = Vec3(0, 0, -1);
    Vec3 r = cross(f, Vec3(0, 1, 0));
    Vec3 c = headPos + f * dist + r * side;
    c.y = headPos.y - 0.1f;
    // Face the head.
    rect = Rect3::facing(c, headPos - c, kWidth * kPixelSize / 2, texH_ * kPixelSize / 2);
    MeshBuilder b;
    b.quad(rect.center, rect.right * rect.hw, rect.up * rect.hh, {1, 1, 1}, 1);
    quad.upload(b.v, b.idx);
}

int Panel::pick(const Vec3& o, const Vec3& d, int& side, float& tHit) const {
    float t, u, v;
    if (!open || !rect.hit(o, d, t, u, v)) return -1;
    tHit = t;
    float py = (1 - v) * 0.5f * texH_;
    float px = (u + 1) * 0.5f * kWidth;
    if (withTabs_ && !tabs.empty() && py >= kHeaderH && py < headerH()) {
        int t = (int)(px / (kWidth / (float)tabs.size()));
        return kTabPick - std::clamp(t, 0, (int)tabs.size() - 1);
    }
    int row = (int)std::floor((py - headerH()) / kRowH);
    if (py < headerH() || row < 0 || row >= visibleRows()) return -1;
    bool nav = paged() && row == visibleRows() - 1;
    if (nav) {
        side = px < kWidth * 0.5f ? -1 : 1;
    } else if (row < (int)valStart_.size() && valEnd_[row] > 0) {
        // The "<" arrow (and anything left of the value's middle) steps back; the rest of the
        // row, including ">" and the label, steps forward.
        int mid = (valStart_[row] + valEnd_[row]) / 2;
        side = (px >= valStart_[row] - 30 && px < mid) ? -1 : 1;
    } else {
        side = 1;
    }
    return row;
}

void Panel::activate(int row, int side) {
    if (row <= kTabPick) {
        int t = kTabPick - row;
        dirty_ = true;
        if (onTab) onTab(t);
        return;
    }
    if (row < 0 || row >= visibleRows()) return;
    if (paged() && row == visibleRows() - 1) {
        page_ = (page_ + side + pageCount()) % pageCount();
        hovered = -1;
        dirty_ = true;
        return;
    }
    int idx = page_ * perPage() + row;
    if (idx >= (int)items_.size()) return;
    auto change = items_[idx].change;  // copy: the callback may replace the item list
    bool hasValue = (bool)items_[idx].value;
    dirty_ = true;
    if (change) change(hasValue ? side : 0);
}

static std::string fit(const std::string& s, int maxChars, bool keepEnd) {
    if ((int)s.size() <= maxChars) return s;
    if (maxChars < 4) return s.substr(0, std::max(0, maxChars));
    return keepEnd ? ".." + s.substr(s.size() - (maxChars - 2)) : s.substr(0, maxChars - 2) + "..";
}

void Panel::redraw() {
    std::vector<std::string> vals;
    for (auto& it : items_) vals.push_back(it.value ? it.value() : std::string());
    vals.push_back(std::to_string(page_));
    std::string tabKey = std::to_string(activeTab) + ":" + std::to_string(hoveredTab);
    for (auto& t : tabs) tabKey += "|" + t;
    if (!dirty_ && vals == lastValues_ && hovered == lastHovered_ && hoveredSide == lastHoveredSide_ &&
        tabKey == lastTabs_)
        return;
    lastHoveredSide_ = hoveredSide;
    lastTabs_ = tabKey;
    dirty_ = false;
    lastValues_ = vals;
    lastHovered_ = hovered;

    Canvas& c = canvas_;
    c.clear(0x10131c);
    c.frameRect(0, 0, kWidth, texH_, 2, 0x2b3650);
    c.fillRect(0, 0, kWidth, kHeaderH, 0x1d2639);
    c.text(20, 20, fit(title, (kWidth - 40) / 24, true), 3, 0xffc857, true);

    if (withTabs_ && !tabs.empty()) {
        int tw = kWidth / (int)tabs.size();
        for (size_t i = 0; i < tabs.size(); ++i) {
            int x = (int)i * tw;
            bool act = (int)i == activeTab, hov = (int)i == hoveredTab;
            c.fillRect(x + 3, kHeaderH + 4, tw - 6, kTabH - 8, act ? 0x3a5a8c : hov ? 0x2a3a5c : 0x1a2030);
            if (act) c.fillRect(x + 3, kHeaderH + kTabH - 7, tw - 6, 3, 0xffc857);
            std::string t = fit(tabs[i], (tw - 12) / 16, false);
            c.text(x + (tw - Canvas::textWidth(t, 2)) / 2, kHeaderH + 15, t, 2, act ? 0xffffff : 0xaab4cc);
        }
    }
    int start = page_ * perPage();
    int n = visibleRows();
    valStart_.assign(n, 0);
    valEnd_.assign(n, 0);
    for (int i = 0; i < n; ++i) {
        int y = headerH() + i * kRowH;
        bool hov = i == hovered;
        bool nav = paged() && i == n - 1;
        c.fillRect(8, y + 3, kWidth - 16, kRowH - 6, hov ? 0x34476e : (i % 2 ? 0x171c29 : 0x1a2030));
        if (nav) {
            std::string p = "<  page " + std::to_string(page_ + 1) + " / " + std::to_string(pageCount()) + "  >";
            c.text((kWidth - Canvas::textWidth(p, 2)) / 2, y + 14, p, 2, 0xffc857);
            continue;
        }
        const PanelItem& it = items_[start + i];
        std::string v = it.value ? "< " + vals[start + i] + " >" : "";
        int valChars = (int)v.size();
        int maxLabel = (kWidth - 48) / 16 - valChars - (valChars ? 1 : 0);
        bool isPath = !it.label.empty() && (it.label.find('/') != std::string::npos);
        c.text(20, y + 14, fit(it.label, maxLabel, isPath), 2, hov ? 0xffffff : 0xd5dcef);
        if (!v.empty()) {
            int x0 = kWidth - 20 - Canvas::textWidth(v, 2), x1 = kWidth - 20;
            valStart_[i] = x0;
            valEnd_[i] = x1;
            c.text(x0, y + 14, v, 2, 0xffc857);
            if (hov) {  // the arrow that the trigger will use lights up
                int aw = Canvas::textWidth("<", 2);
                if (hoveredSide < 0) c.text(x0, y + 14, "<", 2, 0xffffff);
                else c.text(x1 - aw, y + 14, ">", 2, 0xffffff);
            }
        }
    }
    if (!footer.empty())
        c.text(20, headerH() + rows_ * kRowH + 12, fit(footer, (kWidth - 40) / 16, false), 2, 0x8fa0c0);
    uploadTextureRGBA(tex_, kWidth, texH_, c.px.data());
}

// ---- Keypad -------------------------------------------------------------------

static const char* kKeys[14] = {"1", "2", "3", "DEL", "4", "5", "6", ".", "7", "8", "9", "0", "Cancel", "Join"};
static constexpr int kTop = 110, kBtnH = 76;

static void keyRect(int i, int& x, int& y, int& w, int& h) {
    h = kBtnH - 10;
    if (i < 12) {
        int col = i % 4, row = i / 4;
        w = (Keypad::kW - 20) / 4 - 10;
        x = 15 + col * ((Keypad::kW - 20) / 4);
        y = kTop + row * kBtnH;
    } else {
        w = (Keypad::kW - 20) / 2 - 10;
        x = 15 + (i - 12) * ((Keypad::kW - 20) / 2);
        y = kTop + 3 * kBtnH;
    }
}

void Keypad::init() {
    canvas_ = Canvas(kW, kH);
    tex_ = makeTexture(kW, kH, true, true);
}

void Keypad::placeInFront(const Vec3& headPos, const Vec3& headForward, float dist) {
    Vec3 f = normalize(Vec3(headForward.x, 0, headForward.z));
    if (length(f) < 0.1f) f = Vec3(0, 0, -1);
    Vec3 c = headPos + f * dist;
    c.y = headPos.y - 0.12f;
    rect = Rect3::facing(c, headPos - c, kW * 0.00085f / 2, kH * 0.00085f / 2);
    MeshBuilder b;
    b.quad(rect.center, rect.right * rect.hw, rect.up * rect.hh, {1, 1, 1}, 1);
    quad.upload(b.v, b.idx);
    dirty_ = true;
}

int Keypad::pick(const Vec3& o, const Vec3& d, float& tHit) const {
    float t, u, v;
    if (!open || !rect.hit(o, d, t, u, v)) return -1;
    tHit = t;
    int px = (int)((u + 1) * 0.5f * kW), py = (int)((1 - v) * 0.5f * kH);
    for (int i = 0; i < 14; ++i) {
        int x, y, w, h;
        keyRect(i, x, y, w, h);
        if (px >= x && px < x + w && py >= y && py < y + h) return i;
    }
    return -2;  // on the pad, not on a key
}

void Keypad::press(int i) {
    if (i < 0 || i >= 14) return;
    std::string k = kKeys[i];
    if (k == "DEL") { if (!text.empty()) text.pop_back(); }
    else if (k == "Cancel") open = false;
    else if (k == "Join") { if (onJoin) onJoin(text); }
    else if (text.size() < 15) text += k;
    dirty_ = true;
}

void Keypad::redraw() {
    if (!dirty_ && text == lastText_ && hovered == lastHovered_) return;
    dirty_ = false;
    lastText_ = text;
    lastHovered_ = hovered;
    Canvas& c = canvas_;
    c.clear(0x10131c);
    c.frameRect(0, 0, kW, kH, 2, 0x2b3650);
    c.text(16, 12, "JOIN: HOST'S ADDRESS", 2, 0xffc857);
    c.fillRect(15, 44, kW - 30, 52, 0x05070c);
    c.frameRect(15, 44, kW - 30, 52, 2, 0x34476e);
    std::string t = text.empty() ? "e.g. 192.168.1.20" : text;
    c.text(28, 56, t, 3, text.empty() ? 0x55607a : 0xffffff);
    for (int i = 0; i < 14; ++i) {
        int x, y, w, h;
        keyRect(i, x, y, w, h);
        bool join = i == 13;
        c.fillRect(x, y, w, h, i == hovered ? 0x34476e : (join ? 0x2e5a3a : 0x1d2639));
        int sc = std::string(kKeys[i]).size() > 3 ? 2 : 3;
        c.text(x + (w - Canvas::textWidth(kKeys[i], sc)) / 2, y + (h - 8 * sc) / 2, kKeys[i], sc, 0xffffff);
    }
    uploadTextureRGBA(tex_, kW, kH, c.px.data());
}
