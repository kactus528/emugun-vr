#include "retro_host.h"
#include "libretro.h"
#include "log.h"
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <dlfcn.h>
#include <unistd.h>
#include <sys/stat.h>
#include <dirent.h>
#include <set>

static RetroHost* g_host = nullptr;

struct RetroHost::Core {
    std::string name;
    void* handle = nullptr;
    void (*init)();
    void (*deinit)();
    unsigned (*api_version)();
    void (*get_system_info)(retro_system_info*);
    void (*get_system_av_info)(retro_system_av_info*);
    void (*set_environment)(retro_environment_t);
    void (*set_video_refresh)(retro_video_refresh_t);
    void (*set_audio_sample)(retro_audio_sample_t);
    void (*set_audio_sample_batch)(retro_audio_sample_batch_t);
    void (*set_input_poll)(retro_input_poll_t);
    void (*set_input_state)(retro_input_state_t);
    void (*set_controller_port_device)(unsigned, unsigned);
    void (*reset)();
    void (*run)();
    bool (*load_game)(const retro_game_info*);
    void (*unload_game)();
    void* (*get_memory_data)(unsigned);
    size_t (*get_memory_size)(unsigned);
    size_t (*serialize_size)() = nullptr;
    bool (*serialize)(void*, size_t) = nullptr;
    bool (*unserialize)(const void*, size_t) = nullptr;
    retro_disk_control_callback disk{};  // set by multi-disc cores
    bool hasDisk = false;
    bool initialized = false;
};

// ---- C trampolines -------------------------------------------------------

static bool cbEnv(unsigned cmd, void* data) { return g_host->env(cmd, data); }
static void cbVideo(const void* d, unsigned w, unsigned h, size_t p) { g_host->video(d, w, h, p); }
static size_t cbAudioBatch(const int16_t* d, size_t f) { return g_host->audioBatch(d, f); }
static void cbAudio(int16_t l, int16_t r) { g_host->audioSample(l, r); }
static void cbPoll() { g_host->inputPoll(); }
static int16_t cbState(unsigned p, unsigned d, unsigned i, unsigned id) { return g_host->inputState(p, d, i, id); }

static void cbLog(enum retro_log_level level, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int prio = level >= RETRO_LOG_ERROR ? ANDROID_LOG_ERROR
             : level >= RETRO_LOG_WARN  ? ANDROID_LOG_WARN
                                        : ANDROID_LOG_INFO;
    __android_log_vprint(prio, "EmuGunVR-core", fmt, ap);
    va_end(ap);
}

static bool cbRumble(unsigned, enum retro_rumble_effect, uint16_t) { return true; }

// GPU-rendered cores look up GL functions and the framebuffer they should draw into.
static retro_proc_address_t hwGetProc(const char* sym) {
    static void* gles = dlopen("libGLESv3.so", RTLD_NOW | RTLD_LOCAL);
    void* p = gles ? dlsym(gles, sym) : nullptr;
    if (!p) p = (void*)eglGetProcAddress(sym);
    return (retro_proc_address_t)p;
}
static uintptr_t hwGetFb() { return g_host->hwFramebuffer(); }

// ---- lifecycle -----------------------------------------------------------

static void mkdirs(const std::string& p) {
    std::string cur;
    for (size_t i = 0; i < p.size(); ++i) {
        cur += p[i];
        if (p[i] == '/' && i > 0) mkdir(cur.c_str(), 0775);
    }
    mkdir(p.c_str(), 0775);
}

void RetroHost::start(const Paths& p) {
    g_host = this;
    paths_ = p;
    mkdirs(paths_.saveDir);
    quit_ = false;
    thread_ = std::thread([this] { threadMain(); });
}

void RetroHost::shutdown() {
    {
        std::lock_guard<std::mutex> l(cmdMutex_);
        cmds_.push_back([this] { doUnload(); });
    }
    quit_ = true;
    if (thread_.joinable()) thread_.join();
    audio_.stop();
}

static void push(std::mutex& m, std::deque<std::function<void()>>& q, std::function<void()> f) {
    std::lock_guard<std::mutex> l(m);
    q.push_back(std::move(f));
}

void RetroHost::load(const GameEntry& g, bool p2) { push(cmdMutex_, cmds_, [this, g, p2] { doLoad(g, p2); }); }
void RetroHost::unload() {
    push(cmdMutex_, cmds_, [this] {
        if (netActive_) netEnd("Match ended");
        doUnload();
    });
}
void RetroHost::reset() {
    push(cmdMutex_, cmds_, [this] { if (loaded_ && core_) core_->reset(); });
}
std::string stateFile(const std::string& saveDir, const GameEntry& g, int slot) {
    std::string b = g.path.substr(g.path.find_last_of('/') + 1);
    size_t dot = b.find_last_of('.');
    if (dot != std::string::npos) b = b.substr(0, dot);
    // States only load in the emulator that made them (HD and Classic PS1 differ).
    return saveDir + "/states/" + b + "." + g.core + ".state" + std::to_string(slot);
}

// A state saved earlier may carry another name for the same game: the data file a .cue points to
// (an .iso picked from the list before), or another disc's file. Newest match wins.
static bool fileExists(const std::string& p);
// Save states belong to the disc in the drive: disc 1 keeps the plain name, disc N adds ".discN".
std::string RetroHost::stateTarget(int slot) const {
    std::lock_guard<std::mutex> l(stateMutex_);
    if (stateCanonical_.empty()) return "";
    int d = discIndex_.load();
    if (!stateMultiDisc_ || d <= 0) return stateCanonical_ + std::to_string(slot);
    return stateBase_ + ".disc" + std::to_string(d + 1) + "." + stateCore_ + ".state" + std::to_string(slot);
}

std::string RetroHost::resolveStateFile(int slot) const {
    std::vector<std::string> stems;
    std::string core;
    bool multi;
    {
        std::lock_guard<std::mutex> l(stateMutex_);
        stems = stateStems_;
        core = stateCore_;
        multi = stateMultiDisc_;
    }
    std::string c = stateTarget(slot);
    if (c.empty()) return "";
    if (fileExists(c)) return c;
    if (multi && discIndex_.load() > 0) return "";  // older states predate per-disc states: disc 1's
    std::string best, suffix = "." + core + ".state" + std::to_string(slot);
    time_t bestTime = 0;
    for (auto& s : stems) {
        std::string p = paths_.saveDir + "/states/" + s + suffix;
        struct stat st;
        if (stat(p.c_str(), &st) == 0 && st.st_mtime >= bestTime) {
            best = p;
            bestTime = st.st_mtime;
        }
    }
    return best;
}

void RetroHost::saveState(int slot) {
    push(cmdMutex_, cmds_, [this, slot] {
        if (!loaded_ || !core_) return;
        if (netActive_) { setStatus("Save states are off during online play."); return; }
        size_t n = core_->serialize_size ? core_->serialize_size() : 0;
        std::vector<uint8_t> buf(n);
        if (!n || !core_->serialize || !core_->serialize(buf.data(), n)) {
            setStatus("This emulator can't save a state right now.");
            return;
        }
        mkdir((paths_.saveDir + "/states").c_str(), 0775);
        std::string p = stateTarget(slot), tmp = p + ".tmp";
        FILE* f = std::fopen(tmp.c_str(), "wb");
        bool ok = f && std::fwrite(buf.data(), 1, n, f) == n;
        if (f) ok = (std::fclose(f) == 0) && ok;
        if (ok) ok = std::rename(tmp.c_str(), p.c_str()) == 0;
        setStatus(ok ? "Saved state " + std::to_string(slot) + "." : "Couldn't write the save state.");
        saveSram();
    });
}

void RetroHost::loadState(int slot) {
    push(cmdMutex_, cmds_, [this, slot] {
        if (!loaded_ || !core_) return;
        if (netActive_) { setStatus("Save states are off during online play."); return; }
        std::string p = resolveStateFile(slot);
        FILE* f = p.empty() ? nullptr : std::fopen(p.c_str(), "rb");
        if (!f) { setStatus("State " + std::to_string(slot) + " is empty."); return; }
        std::fseek(f, 0, SEEK_END);
        long n = std::ftell(f);
        std::fseek(f, 0, SEEK_SET);
        std::vector<uint8_t> buf(n > 0 ? (size_t)n : 0);
        bool ok = n > 0 && std::fread(buf.data(), 1, buf.size(), f) == buf.size();
        std::fclose(f);
        ok = ok && core_->unserialize && core_->unserialize(buf.data(), buf.size());
        setStatus(ok ? "Loaded state " + std::to_string(slot) + "." : "That state didn't load (made by another version?).");
    });
}

