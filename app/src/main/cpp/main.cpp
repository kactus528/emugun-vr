// EmuGun VR - play light gun games from emulated consoles on a screen floating in the dark.
#include "gfx.h"
#include "library.h"
#include "log.h"
#include "panel.h"
#include "retro_host.h"
#include "scene.h"
#include "settings.h"
#include "storage.h"
#include "text.h"
#include "xr_app.h"

#include <GLES2/gl2ext.h>
#include <android/native_activity.h>
#include <android_native_app_glue.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <sys/stat.h>

namespace {

constexpr int kIdleW = 512, kIdleH = 384;
constexpr float kPi = 3.14159265f;
constexpr float kDeg = kPi / 180.0f;

struct HandState {
    bool trig = false, grip = false, menu = false, stickFlick = false;
    bool trigEdge = false, gripEdge = false;
    bool gunOnScreen = false;
    Vec3 hit;              // screen hit (stage space)
    float rayLen = 3.0f;
    bool pointing = false; // at a panel
    Pose aim;              // adjusted aim pose (stage space)
};

std::string shortPath(const std::string& p) {
    if (p.empty()) return "none";
    std::string root = storage::kRoot;
    if (p.compare(0, root.size(), root) == 0) return p.size() == root.size() ? "/" : p.substr(root.size());
    return p;
}

struct App {
    android_app* android = nullptr;
    JNIEnv* env = nullptr;
    XrApp xr;
    RetroHost emu;
    Scene scene;
    Settings settings;
    Shader shader;
    bool resumed = false;

    std::string baseDir, appGamesDir, appBiosDir, savesDir, settingsPath, libDir;
    std::vector<GameEntry> games;

    Panel menuP, libP, folderP;
    Panel* active = nullptr;
    enum class Pending { None, Library, GamesFolder, BiosFolder } pendingOpen = Pending::None;

    // Folder browser state
    std::string browsePath;
    bool browseBios = false;
    bool firstRun = false;
    bool askedPermission = false;

    Pose home;  // recentered origin; the screen is placed relative to this
    bool homePlaced = false;
    float standingHeight = 1.6f;
    bool appliedRefresh = false;
    bool wasFocused = false;

    // Screen
    Rect3 screen;
    GLuint emuTex = 0, idleTex = 0;
    int texW = 0, texH = 0;
    bool haveFrame = false, anisotropy = false;
    uint64_t emuSeq = 0;
    std::string idleKey;
    double grantAcc = 0;

    // Move-screen mode
    bool moveScreen = false;
    float moveDist = 2.4f;

    HandState hands[2];
    XrTime lastTime = 0;

