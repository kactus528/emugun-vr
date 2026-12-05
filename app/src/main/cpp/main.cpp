// EmuGun VR - play light gun games from emulated consoles in a VR retro room.
#include "gfx.h"
#include "library.h"
#include "log.h"
#include "menu.h"
#include "retro_host.h"
#include "room.h"
#include "settings.h"
#include "text.h"
#include "xr_app.h"

#include <android/native_activity.h>
#include <android_native_app_glue.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <sys/stat.h>

namespace {

constexpr int kEmuTexW = 1024, kEmuTexH = 512;
constexpr int kIdleW = 512, kIdleH = 384;
constexpr int kMarqW = 512, kMarqH = 96;
constexpr float kPi = 3.14159265f;

// Builds a model matrix from an orthonormal basis.
Mat4 basisMat(const Vec3& c, const Vec3& r, const Vec3& u, const Vec3& n, float sx, float sy, float sz) {
    Mat4 m = Mat4::identity();
    m.m[0] = r.x * sx; m.m[1] = r.y * sx; m.m[2] = r.z * sx;
    m.m[4] = u.x * sy; m.m[5] = u.y * sy; m.m[6] = u.z * sy;
    m.m[8] = n.x * sz; m.m[9] = n.y * sz; m.m[10] = n.z * sz;
    m.m[12] = c.x; m.m[13] = c.y; m.m[14] = c.z;
    return m;
}

uint32_t hashColor(const std::string& s) {
    uint32_t h = 2166136261u;
    for (char c : s) h = (h ^ (uint8_t)c) * 16777619u;
    static const uint32_t palette[] = {0x7a2e3b, 0x2e4f7a, 0x2e7a52, 0x6a2e7a, 0x7a5a2e,
                                       0x2e6e7a, 0x7a3e2e, 0x3d3d7a, 0x5a7a2e, 0x7a2e66};
    return palette[h % (sizeof(palette) / sizeof(palette[0]))];
}

struct HandState {
    bool trig = false, grip = false, primary = false, secondary = false, menu = false, stickFlick = false;
    bool trigEdge = false, gripEdge = false;
    // per-frame results
    bool gunOnScreen = false;
    Vec3 hitRoom;              // screen hit point
    float rayLen = 3.0f;       // for the laser / pointer
    bool pointing = false;     // pointing at menu/shelf UI
    Pose aimStage;             // adjusted aim pose
};

struct App {
    android_app* android = nullptr;
    XrApp xr;
    RetroHost emu;
    Room room;
    Menu menu;
    Settings settings;
    Shader shader;
    bool resumed = false;

    std::string baseDir, gamesDir, biosDir, savesDir, settingsPath, libDir;
    std::vector<GameEntry> games;
    int page = 0;

    Pose roomToStage;  // where the room sits in the play space
    bool roomPlaced = false;
    float standingHeight = 1.6f;
    bool appliedRefresh = false;

    GLuint emuTex = 0, idleTex = 0, atlasTex = 0, marqTex = 0, prevTex = 0, nextTex = 0;
    uint64_t emuSeq = 0;
    int emuW = 0, emuH = 0;
    bool haveFrame = false;
    std::string idleKey, marqKey;

    HandState hands[2];
    int hoverCase = -1;     // index into room.cases
    int hoverButton = 0;    // -1 prev, +1 next
    XrTime lastTime = 0;

