// World-locked settings panel. It appears in front of you when opened and stays put
// (it never follows or rotates with your head).
#pragma once
#include "gfx.h"
#include "room.h"
#include "text.h"
#include <functional>
#include <string>
#include <vector>

struct MenuItem {
    std::string label;
    std::function<std::string()> value;      // empty function = plain action row
    std::function<void(int dir)> change;     // dir: -1 left half, +1 right half, 0 action
};

class Menu {
public:
    static constexpr int kWidth = 640, kRowH = 44, kHeaderH = 64;

    std::vector<MenuItem> items;
    bool open = false;
    Rect3 rect;  // stage space
    int hovered = -1;
    std::string footer;

    void init();
    void place(const Vec3& headPos, const Vec3& headForward);
    // Ray in stage space. Returns row index or -1; side gets -1/+1.
    int pick(const Vec3& o, const Vec3& d, int& side, float& tHit) const;
    void activate(int row, int side);
    void redraw();          // re-render the texture if anything changed
    void markDirty() { dirty_ = true; }
    GLuint texture() const { return tex_; }
    Mesh quad;

private:
    GLuint tex_ = 0;
    Canvas canvas_;
    bool dirty_ = true;
    int texH_ = 0;
    std::vector<std::string> lastValues_;
    int lastHovered_ = -2;
};
