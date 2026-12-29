// World-locked list panel (settings, game library, folder browser). It appears where
// it's opened and stays put: it never follows or turns with your head.
#pragma once
#include "gfx.h"
#include "scene.h"
#include "text.h"
#include <functional>
#include <string>
#include <vector>

struct PanelItem {
    std::string label;
    std::function<std::string()> value;  // empty = plain action row
    std::function<void(int dir)> change; // dir: -1 left half, +1 right half, 0 action
};

class Panel {
public:
    static constexpr int kWidth = 720, kRowH = 44, kHeaderH = 64, kFooterH = 40, kTabH = 46;

    std::string title = "EMUGUN VR";
    std::string footer;
    bool open = false;
    int hovered = -1;  // visible row
    int hoveredSide = 0;  // -1 / +1: which arrow of the hovered row's value is pointed at
    // Optional tab strip under the title (e.g. one tab per system).
    std::vector<std::string> tabs;
    int activeTab = 0, hoveredTab = -1;
    std::function<void(int)> onTab;
    static constexpr int kTabPick = -100;  // pick() returns kTabPick - tab for a tab
    Rect3 rect;        // stage space
    Mesh quad;

    void init(int rowsPerPage, bool withTabs = false);
    void setItems(std::vector<PanelItem> items);
    // Places the panel at `dist` meters in front of the head, shifted sideways by `side` meters.
    void placeInFront(const Vec3& headPos, const Vec3& headForward, float dist, float side = 0);
    int pick(const Vec3& o, const Vec3& d, int& sideOut, float& tHit) const;
    void activate(int row, int side);
    void redraw();
    void markDirty() { dirty_ = true; }
    GLuint texture() const { return tex_; }

private:
    int headerH() const { return kHeaderH + (withTabs_ ? kTabH : 0); }
    bool withTabs_ = false;
    std::string lastTabs_;
    int perPage() const;
    int pageCount() const;
    int visibleRows() const;
    bool paged() const { return (int)items_.size() > rows_; }

    std::vector<PanelItem> items_;
    int rows_ = 16, page_ = 0, texH_ = 0;
    GLuint tex_ = 0;
    Canvas canvas_;
    bool dirty_ = true;
    std::vector<std::string> lastValues_;
    int lastHovered_ = -2, lastHoveredSide_ = 0;
    std::vector<int> valStart_, valEnd_;  // per visible row: x range of "< value >" (0,0 = none)
};

// Number pad for typing an IP address.
class Keypad {
public:
    static constexpr int kW = 480, kH = 440;
    std::string text;
    bool open = false;
    int hovered = -1;
    Rect3 rect;
    Mesh quad;
    std::function<void(const std::string&)> onJoin;

    void init();
    void placeInFront(const Vec3& headPos, const Vec3& headForward, float dist);
    int pick(const Vec3& o, const Vec3& d, float& tHit) const;  // button index or -1
    void press(int button);
    void redraw();
    GLuint texture() const { return tex_; }

private:
    GLuint tex_ = 0;
    Canvas canvas_;
    std::string lastText_;
    int lastHovered_ = -2;
    bool dirty_ = true;
};