    // ---------------------------------------------------------------------
    void initPaths() {
        baseDir = android->activity->externalDataPath ? android->activity->externalDataPath : "/sdcard/EmuGunVR";
        gamesDir = baseDir + "/games";
        biosDir = baseDir + "/bios";
        savesDir = baseDir + "/saves";
        settingsPath = baseDir + "/settings.cfg";
        for (auto& d : {baseDir, gamesDir, biosDir, savesDir}) mkdir(d.c_str(), 0775);
        // Drop a hint file so the folders are obvious in SideQuest's file browser.
        std::string readme = gamesDir + "/PUT_GAMES_HERE.txt";
        if (FILE* f = std::fopen(readme.c_str(), "wx")) {
            std::fputs("Copy your own PS1 game dumps here (.cue+.bin, .chd, .pbp, .m3u).\n"
                       "Put BIOS files (e.g. scph5501.bin) in the ../bios folder.\n", f);
            std::fclose(f);
        }

        JNIEnv* env = nullptr;
#ifdef __ANDROID__
        android->activity->vm->AttachCurrentThread(&env, nullptr);
#else
        android->activity->vm->AttachCurrentThread((void**)&env, nullptr);
#endif
        jobject act = android->activity->clazz;
        jclass actCls = env->GetObjectClass(act);
        jmethodID getAI = env->GetMethodID(actCls, "getApplicationInfo", "()Landroid/content/pm/ApplicationInfo;");
        jobject ai = env->CallObjectMethod(act, getAI);
        jclass aiCls = env->GetObjectClass(ai);
        jfieldID fid = env->GetFieldID(aiCls, "nativeLibraryDir", "Ljava/lang/String;");
        auto js = (jstring)env->GetObjectField(ai, fid);
        const char* c = env->GetStringUTFChars(js, nullptr);
        libDir = c;
        env->ReleaseStringUTFChars(js, c);
        LOGI("paths: data=%s lib=%s", baseDir.c_str(), libDir.c_str());
    }

    void initGraphics() {
        shader.build();
        room.init();
        room.build(settings);
        menu.init();
        emuTex = makeTexture(kEmuTexW, kEmuTexH, true, true);
        idleTex = makeTexture(kIdleW, kIdleH, true, true);
        atlasTex = makeTexture(Room::kAtlasCols * Room::kCell, Room::kAtlasRows * Room::kCell, true, true);
        marqTex = makeTexture(kMarqW, kMarqH, true, true);
        prevTex = makeTexture(64, 48, true, false);
        nextTex = makeTexture(64, 48, true, false);
        for (int i = 0; i < 2; ++i) {
            Canvas c(64, 48);
            c.clear(0x24304a);
            c.frameRect(0, 0, 64, 48, 3, 0xffc857);
            c.text(16, 8, i ? ">" : "<", 4, 0xffffff);
            uploadTextureRGBA(i ? nextTex : prevTex, 64, 48, c.px.data());
        }
        buildMenu();
    }

    int pageCount() const { return std::max(1, (int)(games.size() + Room::kPerPage - 1) / Room::kPerPage); }

    void rescan() {
        games = scanGames(gamesDir);
        page = std::min(page, pageCount() - 1);
        refreshShelf();
        idleKey.clear();
        LOGI("found %zu games", games.size());
    }

    void refreshShelf() {
        room.buildShelf(page * Room::kPerPage, (int)games.size());
        Canvas c(Room::kAtlasCols * Room::kCell, Room::kAtlasRows * Room::kCell);
        c.clear(0x101010);
        for (auto& cs : room.cases) {
            if (cs.gameIndex < 0) continue;
            const GameEntry& g = games[cs.gameIndex];
            int x0 = (cs.cell % Room::kAtlasCols) * Room::kCell, y0 = (cs.cell / Room::kAtlasCols) * Room::kCell;
            uint32_t bg = hashColor(g.title);
            c.fillRect(x0, y0, Room::kCell, Room::kCell, bg);
            c.fillRect(x0, y0, Room::kCell, 34, 0x111111);
            c.text(x0 + 10, y0 + 9, "PS1", 2, 0xd0d0d0);
            c.text(x0 + Room::kCell - 10 - Canvas::textWidth("GUN", 2), y0 + 9, "GUN", 2, 0xffc857);
            auto lines = Canvas::wrap(g.title, 9, 5);
            int ty = y0 + 50 + (5 - (int)lines.size()) * 14;
            for (auto& l : lines) {
                int tx = x0 + (Room::kCell - Canvas::textWidth(l, 3)) / 2;
                c.text(tx, ty, l, 3, 0xffffff, true);
                ty += 30;
            }
            c.frameRect(x0 + 4, y0 + 4, Room::kCell - 8, Room::kCell - 8, 3, 0x000000);
        }
        uploadTextureRGBA(atlasTex, c.w, c.h, c.px.data());
        marqKey.clear();
    }