void RetroHost::setPlayer2(bool enabled) {
    push(cmdMutex_, cmds_, [this, enabled] { player2_ = enabled; applyPorts(); });
}
void RetroHost::setSystemDir(const std::string& dir) {
    push(cmdMutex_, cmds_, [this, dir] { paths_.systemDir = dir; });
}

void RetroHost::refreshDiscs() {
    if (!core_ || !core_->hasDisk || !core_->disk.get_num_images) {
        discCount_ = 0;
        return;
    }
    discCount_ = (int)core_->disk.get_num_images();
    discIndex_ = (int)core_->disk.get_image_index();
}

void RetroHost::changeDisc(int index) {
    push(cmdMutex_, cmds_, [this, index] {
        if (!loaded_ || !core_ || !core_->hasDisk || index < 0 || index >= discCount_.load()) return;
        if (netActive_) { setStatus("Discs can't be changed during online play."); return; }
        // Open the tray, swap, and close it again a second later (games watch the lid).
        core_->disk.set_eject_state(true);
        core_->disk.set_image_index((unsigned)index);
        discIndex_ = index;
        discInsertIn_ = 60;
        setStatus("Changing to disc " + std::to_string(index + 1) + "...");
    });
}

void RetroHost::grantFrames(int n) {
    if (n <= 0) return;
    int cur = pending_.load();
    while (!pending_.compare_exchange_weak(cur, std::min(cur + n, 2))) {
    }
}

void RetroHost::flushSave() { push(cmdMutex_, cmds_, [this] { saveSram(); }); }

void RetroHost::setOption(const std::string& key, const std::string& value) {
    std::lock_guard<std::mutex> l(optMutex_);
    optOverrides_[key] = value;
    optDirty_ = true;
}

void RetroHost::setStatus(const std::string& s) {
    std::lock_guard<std::mutex> l(statusMutex_);
    status_ = s;
    LOGI("status: %s", s.c_str());
}

std::string RetroHost::status() {
    std::lock_guard<std::mutex> l(statusMutex_);
    return status_;
}

std::string RetroHost::runningCore() {
    std::lock_guard<std::mutex> l(cmdMutex_);
    return loaded_ ? game_.core : std::string();
}

bool RetroHost::coreAvailable(const std::string& name) const {
    return access((paths_.libDir + "/lib" + name + "_libretro.so").c_str(), R_OK) == 0;
}

RetroHost::Core* RetroHost::getCore(const std::string& name) {
    auto it = cores_.find(name);
    if (it != cores_.end()) return it->second;
    std::string path = paths_.libDir + "/lib" + name + "_libretro.so";
    void* h = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!h) {
        LOGE("dlopen %s failed: %s", path.c_str(), dlerror());
        return nullptr;
    }
    auto* c = new Core();
    c->name = name;
    c->handle = h;
    bool ok = true;
#define SYM(field, sym)                                                     \
    *(void**)&c->field = dlsym(h, sym);                                     \
    if (!c->field) { LOGE("core %s missing %s", name.c_str(), sym); ok = false; }
    SYM(init, "retro_init");
    SYM(deinit, "retro_deinit");
    SYM(api_version, "retro_api_version");
    SYM(get_system_info, "retro_get_system_info");
    SYM(get_system_av_info, "retro_get_system_av_info");
    SYM(set_environment, "retro_set_environment");
    SYM(set_video_refresh, "retro_set_video_refresh");
    SYM(set_audio_sample, "retro_set_audio_sample");
    SYM(set_audio_sample_batch, "retro_set_audio_sample_batch");
    SYM(set_input_poll, "retro_set_input_poll");
    SYM(set_input_state, "retro_set_input_state");
    SYM(set_controller_port_device, "retro_set_controller_port_device");
    SYM(reset, "retro_reset");
    SYM(run, "retro_run");
    SYM(load_game, "retro_load_game");
    SYM(unload_game, "retro_unload_game");
    SYM(get_memory_data, "retro_get_memory_data");
    SYM(get_memory_size, "retro_get_memory_size");
#undef SYM
    // Save states (optional).
    *(void**)&c->serialize_size = dlsym(h, "retro_serialize_size");
    *(void**)&c->serialize = dlsym(h, "retro_serialize");
    *(void**)&c->unserialize = dlsym(h, "retro_unserialize");
    if (!ok) {
        delete c;
        return nullptr;
    }
    cores_[name] = c;
    return c;
}

static bool fileExists(const std::string& p) {
    struct stat st;
    return stat(p.c_str(), &st) == 0;
}

void RetroHost::doLoad(const GameEntry& g, bool p2) {
    doUnload();
    setStatus("Loading " + g.title + "...");
    Core* c = getCore(g.core);
    if (!c) {
        setStatus("Emulator core '" + g.core + "' is missing from this build.");
        return;
    }
    // Cores are kept loaded; initialise once per process.
    {
        std::lock_guard<std::mutex> l(optMutex_);
        optDirty_ = true;
    }
    loadingCore_ = c;
    c->set_environment(cbEnv);
    if (!c->initialized) {
        c->init();
        c->initialized = true;
    }
    c->set_video_refresh(cbVideo);
    c->set_audio_sample(cbAudio);
    c->set_audio_sample_batch(cbAudioBatch);
    c->set_input_poll(cbPoll);
    c->set_input_state(cbState);

    retro_system_info si{};
    c->get_system_info(&si);
    retro_game_info gi{};
    // Beetle Saturn opens .cue/.ccd/.toc/.chd/.m3u only: give a bare disc image a one-track .cue.
    auto loadable = [&](const std::string& path) { return loadableDisc(path, g.system); };
    contentPath_ = loadable(g.path);
    // The player's own disc list ("Set up discs..."/"Insert disc...") wins; then the library's
    // grouping; then a look around the folders.
    std::vector<std::string> discs = readDiscList(g);
    if (discs.size() < 2) discs = g.discs;
    if (discs.size() < 2) discs = siblingDiscs(g.path);
    discPaths_ = discs.size() > 1 ? discs : std::vector<std::string>{g.path};
    saveIdPath_ = discPaths_[0];  // every disc shares disc 1's game save and RAM cartridge
    {
        auto stem = [](const std::string& p) {
            std::string b = baseName(p);
            size_t dot = b.find_last_of('.');
            return dot == std::string::npos ? b : b.substr(0, dot);
        };
        std::lock_guard<std::mutex> l(stateMutex_);
        stateStems_.clear();
        stateDiscs_ = discPaths_;
        for (auto& d : discPaths_) {
            stateStems_.push_back(stem(d));
            stateStems_.push_back(stem(discDataFile(d)));
        }
        GameEntry first = g;
        first.path = discPaths_[0];
        std::string c = stateFile(paths_.saveDir, first, 0);
        stateCanonical_ = c.substr(0, c.size() - 1);  // ".../<disc 1>.<core>.state"
        stateBase_ = paths_.saveDir + "/states/" + stem(discPaths_[0]);
        stateCore_ = g.core;
        stateMultiDisc_ = discPaths_.size() > 1;
    }
    int startDisc = 0;
    for (size_t i = 0; i < discs.size(); ++i)
        if (discs[i] == g.path) startDisc = (int)i;  // boot the disc that was picked
    if (discs.size() > 1) {
        // Separate "(Disc N)" files: hand them to the core as a playlist so it can change discs.
        // Named after disc 1's file: the core names its own save files (the Saturn's RAM cartridge
        // .bcr) after the content, so this keeps them the same as when disc 1 was loaded directly.
        std::string name = baseName(discs[0]);
        if (name.find_last_of('.') != std::string::npos) name = name.substr(0, name.find_last_of('.'));
        std::string m3u = paths_.saveDir + "/" + name + ".m3u";
        if (FILE* f = std::fopen(m3u.c_str(), "w")) {
            for (auto& d : discs) std::fprintf(f, "%s\n", loadable(d).c_str());
            std::fclose(f);
            contentPath_ = m3u;
        }
    }
    if (g.system == System::Saturn) adoptCartSaves(g, discs);
    gi.path = contentPath_.c_str();
    romData_.clear();
    if (!si.need_fullpath) {
        FILE* f = std::fopen(contentPath_.c_str(), "rb");
        if (f) {
            std::fseek(f, 0, SEEK_END);
            long n = std::ftell(f);
            std::fseek(f, 0, SEEK_SET);
            romData_.resize(n > 0 ? (size_t)n : 0);
            if (n > 0 && std::fread(romData_.data(), 1, (size_t)n, f) != (size_t)n) romData_.clear();
            std::fclose(f);
        }
        gi.data = romData_.data();
        gi.size = romData_.size();
    }
    core_ = c;
    hwRequested_ = false;
    hw_ = {};
    loadingCore_ = c;  // disc control is registered during load_game
    if (!c->load_game(&gi)) {
        core_ = nullptr;
        setStatus("Couldn't start " + g.title + ". Check the file and BIOS.");
        return;
    }
    retro_system_av_info av{};
    c->get_system_av_info(&av);
    discInsertIn_ = 0;
    if (startDisc > 0 && core_ && core_->hasDisk) {  // before the first frame: just swap
        core_->disk.set_eject_state(true);
        core_->disk.set_image_index((unsigned)startDisc);
        core_->disk.set_eject_state(false);
    }
    refreshDiscs();
    if (hwRequested_) {
        ensureCoreFbo(av.geometry.max_width, av.geometry.max_height);
        hwActive_ = true;
        if (hw_.context_reset) hw_.context_reset();
        LOGI("GPU renderer active, framebuffer %ux%u", fboW_, fboH_);
    }
    fps_ = av.timing.fps > 1 ? av.timing.fps : 60.0;
    resPhase_ = 0;
    resPrev_[0] = resPrev_[1] = 0;
    int rate = av.timing.sample_rate > 1000 ? (int)(av.timing.sample_rate + 0.5) : 44100;
    if (!audio_.running() || audio_.sampleRate() != rate) audio_.start(rate);

    {
        std::lock_guard<std::mutex> l(cmdMutex_);
        game_ = g;
    }
    player2_ = p2;
    applyPorts();
    loadSram();
    loaded_ = true;

    auto has = [&](std::initializer_list<const char*> names) {
        for (const char* n : names)
            if (fileExists(paths_.systemDir + "/" + n)) return true;
        return false;
    };
    if (g.core == "pcsx_rearmed" &&
        !has({"scph5501.bin", "scph5500.bin", "scph5502.bin", "scph1001.bin", "scph7001.bin", "scph101.bin", "psxonpsp660.bin"}))
        setStatus("Playing " + g.title + " (no BIOS found - using built-in HLE BIOS)");
    else if (g.system == System::Saturn && !has({"sega_101.bin", "mpr-17933.bin"}))
        setStatus("Saturn games need a BIOS: put sega_101.bin (Japan) or mpr-17933.bin (USA/Europe) in your BIOS folder.");
    else if (g.system == System::SegaCD && !has({"bios_CD_U.bin", "bios_CD_E.bin", "bios_CD_J.bin"}))
        setStatus("Sega CD games need a BIOS: put bios_CD_U.bin (or _E / _J) in your BIOS folder.");
    else
        setStatus("Playing " + g.title);
}

