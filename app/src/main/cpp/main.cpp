// EmuGun VR - play light gun games from emulated consoles on a screen floating in the dark.
#include "gfx.h"
#include "library.h"
#include "log.h"
#include "panel.h"
#include "retro_host.h"
#include "scene.h"
#include "settings.h"
#include "net.h"
#include "storage.h"
#include "text.h"
#include "upscale.h"
#include "xr_app.h"

#include <GLES2/gl2ext.h>
#include <android/native_activity.h>
#include <android/asset_manager.h>
#include <android/input.h>
#include <android_native_app_glue.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <chrono>
#include <functional>
#include <set>
#include <string>
#include <sys/stat.h>
#include <dirent.h>
#include <unistd.h>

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

    std::string baseDir, appGamesDir, appBiosDir, savesDir, settingsPath, libDir, marksPath, cachePath;
    std::vector<GameEntry> games;
    GunMarks marks;
    GameEntry current;        // game currently loaded (for per-system settings)
    bool haveCurrent = false;
    std::vector<int> libIndex; // library rows -> games index

    Panel menuP, libP, folderP, netP, foldersP;
    Keypad keypad;
    Panel* active = nullptr;
    enum class Pending { None, Library, GamesFolder, BiosFolder, BiosFolders } pendingOpen = Pending::None;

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
    int texW = 0, texH = 0, swW = 0, swH = 0;
    bool haveFrame = false, anisotropy = false;
    bool frameHw = false;      // current picture came from the HD (GPU) renderer
    UpscalePipeline upscale;
    bool upscaled = false;     // picture went through a pixel-art upscaler this frame
    int baseW = 0, baseH = 0;  // picture size before upscaling
    GLuint hwTex = 0;          // owned by the emulator thread
    int lastGame = -1;
    uint64_t emuSeq = 0;
    std::string idleKey;
    double grantAcc = 0;

    // Aim calibration wizard: 0 off, 1 first marker, 2 second marker
    int calStep = 0;
    bool calOffered = false;  // calibration offered for the game that's starting
    bool calHaveShot = false;     // phase: false = shoot the marker, true = point at the hit mark
    float calShotU = 0, calShotV = 0;
    std::vector<float> calPS_U, calPS_V, calPG_U, calPG_V;  // pairs: sent vs where the game marked it
    bool calZone[2] = {false, false};                       // top-left, bottom-right done
    bool calRightOk = false, calLeftOk = false;              // for the live checklist
    static int calZoneOf(float u, float v) {
        if (u < -0.25f && v > 0.25f) return 0;
        if (u > 0.25f && v < -0.25f) return 1;
        return -1;
    }
    bool calRawValid = false;
    float calRawU = 0, calRawV = 0;  // where the right gun points right now (no calibration)
    GLuint calTex = 0;
    std::string calKey;
    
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
        AAssetManager* am = android->activity->assetManager;
        upscale.setReader([am](const std::string& path, std::string& data) {
            AAsset* a = AAssetManager_open(am, path.c_str(), AASSET_MODE_BUFFER);
            if (!a) return false;
            const void* buf = AAsset_getBuffer(a);
            off_t len = AAsset_getLength(a);
            if (buf) data.assign((const char*)buf, (size_t)len);
            AAsset_close(a);
            return buf != nullptr;
        });
        marksPath = baseDir + "/gun_games.txt";
        cachePath = baseDir + "/scan_cache.txt";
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

    // Emulators take one system folder, so the BIOS folders (and the app's own bios folder) are
    // merged into <data>/system: files are copied over when new or changed. Earlier folders win.
    std::string systemDir;
    std::string biosDir() const { return systemDir; }

    void syncBios() {
        systemDir = baseDir + "/system";
        mkdir(systemDir.c_str(), 0775);
        std::vector<std::string> sources = settings.biosDirs;
        sources.push_back(appBiosDir);
        std::set<std::string> wanted;
        uint64_t total = 0;
        std::function<void(const std::string&, const std::string&, int)> copyDir =
            [&](const std::string& src, const std::string& rel, int depth) {
                DIR* d = opendir(src.c_str());
                if (!d) return;
                while (dirent* e = readdir(d)) {
                    std::string n = e->d_name;
                    if (n.empty() || n[0] == '.') continue;
                    std::string from = src + "/" + n, relName = rel.empty() ? n : rel + "/" + n;
                    struct stat st;
                    if (stat(from.c_str(), &st) != 0) continue;
                    if (S_ISDIR(st.st_mode)) {
                        if (depth < 1) {  // one level of subfolders (some emulators keep BIOS in e.g. "dc/")
                            mkdir((systemDir + "/" + relName).c_str(), 0775);
                            copyDir(from, relName, depth + 1);
                        }
                        continue;
                    }
                    if (!S_ISREG(st.st_mode) || st.st_size > (32 << 20) || wanted.count(relName)) continue;
                    if (total + (uint64_t)st.st_size > (512ull << 20)) continue;
                    total += (uint64_t)st.st_size;
                    wanted.insert(relName);
                    std::string to = systemDir + "/" + relName;
                    struct stat dt;
                    if (stat(to.c_str(), &dt) == 0 && dt.st_size == st.st_size && dt.st_mtime >= st.st_mtime) continue;
                    FILE* in = std::fopen(from.c_str(), "rb");
                    FILE* out = in ? std::fopen(to.c_str(), "wb") : nullptr;
                    if (in && out) {
                        char buf[65536];
                        size_t k;
                        while ((k = std::fread(buf, 1, sizeof(buf), in)) > 0) std::fwrite(buf, 1, k, out);
                    }
                    if (out) std::fclose(out);
                    if (in) std::fclose(in);
                }
                closedir(d);
            };
        for (auto& s : sources) copyDir(s, "", 0);
        // Remove copies whose source folder was removed. Only files this app copied are touched
        // (listed in .emugun-copied), in case an emulator keeps its own files here.
        std::string manifest = systemDir + "/.emugun-copied";
        if (FILE* f = std::fopen(manifest.c_str(), "r")) {
            char line[1024];
            while (std::fgets(line, sizeof(line), f)) {
                std::string n = line;
                while (!n.empty() && (n.back() == '\n' || n.back() == '\r')) n.pop_back();
                if (!n.empty() && n.find("..") == std::string::npos && !wanted.count(n)) unlink((systemDir + "/" + n).c_str());
            }
            std::fclose(f);
        }
        if (FILE* f = std::fopen(manifest.c_str(), "w")) {
            for (auto& n : wanted) std::fprintf(f, "%s\n", n.c_str());
            std::fclose(f);
        }
        emu.setSystemDir(systemDir);
    }

    int stateSlot = 1;  // 0..9
    mutable std::string stateLabelCache;
    mutable int stateLabelSlot = -1;
    mutable double stateLabelTime = 0;
    std::string stateLabel() const {
        if (!haveCurrent || !emu.running()) return std::to_string(stateSlot);
        double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        if (stateLabelSlot == stateSlot && now - stateLabelTime < 1.0) return stateLabelCache;
        stateLabelSlot = stateSlot;
        stateLabelTime = now;
        std::string s = std::to_string(stateSlot);
        struct stat st;
        std::string p = emu.resolveStateFile(stateSlot);
        if (p.empty() || stat(p.c_str(), &st) != 0) return stateLabelCache = s + ": empty";
        char t[32];
        std::strftime(t, sizeof(t), "%b %d %H:%M", std::localtime(&st.st_mtime));
        return stateLabelCache = s + ": " + t;
    }

    std::string biosLabel() const {
        if (settings.biosDirs.empty()) return "built-in";
        if (settings.biosDirs.size() == 1) return shortPath(settings.biosDirs[0]);
        return std::to_string(settings.biosDirs.size()) + " folders";
    }

    void initGraphics() {
        shader.build();
        scene.init();
        menuP.init(18);
        libP.init(14, true);
        libP.onTab = [this](int t) {
            if (t >= 0 && t < (int)libTabs.size()) settings.libTab = (int)libTabs[t];
            saveSettings();
            buildLibrary();
        };
        folderP.init(16);
        netP.init(10);
        foldersP.init(10);
        keypad.init();
        keypad.onJoin = [this](const std::string& ip) {
            if (ip.empty()) return;
            settings.netLastIp = ip;
            saveSettings();
            keypad.open = false;
            emu.netJoin(ip);
            openPanel(netP);
        };
        buildNetPanel();
        idleTex = makeTexture(kIdleW, kIdleH, true, true);
        const char* ext = (const char*)glGetString(GL_EXTENSIONS);
        anisotropy = ext && std::strstr(ext, "GL_EXT_texture_filter_anisotropic");
        buildMenu();
    }

    void saveSettings() { settings.save(settingsPath); }

    // Light-sensing guns (everything but the PS1 GunCon/Justifier, which report coordinates the
    // game then interprets): the emulator's own crosshair is the truth for calibration.
    bool beamGun() const { return haveCurrent && current.system != System::PS1; }
    bool emuCrosshair() const { return beamGun() && (calStep || settings.emuCrosshair); }

    void applyCoreOptions() {
        const Settings& S = settings;
        // Classic (PCSX ReARMed)
        emu.setOption("pcsx_rearmed_gunconadjustx", "0");
        emu.setOption("pcsx_rearmed_gunconadjusty", "0");
        // Show the game's own idea of the aim point while calibrating (Classic core).
        emu.setOption("pcsx_rearmed_crosshair1", "disabled");
        emu.setOption("pcsx_rearmed_neon_enhancement_enable", S.resScale >= 2 ? "enabled" : "disabled");
        emu.setOption("pcsx_rearmed_dithering", S.trueColor ? "disabled" : "enabled");
        // HD (SwanStation)
        const char* filters[] = {"Nearest", "Bilinear", "JINC2", "xBR"};
        emu.setOption("swanstation_GPU_Renderer", "Auto");
        emu.setOption("swanstation_GPU_ResolutionScale", std::to_string(std::clamp(S.resScale, 1, 5)));
        emu.setOption("swanstation_GPU_PGXPEnable", S.pgxp ? "true" : "false");
        emu.setOption("swanstation_GPU_PGXPCulling", "true");
        emu.setOption("swanstation_GPU_PGXPTextureCorrection", "true");
        emu.setOption("swanstation_GPU_TextureFilter", filters[std::clamp(S.texFilter, 0, 3)]);
        emu.setOption("swanstation_GPU_TrueColor", S.trueColor ? "true" : "false");
        emu.setOption("swanstation_GPU_MSAA", std::to_string(S.msaa == 4 ? 4 : S.msaa == 2 ? 2 : 1));
        emu.setOption("swanstation_Display_AspectRatio", "4:3");
        const char* crops[] = {"Overscan", "None", "Borders"};
        emu.setOption("swanstation_Display_CropMode", crops[std::clamp(S.hdCrop, 0, 2)]);
        emu.setOption("swanstation_Display_ShowOSDMessages", "false");
        // The HD core's own reticle shows its position, not where the game reads the shot,
        // so it's misleading; ours shows where you're really pointing.
        emu.setOption("swanstation_Controller_ShowCrosshair", "false");
        // Genesis Plus GX (Master System / Genesis / Sega CD), FCEUmm (NES) and Beetle Saturn emulate
        // the gun's light sensing, so the crosshair they draw is exactly where the game sees the shot.
        // It's shown while calibrating, and during play if "Emulator crosshair" is on.
        bool cross = emuCrosshair();
        emu.setOption("genesis_plus_gx_gun_input", "lightgun");
        emu.setOption("genesis_plus_gx_gun_cursor", cross ? "enabled" : "disabled");
        emu.setOption("fceumm_zapper_mode", "clightgun");
        emu.setOption("fceumm_show_crosshair", cross ? "enabled" : "disabled");
        emu.setOption("beetle_saturn_virtuagun_input", "Lightgun");
        // "Fast": lighter CPU cache emulation (Policenauts otherwise gets the CPU-heavy full mode)
        // and the two SH-2 CPUs kept in step every 8 cycles instead of every instruction.
        emu.setOption("beetle_saturn_cpucache_emumode", settings.saturnFastCache ? "data" : "auto");
        emu.setOption("beetle_saturn_sh2_interleave", settings.saturnFastCache ? "8" : "exact");
        emu.setOption("beetle_saturn_virtuagun_crosshair", cross ? "Cross" : "Off");
        // Red in both ports, so it can't be mistaken for EmuGun's own (blue/orange) crosshair.
        emu.setOption("beetle_saturn_crosshair_color_p1", "red");
        emu.setOption("beetle_saturn_crosshair_color_p2", "red");
    }

    bool biosPresent() {
        std::string d = biosDir();
        for (const char* b : {"scph5500.bin", "scph5501.bin", "scph5502.bin", "scph1001.bin", "scph7001.bin",
                              "scph7502.bin", "scph101.bin", "psxonpsp660.bin", "ps1_rom.bin"}) {
            struct stat st;
            if (stat((d + "/" + b).c_str(), &st) == 0) return true;
        }
        return storage::countBiosFiles(d) > 0;
    }

    bool hdUsable() { return emu.coreAvailable("swanstation") && biosPresent(); }
    bool usingHd() { return settings.renderer == 1 && hdUsable(); }

    void rescan() {
        marks.load(marksPath);
        games.clear();
        std::set<std::string> seen;
        for (auto& dir : settings.gamesDirs) {
            // One scan cache per folder, so folders don't overwrite each other's cache.
            std::string cache = cachePath + "." + std::to_string(std::hash<std::string>{}(dir));
            for (auto& g : scanGames(dir, cache, marks))
                if (seen.insert(g.path).second) games.push_back(g);
        }
        groupDiscs(games);  // after all folders: discs may be in different games folders
        std::stable_sort(games.begin(), games.end(), [](const GameEntry& a, const GameEntry& b) {
            if (a.system != b.system) return a.system < b.system;
            std::string x = a.title, y = b.title;
            for (auto& c : x) c = (char)std::tolower((unsigned char)c);
            for (auto& c : y) c = (char)std::tolower((unsigned char)c);
            return x < y;
        });
        LOGI("found %zu games in %zu folders", games.size(), settings.gamesDirs.size());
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
        keypad.open = false;
        p.placeInFront(xr.head.p, xr.head.q.rotate({0, 0, -1}), 0.85f);
        p.markDirty();
    }
    void closePanels() {
        if (active) active->open = false;
        active = nullptr;
        keypad.open = false;
    }

    // ---- online play --------------------------------------------------------
    bool online() const { return emu.netState() != RetroHost::NetState::Off; }

    void buildNetPanel() {
        std::vector<PanelItem> items = {
            {"Host a game (you are player 1)", {}, [this](int) { emu.netHost(); }},
            {"Join a game (you are player 2)...", {}, [this](int) {
                 closePanels();
                 keypad.text = settings.netLastIp;
                 keypad.open = true;
                 keypad.placeInFront(xr.head.p, xr.head.q.rotate({0, 0, -1}), 0.8f);
             }},
            {"Choose the game (host)", {}, [this](int) {
                 if (!emu.netIsHost()) { emu.setStatus("Player 1 (the host) chooses the game."); return; }
                 openPanel(libP);
             }},
            {"Leave online play", {}, [this](int) { emu.netLeave(); }},
            {"Ping", [this] {
                 int p = emu.netPingMs();
                 return emu.netState() == RetroHost::NetState::Off ? std::string("-") : std::to_string(p) + " ms";
             },
             [](int) {}},
            {"This headset: " + [] {
                 std::string a;
                 for (auto& ip : net::localAddresses()) a += (a.empty() ? "" : ", ") + ip;
                 return a.empty() ? std::string("no network") : a;
             }(), {}, {}},
            {"Over the internet: host forwards UDP port 7845", {}, {}},
        };
        netP.title = "ONLINE PLAY";
        netP.setItems(std::move(items));
    }

    // Guest: player 1 chose a game; find our identical copy by its content fingerprint.
    void handleNetStart() {
        net::StartInfo st;
        if (!emu.netTakeStart(st)) return;
        if (!emu.coreAvailable(st.core)) { emu.netRefuse("player 2's app is missing the " + st.core + " core"); return; }
        if (st.core == "swanstation" && !biosPresent()) { emu.netRefuse("player 2 has no BIOS for the HD renderer"); return; }
        std::vector<size_t> order;
        for (size_t i = 0; i < games.size(); ++i)
            if (games[i].title == st.title) order.insert(order.begin(), i);
            else order.push_back(i);
        for (size_t i : order) {
            uint64_t size = 0;
            uint64_t h = contentHash(games[i].path, size);
            if (h == st.gameHash && size == st.gameSize) {
                GameEntry g = games[i];
                resolveCore(g, st.core == "swanstation");
                g.core = st.core;
                current = g;
                haveCurrent = true;
                syncBios();
                applyCoreOptions();
                if (xr.headValid) standingHeight = xr.head.p.y;
                haveFrame = false;
                emu.netAccept(g);
                closePanels();
                return;
            }
        }
        emu.netRefuse("player 2 doesn't have the exact same copy of " + st.title);
    }

    std::vector<System> libTabs;

    void buildLibrary() {
        // Tabs: systems that have something to show.
        int counts[(int)System::Count] = {};
        for (auto& g : games)
            if (settings.showAllGames || g.gunGame) counts[(int)g.system]++;
        libTabs.clear();
        std::vector<std::string> names;
        for (int s = 0; s < (int)System::Count; ++s)
            if (counts[s]) {
                libTabs.push_back((System)s);
                names.push_back(std::string(systemShort((System)s)) + " " + std::to_string(counts[s]));
            }
        int tab = 0;
        for (size_t i = 0; i < libTabs.size(); ++i)
            if ((int)libTabs[i] == settings.libTab) tab = (int)i;
        libP.tabs = names;
        libP.activeTab = tab;

        std::vector<PanelItem> items;
        items.push_back({"Show all games", [this] { return std::string(settings.showAllGames ? "On" : "Gun games"); },
                         [this](int) {
                             settings.showAllGames = !settings.showAllGames;
                             saveSettings();
                             buildLibrary();
                         }});
        libIndex.clear();
        if (settings.gamesDirs.empty()) {
            items.push_back({"Pick your games folder...", {}, [this](int) { openFolderBrowser(false); }});
        } else if (libTabs.empty()) {
            items.push_back({games.empty() ? std::string("No games found in your folders")
                                           : "No light gun games found - try Show all games", {}, {}});
            items.push_back({"Pick a different folder...", {}, [this](int) { openFolderBrowser(false); }});
            items.push_back({"Rescan", {}, [this](int) { rescan(); }});
        } else {
            System sys = libTabs[tab];
            for (size_t i = 0; i < games.size(); ++i) {
                const GameEntry& g = games[i];
                if (g.system != sys || !(settings.showAllGames || g.gunGame)) continue;
                // Left part of the row plays; the right part marks / unmarks it as a gun game.
                items.push_back({g.title,
                                 [this, i] {
                                     const GameEntry& e = games[i];
                                     if (e.gunGame) return std::string(gunName(e.gun)) + (e.marked ? "*" : "");
                                     return std::string("+ gun");
                                 },
                                 [this, i](int side) {
                                     if (side > 0 && (games[i].marked || !games[i].gunGame)) toggleMark(i);
                                     else loadGame(i);
                                 }});
            }
        }
        libP.title = "CHOOSE A GAME";
        libP.footer = settings.showAllGames ? "Right side of a row: mark / unmark as a gun game"
                                            : "Games from " + foldersLabel();
        libP.setItems(std::move(items));
    }

    std::string foldersLabel() const {
        size_t n = settings.gamesDirs.size();
        if (n == 0) return "none";
        if (n == 1) return shortPath(settings.gamesDirs[0]);
        return std::to_string(n) + " folders";
    }

    // Games folders: add as many as you like; the right side of a row removes it.
    void buildFoldersPanel() {
        std::vector<PanelItem> items;
        items.push_back({"+ Add a folder...", {}, [this](int) { openFolderBrowser(false); }});
        for (size_t i = 0; i < settings.gamesDirs.size(); ++i) {
            std::string d = settings.gamesDirs[i];
            items.push_back({shortPath(d), [] { return std::string("remove"); },
                             [this, d](int side) {
                                 if (side < 0) return;
                                 auto& v = settings.gamesDirs;
                                 v.erase(std::remove(v.begin(), v.end(), d), v.end());
                                 saveSettings();
                                 rescan();
                                 buildFoldersPanel();
                             }});
        }
        items.push_back({"Rescan all folders", {}, [this](int) { rescan(); emu.setStatus("Rescanned: " + std::to_string(games.size()) + " games"); }});
        foldersP.title = "GAMES FOLDERS";
        foldersP.footer = "Each folder is searched two levels deep.";
        foldersP.setItems(std::move(items));
    }

    // Every disc of the running game's system the app knows of (the library, plus the folders
    // around the current disc), to put in the drive by hand: works whatever the files are called.
    void buildDiscPicker() {
        buildDiscPicker("INSERT DISC", "Pick the disc the game asks for. It's remembered for next time.",
                        [this](const std::string& p) {
                            emu.insertDisc(p);
                            closePanels();
                        });
    }

    // "Set up discs...": the player says which file is disc 1, 2, 3... Every disc shares disc 1's
    // game save and RAM cartridge; save states are kept per disc.
    std::vector<std::string> setupDiscs;
    static std::string discLabel(const std::string& p) {
        std::string dir = p.substr(0, p.find_last_of('/'));
        return dir.substr(dir.find_last_of('/') + 1) + " : " + p.substr(p.find_last_of('/') + 1);
    }

    void buildDiscSetup() {
        std::vector<PanelItem> items;
        for (size_t i = 0; i < setupDiscs.size(); ++i) {
            items.push_back({"Disc " + std::to_string(i + 1) + ": " + discLabel(setupDiscs[i]), {}, [this, i](int) {
                                 buildDiscPicker("DISC " + std::to_string(i + 1), "Pick the file for this disc.",
                                                 [this, i](const std::string& p) {
                                                     setupDiscs[i] = p;
                                                     buildDiscSetup();
                                                 });
                             }});
        }
        items.push_back({"+ Add disc " + std::to_string(setupDiscs.size() + 1) + "...", {}, [this](int) {
                             buildDiscPicker("DISC " + std::to_string(setupDiscs.size() + 1), "Pick the file for this disc.",
                                             [this](const std::string& p) {
                                                 setupDiscs.push_back(p);
                                                 buildDiscSetup();
                                             });
                         }});
        if (setupDiscs.size() > 1)
            items.push_back({"Remove disc " + std::to_string(setupDiscs.size()), {}, [this](int) {
                                 setupDiscs.pop_back();
                                 buildDiscSetup();
                             }});
        items.push_back({"Done: restart the game with these discs", {}, [this](int) {
                             emu.setDiscList(setupDiscs);
                             closePanels();
                         }});
        foldersP.title = "SET UP DISCS";
        foldersP.footer = "All discs share one game save and RAM cartridge. States are per disc.";
        foldersP.setItems(std::move(items));
    }

    void buildDiscPicker(const std::string& title, const std::string& footer,
                         std::function<void(const std::string&)> onPick) {
        std::set<std::string> found;
        for (auto& g : games) {
            if (g.system != current.system) continue;
            found.insert(g.path);
            for (auto& d : g.discs) found.insert(d);
        }
        std::function<void(const std::string&, int)> scan = [&](const std::string& dir, int depth) {
            DIR* d = opendir(dir.c_str());
            if (!d) return;
            while (dirent* e = readdir(d)) {
                std::string n = e->d_name;
                if (n.empty() || n[0] == '.') continue;
                std::string p = dir + "/" + n;
                struct stat st;
                if (stat(p.c_str(), &st) != 0) continue;
                if (S_ISDIR(st.st_mode)) {
                    if (depth < 2) scan(p, depth + 1);
                    continue;
                }
                std::string ext = n.substr(n.find_last_of('.') + 1);
                for (auto& c : ext) c = (char)std::tolower((unsigned char)c);
                if (ext == "cue" || ext == "chd" || ext == "ccd" || ext == "toc") found.insert(p);
            }
            closedir(d);
        };
        std::string here = current.path.substr(0, current.path.find_last_of('/'));
        scan(here.substr(0, here.find_last_of('/')), 0);  // the folder above the disc's folder

        std::vector<PanelItem> items;
        for (auto& p : found) {
            std::string dir = p.substr(0, p.find_last_of('/'));
            std::string label = dir.substr(dir.find_last_of('/') + 1) + " : " + p.substr(p.find_last_of('/') + 1);
            if (p == current.path) label = "* " + label;
            items.push_back({label, {}, [onPick, p](int) { onPick(p); }});
        }
        if (items.empty()) items.push_back({"No other discs found", {}, [](int) {}});
        foldersP.title = title;
        foldersP.footer = footer;
        foldersP.setItems(std::move(items));
    }

    // Save files (.bkr / .srm / .bcr / .sav) in Download and the games folders, to use for the
    // running game: e.g. a Policenauts save made in another emulator.
    void buildSaveImporter() {
        std::set<std::string> found;
        std::function<void(const std::string&, int)> scan = [&](const std::string& dir, int depth) {
            if (dir == savesDir) return;
            DIR* d = opendir(dir.c_str());
            if (!d) return;
            while (dirent* e = readdir(d)) {
                std::string n = e->d_name;
                if (n.empty() || n[0] == '.') continue;
                std::string p = dir + "/" + n;
                struct stat st;
                if (stat(p.c_str(), &st) != 0) continue;
                if (S_ISDIR(st.st_mode)) {
                    if (depth < 2) scan(p, depth + 1);
                    continue;
                }
                std::string l = n;
                for (auto& c : l) c = (char)std::tolower((unsigned char)c);
                auto ends = [&](const char* s) {
                    size_t k = std::strlen(s);
                    return l.size() >= k && l.compare(l.size() - k, k, s) == 0;
                };
                if (ends(".bkr") || ends(".bcr") || ends(".srm") || ends(".sav")) found.insert(p);
            }
            closedir(d);
        };
        scan("/sdcard/Download", 0);
        for (auto& d : settings.gamesDirs) scan(d, 0);

        std::vector<PanelItem> items;
        for (auto& p : found) {
            std::string dir = p.substr(0, p.find_last_of('/'));
            std::string label = p.substr(p.find_last_of('/') + 1) + " (" + dir.substr(dir.find_last_of('/') + 1) + ")";
            items.push_back({label, {}, [this, p](int) {
                                 emu.importSave(p);
                                 closePanels();
                             }});
        }
        if (items.empty()) items.push_back({"No save files in Download or your games folders", {}, [](int) {}});
        foldersP.title = "IMPORT SAVE";
        foldersP.footer = ".bkr/.srm = internal memory, .bcr = RAM cartridge. The game restarts.";
        foldersP.setItems(std::move(items));
    }

    void buildBiosFoldersPanel() {
        std::vector<PanelItem> items;
        items.push_back({"+ Add a folder...", {}, [this](int) { openFolderBrowser(true); }});
        for (size_t i = 0; i < settings.biosDirs.size(); ++i) {
            std::string d = settings.biosDirs[i];
            int n = storage::countBiosFiles(d);
            items.push_back({shortPath(d) + " (" + std::to_string(n) + ")", [] { return std::string("remove"); },
                             [this, d](int side) {
                                 if (side < 0) return;
                                 auto& v = settings.biosDirs;
                                 v.erase(std::remove(v.begin(), v.end(), d), v.end());
                                 saveSettings();
                                 syncBios();
                                 buildBiosFoldersPanel();
                             }});
        }
        items.push_back({"Reload BIOS files", {}, [this](int) {
                             syncBios();
                             emu.setStatus("BIOS files reloaded from " + biosLabel() + ".");
                         }});
        foldersP.title = "BIOS FOLDERS";
        foldersP.footer = "All folders are used together. Add one per system if you like.";
        foldersP.setItems(std::move(items));
    }

    void toggleMark(size_t i) {
        GameEntry& g = games[i];
        if (g.marked) {
            marks.marks.erase(g.path);
            g.marked = false;
            g.gunGame = false;  // (built-in list games never get here)
        } else {
            marks.marks[g.path] = g.gun;
            g.marked = g.gunGame = true;
        }
        marks.save(marksPath);
        buildLibrary();
    }

    uint16_t btKeys = 0, btAxes = 0;  // paired Bluetooth / USB gamepad (RetroPad bits)

    // The left controller works as the game's gamepad (stick = D-pad, X/Y/grip/trigger = buttons).
    bool leftPadActive() const {
        if (!haveCurrent || !emu.running() || calStep || settings.leftPad == 2) return false;
        if (settings.player2Gun && current.twoGuns && !online()) return false;  // left hand is player 2's gun
        return settings.leftPad == 1 || current.padGame;
    }

    uint16_t leftPadBits() const {
        const HandInput& in = xr.hands[0];
        auto bit = [](unsigned id) { return (uint16_t)(1u << id); };
        uint16_t b = 0;
        if (in.stick.y > 0.5f) b |= bit(RETRO_DEVICE_ID_JOYPAD_UP);
        if (in.stick.y < -0.5f) b |= bit(RETRO_DEVICE_ID_JOYPAD_DOWN);
        if (in.stick.x < -0.5f) b |= bit(RETRO_DEVICE_ID_JOYPAD_LEFT);
        if (in.stick.x > 0.5f) b |= bit(RETRO_DEVICE_ID_JOYPAD_RIGHT);
        // Bottom face button / confirm (Saturn A, PS1 Cross, NES B), the next one (Saturn B, PS1 Circle).
        if (in.primary) b |= bit(RETRO_DEVICE_ID_JOYPAD_B);
        if (in.secondary) b |= bit(RETRO_DEVICE_ID_JOYPAD_A);
        if (in.grip > 0.6f) b |= bit(RETRO_DEVICE_ID_JOYPAD_R);   // Saturn C
        if (in.trigger > 0.6f) b |= bit(RETRO_DEVICE_ID_JOYPAD_L);  // Saturn Z
        if (in.stickClick) b |= bit(RETRO_DEVICE_ID_JOYPAD_START);
        return b;
    }

    // Calibration / settings profile of the game that's running.
    int profileIdx() const {
        if (!haveCurrent) return frameHw ? 1 : 0;
        switch (current.system) {
        case System::PS1: return current.core == "swanstation" ? 1 : 0;
        case System::NES: return 2;
        case System::MasterSystem: return 3;
        case System::Genesis: return 4;
        case System::SegaCD: return 5;
        case System::Saturn: return 6;
        default: return 0;
        }
    }

    void loadGame(size_t i) {
        if (i >= games.size()) return;
        syncBios();
        if (xr.headValid) standingHeight = xr.head.p.y;
        GameEntry g = games[i];
        resolveCore(g, usingHd());
        if (!emu.coreAvailable(g.core)) {
            emu.setStatus(std::string("This build is missing the ") + systemName(g.system) + " emulator (" + g.core + ").");
            closePanels();
            return;
        }
        lastGame = (int)i;
        calOffered = false;
        current = g;
        haveCurrent = true;
        applyCoreOptions();
        if (online()) {
            if (!emu.netIsHost()) {
                emu.setStatus("Player 1 (the host) chooses the game.");
                closePanels();
                return;
            }
            if (emu.netState() == RetroHost::NetState::Hosting) {
                emu.setStatus("Wait for player 2 to join first.");
                return;
            }
            uint64_t size = 0;
            uint64_t h = contentHash(g.path, size);
            emu.netStartGame(g, h, size);
            haveFrame = false;
            closePanels();
            return;
        }
        emu.load(g, settings.player2Gun);
        haveFrame = false;
        idleKey.clear();
        closePanels();
    }

    void openFolderBrowser(bool bios) {
        browseBios = bios;
        std::string cur = bios ? (settings.biosDirs.empty() ? "" : settings.biosDirs.back())
                               : (settings.gamesDirs.empty() ? "" : settings.gamesDirs.back());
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
            if (!dir.empty() && dir != appBiosDir &&
                std::find(settings.biosDirs.begin(), settings.biosDirs.end(), dir) == settings.biosDirs.end())
                settings.biosDirs.push_back(dir);
            saveSettings();
            syncBios();
            closePanels();
            pendingOpen = firstRun ? Pending::Library : Pending::BiosFolders;
            firstRun = false;
        } else {
            if (std::find(settings.gamesDirs.begin(), settings.gamesDirs.end(), dir) == settings.gamesDirs.end())
                settings.gamesDirs.push_back(dir);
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
            items.push_back({"USE THIS FOLDER (" + std::to_string(n) + " light gun game" + (n == 1 ? "" : "s") + ")", {},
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
            {"Online play...", {}, [this](int) { buildNetPanel(); openPanel(netP); }},
            {"Resume", {}, [this](int) { closePanels(); }},
            {"Reset game", {}, [this](int) { emu.reset(); closePanels(); }},
            {"State slot", [this] { return stateLabel(); },
             [this](int d) { stateSlot = (stateSlot + (d < 0 ? 9 : 1)) % 10; }},
            {"Save state", {}, [this](int) {
                 if (!emu.running()) return;
                 emu.saveState(stateSlot);
                 closePanels();
             }},
            {"Load state", {}, [this](int) {
                 if (!emu.running()) return;
                 emu.loadState(stateSlot);
                 closePanels();
             }},
            {"Insert disc...", {}, [this](int) {
                 if (!emu.running()) return;
                 buildDiscPicker();
                 openPanel(foldersP);
             }},
            {"Set up discs...", {}, [this](int) {
                 if (!emu.running()) return;
                 setupDiscs = emu.discList();
                 if (setupDiscs.empty()) setupDiscs.push_back(current.path);
                 buildDiscSetup();
                 openPanel(foldersP);
             }},
            {"Import save file...", {}, [this](int) {
                 if (!emu.running()) return;
                 buildSaveImporter();
                 openPanel(foldersP);
             }},
            {"Emulator speed", [this] {
                 if (!emu.running()) return std::string("-");
                 char b[48];
                 std::snprintf(b, sizeof(b), "%.0f of %.0f fps", emu.emuFps(), emu.fps());
                 return std::string(b);
             },
             [](int) {}},
            {"Change disc", [this] {
                 int n = emu.discCount();
                 if (!emu.running()) return std::string("-");
                 if (n < 2) return std::string("only 1 disc found");
                 return "Disc " + std::to_string(emu.discIndex() + 1) + " of " + std::to_string(n);
             },
             [this](int d) {
                 int n = emu.discCount();
                 if (!emu.running() || n < 2) return;
                 emu.changeDisc((emu.discIndex() + (d < 0 ? -1 : 1) + n) % n);
             }},
            {"Eject game", {}, [this](int) { emu.unload(); haveFrame = false; idleKey.clear(); closePanels(); }},
            {"Games folders", [this] { return foldersLabel(); }, [this](int) { buildFoldersPanel(); openPanel(foldersP); }},
            {"BIOS folders", [this] { return biosLabel(); }, [this](int) { buildBiosFoldersPanel(); openPanel(foldersP); }},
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
            {"Renderer", [this] {
                 if (settings.renderer == 0) return std::string("Classic");
                 if (!emu.coreAvailable("swanstation")) return std::string("HD (missing)");
                 return std::string(biosPresent() ? "HD" : "HD (needs BIOS)");
             },
             [this](int) {
                 settings.renderer ^= 1;
                 if (settings.resScale > 2 && settings.renderer == 0) settings.resScale = 2;
                 saveSettings();
                 if (emu.running() && lastGame >= 0) loadGame((size_t)lastGame);  // restart with the new renderer
             }},
            {"Resolution", [this] {
                 int s = settings.renderer == 1 ? settings.resScale : std::min(settings.resScale, 2);
                 return std::to_string(s) + "x (" + std::to_string(240 * s) + "p)";
             },
             [this](int d) {
                 int maxS = settings.renderer == 1 ? 5 : 2;
                 settings.resScale = std::clamp(settings.resScale + d, 1, maxS);
                 applyCoreOptions();
                 saveSettings();
             }},
            {"Fix wobbly 3D (HD)", [&S, onOff] { return onOff(S.pgxp); },
             [this](int) { settings.pgxp = !settings.pgxp; applyCoreOptions(); saveSettings(); }},
            {"Texture smoothing (HD)", [&S] {
                 const char* n[] = {"Off", "Bilinear", "JINC2", "xBR"};
                 return std::string(n[std::clamp(S.texFilter, 0, 3)]);
             },
             [this](int d) { settings.texFilter = (settings.texFilter + d + 4) % 4; applyCoreOptions(); saveSettings(); }},
            {"True color (no dither)", [&S, onOff] { return onOff(S.trueColor); },
             [this](int) { settings.trueColor = !settings.trueColor; applyCoreOptions(); saveSettings(); }},
            {"Anti-aliasing (HD)", [&S] { return S.msaa > 1 ? std::to_string(S.msaa) + "x" : std::string("Off"); },
             [this](int d) {
                 const int o[] = {1, 2, 4};
                 int i = settings.msaa == 4 ? 2 : settings.msaa == 2 ? 1 : 0;
                 settings.msaa = o[std::clamp(i + d, 0, 2)];
                 applyCoreOptions();
                 saveSettings();
             }},
            {"Saturn speed", [&S] { return std::string(S.saturnFastCache ? "Fast" : "Accurate"); },
             [this](int) {
                 settings.saturnFastCache = !settings.saturnFastCache;
                 applyCoreOptions();
                 saveSettings();
                 // The emulator picks its cache mode when a game starts: restart a running Saturn game.
                 if (haveCurrent && emu.running() && current.system == System::Saturn) emu.restartGame();
             }},
            {"Upscaler", [this] {
                 std::string n = upscalerName(settings.upscaler);
                 if (upscale.failed(settings.upscaler)) n += " (failed)";
                 else if (settings.upscaler && haveFrame && !upscalerApplies()) n += " (needs 1x)";
                 return n;
             },
             [this](int d) {
                 int n = upscalerCount();
                 settings.upscaler = (settings.upscaler + d + n) % n;
                 saveSettings();
                 runUpscaler();
             }},
            {"Screen filter", [&S] {
                 const char* n[] = {"Smooth", "Sharp pixels", "Sharpen", "CRT"};
                 return std::string(n[std::clamp(S.screenFilter, 0, 3)]);
             },
             [this](int d) { settings.screenFilter = (settings.screenFilter + d + 4) % 4; saveSettings(); }},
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
            {"Crosshair", [&S, onOff] { return onOff(S.crosshair); },
             [this](int) { settings.crosshair = !settings.crosshair; applyCoreOptions(); saveSettings(); }},
            {"Emulator crosshair", [&S, onOff] { return onOff(S.emuCrosshair); },
             [this](int) { settings.emuCrosshair = !settings.emuCrosshair; applyCoreOptions(); saveSettings(); }},
            {"Laser sight", [&S, onOff] { return onOff(S.laser); }, toggle(settings.laser)},
            {"Gun angle", [&S] { return std::to_string(S.gunAngleDeg) + " deg"; },
             [this](int d) { settings.gunAngleDeg = std::clamp(settings.gunAngleDeg + d * 5, -30, 45); saveSettings(); }},
            {"Gun type (this game)", [this] {
                 return haveCurrent && emu.running() ? std::string(gunName(current.gun)) : std::string("-");
             },
             [this](int d) {
                 if (!haveCurrent || !emu.running() || lastGame < 0 || lastGame >= (int)games.size()) return;
                 auto guns = gunsFor(current.system);
                 if (guns.size() < 2) return;
                 int k = 0;
                 for (size_t j = 0; j < guns.size(); ++j)
                     if (guns[j] == current.gun) k = (int)j;
                 Gun ng = guns[(k + d + guns.size()) % guns.size()];
                 games[lastGame].gun = ng;
                 games[lastGame].marked = games[lastGame].gunGame = true;
                 marks.marks[games[lastGame].path] = ng;
                 marks.save(marksPath);
                 loadGame((size_t)lastGame);  // restart with the new gun plugged in
             }},
            {"Calibrate aim", {}, [this](int) { startCalibration(); }},
            {"HD picture crop", [&S] {
                 const char* n[] = {"Overscan", "None", "Borders"};
                 return std::string(n[std::clamp(S.hdCrop, 0, 2)]);
             },
             [this](int d) { settings.hdCrop = (settings.hdCrop + d + 3) % 3; applyCoreOptions(); saveSettings(); }},
            {"Aim calibration", [this] {
                 int r = profileIdx();
                 char b[48];
                 std::snprintf(b, sizeof b, "x%.2f y%.2f", settings.calScaleX[r], settings.calScaleY[r]);
                 return std::string(b);
             },
             [this](int) {}},
            {"Reset aim calibration", {}, [this](int) {
                 int r = profileIdx();
                 settings.calScaleX[r] = settings.calScaleY[r] = 1;
                 settings.calOffX[r] = settings.calOffY[r] = 0;
                 saveSettings();
                 emu.setStatus("Aim calibration reset");
             }},
            {"Aim trim X", [&S] { return std::to_string(S.gunconAdjustX) + "%"; },
             [this](int d) { settings.gunconAdjustX = std::clamp(settings.gunconAdjustX + d, -40, 40); saveSettings(); }},
            {"Aim trim Y", [&S] { return std::to_string(S.gunconAdjustY) + "%"; },
             [this](int d) { settings.gunconAdjustY = std::clamp(settings.gunconAdjustY + d, -40, 40); saveSettings(); }},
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
            {"Left controller gamepad", [&S] {
                 const char* n[] = {"Games that need it", "Always", "Off"};
                 return std::string(n[std::clamp(S.leftPad, 0, 2)]);
             },
             [this](int d) { settings.leftPad = (settings.leftPad + (d < 0 ? 2 : 1)) % 3; saveSettings(); }},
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
#ifdef EMUGUN_BUILD
        menuP.title = "EMUGUN VR  build " EMUGUN_BUILD;
#else
        menuP.title = "EMUGUN VR";
#endif
        menuP.footer = "Trigger picks. Left/right half of a row: - / +";
        menuP.setItems(std::move(items));
    }

    // ---- aim calibration ---------------------------------------------------
    // The game may stretch the gun's range differently from the picture. The player lines the
    // game's own crosshair (or bullet hole) up with two markers; from where the gun was really
    // pointing we solve a per-axis scale + offset for this renderer.
    void startCalibration() {
        closePanels();
        if (!emu.running()) {
            emu.setStatus("Start a game first (its gun calibration screen works well), then calibrate.");
            return;
        }
        calStep = 1;
        calHaveShot = false;
        calPS_U.clear(); calPS_V.clear(); calPG_U.clear(); calPG_V.clear();
        calZone[0] = calZone[1] = false;
        calKey.clear();
        applyCoreOptions();
    }

    // Left trigger: the game's mark for the latest shot is where the left controller points.
    void calibrationConfirm(float sentU, float sentV) {
        calPS_U.push_back(sentU);
        calPS_V.push_back(sentV);
        calPG_U.push_back(calRawU);
        calPG_V.push_back(calRawV);
        calKey.clear();
        xr.haptic(0, 0.4f, 0.05f);

        int z = calZoneOf(calRawU, calRawV);
        if (z >= 0) calZone[z] = true;
        if (!calZone[0] || !calZone[1]) return;  // need both corners

        // Least-squares line per axis: game = a * sent + b; we want sent = (aimed - b) / a.
        auto fit = [](const std::vector<float>& sx, const std::vector<float>& gx, float& scale, float& off) {
            double n = (double)sx.size(), ms = 0, mg = 0;
            for (size_t i = 0; i < sx.size(); ++i) { ms += sx[i]; mg += gx[i]; }
            ms /= n;
            mg /= n;
            double cov = 0, var = 0;
            for (size_t i = 0; i < sx.size(); ++i) {
                cov += (sx[i] - ms) * (gx[i] - mg);
                var += (sx[i] - ms) * (sx[i] - ms);
            }
            if (var < 1e-4) return false;
            double a = cov / var, b = mg - a * ms;
            if (a < 0.4 || a > 2.5) return false;
            scale = (float)(1.0 / a);
            off = (float)(-b / a);
            return true;
        };
        float sx, ox, sy, oy;
        bool okX = fit(calPS_U, calPG_U, sx, ox);
        bool okY = fit(calPS_V, calPG_V, sy, oy);
        calStep = 0;
        applyCoreOptions();  // hides the calibration crosshair again
        if (!okX || !okY) {
            emu.setStatus("Calibration didn't look right - try again from the menu.");
            return;
        }
        int r = profileIdx();
        settings.calScaleX[r] = sx;
        settings.calOffX[r] = ox;
        settings.calScaleY[r] = sy;
        settings.calOffY[r] = oy;
        settings.calDone[r] = true;
        settings.gunconAdjustX = settings.gunconAdjustY = 0;
        saveSettings();
        char b[96];
        const char* pn[] = {"PS1 Classic", "PS1 HD", "NES", "Master System", "Genesis", "Sega CD", "Saturn"};
        std::snprintf(b, sizeof b, "Aim calibrated (%s): x%.2f y%.2f", pn[r], sx, sy);
        emu.setStatus(b);
        xr.haptic(1, 0.6f, 0.12f);
    }

    static constexpr int kCalW = 1024, kCalH = 300;
    void updateCalibrationText() {
        std::string key = std::to_string(calPS_U.size()) + (calRightOk ? "R" : "r") + (calLeftOk ? "L" : "l") +
                          (calZone[0] ? "A" : "a") + (calZone[1] ? "B" : "b");
        if (key == calKey) return;
        calKey = key;
        if (!calTex) calTex = makeTexture(kCalW, kCalH, true, true);
        Canvas c(kCalW, kCalH);
        c.clear(0x10131c);
        c.frameRect(0, 0, kCalW, kCalH, 4, 0xffc857);
        c.text(24, 18, "AIM CALIBRATION", 4, 0xffc857, true);
        c.text(kCalW - 24 - Canvas::textWidth("Left Menu button = cancel", 2), 30, "Left Menu button = cancel", 2, 0x9fb3d9);
        auto step = [&](int y, const std::string& n, const std::string& t, int state) {
            // state: 1 ok (green tick), 0 waiting (grey), -1 n/a
            c.text(24, y, n, 3, 0xffffff);
            c.text(80, y + 4, t, 2, 0xe6ecff);
            if (state >= 0) {
                std::string m = state ? "OK" : "--";
                c.fillRect(kCalW - 96, y - 4, 72, 34, state ? 0x2e7a52 : 0x3a3f4f);
                c.text(kCalW - 96 + (72 - Canvas::textWidth(m, 2)) / 2, y + 4, m, 2, 0xffffff);
            }
        };
        step(80, "1", "Aim your RIGHT gun at one of the outlined corners. Hold it still.", calRightOk ? 1 : 0);
        step(124, "2", beamGun() ? "Point your LEFT controller at the emulator's cross." :
                                   "Point your LEFT controller at the GAME's cursor (or shot mark).", calLeftOk ? 1 : 0);
        step(168, "3", "Press the LEFT trigger.  (The right trigger is left for the game.)", -1);
        int y = 224;
        c.text(24, y, "Corners:", 2, 0xffffff);
        auto corner = [&](int x, const std::string& name, bool done) {
            std::string t = name + (done ? "  DONE" : "  needed");
            c.fillRect(x, y - 8, Canvas::textWidth(t, 2) + 24, 32, done ? 0x2e7a52 : 0x5a4a1c);
            c.text(x + 12, y, t, 2, 0xffffff);
        };
        corner(170, "TOP-LEFT", calZone[0]);
        corner(520, "BOTTOM-RIGHT", calZone[1]);
        uploadTextureRGBA(calTex, kCalW, kCalH, c.px.data());
    }

    // ---- idle screen ------------------------------------------------------
    void updateIdleScreen() {
        std::string status = emu.status();
        std::string key = foldersLabel() + "|" + std::to_string(games.size()) + "|" + status + "|" +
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
        else if (settings.gamesDirs.empty()) line("Pick your games folder to begin.", 0xffffff);
        else if (games.empty()) line("No games found in your games folders.", 0xff9a8a);
        else line("Left controller Menu button > Choose game", 0xd0e0ff);
        if (!status.empty()) line(status, 0xffd27f);
        uploadTextureRGBA(idleTex, kIdleW, kIdleH, c.px.data());
    }

    void handleFrame(const FrameView& f) {
        if (f.w <= 0 || f.h <= 0 || (!f.px && !f.tex)) {
            haveFrame = false;
            return;
        }
        if (f.hw) {
            // HD renderer: the emulator thread drew into a shared texture; wait for it on the GPU.
            if (f.fence) {
                glWaitSync(f.fence, 0, GL_TIMEOUT_IGNORED);
                glDeleteSync(f.fence);
            }
            hwTex = f.tex;
            texW = baseW = f.w;
            texH = baseH = f.h;
            frameHw = true;
            haveFrame = true;
            runUpscaler();
            return;
        }
        frameHw = false;
        if (f.w != swW || f.h != swH || !emuTex) {
            if (emuTex) glDeleteTextures(1, &emuTex);
            glGenTextures(1, &emuTex);
            glBindTexture(GL_TEXTURE_2D, emuTex);
            int levels = 1 + (int)std::floor(std::log2((double)std::max(f.w, f.h)));
            glTexStorage2D(GL_TEXTURE_2D, levels, GL_SRGB8_ALPHA8, f.w, f.h);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            swW = f.w;
            swH = f.h;
        }
        glBindTexture(GL_TEXTURE_2D, emuTex);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, f.w, f.h, GL_RGBA, GL_UNSIGNED_BYTE, f.px);
        // Mipmaps stop the picture shimmering when the screen is far away or seen at an angle.
        glGenerateMipmap(GL_TEXTURE_2D);
        texW = baseW = f.w;
        texH = baseH = f.h;
        haveFrame = true;
        runUpscaler();
    }

    // Upscalers work on the console's native picture (not HD renders above 1x or 480-line modes).
    bool upscalerApplies() const {
        return settings.upscaler != 0 && baseH > 0 && baseH <= 300 && (!frameHw || settings.resScale == 1);
    }
    void runUpscaler() {
        upscaled = false;
        if (!upscalerApplies()) return;
        GLuint src = frameHw ? hwTex : emuTex;
        // Software frames: sRGB texture holding BGRX bytes. HD frames: RGBA8 holding sRGB values.
        upscaled = upscale.run(settings.upscaler, src, baseW, baseH, !frameHw, !frameHw);
    }

    // Sampling state is set on whichever texture is about to be drawn.
    void bindPicture() {
        GLuint t = upscaled ? upscale.output() : frameHw ? hwTex : emuTex;
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, t);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        if (anisotropy) glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, 4.0f);
    }

    // How many texels make one original console pixel, so filters work at console scale.
    float pictureScale() const {
        if (upscaled) return upscale.scale();
        float s = 1;
        if (frameHw) s = (float)std::clamp(settings.resScale, 1, 5);
        else if (texH > 300 && settings.resScale >= 2) s = 2;
        return s;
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
            else if (p == Pending::BiosFolders) { buildBiosFoldersPanel(); openPanel(foldersP); }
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
            if (active || keypad.open) closePanels();
            else if (calStep) { calStep = 0; applyCoreOptions(); }
            else if (moveScreen) moveScreen = false;
            else openPanel(menuP);
        }
        hands[0].menu = menuBtn;

        // Player-driven movement only (off by default).
        if (xr.headValid && !active && !moveScreen) {
            Vec3 f = xr.head.q.rotate({0, 0, -1});
            f = normalize(Vec3(f.x, 0, f.z));
            Vec3 r = cross(f, {0, 1, 0});
            if (settings.stickMove && !leftPadActive()) {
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

        handleNetStart();
        {
            std::string ns = emu.netStatus();
            if (ns != netP.footer) { netP.footer = ns; netP.markDirty(); }
        }

        InputFrame frame{};
        if (active) { active->hovered = -1; active->hoveredTab = -1; }
        keypad.hovered = -1;

        for (int h = 0; h < 2; ++h) {
            HandState& s = hands[h];
            HandInput& in = xr.hands[h];
            s.gunOnScreen = false;
            s.pointing = false;
            s.rayLen = 3.0f;
            if (!in.aimValid) continue;
            Vec3 o = s.aim.p, d = s.aim.q.rotate({0, 0, -1});
            bool isGun = h == 1 || (settings.player2Gun && !online());
            int port = h == 1 ? 0 : 1;

            if (keypad.open) {
                float tHit = 0;
                int k = keypad.pick(o, d, tHit);
                if (k != -1) {
                    s.pointing = true;
                    s.rayLen = tHit;
                    if (k >= 0) keypad.hovered = k;
                    if (k >= 0 && (s.trigEdge || s.gripEdge)) {
                        xr.haptic(h, 0.3f, 0.02f);
                        keypad.press(k);
                    }
                }
                continue;
            }
            if (active) {
                int side = 0;
                float tHit = 0;
                int row = active->pick(o, d, side, tHit);
                if (row >= 0 || row <= Panel::kTabPick) {
                    s.pointing = true;
                    s.rayLen = tHit;
                    if (row >= 0) { active->hovered = row; active->hoveredSide = side; }
                    else active->hoveredTab = Panel::kTabPick - row;
                    if (s.trigEdge || s.gripEdge) {
                        xr.haptic(h, 0.3f, 0.02f);
                        active->activate(row, side);  // may close or swap panels
                        if (!active) break;
                    }
                }
                continue;
            }
            if (calStep && h == 0) {
                // Calibration step 2: the left controller points at the game's hit mark,
                // so the right gun never has to move or fire again.
                float t, u, v;
                if (screen.hit(o, d, t, u, v)) {
                    calRawValid = true;
                    calRawU = u;
                    calRawV = v;
                    s.pointing = true;
                    s.rayLen = t;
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
                int r = profileIdx();
                float su = settings.calScaleX[r] * u + settings.calOffX[r] + settings.gunconAdjustX * 0.02f;
                float sv = settings.calScaleY[r] * v + settings.calOffY[r] - settings.gunconAdjustY * 0.02f;
                // Pointing at the screen must never read as off-screen, even after calibration.
                g.x = (int16_t)(std::clamp(su, -0.97f, 0.97f) * 32767.0f);
                g.y = (int16_t)(std::clamp(-sv, -0.97f, 0.97f) * 32767.0f);
                if (calStep && h == 1) {
                    calHaveShot = true;  // right gun is on the screen: remember what we're sending now
                    calShotU = su;
                    calShotV = sv;
                }
            } else {
                g.offscreen = true;
            }
            g.trigger = s.trig;
            g.reload = s.grip;
            g.auxA = in.primary;
            g.auxB = in.secondary;
            // The Virtua Gun has a Start button (Virtua Cop starts with it): right B.
            if (haveCurrent && current.system == System::Saturn) g.start = in.secondary;
            if (s.trigEdge && emu.running()) xr.haptic(h, 0.55f, 0.04f);
        }

        // First game on a light-sensing system: calibrate right away, while it boots.
        if (!calOffered && !calStep && haveFrame && emu.running() && beamGun() && !active && !online() &&
            !settings.calDone[profileIdx()]) {
            calOffered = true;
            startCalibration();
            emu.setStatus(std::string("First ") + systemName(current.system) +
                          " game: line up your aim now (left Menu button skips).");
        }

        if (leftPadActive()) frame.gun[0].pad = leftPadBits();
        // A paired gamepad is always player 1's pad, alongside the Touch controllers.
        if (haveCurrent && emu.running()) frame.gun[0].pad |= btKeys | btAxes;

        calRightOk = calHaveShot;
        calLeftOk = calRawValid;
        // Left trigger: "the game's cursor/mark for where the right gun is aimed is here".
        if (calStep && hands[0].trigEdge && calHaveShot && calRawValid) calibrationConfirm(calShotU, calShotV);
        calRawValid = false;
        calHaveShot = false;  // refreshed every frame while the right gun points at the screen

        if (settings.physicalDuck && emu.running() && xr.headValid) {
            bool ducking = xr.head.p.y < standingHeight - settings.duckDepthCm / 100.0f;
            bool press = settings.coverHoldToHide ? ducking : !ducking;
            if (press) (settings.coverButton ? frame.gun[0].auxB : frame.gun[0].auxA) = true;
        }

        // Online, pausing would freeze the other player too, so the menu doesn't pause.
        bool paused = (active == &menuP && !emu.netActive()) || !focused;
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

        emu.fetchFrame(emuSeq, [this](const FrameView& f) { handleFrame(f); });
        if (!emu.running()) haveFrame = false;

        updateIdleScreen();
        if (calStep) updateCalibrationText();
        if (active) active->redraw();
        if (keypad.open) keypad.redraw();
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
            float scale = pictureScale();
            float lines = (upscaled ? upscale.outH() : texH) / scale;
            if (lines > 300) lines *= 0.5f;  // interlaced 480-line modes: keep 240-line scanlines
            glUniform1i(shader.uScreenMode, 1);
            glUniform1i(shader.uSwizzle, (frameHw || upscaled) ? 0 : 1);
            glUniform1i(shader.uDecode, (frameHw || upscaled) ? 1 : 0);
            glUniform1i(shader.uFilter, std::clamp(settings.screenFilter, 0, 3));
            int tw = upscaled ? upscale.outW() : texW, th = upscaled ? upscale.outH() : texH;
            glUniform2f(shader.uTexSize, (float)tw, (float)th);
            glUniform1f(shader.uSrcScale, settings.screenFilter == 1 ? 1.0f : scale);
            glUniform1f(shader.uScanlines, settings.scanlines ? 1.0f : 0.0f);
            glUniform1f(shader.uLines, lines);
            glUniform2f(shader.uUvScale, 1.0f, 1.0f);
            glUniform4f(shader.uTint, 0, 0, 0, 0);
            bindPicture();
            scene.unitQuad.draw();
            glUniform1i(shader.uScreenMode, 0);
        } else {
            drawMesh(scene.unitQuad, vp, screenM, idleTex);
        }

        for (int h = 0; h < 2; ++h) {
            const HandInput& in = xr.hands[h];
            const HandState& s = hands[h];
            if (!in.aimValid) continue;
            bool isGun = h == 1 || (settings.player2Gun && !online());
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
            // While calibrating with the emulator's cross, EmuGun's own crosshair is hidden so
            // there's only one cross to point at.
            if (isGun && settings.crosshair && s.gunOnScreen && !active && !moveScreen && !(calStep && beamGun())) {
                Vec3 c = s.hit + r.normal * 0.004f;
                float L = r.hw * 0.07f, T = std::max(0.006f, r.hw * 0.008f);
                drawMesh(scene.unitQuad, vp, basisMat(c, r.right, r.up, r.normal, L, T, 1), 0, 1, pc);
                drawMesh(scene.unitQuad, vp, basisMat(c, r.right, r.up, r.normal, T, L, 1), 0, 1, pc);
            }
        }

        if (calStep) {
            // Outlined target corners (green once done) and the points marked so far.
            for (int zi = 0; zi < 2; ++zi) {
                float cu = zi == 0 ? -0.62f : 0.62f, cv = zi == 0 ? 0.62f : -0.62f;
                Color col = calZone[zi] ? srgb(0x3ddc84) : srgb(0xffc857);
                Vec3 c = r.center + r.right * (cu * r.hw) + r.up * (cv * r.hh) + r.normal * 0.005f;
                float bw = r.hw * 0.7f, bh = r.hh * 0.7f, t = std::max(0.004f, r.hw * 0.006f);
                drawMesh(scene.unitQuad, vp, basisMat(c + r.up * (bh / 2), r.right, r.up, r.normal, bw, t, 1), 0, 1, col);
                drawMesh(scene.unitQuad, vp, basisMat(c - r.up * (bh / 2), r.right, r.up, r.normal, bw, t, 1), 0, 1, col);
                drawMesh(scene.unitQuad, vp, basisMat(c + r.right * (bw / 2), r.right, r.up, r.normal, t, bh, 1), 0, 1, col);
                drawMesh(scene.unitQuad, vp, basisMat(c - r.right * (bw / 2), r.right, r.up, r.normal, t, bh, 1), 0, 1, col);
            }
            for (size_t i = 0; i < calPG_U.size(); ++i) {
                Vec3 c = r.center + r.right * (calPG_U[i] * r.hw) + r.up * (calPG_V[i] * r.hh) + r.normal * 0.006f;
                float k = r.hw * 0.02f;
                drawMesh(scene.unitQuad, vp, basisMat(c, r.right, r.up, r.normal, k, k, 1), 0, 1, srgb(0x3ddc84));
            }
            float pw = std::max(1.0f, r.hw * 1.6f), ph = pw * kCalH / kCalW;
            Vec3 tc = r.center + r.up * (r.hh + ph / 2 + 0.05f) + r.normal * 0.01f;
            drawMesh(scene.unitQuad, vp, basisMat(tc, r.right, r.up, r.normal, pw, ph, 1), calTex);
        }

        // The other player's crosshair (online), in their colour.
        GunState rg;
        if (emu.netRemoteGun(rg) && !rg.offscreen && haveFrame) {
            float u = rg.x / 32767.0f, v = -rg.y / 32767.0f;
            Vec3 c = r.center + r.right * (u * r.hw) + r.up * (v * r.hh) + r.normal * 0.004f;
            Color oc = emu.netIsHost() ? srgb(0xffb347) : srgb(0x5fa8ff);
            drawMesh(scene.unitQuad, vp, basisMat(c, r.right, r.up, r.normal, 0.05f, 0.008f, 1), 0, 1, oc);
            drawMesh(scene.unitQuad, vp, basisMat(c, r.right, r.up, r.normal, 0.008f, 0.05f, 1), 0, 1, oc);
        }
        if (keypad.open) drawMesh(keypad.quad, vp, Mat4::identity(), keypad.texture());
        if (active) drawMesh(active->quad, vp, Mat4::identity(), active->texture());
    }
};