    void applyTvSettings() {
        room.build(settings);
        refreshShelf();
    }

    void saveSettings() { settings.save(settingsPath); }

    void applyCoreOptions() {
        emu.setOption("pcsx_rearmed_gunconadjustx", std::to_string(settings.gunconAdjustX));
        emu.setOption("pcsx_rearmed_gunconadjusty", std::to_string(settings.gunconAdjustY));
    }

    void recenter() {
        if (!xr.headValid) return;
        Vec3 f = xr.head.q.rotate({0, 0, -1});
        float yaw = std::atan2(-f.x, -f.z);
        roomToStage.q = Quat::axisAngle({0, 1, 0}, yaw);
        roomToStage.p = {xr.head.p.x, 0, xr.head.p.z};
        roomPlaced = true;
    }

    void setStandingHeight() {
        if (xr.headValid) standingHeight = xr.head.p.y;
    }

    // ---------------------------------------------------------------------
    void buildMenu() {
        auto onOff = [](bool b) { return std::string(b ? "On" : "Off"); };
        auto& S = settings;
        auto saved = [this](std::function<void()> f) { return [this, f](int) { f(); saveSettings(); }; };
        menu.items = {
            {"Resume", {}, [this](int) { menu.open = false; }},
            {"Reset game", {}, [this](int) { emu.reset(); menu.open = false; }},
            {"Eject game", {}, [this](int) { emu.unload(); haveFrame = false; menu.open = false; }},
            {"2nd gun (left hand)", [&S, onOff] { return onOff(S.player2Gun); },
             saved([this] { settings.player2Gun = !settings.player2Gun; emu.setPlayer2(settings.player2Gun); })},
            {"Crosshair", [&S, onOff] { return onOff(S.crosshair); }, saved([this] { settings.crosshair = !settings.crosshair; })},
            {"Laser sight", [&S, onOff] { return onOff(S.laser); }, saved([this] { settings.laser = !settings.laser; })},
            {"Gun angle", [&S] { return std::to_string(S.gunAngleDeg) + " deg"; },
             [this](int d) { settings.gunAngleDeg = std::clamp(settings.gunAngleDeg + d * 5, -30, 45); saveSettings(); }},
            {"Aim trim X", [&S] { return std::to_string(S.gunconAdjustX) + "%"; },
             [this](int d) { settings.gunconAdjustX = std::clamp(settings.gunconAdjustX + d, -40, 40); applyCoreOptions(); saveSettings(); }},
            {"Aim trim Y", [&S] { return std::to_string(S.gunconAdjustY) + "%"; },
             [this](int d) { settings.gunconAdjustY = std::clamp(settings.gunconAdjustY + d, -40, 40); applyCoreOptions(); saveSettings(); }},
            {"Duck to take cover", [&S, onOff] { return onOff(S.physicalDuck); },
             saved([this] { settings.physicalDuck = !settings.physicalDuck; setStandingHeight(); })},
            {"Cover button", [&S] { return std::string(S.coverButton ? "GunCon B" : "GunCon A"); },
             saved([this] { settings.coverButton ^= 1; })},
            {"Ducking presses it", [&S] { return std::string(S.coverHoldToHide ? "Yes" : "Inverted"); },
             saved([this] { settings.coverHoldToHide = !settings.coverHoldToHide; })},
            {"Set standing height", {}, [this](int) { setStandingHeight(); }},
            {"TV distance", [&S] { char b[16]; std::snprintf(b, sizeof b, "%.1f m", S.tvDistance); return std::string(b); },
             [this](int d) { settings.tvDistance = std::clamp(settings.tvDistance + d * 0.2f, 1.2f, 4.0f); applyTvSettings(); saveSettings(); }},
            {"TV size", [&S] { const char* n[] = {"Small", "Medium", "Large"}; return std::string(n[std::clamp(S.tvSize, 0, 2)]); },
             [this](int d) { settings.tvSize = std::clamp(settings.tvSize + d, 0, 2); applyTvSettings(); saveSettings(); }},
            {"Scanlines", [&S, onOff] { return onOff(S.scanlines); }, saved([this] { settings.scanlines = !settings.scanlines; })},
            {"Refresh rate", [&S] { return std::to_string(S.refreshRate) + " Hz"; },
             [this](int d) {
                 auto rates = xr.refreshRates();
                 if (rates.empty()) return;
                 std::sort(rates.begin(), rates.end());
                 int cur = 0;
                 for (size_t i = 0; i < rates.size(); ++i)
                     if (std::fabs(rates[i] - settings.refreshRate) < 0.5f) cur = (int)i;
                 cur = std::clamp(cur + d, 0, (int)rates.size() - 1);
                 settings.refreshRate = (int)std::lround(rates[cur]);
                 xr.requestRefreshRate(rates[cur]);
                 saveSettings();
             }},
            {"Stick movement", [&S, onOff] { return onOff(S.stickMove); }, saved([this] { settings.stickMove = !settings.stickMove; })},
            {"Move speed", [&S] { char b[16]; std::snprintf(b, sizeof b, "%.1f m/s", S.moveSpeed); return std::string(b); },
             [this](int d) { settings.moveSpeed = std::clamp(settings.moveSpeed + d * 0.25f, 0.25f, 3.0f); saveSettings(); }},
            {"Snap turn", [&S] { return S.snapTurnDeg ? std::to_string(S.snapTurnDeg) + " deg" : std::string("Off"); },
             [this](int d) {
                 const int opts[] = {0, 30, 45};
                 int i = settings.snapTurnDeg == 30 ? 1 : settings.snapTurnDeg == 45 ? 2 : 0;
                 settings.snapTurnDeg = opts[std::clamp(i + d, 0, 2)];
                 saveSettings();
             }},
            {"Recenter room here", {}, [this](int) { recenter(); menu.open = false; }},
            {"Rescan games folder", {}, [this](int) { rescan(); }},
        };
        menu.footer = "Trigger: pick  Left/right half: -/+";
    }