void RetroHost::doUnload() {
    if (!loaded_ || !core_) return;
    saveSram();
    core_->unload_game();
    if (hwActive_ && hw_.context_destroy) hw_.context_destroy();
    hwActive_ = hwRequested_ = false;
    loaded_ = false;
    discCount_ = 0;
    discIndex_ = 0;
    core_ = nullptr;
    {
        std::lock_guard<std::mutex> l(frameMutex_);
        frameW_ = frameH_ = 0;
        frameIsHw_ = false;
        if (hwFence_) { glDeleteSync(hwFence_); hwFence_ = nullptr; }
        ++frameSeq_;
    }
    setStatus("");
}

void RetroHost::applyPorts() {
    if (!core_) return;
    int gp = game_.gunPort, other = 1 - gp;
    bool second = (player2_ || netGame_) && game_.twoGuns;
    core_->set_controller_port_device((unsigned)gp, game_.gunDevice);
    core_->set_controller_port_device((unsigned)other, second ? game_.gunDevice : game_.padDevice);
    for (int& p : lgPlayer_) p = -1;
    lgNext_ = 0;
}

// The Saturn RAM cartridge save is "<content name>.bcr" (or .4mb.bcr) in the save folder. Builds
// 30-32 named the disc playlist after the game title, so a cartridge save may sit under another
// name: copy the newest one to the name the core will look for now.
void RetroHost::adoptCartSaves(const GameEntry& g, const std::vector<std::string>& discs) {
    auto stem = [](const std::string& p) {
        std::string b = baseName(p);
        size_t dot = b.find_last_of('.');
        return dot == std::string::npos ? b : b.substr(0, dot);
    };
    std::string want = stem(contentPath_);
    std::vector<std::string> names;
    std::string titled;
    for (char ch : g.title) titled += (std::isalnum((unsigned char)ch) || ch == ' ' || ch == '-') ? ch : '_';
    names.push_back(titled);
    names.push_back(stem(g.path));
    for (auto& d : discs) names.push_back(stem(d));
    for (const char* ext : {"bcr", "4mb.bcr"}) {
        std::string target = paths_.saveDir + "/" + want + "." + ext;
        if (fileExists(target)) continue;
        std::string best;
        time_t bestTime = 0;
        for (auto& n : names) {
            std::string p = paths_.saveDir + "/" + n + "." + ext;
            struct stat st;
            if (p != target && stat(p.c_str(), &st) == 0 && st.st_size > 0 && st.st_mtime >= bestTime) {
                best = p;
                bestTime = st.st_mtime;
            }
        }
        if (best.empty()) continue;
        FILE* in = std::fopen(best.c_str(), "rb");
        FILE* out = in ? std::fopen(target.c_str(), "wb") : nullptr;
        if (in && out) {
            char buf[65536];
            size_t k;
            while ((k = std::fread(buf, 1, sizeof(buf), in)) > 0) std::fwrite(buf, 1, k, out);
            LOGI("RAM cartridge save %s -> %s", best.c_str(), target.c_str());
        }
        if (out) std::fclose(out);
        if (in) std::fclose(in);
    }
}

// Beetle Saturn opens .cue/.ccd/.toc/.chd/.m3u only: give a bare disc image a one-track .cue.
std::string RetroHost::loadableDisc(const std::string& path, System sys) {
    if (sys != System::Saturn) return path;
    std::string ext = path.substr(path.find_last_of('.') + 1);
    for (auto& ch : ext) ch = (char)std::tolower((unsigned char)ch);
    if (ext != "bin" && ext != "img" && ext != "iso" && ext != "mdf") return path;
    char head[32] = {};
    if (FILE* f = std::fopen(path.c_str(), "rb")) {
        std::fread(head, 1, sizeof(head), f);
        std::fclose(f);
    }
    bool cooked = std::memcmp(head, "SEGA SEGASATURN", 15) == 0;  // 2048-byte sectors
    std::string cue = paths_.saveDir + "/" + path.substr(path.find_last_of('/') + 1) + ".cue";
    FILE* f = std::fopen(cue.c_str(), "w");
    if (!f) return path;
    std::fprintf(f, "FILE \"%s\" BINARY\n  TRACK 01 %s\n    INDEX 01 00:00:00\n", path.c_str(),
                 cooked ? "MODE1/2048" : "MODE1/2352");
    std::fclose(f);
    return cue;
}

// "<saves>/<game file name>.discs": the discs of a game, one path per line, in order.
static std::string discListPath(const std::string& saveDir, const GameEntry& g) {
    std::string b = baseName(g.path);
    size_t dot = b.find_last_of('.');
    return saveDir + "/" + (dot == std::string::npos ? b : b.substr(0, dot)) + ".discs";
}

std::vector<std::string> RetroHost::readDiscList(const GameEntry& g) {
    std::vector<std::string> out;
    FILE* f = std::fopen(discListPath(paths_.saveDir, g).c_str(), "r");
    if (!f) return out;
    char line[2048];
    while (std::fgets(line, sizeof(line), f)) {
        std::string p = line;
        while (!p.empty() && (p.back() == '\n' || p.back() == '\r')) p.pop_back();
        if (!p.empty() && fileExists(p) && std::find(out.begin(), out.end(), p) == out.end()) out.push_back(p);
    }
    std::fclose(f);
    if (!out.empty() && std::find(out.begin(), out.end(), g.path) == out.end()) out.insert(out.begin(), g.path);
    return out;
}