    // ---------------------------------------------------------------------
    void initPaths() {
        baseDir = android->activity->externalDataPath ? android->activity->externalDataPath : "/sdcard/EmuGunVR";
        appGamesDir = baseDir + "/games";
        appBiosDir = baseDir + "/bios";
        savesDir = baseDir + "/saves";
        settingsPath = baseDir + "/settings.cfg";
        for (auto& d : {baseDir, appGamesDir, appBiosDir, savesDir}) mkdir(d.c_str(), 0775);

#ifdef __ANDROID__
        android->activity->vm->AttachCurrentThread(&env, nullptr);
#else
        android->activity->vm->AttachCurrentThread((void**)&env, nullptr);
#endif
        storage::init(android->activity, env);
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

    std::string biosDir() const { return settings.biosDir.empty() ? appBiosDir : settings.biosDir; }

    void initGraphics() {
        shader.build();
        scene.init();
        menuP.init(18);
        libP.init(16);
        folderP.init(16);
        idleTex = makeTexture(kIdleW, kIdleH, true, true);
        const char* ext = (const char*)glGetString(GL_EXTENSIONS);
        anisotropy = ext && std::strstr(ext, "GL_EXT_texture_filter_anisotropic");
        buildMenu();
    }

    void saveSettings() { settings.save(settingsPath); }

    void applyCoreOptions() {
        emu.setOption("pcsx_rearmed_gunconadjustx", std::to_string(settings.gunconAdjustX));
        emu.setOption("pcsx_rearmed_gunconadjusty", std::to_string(settings.gunconAdjustY));
    }

    void rescan() {
        games = settings.gamesDir.empty() ? std::vector<GameEntry>() : scanGames(settings.gamesDir);
        LOGI("found %zu games in %s", games.size(), settings.gamesDir.c_str());
        buildLibrary();
        idleKey.clear();
    }

    // ---- panels -----------------------------------------------------------
    void openPanel(Panel& p) {
        if (!xr.headValid) return;
        if (active && active != &p) active->open = false;
        active = &p;
        p.open = true;
        moveScreen = false;
        p.placeInFront(xr.head.p, xr.head.q.rotate({0, 0, -1}), 0.85f);
        p.markDirty();
    }
    void closePanels() {
        if (active) active->open = false;
        active = nullptr;
    }

    void buildLibrary() {
        std::vector<PanelItem> items;
        if (settings.gamesDir.empty()) {
            items.push_back({"Pick your games folder...", {}, [this](int) { openFolderBrowser(false); }});
        } else if (games.empty()) {
            items.push_back({"No games found in " + shortPath(settings.gamesDir), {}, {}});
            items.push_back({"Pick a different folder...", {}, [this](int) { openFolderBrowser(false); }});
            items.push_back({"Rescan", {}, [this](int) { rescan(); }});
        } else {
            for (size_t i = 0; i < games.size(); ++i)
                items.push_back({games[i].title, {}, [this, i](int) { loadGame(i); }});
        }
        libP.title = "CHOOSE A GAME" + (games.empty() ? std::string() : " (" + std::to_string(games.size()) + ")");
        libP.footer = "Games: " + shortPath(settings.gamesDir);
        libP.setItems(std::move(items));
    }

    void loadGame(size_t i) {
        if (i >= games.size()) return;
        emu.setSystemDir(biosDir());
        if (xr.headValid) standingHeight = xr.head.p.y;
        emu.load(games[i], settings.player2Gun);
        haveFrame = false;
        idleKey.clear();
        closePanels();
    }

    void openFolderBrowser(bool bios) {
        browseBios = bios;
        std::string cur = bios ? settings.biosDir : settings.gamesDir;
        browsePath = !cur.empty() && storage::canList(cur) ? cur : storage::kRoot;
        if (!storage::hasPermission() && !askedPermission) {
            askedPermission = true;
            storage::requestPermission();
        }
        buildFolderItems();
        openPanel(folderP);
    }

    void chooseFolder(const std::string& dir) {
        if (browseBios) {
            settings.biosDir = dir;
            saveSettings();
            emu.setSystemDir(biosDir());
            closePanels();
            pendingOpen = Pending::Library;
            firstRun = false;
        } else {
            settings.gamesDir = dir;
            saveSettings();
            rescan();
            closePanels();
            pendingOpen = firstRun ? Pending::BiosFolder : Pending::Library;
        }
    }

    void buildFolderItems() {
        std::vector<PanelItem> items;
        folderP.title = browseBios ? "PICK BIOS FOLDER" : "PICK GAMES FOLDER";
        if (!storage::hasPermission() && !storage::canList(storage::kRoot)) {
            items.push_back({"Allow storage access (prompt)", {}, [this](int) { storage::requestPermission(); }});
            items.push_back({"I allowed it - check again", {}, [this](int) { buildFolderItems(); }});
            items.push_back({"Use the app's own folder instead", {}, [this](int) {
                                 chooseFolder(browseBios ? appBiosDir : appGamesDir);
                             }});
            folderP.footer = "Or: Quest Settings > Apps > EmuGun VR > Permissions";
            folderP.setItems(std::move(items));
            return;
        }
        if (browseBios) {
            int n = storage::countBiosFiles(browsePath);
            items.push_back({"USE THIS FOLDER (" + std::to_string(n) + " BIOS file" + (n == 1 ? "" : "s") + ")", {},
                             [this](int) { chooseFolder(browsePath); }});
            items.push_back({"Skip - use the built-in BIOS", {}, [this](int) { chooseFolder(""); }});
        } else {
            int n = storage::countGameFiles(browsePath);
            items.push_back({"USE THIS FOLDER (" + std::to_string(n) + " game" + (n == 1 ? "" : "s") + ")", {},
                             [this](int) { chooseFolder(browsePath); }});
        }
        if (browsePath != storage::kRoot && browsePath.size() > 1)
            items.push_back({".. (up one folder)", {}, [this](int) {
                                 browsePath = storage::parent(browsePath);
                                 buildFolderItems();
                             }});
        for (auto& d : storage::listSubdirs(browsePath)) {
            std::string next = browsePath + "/" + d;
            items.push_back({"> " + d, {}, [this, next](int) {
                                 browsePath = next;
                                 buildFolderItems();
                             }});
        }
        folderP.footer = shortPath(browsePath);
        folderP.setItems(std::move(items));
    }

    // ---- refresh rate -----------------------------------------------------
    float pickRefresh() {
        auto rates = xr.refreshRates();
        if (rates.empty()) return 0;
        auto has = [&](float hz) {
            for (float r : rates)
                if (std::fabs(r - hz) < 0.5f) return r;
            return 0.0f;
        };
        if (settings.refreshRate > 0) {
            if (float r = has((float)settings.refreshRate)) return r;
        }
        for (float pref : {120.0f, 90.0f, 72.0f})
            if (float r = has(pref)) return r;
        return rates.back();
    }

    // ---- screen -----------------------------------------------------------
    void updateScreenRect() {
        Vec3 c = home.apply({settings.screenX, settings.screenY, settings.screenZ});
        c.y = settings.screenY;
        Quat q = home.q * Quat::axisAngle({0, 1, 0}, settings.screenYaw * kDeg);
        Vec3 n = q.rotate({0, 0, 1});
        float w = settings.screenWidth;
        screen = Rect3::facing(c, n, w / 2, w * 0.375f);
    }

    void setScreenFromStage(const Vec3& c, const Vec3& normal) {
        Pose inv = home.inverse();
        Vec3 l = inv.apply(c);
        Vec3 ln = inv.q.rotate(normal);
        settings.screenX = l.x;
        settings.screenZ = l.z;
        settings.screenY = c.y;
        settings.screenYaw = std::atan2(ln.x, ln.z) / kDeg;
    }

    void recenter() {
        if (!xr.headValid) return;
        Vec3 f = xr.head.q.rotate({0, 0, -1});
        float yaw = std::atan2(-f.x, -f.z);
        home.q = Quat::axisAngle({0, 1, 0}, yaw);
        home.p = {xr.head.p.x, 0, xr.head.p.z};
        homePlaced = true;
    }

    // ---- settings menu ----------------------------------------------------
    void buildMenu() {
        auto onOff = [](bool b) { return std::string(b ? "On" : "Off"); };
        auto& S = settings;
        auto toggle = [this](bool& b) { return [this, &b](int) { b = !b; saveSettings(); }; };
        auto fmt = [](const char* f, float v) { char b[24]; std::snprintf(b, sizeof b, f, v); return std::string(b); };
        std::vector<PanelItem> items = {
            {"Choose game", {}, [this](int) { openPanel(libP); }},
            {"Resume", {}, [this](int) { closePanels(); }},
            {"Reset game", {}, [this](int) { emu.reset(); closePanels(); }},
            {"Eject game", {}, [this](int) { emu.unload(); haveFrame = false; idleKey.clear(); closePanels(); }},
            {"Games folder", [&S] { return shortPath(S.gamesDir); }, [this](int) { openFolderBrowser(false); }},
            {"BIOS folder", [&S] { return S.biosDir.empty() ? std::string("built-in") : shortPath(S.biosDir); },
             [this](int) { openFolderBrowser(true); }},
            {"Screen distance",
             [this, fmt] { return fmt("%.1f m", std::sqrt(settings.screenX * settings.screenX + settings.screenZ * settings.screenZ)); },
             [this](int d) {
                 float x = settings.screenX, z = settings.screenZ, len = std::sqrt(x * x + z * z);
                 if (len < 0.01f) { x = 0; z = -1; len = 1; }
                 float nl = std::clamp(len + d * 0.2f, 0.8f, 12.0f);
                 settings.screenX = x / len * nl;
                 settings.screenZ = z / len * nl;
                 saveSettings();
             }},
            {"Screen size", [this, fmt] { return fmt("%.1f m wide", settings.screenWidth); },
             [this](int d) { settings.screenWidth = std::clamp(settings.screenWidth + d * 0.2f, 0.6f, 10.0f); saveSettings(); }},
            {"Screen height", [this, fmt] { return fmt("%.2f m", settings.screenY); },
             [this](int d) { settings.screenY = std::clamp(settings.screenY + d * 0.1f, 0.3f, 4.0f); saveSettings(); }},
            {"Move screen (aim, then trigger)", {}, [this](int) {
                 closePanels();
                 moveScreen = true;
                 if (xr.hands[1].aimValid) moveDist = std::max(0.8f, length(screen.center - xr.hands[1].aim.p));
             }},
            {"Reset screen position", {}, [this](int) { settings.resetScreen(); saveSettings(); }},
            {"Smooth picture", [&S, onOff] { return onOff(S.smoothPicture); },
             [this](int) { settings.smoothPicture = !settings.smoothPicture; texW = texH = 0; emuSeq = 0; saveSettings(); }},
            {"Scanlines", [&S, onOff] { return onOff(S.scanlines); }, toggle(settings.scanlines)},
            {"Floor grid", [&S, onOff] { return onOff(S.floorGrid); }, toggle(settings.floorGrid)},
            {"Refresh rate",
             [this] {
                 int hz = (int)std::lround(xr.displayHz);
                 return settings.refreshRate ? std::to_string(settings.refreshRate) + " Hz"
                                             : "Auto (" + std::to_string(hz) + ")";
             },
             [this](int d) {
                 std::vector<int> opts = {0};
                 for (float r : xr.refreshRates()) opts.push_back((int)std::lround(r));
                 int cur = 0;
                 for (size_t i = 0; i < opts.size(); ++i)
                     if (opts[i] == settings.refreshRate) cur = (int)i;
                 settings.refreshRate = opts[std::clamp(cur + d, 0, (int)opts.size() - 1)];
                 if (float r = pickRefresh()) xr.requestRefreshRate(r);
                 saveSettings();
             }},
            {"2nd gun (left hand)", [&S, onOff] { return onOff(S.player2Gun); },
             [this](int) { settings.player2Gun = !settings.player2Gun; emu.setPlayer2(settings.player2Gun); saveSettings(); }},
            {"Crosshair", [&S, onOff] { return onOff(S.crosshair); }, toggle(settings.crosshair)},
            {"Laser sight", [&S, onOff] { return onOff(S.laser); }, toggle(settings.laser)},
            {"Gun angle", [&S] { return std::to_string(S.gunAngleDeg) + " deg"; },
             [this](int d) { settings.gunAngleDeg = std::clamp(settings.gunAngleDeg + d * 5, -30, 45); saveSettings(); }},
            {"Aim trim X", [&S] { return std::to_string(S.gunconAdjustX) + "%"; },
             [this](int d) { settings.gunconAdjustX = std::clamp(settings.gunconAdjustX + d, -40, 40); applyCoreOptions(); saveSettings(); }},
            {"Aim trim Y", [&S] { return std::to_string(S.gunconAdjustY) + "%"; },
             [this](int d) { settings.gunconAdjustY = std::clamp(settings.gunconAdjustY + d, -40, 40); applyCoreOptions(); saveSettings(); }},
            {"Duck to take cover", [&S, onOff] { return onOff(S.physicalDuck); },
             [this](int) {
                 settings.physicalDuck = !settings.physicalDuck;
                 if (xr.headValid) standingHeight = xr.head.p.y;
                 saveSettings();
             }},
            {"Cover button", [&S] { return std::string(S.coverButton ? "GunCon B" : "GunCon A"); },
             [this](int) { settings.coverButton ^= 1; saveSettings(); }},
            {"Ducking presses it", [&S] { return std::string(S.coverHoldToHide ? "Yes" : "Inverted"); },
             toggle(settings.coverHoldToHide)},
            {"Set standing height", {}, [this](int) { if (xr.headValid) standingHeight = xr.head.p.y; }},
            {"Stick movement", [&S, onOff] { return onOff(S.stickMove); }, toggle(settings.stickMove)},
            {"Move speed", [this, fmt] { return fmt("%.2f m/s", settings.moveSpeed); },
             [this](int d) { settings.moveSpeed = std::clamp(settings.moveSpeed + d * 0.25f, 0.25f, 3.0f); saveSettings(); }},
            {"Snap turn", [&S] { return S.snapTurnDeg ? std::to_string(S.snapTurnDeg) + " deg" : std::string("Off"); },
             [this](int d) {
                 const int opts[] = {0, 30, 45};
                 int i = settings.snapTurnDeg == 30 ? 1 : settings.snapTurnDeg == 45 ? 2 : 0;
                 settings.snapTurnDeg = opts[std::clamp(i + d, 0, 2)];
                 saveSettings();
             }},
            {"Recenter (screen in front of me)", {}, [this](int) { recenter(); closePanels(); }},
            {"Rescan games folder", {}, [this](int) { rescan(); }},
        };
        menuP.title = "EMUGUN VR";
        menuP.footer = "Trigger picks. Left/right half of a row: - / +";
        menuP.setItems(std::move(items));
    }

    // ---- idle screen ------------------------------------------------------
    void updateIdleScreen() {
        std::string status = emu.status();
        std::string key = settings.gamesDir + "|" + std::to_string(games.size()) + "|" + status + "|" +
                          (emu.running() ? "1" : "0");
        if (key == idleKey) return;
        idleKey = key;
        Canvas c(kIdleW, kIdleH);
        c.clear(0x05070c);
        c.text((kIdleW - Canvas::textWidth("EMUGUN VR", 5)) / 2, 40, "EMUGUN VR", 5, 0xffc857, true);
        int y = 120;
        auto line = [&](const std::string& s, uint32_t col, int scale = 2) {
            for (auto& l : Canvas::wrap(s, (kIdleW - 32) / (8 * scale), 3)) {
                c.text((kIdleW - Canvas::textWidth(l, scale)) / 2, y, l, scale, col, true);
                y += 10 * scale;
            }
            y += 8;
        };
        if (emu.running()) line("Loading...", 0xffffff, 3);
        else if (settings.gamesDir.empty()) line("Pick your games folder to begin.", 0xffffff);
        else if (games.empty()) line("No games found in " + shortPath(settings.gamesDir), 0xff9a8a);
        else line("Left controller Menu button > Choose game", 0xd0e0ff);
        if (!status.empty()) line(status, 0xffd27f);
        uploadTextureRGBA(idleTex, kIdleW, kIdleH, c.px.data());
    }

    void uploadEmuFrame(const uint32_t* px, int w, int h) {
        if (!px || w <= 0 || h <= 0) { haveFrame = false; return; }
        if (w != texW || h != texH || !emuTex) {
            if (emuTex) glDeleteTextures(1, &emuTex);
            glGenTextures(1, &emuTex);
            glBindTexture(GL_TEXTURE_2D, emuTex);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_SRGB8_ALPHA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            if (settings.smoothPicture) {
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                if (anisotropy) glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, 4.0f);
            } else {
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            }
            texW = w;
            texH = h;
        } else {
            glBindTexture(GL_TEXTURE_2D, emuTex);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);
        }
        // Mipmaps stop the picture shimmering when the screen is far away or seen at an angle.
        if (settings.smoothPicture) glGenerateMipmap(GL_TEXTURE_2D);
        haveFrame = true;
    }