    // ---------------------------------------------------------------------
    void updateIdleScreen() {
        std::string status = emu.status();
        std::string key = std::to_string(games.size()) + "|" + status + "|" + (emu.running() ? "1" : "0");
        if (key == idleKey) return;
        idleKey = key;
        Canvas c(kIdleW, kIdleH);
        c.clear(0x0b1a3a);
        for (int y = 0; y < kIdleH; y += 4) c.fillRect(0, y, kIdleW, 1, 0x0a1633);
        c.text((kIdleW - Canvas::textWidth("EMUGUN VR", 5)) / 2, 30, "EMUGUN VR", 5, 0xffc857, true);
        int y = 100;
        auto line = [&](const std::string& s, uint32_t col, int scale = 2) {
            for (auto& l : Canvas::wrap(s, (kIdleW - 32) / (8 * scale), 3)) {
                c.text(16, y, l, scale, col, true);
                y += 10 * scale;
            }
            y += 6;
        };
        if (emu.running()) {
            line("Loading...", 0xffffff, 3);
        } else if (games.empty()) {
            line("No games found.", 0xff8a8a, 3);
            line("Copy your own game files to:", 0xffffff);
            line("Android/data/com.kactus528.emugunvr/files/games", 0x9fd3ff);
            line("BIOS files go in .../files/bios", 0xffffff);
            line("Then: left Menu button > Rescan games folder", 0xd0d0d0);
        } else {
            line(std::to_string(games.size()) + " game" + (games.size() == 1 ? "" : "s") + " on the shelf", 0xffffff, 3);
            line("Point at a case on the shelf to your left and squeeze the grip to play.", 0xd0e0ff);
            line("Left Menu button opens settings.", 0xd0d0d0);
        }
        if (!status.empty()) line(status, 0xffd27f);
        uploadTextureRGBA(idleTex, kIdleW, kIdleH, c.px.data());
    }