// Save files from elsewhere (another emulator, a download): Mednafen/RetroArch .bkr or .srm hold
// the Saturn's internal memory (or any system's battery save), .bcr the Saturn RAM cartridge.
// The game is closed first (the emulator writes its own saves when it closes), the file copied
// to this game's save name, and the game started again.
void RetroHost::importSave(const std::string& path) {
    push(cmdMutex_, cmds_, [this, path] {
        if (!loaded_ || !core_) return;
        if (netActive_) { setStatus("Saves can't be imported during online play."); return; }
        std::string lowerName = baseName(path);
        for (auto& c : lowerName) c = (char)std::tolower((unsigned char)c);
        auto ends = [&](const char* s) {
            size_t n = std::strlen(s);
            return lowerName.size() >= n && lowerName.compare(lowerName.size() - n, n, s) == 0;
        };
        GameEntry g = game_;
        bool p2 = player2_;
        std::string stem = baseName(contentPath_);
        if (stem.find_last_of('.') != std::string::npos) stem = stem.substr(0, stem.find_last_of('.'));
        std::string target;
        if (ends(".4mb.bcr")) target = paths_.saveDir + "/" + stem + ".4mb.bcr";
        else if (ends(".bcr")) target = paths_.saveDir + "/" + stem + ".bcr";
        else if (ends(".bkr") || ends(".srm") || ends(".sav")) target = sramFile();
        else { setStatus("That isn't a save file this app knows."); return; }
        doUnload();
        // keep what was there, just in case
        if (fileExists(target)) std::rename(target.c_str(), (target + ".before-import").c_str());
        FILE* in = std::fopen(path.c_str(), "rb");
        FILE* out = in ? std::fopen(target.c_str(), "wb") : nullptr;
        bool ok = in && out;
        if (ok) {
            char buf[65536];
            size_t k;
            while ((k = std::fread(buf, 1, sizeof(buf), in)) > 0) ok = std::fwrite(buf, 1, k, out) == k && ok;
        }
        if (out) ok = std::fclose(out) == 0 && ok;
        if (in) std::fclose(in);
        doLoad(g, p2);
        setStatus(ok ? "Imported " + baseName(path) + ". Load it from the game's own menu."
                     : "Couldn't copy " + baseName(path) + ".");
    });
}

static std::string discListPath(const std::string& saveDir, const GameEntry& g);

// The player's disc list for this game: written under every disc's name (whichever disc is
// started finds it), then the game restarts with all of them in the emulator.
void RetroHost::setDiscList(const std::vector<std::string>& discs) {
    push(cmdMutex_, cmds_, [this, discs] {
        if (!loaded_ || !core_) return;
        if (netActive_) { setStatus("Discs can't be changed during online play."); return; }
        for (auto& d : discs) {
            GameEntry key = game_;
            key.path = d;
            if (FILE* f = std::fopen(discListPath(paths_.saveDir, key).c_str(), "w")) {
                for (auto& p : discs) std::fprintf(f, "%s\n", p.c_str());
                std::fclose(f);
            }
        }
        GameEntry g = game_;
        g.path = discs.empty() ? g.path : discs[0];
        g.discs.clear();
        bool p2 = player2_;
        doUnload();
        doLoad(g, p2);
        setStatus(std::to_string(discs.size()) + " discs set up. Change disc switches between them.");
    });
}

void RetroHost::restartGame() {
    push(cmdMutex_, cmds_, [this] {
        if (!loaded_ || !core_) return;
        GameEntry g = game_;
        bool p2 = player2_;
        int disc = discIndex_.load();
        doUnload();
        doLoad(g, p2);
        if (disc > 0 && core_ && core_->hasDisk && disc < discCount_.load()) {  // same disc back in
            core_->disk.set_eject_state(true);
            core_->disk.set_image_index((unsigned)disc);
            core_->disk.set_eject_state(false);
            refreshDiscs();
        }
    });
}

void RetroHost::insertDisc(const std::string& path) {
    push(cmdMutex_, cmds_, [this, path] {
        if (!loaded_ || !core_) return;
        if (netActive_) { setStatus("Discs can't be changed during online play."); return; }
        if (!core_->hasDisk || !core_->disk.get_num_images) { setStatus("This emulator can't change discs."); return; }
        retro_disk_control_callback& dc = core_->disk;
        unsigned n = dc.get_num_images();
        std::string want = loadableDisc(path, game_.system);
        // Already in the list? (the emulator may hold either the file or the .cue made for it)
        int index = -1;
        std::vector<std::string>& list = discPaths_;
        for (size_t i = 0; i < list.size() && i < n; ++i)
            if (list[i] == path) index = (int)i;
        dc.set_eject_state(true);
        if (index < 0) {
            if (!dc.add_image_index || !dc.replace_image_index || !dc.add_image_index()) {
                dc.set_eject_state(false);
                setStatus("Couldn't add that disc.");
                return;
            }
            retro_game_info info{};
            info.path = want.c_str();
            if (!dc.replace_image_index(n, &info)) {
                dc.set_eject_state(false);
                setStatus("Couldn't open that disc.");
                return;
            }
            index = (int)n;
            while (list.size() < n) list.push_back("");  // keep positions in step with the emulator
            list.push_back(path);
            {
                std::lock_guard<std::mutex> l(stateMutex_);
                stateDiscs_ = list;
                stateMultiDisc_ = true;
            }
            if (FILE* f = std::fopen(discListPath(paths_.saveDir, game_).c_str(), "w")) {
                for (auto& p : list) std::fprintf(f, "%s\n", p.c_str());
                std::fclose(f);
            }
        }
        dc.set_image_index((unsigned)index);
        discIndex_ = index;
        discInsertIn_ = 60;
        refreshDiscs();
        discIndex_ = index;
        setStatus("Changing disc...");
    });
}

std::string RetroHost::sramFile() const {
    return paths_.saveDir + "/" + saveBaseName(saveIdPath_.empty() ? game_.path : saveIdPath_) + ".srm";
}

// Saves written before discs shared one: "<disc file name>.srm" for any disc of this game.
// Returns the newest one, or "".
static std::string oldSramPath(const std::string& dir, const GameEntry& g) {
    std::string want = saveBaseName(g.path), best;
    // the exact names older versions used: "<file name>.srm" for any disc of this game
    std::set<std::string> exact;
    std::vector<std::string> discs = g.discs;
    for (auto& p : siblingDiscs(g.path)) discs.push_back(p);
    discs.push_back(g.path);
    for (auto& p : discs) {
        std::string b = baseName(p);
        size_t dot = b.find_last_of('.');
        exact.insert((dot == std::string::npos ? b : b.substr(0, dot)) + ".srm");
    }
    time_t bestTime = 0;
    DIR* d = opendir(dir.c_str());
    if (!d) return "";
    while (dirent* e = readdir(d)) {
        std::string n = e->d_name;
        if (n.size() < 5 || n.compare(n.size() - 4, 4, ".srm") != 0) continue;
        if ((saveBaseName(n) != want && !exact.count(n)) || n == want + ".srm") continue;
        struct stat st;
        std::string p = dir + "/" + n;
        if (stat(p.c_str(), &st) == 0 && st.st_size > 0 && st.st_mtime >= bestTime) {
            best = p;
            bestTime = st.st_mtime;
        }
    }
    closedir(d);
    return best;
}

static uint64_t memHash(const void* d, size_t n) {
    uint64_t h = 1469598103934665603ull;
    const uint8_t* p = (const uint8_t*)d;
    for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 1099511628211ull;
    return h;
}

// Called every second: writes the save only when the game has changed it, so a save made just
// before quitting is on disk within a second.
void RetroHost::saveSram() {
    if (!loaded_ || !core_ || netGame_) return;
    void* d = core_->get_memory_data(RETRO_MEMORY_SAVE_RAM);
    size_t n = core_->get_memory_size(RETRO_MEMORY_SAVE_RAM);
    if (!d || !n) return;
    uint64_t h = memHash(d, n);
    if (h == sramHash_) return;
    sramHash_ = h;
    std::string p = sramFile();
    std::string tmp = p + ".tmp";
    FILE* f = std::fopen(tmp.c_str(), "wb");
    if (!f) return;
    bool ok = std::fwrite(d, 1, n, f) == n;
    std::fclose(f);
    if (ok) std::rename(tmp.c_str(), p.c_str());
}