    // ---------------------------------------------------------------------
    void update(XrTime t) {
        float dt = lastTime ? std::min(0.1f, (float)((t - lastTime) * 1e-9)) : 0.0f;
        lastTime = t;

        if (!appliedRefresh && xr.sessionRunning()) {
            if (float r = pickRefresh()) xr.requestRefreshRate(r);
            appliedRefresh = true;
        }
        if (xr.headValid && (!homePlaced || xr.consumeSpaceChanged())) {
            recenter();
            standingHeight = xr.head.p.y;
        }
        // Coming back from the permission prompt or the system menu: refresh the folder list.
        bool focused = xr.focused();
        if (focused && !wasFocused && active == &folderP) buildFolderItems();
        wasFocused = focused;

        if (xr.headValid && pendingOpen != Pending::None) {
            Pending p = pendingOpen;
            pendingOpen = Pending::None;
            if (p == Pending::Library) openPanel(libP);
            else openFolderBrowser(p == Pending::BiosFolder);
        }

        for (int h = 0; h < 2; ++h) {
            HandInput& in = xr.hands[h];
            HandState& s = hands[h];
            bool trig = s.trig ? in.trigger > 0.35f : in.trigger > 0.6f;
            bool grip = s.grip ? in.grip > 0.35f : in.grip > 0.6f;
            s.trigEdge = trig && !s.trig;
            s.gripEdge = grip && !s.grip;
            s.trig = trig;
            s.grip = grip;
            s.aim = in.aim;
            s.aim.q = in.aim.q * Quat::axisAngle({1, 0, 0}, -settings.gunAngleDeg * kDeg);
        }
        bool menuBtn = xr.hands[0].menu;
        if (menuBtn && !hands[0].menu) {
            if (active) closePanels();
            else if (moveScreen) moveScreen = false;
            else openPanel(menuP);
        }
        hands[0].menu = menuBtn;

        // Player-driven movement only (off by default).
        if (xr.headValid && !active && !moveScreen) {
            Vec3 f = xr.head.q.rotate({0, 0, -1});
            f = normalize(Vec3(f.x, 0, f.z));
            Vec3 r = cross(f, {0, 1, 0});
            if (settings.stickMove) {
                Vec2 st = xr.hands[0].stick;
                if (std::fabs(st.x) > 0.2f || std::fabs(st.y) > 0.2f)
                    home.p = home.p - (r * st.x + f * st.y) * (settings.moveSpeed * dt);
            }
            if (settings.snapTurnDeg) {
                float sx = xr.hands[1].stick.x;
                bool flick = std::fabs(sx) > 0.75f;
                if (flick && !hands[1].stickFlick) {
                    Quat q = Quat::axisAngle({0, 1, 0}, (sx > 0 ? 1.0f : -1.0f) * settings.snapTurnDeg * kDeg);
                    Vec3 pivot{xr.head.p.x, 0, xr.head.p.z};
                    home = Pose{q, pivot - q.rotate(pivot)} * home;
                }
                hands[1].stickFlick = std::fabs(sx) > 0.4f && (flick || hands[1].stickFlick);
            }
        }

        // Move-screen mode: the screen rides the right-hand ray and turns to face you.
        if (moveScreen && xr.hands[1].aimValid && xr.headValid) {
            moveDist = std::clamp(moveDist + xr.hands[1].stick.y * 2.0f * dt, 0.8f, 12.0f);
            settings.screenWidth = std::clamp(settings.screenWidth + xr.hands[0].stick.y * 1.0f * dt, 0.6f, 10.0f);
            Vec3 o = xr.hands[1].aim.p, d = xr.hands[1].aim.q.rotate({0, 0, -1});
            Vec3 c = o + d * moveDist;
            setScreenFromStage(c, xr.head.p - c);
            if (hands[1].trigEdge || hands[0].trigEdge) {
                moveScreen = false;
                saveSettings();
                xr.haptic(1, 0.4f, 0.05f);
            }
        }
        updateScreenRect();

        InputFrame frame{};
        if (active) active->hovered = -1;

        for (int h = 0; h < 2; ++h) {
            HandState& s = hands[h];
            HandInput& in = xr.hands[h];
            s.gunOnScreen = false;
            s.pointing = false;
            s.rayLen = 3.0f;
            if (!in.aimValid) continue;
            Vec3 o = s.aim.p, d = s.aim.q.rotate({0, 0, -1});
            bool isGun = h == 1 || settings.player2Gun;
            int port = h == 1 ? 0 : 1;

            if (active) {
                int side = 0;
                float tHit = 0;
                int row = active->pick(o, d, side, tHit);
                if (row >= 0) {
                    s.pointing = true;
                    s.rayLen = tHit;
                    active->hovered = row;
                    if (s.trigEdge || s.gripEdge) {
                        xr.haptic(h, 0.3f, 0.02f);
                        active->activate(row, side);  // may close or swap panels
                        if (!active) break;
                    }
                }
                continue;
            }
            if (moveScreen || !isGun) continue;

            GunState& g = frame.gun[port];
            float t, u, v;
            if (screen.hit(o, d, t, u, v)) {
                s.gunOnScreen = true;
                s.hit = o + d * t;
                s.rayLen = t;
                g.offscreen = false;
                g.x = (int16_t)std::clamp(u * 32767.0f, -32767.0f, 32767.0f);
                g.y = (int16_t)std::clamp(-v * 32767.0f, -32767.0f, 32767.0f);
            } else {
                g.offscreen = true;
            }
            g.trigger = s.trig;
            g.reload = s.grip;
            g.auxA = in.primary;
            g.auxB = in.secondary;
            if (s.trigEdge && emu.running()) xr.haptic(h, 0.55f, 0.04f);
        }

        if (settings.physicalDuck && emu.running() && xr.headValid) {
            bool ducking = xr.head.p.y < standingHeight - settings.duckDepthCm / 100.0f;
            bool press = settings.coverHoldToHide ? ducking : !ducking;
            if (press) (settings.coverButton ? frame.gun[0].auxB : frame.gun[0].auxA) = true;
        }

        bool paused = active == &menuP || !focused;
        emu.setPaused(paused);
        emu.submitInput(frame);
        if (!paused) {
            grantAcc += emu.fps() / std::max(30.0, xr.displayHz);
            int n = (int)grantAcc;
            grantAcc -= n;
            emu.grantFrames(n);
        } else {
            grantAcc = 0;
        }

        emu.fetchFrame(emuSeq, [this](const uint32_t* px, int w, int h) { uploadEmuFrame(px, w, h); });
        if (!emu.running()) haveFrame = false;

        updateIdleScreen();
        if (active) active->redraw();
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
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        glUseProgram(shader.prog);
        glUniform1i(shader.uTex, 0);

        Mat4 vp = proj * view;
        Vec3 lp = xr.head.p + Vec3(0, 0.6f, 0);
        glUniform3f(shader.uLightPos, lp.x, lp.y, lp.z);
        glUniform3f(shader.uLightCol, 1.2f, 1.15f, 1.1f);
        glUniform3f(shader.uAmbient, 0.22f, 0.22f, 0.26f);
        float glow = haveFrame ? 0.5f : 0.2f;
        Vec3 sl = screen.center + screen.normal * 0.5f;
        glUniform3f(shader.uScreenLight, 0.6f * glow, 0.65f * glow, 0.8f * glow);
        glUniform3f(shader.uScreenLightPos, sl.x, sl.y, sl.z);

        if (settings.floorGrid) drawMesh(scene.grid, vp, Mat4::fromPose(home));

        // Thin dark border so the screen edge reads against black even on dark scenes.
        const Rect3& r = screen;
        drawMesh(scene.unitQuad, vp,
                 basisMat(r.center - r.normal * 0.004f, r.right, r.up, r.normal, r.hw * 2 + 0.03f, r.hh * 2 + 0.03f, 1),
                 0, 1, moveScreen ? srgb(0xffc857) : srgb(0x181a20));
        Mat4 screenM = basisMat(r.center, r.right, r.up, r.normal, r.hw * 2, r.hh * 2, 1);
        if (haveFrame) {
            Mat4 mvp = vp * screenM;
            glUniformMatrix4fv(shader.uMVP, 1, GL_FALSE, mvp.m);
            glUniformMatrix4fv(shader.uModel, 1, GL_FALSE, screenM.m);
            glUniform1i(shader.uScreenMode, 1);
            glUniform1f(shader.uScanlines, settings.scanlines ? 1.0f : 0.0f);
            glUniform1f(shader.uLines, (float)texH);
            glUniform2f(shader.uUvScale, 1.0f, 1.0f);
            glUniform4f(shader.uTint, 0, 0, 0, 0);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, emuTex);
            scene.unitQuad.draw();
            glUniform1i(shader.uScreenMode, 0);
        } else {
            drawMesh(scene.unitQuad, vp, screenM, idleTex);
        }