// Bluetooth (or USB) gamepads paired with the Quest arrive as ordinary Android input events.
int32_t onInputEvent(android_app* a, AInputEvent* e) {
    auto* app = (App*)a->userData;
    int32_t src = AInputEvent_getSource(e);
    bool pad = (src & AINPUT_SOURCE_GAMEPAD) == AINPUT_SOURCE_GAMEPAD ||
               (src & AINPUT_SOURCE_JOYSTICK) == AINPUT_SOURCE_JOYSTICK;
    if (AInputEvent_getType(e) == AINPUT_EVENT_TYPE_KEY) {
        if (!pad && (src & AINPUT_SOURCE_DPAD) != AINPUT_SOURCE_DPAD) return 0;
        int id = -1;
        switch (AKeyEvent_getKeyCode(e)) {
        // Positional (RetroPad) layout: bottom = B, right = A, left = Y, top = X.
        case AKEYCODE_BUTTON_A: id = RETRO_DEVICE_ID_JOYPAD_B; break;
        case AKEYCODE_BUTTON_B: id = RETRO_DEVICE_ID_JOYPAD_A; break;
        case AKEYCODE_BUTTON_X: id = RETRO_DEVICE_ID_JOYPAD_Y; break;
        case AKEYCODE_BUTTON_Y: id = RETRO_DEVICE_ID_JOYPAD_X; break;
        case AKEYCODE_BUTTON_L1: id = RETRO_DEVICE_ID_JOYPAD_L; break;
        case AKEYCODE_BUTTON_R1: id = RETRO_DEVICE_ID_JOYPAD_R; break;
        case AKEYCODE_BUTTON_L2: id = RETRO_DEVICE_ID_JOYPAD_L2; break;
        case AKEYCODE_BUTTON_R2: id = RETRO_DEVICE_ID_JOYPAD_R2; break;
        case AKEYCODE_BUTTON_THUMBL: id = RETRO_DEVICE_ID_JOYPAD_L3; break;
        case AKEYCODE_BUTTON_THUMBR: id = RETRO_DEVICE_ID_JOYPAD_R3; break;
        case AKEYCODE_BUTTON_START: id = RETRO_DEVICE_ID_JOYPAD_START; break;
        case AKEYCODE_BUTTON_SELECT: id = RETRO_DEVICE_ID_JOYPAD_SELECT; break;
        case AKEYCODE_DPAD_UP: id = RETRO_DEVICE_ID_JOYPAD_UP; break;
        case AKEYCODE_DPAD_DOWN: id = RETRO_DEVICE_ID_JOYPAD_DOWN; break;
        case AKEYCODE_DPAD_LEFT: id = RETRO_DEVICE_ID_JOYPAD_LEFT; break;
        case AKEYCODE_DPAD_RIGHT: id = RETRO_DEVICE_ID_JOYPAD_RIGHT; break;
        default: return 0;
        }
        int32_t act = AKeyEvent_getAction(e);
        if (act == AKEY_EVENT_ACTION_DOWN) app->btKeys |= (uint16_t)(1u << id);
        else if (act == AKEY_EVENT_ACTION_UP) app->btKeys &= (uint16_t)~(1u << id);
        return 1;
    }
    if (AInputEvent_getType(e) == AINPUT_EVENT_TYPE_MOTION && pad) {
        auto ax = [e](int32_t a) { return AMotionEvent_getAxisValue(e, a, 0); };
        float x = ax(AMOTION_EVENT_AXIS_X), y = ax(AMOTION_EVENT_AXIS_Y);
        float hx = ax(AMOTION_EVENT_AXIS_HAT_X), hy = ax(AMOTION_EVENT_AXIS_HAT_Y);
        float lt = std::max(ax(AMOTION_EVENT_AXIS_LTRIGGER), ax(AMOTION_EVENT_AXIS_BRAKE));
        float rt = std::max(ax(AMOTION_EVENT_AXIS_RTRIGGER), ax(AMOTION_EVENT_AXIS_GAS));
        uint16_t b = 0;
        auto set = [&b](bool on, unsigned id) { if (on) b |= (uint16_t)(1u << id); };
        // The left stick and the hat both work as the D-pad.
        set(y < -0.5f || hy < -0.5f, RETRO_DEVICE_ID_JOYPAD_UP);
        set(y > 0.5f || hy > 0.5f, RETRO_DEVICE_ID_JOYPAD_DOWN);
        set(x < -0.5f || hx < -0.5f, RETRO_DEVICE_ID_JOYPAD_LEFT);
        set(x > 0.5f || hx > 0.5f, RETRO_DEVICE_ID_JOYPAD_RIGHT);
        set(lt > 0.5f, RETRO_DEVICE_ID_JOYPAD_L2);
        set(rt > 0.5f, RETRO_DEVICE_ID_JOYPAD_R2);
        app->btAxes = b;
        return 1;
    }
    return 0;
}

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
    a->onInputEvent = onInputEvent;

    app->initPaths();
    app->settings.load(app->settingsPath);

    if (!app->xr.init(a)) {
        LOGE("OpenXR init failed");
        ANativeActivity_finish(a->activity);
    } else {
        app->initGraphics();
        app->rescan();
        app->emu.setEgl(app->xr.eglDisplay(), app->xr.eglConfig(), app->xr.eglContext());
        app->syncBios();
        app->emu.start({app->libDir, app->biosDir(), app->savesDir});
        app->applyCoreOptions();
        if (app->settings.gamesDirs.empty()) {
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