    void updateMarquee() {
        std::string text;
        if (hoverCase >= 0 && room.cases[hoverCase].gameIndex >= 0) text = games[room.cases[hoverCase].gameIndex].title;
        std::string key = text + "|" + std::to_string(page);
        if (key == marqKey) return;
        marqKey = key;
        Canvas c(kMarqW, kMarqH);
        c.clear(0x14141c);
        c.frameRect(0, 0, kMarqW, kMarqH, 3, 0xffc857);
        if (!text.empty()) {
            auto lines = Canvas::wrap(text, 30, 2);
            int y = lines.size() == 1 ? 28 : 14;
            for (auto& l : lines) {
                c.text((kMarqW - Canvas::textWidth(l, 2)) / 2, y, l, 2, 0xffffff, true);
                y += 22;
            }
            c.text((kMarqW - Canvas::textWidth("squeeze grip to play", 1)) / 2, kMarqH - 16, "squeeze grip to play", 1, 0xffc857);
        } else {
            std::string p = "GAMES  -  page " + std::to_string(page + 1) + "/" + std::to_string(pageCount());
            c.text((kMarqW - Canvas::textWidth(p, 2)) / 2, 38, p, 2, 0xffc857, true);
        }
        uploadTextureRGBA(marqTex, kMarqW, kMarqH, c.px.data());
    }

