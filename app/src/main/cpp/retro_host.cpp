#include "retro_host.h"
#include "libretro.h"
#include "log.h"
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <algorithm>
#include <cstring>
#include <dlfcn.h>
#include <sys/stat.h>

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
void RetroHost::unload() { push(cmdMutex_, cmds_, [this] { doUnload(); }); }
void RetroHost::reset() {
    push(cmdMutex_, cmds_, [this] { if (loaded_ && core_) core_->reset(); });
}
void RetroHost::setPlayer2(bool enabled) {
    push(cmdMutex_, cmds_, [this, enabled] { player2_ = enabled; applyPorts(); });
}
void RetroHost::setSystemDir(const std::string& dir) {
    push(cmdMutex_, cmds_, [this, dir] { paths_.systemDir = dir; });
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

std::string RetroHost::loadedTitle() {
    std::lock_guard<std::mutex> l(cmdMutex_);
    return loaded_ ? game_.title : std::string();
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
    gi.path = g.path.c_str();
    romData_.clear();
    if (!si.need_fullpath) {
        FILE* f = std::fopen(g.path.c_str(), "rb");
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
    if (!c->load_game(&gi)) {
        core_ = nullptr;
        setStatus("Couldn't start " + g.title + ". Check the file and BIOS.");
        return;
    }
    retro_system_av_info av{};
    c->get_system_av_info(&av);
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

    bool bios = false;
    for (const char* b : {"scph5501.bin", "scph5500.bin", "scph5502.bin", "scph1001.bin", "scph7001.bin",
                          "scph101.bin", "psxonpsp660.bin"})
        if (fileExists(paths_.systemDir + "/" + b)) bios = true;
    if (g.core == "pcsx_rearmed" && !bios)
        setStatus("Playing " + g.title + " (no BIOS found - using built-in HLE BIOS)");
    else
        setStatus("Playing " + g.title);
}

void RetroHost::doUnload() {
    if (!loaded_ || !core_) return;
    saveSram();
    core_->unload_game();
    loaded_ = false;
    core_ = nullptr;
    {
        std::lock_guard<std::mutex> l(frameMutex_);
        frameW_ = frameH_ = 0;
        ++frameSeq_;
    }
    setStatus("");
}

void RetroHost::applyPorts() {
    if (!core_) return;
    core_->set_controller_port_device(0, game_.gunDevice);
    core_->set_controller_port_device(1, player2_ ? game_.gunDevice : RETRO_DEVICE_NONE);
}

static std::string sramPath(const std::string& dir, const GameEntry& g) {
    std::string b = baseName(g.path);
    size_t dot = b.find_last_of('.');
    if (dot != std::string::npos) b = b.substr(0, dot);
    return dir + "/" + b + ".srm";
}

void RetroHost::saveSram() {
    if (!loaded_ || !core_) return;
    void* d = core_->get_memory_data(RETRO_MEMORY_SAVE_RAM);
    size_t n = core_->get_memory_size(RETRO_MEMORY_SAVE_RAM);
    if (!d || !n) return;
    std::string p = sramPath(paths_.saveDir, game_);
    std::string tmp = p + ".tmp";
    FILE* f = std::fopen(tmp.c_str(), "wb");
    if (!f) return;
    bool ok = std::fwrite(d, 1, n, f) == n;
    std::fclose(f);
    if (ok) std::rename(tmp.c_str(), p.c_str());
}

void RetroHost::loadSram() {
    void* d = core_->get_memory_data(RETRO_MEMORY_SAVE_RAM);
    size_t n = core_->get_memory_size(RETRO_MEMORY_SAVE_RAM);
    if (!d || !n) return;
    FILE* f = std::fopen(sramPath(paths_.saveDir, game_).c_str(), "rb");
    if (!f) return;
    size_t got = std::fread(d, 1, n, f);
    (void)got;
    std::fclose(f);
}

// ---- emulator thread -----------------------------------------------------

void RetroHost::threadMain() {
    using clock = std::chrono::steady_clock;
    auto lastSave = clock::now();
    while (!quit_) {
        std::deque<std::function<void()>> todo;
        {
            std::lock_guard<std::mutex> l(cmdMutex_);
            todo.swap(cmds_);
        }
        for (auto& f : todo) f();

        if (!loaded_ || paused_) {
            pending_ = 0;
            std::this_thread::sleep_for(std::chrono::milliseconds(4));
            continue;
        }
        if (audio_.disconnected.exchange(false)) audio_.start(audio_.sampleRate());

        if (pending_.load() <= 0) {
            std::this_thread::sleep_for(std::chrono::microseconds(500));
            continue;
        }
        pending_.fetch_sub(1);
        core_->run();

        if (clock::now() - lastSave > std::chrono::seconds(30)) {
            saveSram();
            lastSave = clock::now();
        }
    }
    doUnload();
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
    case RETRO_ENVIRONMENT_GET_LANGUAGE:
        *(unsigned*)data = RETRO_LANGUAGE_ENGLISH;
        return true;
    default:
        return false;
    }
}

void RetroHost::video(const void* data, unsigned w, unsigned h, size_t pitch) {
    if (!data || data == RETRO_HW_FRAME_BUFFER_VALID || !w || !h) return;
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
    ++frameSeq_;
}

bool RetroHost::fetchFrame(uint64_t& lastSeq, const std::function<void(const uint32_t*, int, int)>& upload) {
    std::lock_guard<std::mutex> l(frameMutex_);
    if (frameSeq_ == lastSeq) return false;
    lastSeq = frameSeq_;
    upload(frameW_ && frameH_ ? frame_.data() : nullptr, frameW_, frameH_);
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
    if (port > 1) return 0;
    const GunState& g = cur_.gun[port];
    if ((device & RETRO_DEVICE_MASK) != RETRO_DEVICE_LIGHTGUN) return 0;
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