void RetroHost::loadSram() {
    sramHash_ = 0;
    if (netGame_) return;
    void* d = core_->get_memory_data(RETRO_MEMORY_SAVE_RAM);
    size_t n = core_->get_memory_size(RETRO_MEMORY_SAVE_RAM);
    if (!d || !n) return;
    FILE* f = std::fopen(sramFile().c_str(), "rb");
    if (!f) {
        GameEntry id = game_;
        id.path = saveIdPath_;
        id.discs = discPaths_;
        std::string old = oldSramPath(paths_.saveDir, id);
        if (!old.empty()) {
            LOGI("using older save %s", old.c_str());
            f = std::fopen(old.c_str(), "rb");
        }
    }
    if (!f) return;
    size_t got = std::fread(d, 1, n, f);
    (void)got;
    std::fclose(f);
    sramHash_ = memHash(d, n);
}

// ---- emulator thread -----------------------------------------------------

void RetroHost::threadMain() {
    using clock = std::chrono::steady_clock;
    auto lastSave = clock::now(), fpsStart = clock::now();
    int fpsFrames = 0;
    glReady_ = initGl();
    while (!quit_) {
        std::deque<std::function<void()>> todo;
        {
            std::lock_guard<std::mutex> l(cmdMutex_);
            todo.swap(cmds_);
        }
        for (auto& f : todo) f();

        if (!loaded_ || (paused_ && !netActive_)) {
            netPoll();
            pending_ = 0;
            std::this_thread::sleep_for(std::chrono::milliseconds(4));
            continue;
        }
        if (audio_.disconnected.exchange(false)) audio_.start(audio_.sampleRate());

        if (pending_.load() <= 0) {
            netPoll();
            std::this_thread::sleep_for(std::chrono::microseconds(500));
            continue;
        }
        if (netActive_) {
            netPoll();
            if (!netStep()) {
                std::this_thread::sleep_for(std::chrono::microseconds(300));
                continue;
            }
            pending_.fetch_sub(1);
        } else {
            pending_.fetch_sub(1);
            core_->run();
        }
        ++fpsFrames;
        if (clock::now() - fpsStart >= std::chrono::seconds(1)) {
            emuFps_ = fpsFrames / std::chrono::duration<float>(clock::now() - fpsStart).count();
            fpsFrames = 0;
            fpsStart = clock::now();
        }
        if (discInsertIn_ > 0 && --discInsertIn_ == 0 && core_ && core_->hasDisk) {
            core_->disk.set_eject_state(false);
            refreshDiscs();
            setStatus("Disc " + std::to_string(discIndex_.load() + 1) + " is in. Playing " + game_.title);
        }

        if (clock::now() - lastSave > std::chrono::seconds(1)) {
            saveSram();
            lastSave = clock::now();
        }
    }
    if (netActive_ || link_.open()) netEnd("");
    doUnload();
    destroyGl();
}

// ---- GPU-rendered cores --------------------------------------------------

bool RetroHost::initGl() {
    if (dpy_ == EGL_NO_DISPLAY || share_ == EGL_NO_CONTEXT) return false;
    const EGLint ctxAttr[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    ctx_ = eglCreateContext(dpy_, cfg_, share_, ctxAttr);
    const EGLint pb[] = {EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE};
    surf_ = eglCreatePbufferSurface(dpy_, cfg_, pb);
    if (ctx_ == EGL_NO_CONTEXT || surf_ == EGL_NO_SURFACE || !eglMakeCurrent(dpy_, surf_, surf_, ctx_)) {
        LOGE("emulator GL context failed (0x%x) - HD renderer unavailable", eglGetError());
        return false;
    }
    LOGI("emulator GL context ready");
    return true;
}

void RetroHost::destroyGl() {
    if (!glReady_) return;
    for (auto& r : ring_) {
        if (r.fbo) glDeleteFramebuffers(1, &r.fbo);
        if (r.tex) glDeleteTextures(1, &r.tex);
    }
    for (auto& d : graveyard_) {
        glDeleteFramebuffers(1, &d.fbo);
        glDeleteTextures(1, &d.tex);
    }
    if (coreFbo_) glDeleteFramebuffers(1, &coreFbo_);
    if (coreColor_) glDeleteRenderbuffers(1, &coreColor_);
    if (coreDepth_) glDeleteRenderbuffers(1, &coreDepth_);
    eglMakeCurrent(dpy_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroySurface(dpy_, surf_);
    eglDestroyContext(dpy_, ctx_);
    glReady_ = false;
}

void RetroHost::ensureCoreFbo(unsigned w, unsigned h) {
    GLint maxRb = 4096;
    glGetIntegerv(GL_MAX_RENDERBUFFER_SIZE, &maxRb);
    w = std::min<unsigned>(std::max(w, 64u), (unsigned)maxRb);
    h = std::min<unsigned>(std::max(h, 64u), (unsigned)maxRb);
    if (coreFbo_ && w <= fboW_ && h <= fboH_) return;
    w = std::max(w, fboW_);
    h = std::max(h, fboH_);
    GLint prevFb = 0, prevRb = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFb);
    glGetIntegerv(GL_RENDERBUFFER_BINDING, &prevRb);
    if (!coreFbo_) glGenFramebuffers(1, &coreFbo_);
    if (!coreColor_) glGenRenderbuffers(1, &coreColor_);
    glBindRenderbuffer(GL_RENDERBUFFER, coreColor_);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, (GLsizei)w, (GLsizei)h);
    glBindFramebuffer(GL_FRAMEBUFFER, coreFbo_);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, coreColor_);
    if (hw_.depth) {
        if (!coreDepth_) glGenRenderbuffers(1, &coreDepth_);
        glBindRenderbuffer(GL_RENDERBUFFER, coreDepth_);
        glRenderbufferStorage(GL_RENDERBUFFER, hw_.stencil ? GL_DEPTH24_STENCIL8 : GL_DEPTH_COMPONENT24, (GLsizei)w,
                              (GLsizei)h);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, hw_.stencil ? GL_DEPTH_STENCIL_ATTACHMENT : GL_DEPTH_ATTACHMENT,
                                  GL_RENDERBUFFER, coreDepth_);
    }
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) LOGE("core framebuffer incomplete");
    glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)prevFb);
    glBindRenderbuffer(GL_RENDERBUFFER, (GLuint)prevRb);
    fboW_ = w;
    fboH_ = h;
    LOGI("core framebuffer %ux%u", w, h);
}

// Copy the core's picture (bottom-left origin) into a top-row-first mipmapped texture
// the renderer can sample on its own context. A fence tells the renderer when it's ready.
void RetroHost::publishHwFrame(unsigned w, unsigned h) {
    w = std::min(w, fboW_);
    h = std::min(h, fboH_);
    if (!w || !h) return;

    for (auto it = graveyard_.begin(); it != graveyard_.end();) {
        if (--it->frames <= 0) {
            glDeleteFramebuffers(1, &it->fbo);
            glDeleteTextures(1, &it->tex);
            it = graveyard_.erase(it);
        } else {
            ++it;
        }
    }

    GLint prevRead = 0, prevDraw = 0, prevTex = 0, prevUnit = 0;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prevRead);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prevDraw);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prevUnit);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex);
    GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
    glDisable(GL_SCISSOR_TEST);

    ringIdx_ = (ringIdx_ + 1) % 4;
    RingTex& r = ring_[ringIdx_];
    if (r.w != (int)w || r.h != (int)h) {
        if (r.tex) graveyard_.push_back({r.tex, r.fbo, 8});
        glGenTextures(1, &r.tex);
        glBindTexture(GL_TEXTURE_2D, r.tex);
        int levels = 1 + (int)std::floor(std::log2((double)std::max(w, h)));
        glTexStorage2D(GL_TEXTURE_2D, levels, GL_RGBA8, (GLsizei)w, (GLsizei)h);
        glGenFramebuffers(1, &r.fbo);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, r.fbo);
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, r.tex, 0);
        r.w = (int)w;
        r.h = (int)h;
    }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, coreFbo_);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, r.fbo);
    bool flip = hw_.bottom_left_origin;
    glBlitFramebuffer(0, 0, (GLint)w, (GLint)h, 0, flip ? (GLint)h : 0, (GLint)w, flip ? 0 : (GLint)h,
                      GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glBindTexture(GL_TEXTURE_2D, r.tex);
    glGenerateMipmap(GL_TEXTURE_2D);

    glBindTexture(GL_TEXTURE_2D, (GLuint)prevTex);
    glActiveTexture((GLenum)prevUnit);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)prevRead);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)prevDraw);
    if (scissor) glEnable(GL_SCISSOR_TEST);

    GLsync fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    glFlush();
    std::lock_guard<std::mutex> l(frameMutex_);
    if (hwFence_) glDeleteSync(hwFence_);  // renderer skipped the previous frame
    hwFence_ = fence;
    hwTex_ = r.tex;
    frameW_ = (int)w;
    frameH_ = (int)h;
    frameIsHw_ = true;
    ++frameSeq_;
}