    // ---------------------------------------------------------------------
    void update(XrTime t) {
        float dt = lastTime ? std::min(0.1f, (float)((t - lastTime) * 1e-9)) : 0.0f;
        lastTime = t;

        if (!appliedRefresh && xr.sessionRunning()) {
            xr.requestRefreshRate((float)settings.refreshRate);
            appliedRefresh = true;
        }
        if (xr.headValid && (!roomPlaced || xr.consumeSpaceChanged())) {
            recenter();
            setStandingHeight();
        }

        // Button edges
        for (int h = 0; h < 2; ++h) {
            HandInput& in = xr.hands[h];
            HandState& s = hands[h];
            bool trig = s.trig ? in.trigger > 0.35f : in.trigger > 0.6f;
            bool grip = s.grip ? in.grip > 0.35f : in.grip > 0.6f;
            s.trigEdge = trig && !s.trig;
            s.gripEdge = grip && !s.grip;
            s.trig = trig;
            s.grip = grip;
            // Aim with the configurable downward angle.
            s.aimStage = in.aim;
            s.aimStage.q = in.aim.q * Quat::axisAngle({1, 0, 0}, -settings.gunAngleDeg * kPi / 180.0f);
        }
        bool menuBtn = xr.hands[0].menu;
        if (menuBtn && !hands[0].menu) {
            menu.open = !menu.open;
            if (menu.open && xr.headValid) menu.place(xr.head.p, xr.head.q.rotate({0, 0, -1}));
        }
        hands[0].menu = menuBtn;

        // Player-driven movement only (off by default).
        if (xr.headValid && !menu.open) {
            Vec3 f = xr.head.q.rotate({0, 0, -1});
            f = normalize(Vec3(f.x, 0, f.z));
            Vec3 r = cross(f, {0, 1, 0});
            if (settings.stickMove) {
                Vec2 st = xr.hands[0].stick;
                if (std::fabs(st.x) > 0.2f || std::fabs(st.y) > 0.2f) {
                    Vec3 move = (r * st.x + f * st.y) * (settings.moveSpeed * dt);
                    roomToStage.p = roomToStage.p - move;
                }
            }
            if (settings.snapTurnDeg) {
                float sx = xr.hands[1].stick.x;
                bool flick = std::fabs(sx) > 0.75f;
                if (flick && !hands[1].stickFlick) {
                    float ang = (sx > 0 ? 1.0f : -1.0f) * settings.snapTurnDeg * kPi / 180.0f;
                    Quat q = Quat::axisAngle({0, 1, 0}, ang);
                    Vec3 pivot{xr.head.p.x, 0, xr.head.p.z};
                    Pose turn{q, pivot - q.rotate(pivot)};
                    roomToStage = turn * roomToStage;
                }
                hands[1].stickFlick = std::fabs(sx) > 0.4f && (flick || hands[1].stickFlick);
            }
        }

        Pose stageToRoom = roomToStage.inverse();
        InputFrame frame{};
        hoverCase = -1;
        menu.hovered = -1;

        for (int h = 0; h < 2; ++h) {
            HandState& s = hands[h];
            HandInput& in = xr.hands[h];
            s.gunOnScreen = false;
            s.pointing = false;
            s.rayLen = 3.0f;
            if (!in.aimValid) continue;
            Vec3 oS = s.aimStage.p, dS = s.aimStage.q.rotate({0, 0, -1});
            bool isGun = h == 1 || settings.player2Gun;
            int port = h == 1 ? 0 : 1;

            // 1. Menu
            if (menu.open) {
                int side = 0;
                float t = 0;
                int row = menu.pick(oS, dS, side, t);
                if (row >= 0) {
                    s.pointing = true;
                    s.rayLen = t;
                    menu.hovered = row;
                    if (s.trigEdge || s.gripEdge) {
                        menu.activate(row, side);
                        xr.haptic(h, 0.3f, 0.02f);
                    }
                }
                continue;  // no gameplay input while the menu is open
            }

            Vec3 o = stageToRoom.apply(oS), d = stageToRoom.q.rotate(dS);

            // 2. Shelf
            float best = 1e9f;
            int bestCase = -1, bestBtn = 0;
            float t, u, v;
            for (size_t i = 0; i < room.cases.size(); ++i)
                if (room.cases[i].gameIndex >= 0 && room.cases[i].rect.hit(o, d, t, u, v) && t < best) {
                    best = t;
                    bestCase = (int)i;
                }
            if (pageCount() > 1) {
                if (room.pagePrev.hit(o, d, t, u, v) && t < best) { best = t; bestCase = -1; bestBtn = -1; }
                if (room.pageNext.hit(o, d, t, u, v) && t < best) { best = t; bestCase = -1; bestBtn = 1; }
            }
            float screenT = 1e9f, su = 0, sv = 0;
            bool onScreen = room.screen.hit(o, d, screenT, su, sv);
            if ((bestCase >= 0 || bestBtn) && (!onScreen || best < screenT)) {
                s.pointing = true;
                s.rayLen = best;
                bool pick = s.gripEdge || (s.trigEdge && !emu.running());
                if (bestCase >= 0) {
                    hoverCase = bestCase;
                    if (pick) {
                        const GameEntry& g = games[room.cases[bestCase].gameIndex];
                        setStandingHeight();
                        emu.load(g, settings.player2Gun);
                        haveFrame = false;
                        idleKey.clear();
                        xr.haptic(h, 0.6f, 0.08f);
                    }
                } else if (pick) {
                    page = (page + bestBtn + pageCount()) % pageCount();
                    refreshShelf();
                    xr.haptic(h, 0.3f, 0.03f);
                }
                if (isGun) frame.gun[port].offscreen = true;
                continue;
            }

            // 3. Gun at the TV
            if (!isGun) continue;
            GunState& g = frame.gun[port];
            if (onScreen) {
                s.gunOnScreen = true;
                s.hitRoom = o + d * screenT;
                s.rayLen = screenT;
                g.offscreen = false;
                g.x = (int16_t)std::clamp(su * 32767.0f, -32767.0f, 32767.0f);
                g.y = (int16_t)std::clamp(-sv * 32767.0f, -32767.0f, 32767.0f);
            } else {
                g.offscreen = true;
            }
            g.trigger = s.trig;
            g.reload = s.grip;  // grip = instant off-screen reload
            g.auxA = in.primary;
            g.auxB = in.secondary;
            if (s.trigEdge && emu.running()) xr.haptic(h, 0.55f, 0.04f);
        }

        // Cover pedal from physical ducking (player 1).
        if (settings.physicalDuck && emu.running() && xr.headValid) {
            bool ducking = xr.head.p.y < standingHeight - settings.duckDepthCm / 100.0f;
            bool press = settings.coverHoldToHide ? ducking : !ducking;
            if (press) {
                if (settings.coverButton) frame.gun[0].auxB = true;
                else frame.gun[0].auxA = true;
            }
        }

        emu.setPaused(menu.open || !xr.focused());
        emu.submitInput(frame);

        // Pull the newest emulator frame.
        emu.fetchFrame(emuSeq, [this](const uint32_t* px, int w, int h) {
            if (!px) { haveFrame = false; return; }
            emuW = std::min(w, kEmuTexW);
            emuH = std::min(h, kEmuTexH);
            glBindTexture(GL_TEXTURE_2D, emuTex);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
            glPixelStorei(GL_UNPACK_ROW_LENGTH, w);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, emuW, emuH, GL_RGBA, GL_UNSIGNED_BYTE, px);
            glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
            haveFrame = true;
        });
        if (!emu.running()) haveFrame = false;