        for (int h = 0; h < 2; ++h) {
            const HandInput& in = xr.hands[h];
            const HandState& s = hands[h];
            if (!in.aimValid) continue;
            bool isGun = h == 1 || settings.player2Gun;
            Mat4 gunM = Mat4::fromPose(s.aim);
            Color pc = h == 1 ? srgb(0x5fa8ff) : srgb(0xffb347);
            if (isGun) {
                drawMesh(scene.gunMesh[h == 1 ? 0 : 1], vp, gunM);
            } else {
                Mat4 remote = gunM * basisMat({0, 0, 0.02f}, {1, 0, 0}, {0, 1, 0}, {0, 0, 1}, 0.035f, 0.025f, 0.11f);
                drawMesh(scene.unitBox, vp, remote, 0, 1, srgb(0x3a3a44));
            }
            bool moving = moveScreen && h == 1;
            bool showRay = s.pointing || moving || (isGun && settings.laser && !active);
            if (showRay) {
                float len = moving ? moveDist : s.rayLen;
                Mat4 beam = gunM * basisMat({0, 0, -len / 2}, {1, 0, 0}, {0, 1, 0}, {0, 0, 1}, 0.0025f, 0.0025f, len);
                drawMesh(scene.unitBox, vp, beam, 0, 1,
                         s.pointing ? srgb(0xffffff) : moving ? srgb(0xffc857) : srgb(0xff3030));
            }
            if (isGun && settings.crosshair && s.gunOnScreen && !active && !moveScreen) {
                Vec3 c = s.hit + r.normal * 0.004f;
                drawMesh(scene.unitQuad, vp, basisMat(c, r.right, r.up, r.normal, 0.04f, 0.006f, 1), 0, 1, pc);
                drawMesh(scene.unitQuad, vp, basisMat(c, r.right, r.up, r.normal, 0.006f, 0.04f, 1), 0, 1, pc);
            }
        }

        if (active) drawMesh(active->quad, vp, Mat4::identity(), active->texture());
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
        app->emu.start({app->libDir, app->biosDir(), app->savesDir});
        app->applyCoreOptions();
        if (app->settings.gamesDir.empty()) {
            app->firstRun = true;
            app->pendingOpen = App::Pending::GamesFolder;
        } else {
            app->pendingOpen = App::Pending::Library;
        }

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
    while (!a->destroyRequested) {
        int events;
        android_poll_source* src;
        if (ALooper_pollOnce(-1, nullptr, &events, (void**)&src) >= 0 && src) src->process(a, src);
    }
    delete app;
}