// ---- callbacks -----------------------------------------------------------

bool RetroHost::env(unsigned cmd, void* data) {
    switch (cmd & ~RETRO_ENVIRONMENT_EXPERIMENTAL) {
    case RETRO_ENVIRONMENT_GET_CAN_DUPE:
        *(bool*)data = true;
        return true;
    case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT: {
        int f = *(const enum retro_pixel_format*)data;
        if (f == RETRO_PIXEL_FORMAT_XRGB8888 || f == RETRO_PIXEL_FORMAT_RGB565 || f == RETRO_PIXEL_FORMAT_0RGB1555) {
            pixelFormat_ = f;
            return true;
        }
        return false;
    }
    case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
        *(const char**)data = paths_.systemDir.c_str();
        return true;
    case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
    case RETRO_ENVIRONMENT_GET_CORE_ASSETS_DIRECTORY:
        *(const char**)data = paths_.saveDir.c_str();
        return true;
    case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
        ((retro_log_callback*)data)->log = cbLog;
        return true;
    case RETRO_ENVIRONMENT_GET_RUMBLE_INTERFACE:
        ((retro_rumble_interface*)data)->set_rumble_state = cbRumble;
        return true;
    case RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION:
        return false;  // forces the simple SET_VARIABLES path
    case RETRO_ENVIRONMENT_SET_VARIABLES: {
        std::lock_guard<std::mutex> l(optMutex_);
        for (auto* v = (const retro_variable*)data; v && v->key; ++v) {
            std::string val = v->value ? v->value : "";
            size_t semi = val.find("; ");
            std::string list = semi == std::string::npos ? val : val.substr(semi + 2);
            size_t bar = list.find('|');
            optDefaults_[v->key] = bar == std::string::npos ? list : list.substr(0, bar);
        }
        optDirty_ = true;
        return true;
    }
    case RETRO_ENVIRONMENT_GET_VARIABLE: {
        auto* v = (retro_variable*)data;
        if (!v || !v->key) return false;
        std::lock_guard<std::mutex> l(optMutex_);
        std::string k = v->key;
        auto o = optOverrides_.find(k);
        std::string val;
        if (o != optOverrides_.end()) val = o->second;
        else {
            auto d = optDefaults_.find(k);
            if (d == optDefaults_.end()) { v->value = nullptr; return false; }
            val = d->second;
        }
        auto& slot = optCache_[k];
        if (slot != val) slot = val;
        v->value = slot.c_str();
        return true;
    }
    case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE: {
        std::lock_guard<std::mutex> l(optMutex_);
        *(bool*)data = optDirty_;
        optDirty_ = false;
        return true;
    }
    case RETRO_ENVIRONMENT_SET_GEOMETRY:
    case RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO:
        if ((cmd & ~RETRO_ENVIRONMENT_EXPERIMENTAL) == RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO) {
            auto* av = (const retro_system_av_info*)data;
            if (av->timing.fps > 1) fps_ = av->timing.fps;
            if (hwActive_) ensureCoreFbo(av->geometry.max_width, av->geometry.max_height);
        }
        return true;
    case RETRO_ENVIRONMENT_SET_MESSAGE: {
        auto* m = (const retro_message*)data;
        if (m && m->msg) LOGI("core message: %s", m->msg);
        return true;
    }
    case RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS:
    case RETRO_ENVIRONMENT_SET_CONTROLLER_INFO:
    case RETRO_ENVIRONMENT_SET_PERFORMANCE_LEVEL:
    case RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME:
        return true;
    case RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER:
        if (!glReady_) return false;
        *(unsigned*)data = RETRO_HW_CONTEXT_OPENGLES_VERSION;
        return true;
    case RETRO_ENVIRONMENT_SET_HW_RENDER: {
        auto* cb = (retro_hw_render_callback*)data;
        bool gles3 = cb->context_type == RETRO_HW_CONTEXT_OPENGLES3 ||
                     (cb->context_type == RETRO_HW_CONTEXT_OPENGLES_VERSION && cb->version_major >= 3);
        if (!glReady_ || !gles3) return false;
        cb->get_current_framebuffer = hwGetFb;
        cb->get_proc_address = hwGetProc;
        hw_ = *cb;
        hwRequested_ = true;
        LOGI("core requested GLES %u.%u renderer", cb->version_major, cb->version_minor);
        return true;
    }
    case RETRO_ENVIRONMENT_SET_HW_SHARED_CONTEXT:
        return true;
    case RETRO_ENVIRONMENT_SET_DISK_CONTROL_INTERFACE:
        if (loadingCore_ && data) {
            loadingCore_->disk = *(const retro_disk_control_callback*)data;
            loadingCore_->hasDisk = true;
        }
        return true;
    case RETRO_ENVIRONMENT_GET_LANGUAGE:
        *(unsigned*)data = RETRO_LANGUAGE_ENGLISH;
        return true;
    default:
        return false;
    }
}

void RetroHost::video(const void* data, unsigned w, unsigned h, size_t pitch) {
    if (!data || !w || !h) return;
    if (data == RETRO_HW_FRAME_BUFFER_VALID) {
        if (hwActive_) publishHwFrame(w, h);
        return;
    }
    std::lock_guard<std::mutex> l(frameMutex_);
    frame_.resize((size_t)w * h);
    const auto* src = (const uint8_t*)data;
    if (pixelFormat_ == RETRO_PIXEL_FORMAT_XRGB8888) {
        for (unsigned y = 0; y < h; ++y) std::memcpy(&frame_[(size_t)y * w], src + y * pitch, (size_t)w * 4);
    } else {
        bool is565 = pixelFormat_ == RETRO_PIXEL_FORMAT_RGB565;
        for (unsigned y = 0; y < h; ++y) {
            const auto* row = (const uint16_t*)(src + y * pitch);
            uint32_t* dst = &frame_[(size_t)y * w];
            for (unsigned x = 0; x < w; ++x) {
                uint16_t p = row[x];
                uint32_t r, g, b;
                if (is565) { r = p >> 11 & 31; g = p >> 5 & 63; b = p & 31; r = r << 3 | r >> 2; g = g << 2 | g >> 4; b = b << 3 | b >> 2; }
                else { r = p >> 10 & 31; g = p >> 5 & 31; b = p & 31; r = r << 3 | r >> 2; g = g << 3 | g >> 2; b = b << 3 | b >> 2; }
                dst[x] = r << 16 | g << 8 | b;
            }
        }
    }
    frameW_ = (int)w;
    frameH_ = (int)h;
    frameIsHw_ = false;
    ++frameSeq_;
}

bool RetroHost::fetchFrame(uint64_t& lastSeq, const std::function<void(const FrameView&)>& upload) {
    std::lock_guard<std::mutex> l(frameMutex_);
    if (frameSeq_ == lastSeq) return false;
    lastSeq = frameSeq_;
    FrameView v;
    v.w = frameW_;
    v.h = frameH_;
    if (frameW_ && frameH_) {
        if (frameIsHw_) {
            v.hw = true;
            v.tex = hwTex_;
            v.fence = hwFence_;
            hwFence_ = nullptr;  // the renderer owns it now
        } else {
            v.px = frame_.data();
        }
    }
    upload(v);
    return true;
}

// Emulation is locked to the display, which runs a hair off the game's exact rate,
// so audio is resampled very slightly (at most 0.5%) to keep the buffer level steady.
size_t RetroHost::audioBatch(const int16_t* in, size_t frames) {
    if (!audio_.running() || !frames) return frames;
    double target = audio_.sampleRate() * 0.07;
    double fill = (double)audio_.queuedFrames();
    double err = std::max(-1.0, std::min(1.0, (target - fill) / target));
    double ratio = 1.0 + err * 0.005;  // >1 = produce more samples
    double step = 1.0 / ratio;
    resOut_.clear();
    double pos = resPhase_;
    const double n = (double)frames;
    while (pos < n) {
        size_t i = (size_t)pos;
        double fr = pos - (double)i;
        // x(0) = previous batch's last frame, x(k>=1) = in[k-1]
        const int16_t* a = i == 0 ? resPrev_ : &in[(i - 1) * 2];
        const int16_t* b = &in[i * 2];
        resOut_.push_back((int16_t)(a[0] + (b[0] - a[0]) * fr));
        resOut_.push_back((int16_t)(a[1] + (b[1] - a[1]) * fr));
        pos += step;
    }
    resPhase_ = pos - n;
    resPrev_[0] = in[(frames - 1) * 2];
    resPrev_[1] = in[(frames - 1) * 2 + 1];
    audio_.write(resOut_.data(), resOut_.size() / 2);
    return frames;
}