        updateIdleScreen();
        updateMarquee();
        if (menu.open) menu.redraw();
    }

    // ---------------------------------------------------------------------
    void drawMesh(const Mesh& m, const Mat4& vp, const Mat4& model, GLuint tex = 0, float tintA = 0,
                  Color tint = {0, 0, 0}) {
        Mat4 mvp = vp * model;
        glUniformMatrix4fv(shader.uMVP, 1, GL_FALSE, mvp.m);
        glUniformMatrix4fv(shader.uModel, 1, GL_FALSE, model.m);
        glUniform1i(shader.uUseTex, tex ? 1 : 0);
        glUniform1i(shader.uScreenMode, 0);
        glUniform4f(shader.uTint, tint.r, tint.g, tint.b, tintA);
        if (tex) {
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, tex);
        }
        m.draw();
    }

    void render(const Mat4& proj, const Mat4& view) {
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_LEQUAL);
        glDisable(GL_CULL_FACE);
        glDisable(GL_BLEND);
        glClearColor(0.02f, 0.02f, 0.03f, 1);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        glUseProgram(shader.prog);
        glUniform1i(shader.uTex, 0);

        Mat4 vp = proj * view;
        Mat4 roomM = Mat4::fromPose(roomToStage);
        Vec3 lamp = roomToStage.apply(room.lampPos);
        Vec3 scr = roomToStage.apply(room.screenLightPos);
        glUniform3f(shader.uLightPos, lamp.x, lamp.y, lamp.z);
        glUniform3f(shader.uLightCol, 1.5f, 1.15f, 0.75f);
        glUniform3f(shader.uAmbient, 0.16f, 0.16f, 0.22f);
        float glow = haveFrame ? 0.55f : 0.3f;
        glUniform3f(shader.uScreenLight, 0.55f * glow, 0.65f * glow, 1.0f * glow);
        glUniform3f(shader.uScreenLightPos, scr.x, scr.y, scr.z);

        drawMesh(room.staticMesh, vp, roomM);
        drawMesh(room.caseBodyMesh, vp, roomM);
        drawMesh(room.casesMesh, vp, roomM, atlasTex);
        drawMesh(room.marqueeQuad, vp, roomM, marqTex);
        if (pageCount() > 1) {
            drawMesh(room.prevQuad, vp, roomM, prevTex);
            drawMesh(room.nextQuad, vp, roomM, nextTex);
        }

        // TV picture
        if (haveFrame) {
            Mat4 mvp = vp * roomM;
            glUniformMatrix4fv(shader.uMVP, 1, GL_FALSE, mvp.m);
            glUniformMatrix4fv(shader.uModel, 1, GL_FALSE, roomM.m);
            glUniform1i(shader.uScreenMode, 1);
            glUniform1f(shader.uScanlines, settings.scanlines ? 1.0f : 0.0f);
            glUniform2f(shader.uUvScale, (float)emuW / kEmuTexW, (float)emuH / kEmuTexH);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, emuTex);
            room.screenQuad.draw();
            glUniform1i(shader.uScreenMode, 0);
        } else {
            drawMesh(room.screenQuad, vp, roomM, idleTex);
        }

        // Hovered case outline
        if (hoverCase >= 0) {
            const Rect3& r = room.cases[hoverCase].rect;
            Mat4 m = roomM * basisMat(r.center - r.normal * 0.003f, r.right, r.up, r.normal, r.hw * 2 + 0.025f,
                                      r.hh * 2 + 0.025f, 1);
            drawMesh(room.unitQuad, vp, m, 0, 1, srgb(0xffc857));
        }

        // Guns, crosshairs, lasers, pointers
        for (int h = 0; h < 2; ++h) {
            const HandInput& in = xr.hands[h];
            const HandState& s = hands[h];
            if (!in.aimValid) continue;
            bool isGun = h == 1 || settings.player2Gun;
            Mat4 gunM = Mat4::fromPose(s.aimStage);
            Color pc = h == 1 ? srgb(0x5fa8ff) : srgb(0xffb347);
            if (isGun) {
                drawMesh(room.gunMesh[h == 1 ? 0 : 1], vp, gunM);
            } else {
                Mat4 remote = gunM * basisMat({0, 0, 0.02f}, {1, 0, 0}, {0, 1, 0}, {0, 0, 1}, 0.035f, 0.025f, 0.11f);
                drawMesh(room.unitBox, vp, remote, 0, 1, srgb(0x3a3a44));
            }
            bool showRay = s.pointing || (isGun && settings.laser && !menu.open);
            if (showRay) {
                float len = s.rayLen;
                Mat4 beam = gunM * basisMat({0, 0, -len / 2}, {1, 0, 0}, {0, 1, 0}, {0, 0, 1}, 0.0025f, 0.0025f, len);
                drawMesh(room.unitBox, vp, beam, 0, 1, s.pointing ? srgb(0xffffff) : srgb(0xff3030));
            }
            if (isGun && settings.crosshair && s.gunOnScreen && !menu.open) {
                const Rect3& r = room.screen;
                Vec3 c = s.hitRoom + r.normal * 0.004f;
                drawMesh(room.unitQuad, vp, roomM * basisMat(c, r.right, r.up, r.normal, 0.04f, 0.006f, 1), 0, 1, pc);
                drawMesh(room.unitQuad, vp, roomM * basisMat(c, r.right, r.up, r.normal, 0.006f, 0.04f, 1), 0, 1, pc);
            }
        }

        if (menu.open) drawMesh(menu.quad, vp, Mat4::identity(), menu.texture());
    }
};