void RetroHost::audioSample(int16_t l, int16_t r) {
    int16_t s[2] = {l, r};
    audioBatch(s, 1);
}

void RetroHost::submitInput(const InputFrame& f) {
    std::lock_guard<std::mutex> l(inputMutex_);
    latest_ = f;
    for (int p = 0; p < 2; ++p) {
        latchTrigger_[p] |= f.gun[p].trigger;
        latchReload_[p] |= f.gun[p].reload;
        latchA_[p] |= f.gun[p].auxA;
        latchB_[p] |= f.gun[p].auxB;
    }
}

void RetroHost::inputPoll() {
    if (netActive_) return;  // lockstep already filled cur_ for this frame
    std::lock_guard<std::mutex> l(inputMutex_);
    cur_ = latest_;
    for (int p = 0; p < 2; ++p) {
        cur_.gun[p].trigger |= latchTrigger_[p];
        cur_.gun[p].reload |= latchReload_[p];
        cur_.gun[p].auxA |= latchA_[p];
        cur_.gun[p].auxB |= latchB_[p];
        latchTrigger_[p] = latchReload_[p] = latchA_[p] = latchB_[p] = false;
    }
}

int16_t RetroHost::inputState(unsigned port, unsigned device, unsigned index, unsigned id) {
    if (port > 3) return 0;
    if ((device & RETRO_DEVICE_MASK) == RETRO_DEVICE_JOYPAD) {
        // Gamepads: port 1 is player 1's pad, port 2 player 2's. Ports with a gun ignore it.
        uint16_t pad = cur_.gun[port & 1].pad;
        if (id == RETRO_DEVICE_ID_JOYPAD_MASK) return (int16_t)pad;
        return id < 16 ? (pad >> id) & 1 : 0;
    }
    if ((device & RETRO_DEVICE_MASK) != RETRO_DEVICE_LIGHTGUN) return 0;
    // Guns can sit in any port (the NES Zapper and Sega guns use port 2). The first port the
    // game reads a gun from is player 1, the next is player 2. This is deterministic, so it's
    // the same on both headsets in online play.
    if (lgPlayer_[port] < 0) lgPlayer_[port] = lgNext_ < 2 ? lgNext_++ : 1;
    const GunState& g = cur_.gun[lgPlayer_[port]];
    switch (id) {
    case RETRO_DEVICE_ID_LIGHTGUN_SCREEN_X: return g.x;
    case RETRO_DEVICE_ID_LIGHTGUN_SCREEN_Y: return g.y;
    case RETRO_DEVICE_ID_LIGHTGUN_IS_OFFSCREEN: return g.offscreen;
    case RETRO_DEVICE_ID_LIGHTGUN_TRIGGER: return g.trigger;
    case RETRO_DEVICE_ID_LIGHTGUN_RELOAD: return g.reload;
    case RETRO_DEVICE_ID_LIGHTGUN_AUX_A: return g.auxA;
    case RETRO_DEVICE_ID_LIGHTGUN_AUX_B: return g.auxB;
    case RETRO_DEVICE_ID_LIGHTGUN_START: return g.start;
    default: return 0;
    }
}

// ---- online play ---------------------------------------------------------
// Both headsets run the same core on the same disc. Each frame's gun input is sent to the
// other side; a frame only runs once both players' inputs for it are known. Inputs are
// scheduled `delay_` frames ahead so the network round trip is hidden.

void RetroHost::netSetStatus(const std::string& s) {
    std::lock_guard<std::mutex> l(netMutex_);
    netStatus_ = s;
    LOGI("net: %s", s.c_str());
}

std::string RetroHost::netStatus() {
    std::lock_guard<std::mutex> l(netMutex_);
    return netStatus_;
}

bool RetroHost::netRemoteGun(GunState& g) {
    std::lock_guard<std::mutex> l(netMutex_);
    g = remoteGun_;
    return remoteGunValid_ && netActive_;
}

void RetroHost::netHost() {
    push(cmdMutex_, cmds_, [this] {
        netEnd("");
        std::string err;
        if (!link_.host(net::kPort, err)) {
            netSetStatus("Couldn't host: " + err);
            return;
        }
        netState_ = NetState::Hosting;
        lastRecv_ = net::nowMicros();
        netSetStatus("Waiting for player 2 to join...");
    });
}

void RetroHost::netJoin(const std::string& ip) {
    push(cmdMutex_, cmds_, [this, ip] {
        netEnd("");
        std::string err;
        if (!link_.join(ip, net::kPort, err)) {
            netSetStatus("Couldn't join: " + err);
            return;
        }
        netState_ = NetState::Connecting;
        lastRecv_ = net::nowMicros();
        lastResend_ = 0;
        netSetStatus("Connecting to " + ip + "...");
    });
}

void RetroHost::netLeave() { push(cmdMutex_, cmds_, [this] { netEnd("Left online play"); }); }

void RetroHost::netStartGame(const GameEntry& g, uint64_t hash, uint64_t size) {
    push(cmdMutex_, cmds_, [this, g, hash, size] {
        if (netState_ != NetState::Lobby && netState_ != NetState::Playing && netState_ != NetState::Starting) return;
        if (netActive_) { netActive_ = false; doUnload(); }
        hostGame_ = g;
        hostStart_.session = (uint32_t)(net::nowMicros() * 2654435761u) | 1u;
        int ping = pingMs_.load();
        hostStart_.delay = (uint8_t)std::clamp((int)std::ceil(ping / 2.0 / 16.7) + 2, 2, 10);
        hostStart_.gameHash = hash;
        hostStart_.gameSize = size;
        hostStart_.core = g.core;
        hostStart_.title = g.title;
        netState_ = NetState::Starting;
        lastResend_ = 0;
        netSetStatus("Asking player 2 to load " + g.title + "...");
    });
}

bool RetroHost::netTakeStart(net::StartInfo& out) {
    std::lock_guard<std::mutex> l(netMutex_);
    if (!startPending_) return false;
    startPending_ = false;
    out = guestStart_;
    return true;
}

void RetroHost::netAccept(const GameEntry& g) {
    push(cmdMutex_, cmds_, [this, g] {
        net::StartInfo st;
        {
            std::lock_guard<std::mutex> l(netMutex_);
            st = guestStart_;
        }
        session_ = st.session;
        delay_ = st.delay;
        netGame_ = true;
        doLoad(g, false);
        if (!loaded_) {
            netGame_ = false;
            link_.send(net::Link::reject("player 2 couldn't start the game"));
            netState_ = NetState::Lobby;
            return;
        }
        netBegin();
        link_.send(net::Link::ready(session_));
    });
}

void RetroHost::netRefuse(const std::string& why) {
    push(cmdMutex_, cmds_, [this, why] {
        link_.send(net::Link::reject(why));
        netState_ = NetState::Lobby;
        netSetStatus("Couldn't join the game: " + why);
    });
}

void RetroHost::netBegin() {
    localIn_.clear();
    remoteIn_.clear();
    myCsum_.clear();
    theirCsum_.clear();
    net::WireGun idle;  // off-screen, nothing pressed
    for (uint32_t f = 0; f < delay_; ++f) localIn_[f] = remoteIn_[f] = idle;
    netFrame_ = 0;
    gotRemoteInput_ = false;
    desync_ = false;
    stallSince_ = 0;
    {
        std::lock_guard<std::mutex> l(inputMutex_);
        for (int p = 0; p < 2; ++p) latchTrigger_[p] = latchReload_[p] = latchA_[p] = latchB_[p] = false;
    }
    applyPorts();
    netActive_ = true;
    netState_ = NetState::Playing;
    netSetStatus(std::string("Online: ") + (netIsHost() ? "you are player 1" : "you are player 2") +
                 " (delay " + std::to_string(delay_) + " frames)");
}

void RetroHost::netEnd(const std::string& why) {
    bool was = netActive_;
    netActive_ = false;
    link_.close();
    netState_ = NetState::Off;
    {
        std::lock_guard<std::mutex> l(netMutex_);
        startPending_ = false;
        remoteGunValid_ = false;
    }
    if (was && netGame_) {
        // An online game used a blank memory card; don't keep playing it as if it were local.
        doUnload();
    }
    netGame_ = false;
    applyPorts();
    if (!why.empty()) netSetStatus(why);
}