void onAppCmd(android_app* a, int32_t cmd) {
    auto* app = (App*)a->userData;
    switch (cmd) {
    case APP_CMD_RESUME: app->resumed = true; break;
    case APP_CMD_PAUSE:
        app->resumed = false;
        app->emu.flushSave();
        break;
    case APP_CMD_DESTROY: break;
    default: break;
    }
}

}  // namespace

void android_main(android_app* a) {
    auto* app = new App();
    app->android = a;
    a->userData = app;
    a->onAppCmd = onAppCmd;

    app->initPaths();
    app->settings.load(app->settingsPath);

    if (!app->xr.init(a)) {
        LOGE("OpenXR init failed");
        ANativeActivity_finish(a->activity);
    } else {
        app->initGraphics();
        app->rescan();
        app->emu.start({app->libDir, app->biosDir, app->savesDir});
        app->applyCoreOptions();

        bool exit = false;
        while (!exit) {
            for (;;) {
                int events = 0;
                android_poll_source* src = nullptr;
                int timeout = (!app->resumed && !app->xr.sessionRunning() && !a->destroyRequested) ? -1 : 0;
                if (ALooper_pollOnce(timeout, nullptr, &events, (void**)&src) < 0) break;
                if (src) src->process(a, src);
                if (a->destroyRequested) { exit = true; break; }
            }
            if (exit) break;
            if (!app->xr.pollEvents()) break;
            if (!app->xr.sessionRunning()) continue;
            app->xr.frame([app](XrTime t) { app->update(t); },
                          [app](int, const Mat4& proj, const Mat4& view, const Vec3&) { app->render(proj, view); });
        }
        app->emu.shutdown();
        app->xr.shutdown();
    }
    app->android->activity->vm->DetachCurrentThread();
    if (!a->destroyRequested) ANativeActivity_finish(a->activity);
    // Let the glue finish its destroy handshake.
    while (!a->destroyRequested) {
        int events;
        android_poll_source* src;
        if (ALooper_pollOnce(-1, nullptr, &events, (void**)&src) >= 0 && src) src->process(a, src);
    }
    delete app;
}