uint64_t RetroHost::ramHash() {
    if (!core_) return 0;
    auto* d = (const uint8_t*)core_->get_memory_data(RETRO_MEMORY_SYSTEM_RAM);
    size_t n = core_->get_memory_size(RETRO_MEMORY_SYSTEM_RAM);
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; d && i < n; ++i) h = (h ^ d[i]) * 1099511628211ull;
    return h;
}

void RetroHost::netSendInputs(bool force) {
    uint64_t now = net::nowMicros();
    if (!force && now - lastSend_ < 8000) return;
    lastSend_ = now;
    if (localIn_.empty()) return;
    uint32_t newest = localIn_.rbegin()->first;
    uint32_t first = newest >= 31 ? newest - 31 : 0;
    first = std::max(first, localIn_.begin()->first);
    std::vector<net::WireGun> g;
    for (uint32_t f = first; f <= newest; ++f) {
        auto it = localIn_.find(f);
        g.push_back(it != localIn_.end() ? it->second : net::WireGun());
    }
    link_.send(net::Link::input(session_, first, g));
}

bool RetroHost::netStep() {
    auto rIt = remoteIn_.find(netFrame_);
    auto lIt = localIn_.find(netFrame_);
    if (rIt == remoteIn_.end() || lIt == localIn_.end()) {
        uint64_t now = net::nowMicros();
        if (!stallSince_) stallSince_ = now;
        if (now - stallSince_ > 1500000) netSetStatus("Waiting for the other player...");
        netSendInputs(false);
        return false;
    }
    if (stallSince_ && net::nowMicros() - stallSince_ > 1500000)
        netSetStatus(std::string("Online: ") + (netIsHost() ? "you are player 1" : "you are player 2"));
    stallSince_ = 0;

    // Schedule this headset's current gun state for a frame `delay_` ahead.
    GunState mine;
    {
        std::lock_guard<std::mutex> l(inputMutex_);
        mine = latest_.gun[0];
        mine.trigger |= latchTrigger_[0];
        mine.reload |= latchReload_[0];
        mine.auxA |= latchA_[0];
        mine.auxB |= latchB_[0];
        latchTrigger_[0] = latchReload_[0] = latchA_[0] = latchB_[0] = false;
    }
    localIn_[netFrame_ + delay_] = net::WireGun::from(mine);
    netSendInputs(true);

    GunState local = lIt->second.to(), remote = rIt->second.to();
    bool host = netIsHost();
    cur_.gun[0] = host ? local : remote;
    cur_.gun[1] = host ? remote : local;
    {
        std::lock_guard<std::mutex> l(netMutex_);
        remoteGun_ = remote;
        remoteGunValid_ = true;
    }
    core_->run();

    uint32_t f = netFrame_++;
    if (f > 0 && f % 120 == 0) {
        uint64_t h = ramHash();
        myCsum_[f] = h;
        link_.send(net::Link::checksum(session_, f, h));
        auto t = theirCsum_.find(f);
        if (t != theirCsum_.end() && t->second != h && !desync_) {
            desync_ = true;
            netSetStatus("Out of sync! Pick the game again to restart the match.");
        }
    }
    // Forget old frames.
    while (!localIn_.empty() && localIn_.begin()->first + 64 < netFrame_) localIn_.erase(localIn_.begin());
    while (!remoteIn_.empty() && remoteIn_.begin()->first + 64 < netFrame_) remoteIn_.erase(remoteIn_.begin());
    while (myCsum_.size() > 32) myCsum_.erase(myCsum_.begin());
    while (theirCsum_.size() > 32) theirCsum_.erase(theirCsum_.begin());
    return true;
}

void RetroHost::netPoll() {
    if (!link_.open()) return;
    uint64_t now = net::nowMicros();
    std::vector<uint8_t> pkt;
    while (link_.recv(pkt)) {
        net::Reader r{};
        uint8_t type = net::parse(pkt, r);
        if (!type) continue;
        lastRecv_ = now;
        switch ((net::Msg)type) {
        case net::Msg::Hello:
            if (netIsHost()) {
                link_.send(net::Link::simple(net::Msg::Welcome));
                if (netState_ == NetState::Hosting) {
                    netState_ = NetState::Lobby;
                    netSetStatus("Player 2 joined! Choose a game to start.");
                }
            }
            break;
        case net::Msg::Welcome:
            if (netState_ == NetState::Connecting) {
                netState_ = NetState::Lobby;
                netSetStatus("Connected. Waiting for player 1 to choose a game...");
            }
            break;
        case net::Msg::Start: {
            if (netIsHost()) break;
            net::StartInfo st;
            st.session = r.get<uint32_t>();
            st.delay = r.get<uint8_t>();
            st.gameHash = r.get<uint64_t>();
            st.gameSize = r.get<uint64_t>();
            st.core = r.str();
            st.title = r.str();
            if (!r.ok) break;
            if (st.session == session_ && netActive_) {
                link_.send(net::Link::ready(session_));  // our READY was lost
                break;
            }
            if (netState_ == NetState::Starting) break;  // already deciding
            if (netActive_) { netActive_ = false; doUnload(); }
            netState_ = NetState::Starting;
            std::lock_guard<std::mutex> l(netMutex_);
            guestStart_ = st;
            startPending_ = true;
            netStatus_ = "Player 1 chose " + st.title + ". Loading...";
            break;
        }
        case net::Msg::Ready: {
            uint32_t sess = r.get<uint32_t>();
            if (!netIsHost() || !r.ok || netState_ != NetState::Starting || sess != hostStart_.session) break;
            session_ = hostStart_.session;
            delay_ = hostStart_.delay;
            netGame_ = true;
            doLoad(hostGame_, false);
            if (!loaded_) {
                netGame_ = false;
                netState_ = NetState::Lobby;
                break;
            }
            netBegin();
            break;
        }
        case net::Msg::Reject: {
            std::string why = r.str();
            netState_ = NetState::Lobby;
            netSetStatus("Other player: " + why);
            break;
        }
        case net::Msg::Input: {
            uint32_t sess = r.get<uint32_t>();
            uint32_t first = r.get<uint32_t>();
            uint8_t n = r.get<uint8_t>();
            if (!r.ok || sess != session_ || !netActive_) break;
            for (uint8_t i = 0; i < n; ++i) {
                net::WireGun g;
                g.x = r.get<int16_t>();
                g.y = r.get<int16_t>();
                g.flags = r.get<uint8_t>();
                g.pad = r.get<uint16_t>();
                if (!r.ok) break;
                uint32_t f = first + i;
                if (f + 64 >= netFrame_) remoteIn_[f] = g;
            }
            gotRemoteInput_ = true;
            break;
        }
        case net::Msg::Checksum: {
            uint32_t sess = r.get<uint32_t>();
            uint32_t f = r.get<uint32_t>();
            uint64_t h = r.get<uint64_t>();
            if (!r.ok || sess != session_) break;
            theirCsum_[f] = h;
            auto m = myCsum_.find(f);
            if (m != myCsum_.end() && m->second != h && !desync_) {
                desync_ = true;
                netSetStatus("Out of sync! Pick the game again to restart the match.");
            }
            break;
        }
        case net::Msg::Ping:
            link_.send(net::Link::ping(net::Msg::Pong, r.get<uint64_t>()));
            break;
        case net::Msg::Pong: {
            uint64_t t = r.get<uint64_t>();
            if (r.ok && t <= now) pingMs_ = (int)((now - t) / 1000);
            break;
        }
        case net::Msg::Bye:
            netEnd("The other player left.");
            return;
        default:
            break;
        }
    }

    // Keep handshakes moving even if a packet gets lost.
    if (now - lastResend_ > 300000) {
        lastResend_ = now;
        NetState st = netState_;
        if (st == NetState::Connecting) link_.send(net::Link::simple(net::Msg::Hello));
        if (st == NetState::Starting && netIsHost()) link_.send(net::Link::start(hostStart_));
        if (netActive_ && !netIsHost() && !gotRemoteInput_) link_.send(net::Link::ready(session_));
    }
    if (link_.hasPeer() && now - lastPing_ > 1000000) {
        lastPing_ = now;
        link_.send(net::Link::ping(net::Msg::Ping, now));
    }
    NetState st = netState_;
    if (st != NetState::Hosting && st != NetState::Off && now - lastRecv_ > 10000000) {
        netEnd(st == NetState::Connecting ? "Couldn't reach that address (check the IP, and that port 7845 is open)."
                                          : "Connection lost.");
    }
}
