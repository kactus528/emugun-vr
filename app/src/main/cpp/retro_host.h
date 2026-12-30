// Minimal libretro frontend. All core calls happen on one emulator thread, which also
// owns a GL context shared with the renderer so GPU-rendered cores (HD) can draw.
#pragma once
#include "audio.h"
#include "input_frame.h"
#include "library.h"
#include "libretro.h"
#include "net.h"
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <atomic>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// What the renderer gets each new frame: CPU pixels (software cores) or a GL texture (HD cores).
struct FrameView {
    const uint32_t* px = nullptr;  // XRGB8888 (BGRX bytes), top row first
    int w = 0, h = 0;
    bool hw = false;
    GLuint tex = 0;                // RGBA8, top row first, mipmapped
    GLsync fence = nullptr;        // wait on this before sampling tex, then delete it
};

std::string stateFile(const std::string& saveDir, const GameEntry& g, int slot);

class RetroHost {
public:
    struct Paths {
        std::string libDir;     // APK native library dir (cores live here)
        std::string systemDir;  // BIOS files
        std::string saveDir;    // memory cards
    };

    void setEgl(EGLDisplay d, EGLConfig c, EGLContext shareWith) { dpy_ = d; cfg_ = c; share_ = shareWith; }
    void start(const Paths& p);
    void shutdown();

    // Commands (thread-safe, executed on the emulator thread).
    void load(const GameEntry& g, bool player2Gun);
    void unload();
    void reset();
    void setPlayer2(bool enabled);
    void setOption(const std::string& key, const std::string& value);
    void flushSave();
    void setPaused(bool p) { paused_ = p; }
    void setSystemDir(const std::string& dir);

    // Display-locked pacing: the render loop grants emulated frames as display frames
    // go by, so at 120 Hz every game frame is shown exactly twice.
    void grantFrames(int n);
    double fps() const { return fps_.load(); }
    // Multi-disc games. discCount() is 0 when the running game can't change discs.
    int discCount() const { return discCount_.load(); }
    int discIndex() const { return discIndex_.load(); }
    float emuFps() const { return emuFps_.load(); }  // frames the emulator actually ran last second
    void changeDisc(int index);
    // Put any disc file in the drive (added to this game's discs and remembered for next time).
    void insertDisc(const std::string& path);
    // Use a save file from another emulator or a download for the running game (restarts it).
    void importSave(const std::string& path);
    // Save states, per game and emulator, in <saves>/states.
    void saveState(int slot);
    std::string resolveStateFile(int slot) const;  // existing state file for the slot, or ""
    std::string stateTarget(int slot) const;        // where a state for the disc in the drive goes
    // The game's discs in order, chosen by the player; restarts the game with them.
    void setDiscList(const std::vector<std::string>& discs);
    void restartGame();  // close and start the running game again (same disc in the drive)
    std::vector<std::string> discList() const { std::lock_guard<std::mutex> l(stateMutex_); return stateDiscs_; }
    void loadState(int slot);

    void submitInput(const InputFrame& f);
    bool fetchFrame(uint64_t& lastSeq, const std::function<void(const FrameView&)>& upload);

    bool running() const { return loaded_; }
    bool coreAvailable(const std::string& name) const;
    std::string runningCore();
    std::string status();
    void setStatus(const std::string& s);

    // ---- online play (ZSNES-style lockstep) ----
    enum class NetState { Off, Hosting, Connecting, Lobby, Starting, Playing };
    void netHost();
    void netJoin(const std::string& ip);
    void netLeave();
    void netStartGame(const GameEntry& g, uint64_t hash, uint64_t size);  // host picks the game
    bool netTakeStart(net::StartInfo& out);                                // guest: game the host picked
    void netAccept(const GameEntry& g);                                    // guest found the same game
    void netRefuse(const std::string& why);
    NetState netState() const { return netState_.load(); }
    bool netActive() const { return netActive_.load(); }
    bool netIsHost() const { return link_.role() == net::Link::Role::Host; }
    std::string netStatus();
    int netPingMs() const { return pingMs_.load(); }
    bool netRemoteGun(GunState& g);

    // libretro callbacks (static trampolines use the single instance).
    bool env(unsigned cmd, void* data);
    void video(const void* data, unsigned w, unsigned h, size_t pitch);
    size_t audioBatch(const int16_t* data, size_t frames);
    void audioSample(int16_t l, int16_t r);
    void inputPoll();
    int16_t inputState(unsigned port, unsigned device, unsigned index, unsigned id);
    uintptr_t hwFramebuffer() const { return coreFbo_; }

private:
    struct Core;
    void threadMain();
    void doLoad(const GameEntry& g, bool p2);
    void doUnload();
    void applyPorts();
    void saveSram();
    void loadSram();
    Core* getCore(const std::string& name);
    // GPU-rendered cores
    bool initGl();
    void destroyGl();
    void ensureCoreFbo(unsigned w, unsigned h);
    void publishHwFrame(unsigned w, unsigned h);
    // online play (emulator thread)
    void netPoll();
    void netSetStatus(const std::string& s);
    void netBegin();
    void netEnd(const std::string& why);
    bool netStep();  // runs one lockstep frame if both inputs are in; false = waiting
    void netSendInputs(bool force);
    uint64_t ramHash();

    Paths paths_;
    Core* loadingCore_ = nullptr;  // core whose environment calls are being handled (for disc control)
    std::thread thread_;
    std::atomic<bool> quit_{false};
    std::atomic<bool> paused_{false};
    std::atomic<bool> loaded_{false};

    std::mutex cmdMutex_;
    std::deque<std::function<void()>> cmds_;

    std::map<std::string, Core*> cores_;
    Core* core_ = nullptr;
    GameEntry game_;
    bool player2_ = false;
    std::vector<uint8_t> romData_;
    std::atomic<double> fps_{60.0};
    std::atomic<int> discCount_{0}, discIndex_{0};
    int discInsertIn_ = 0;  // frames until the new disc goes in (the tray stays open a moment)
    std::string contentPath_;
    uint64_t sramHash_ = 0;  // of the save last written / loaded
    void refreshDiscs();
    void adoptCartSaves(const GameEntry& g, const std::vector<std::string>& discs);
    std::string loadableDisc(const std::string& path, System sys);
    std::vector<std::string> discPaths_;
    mutable std::mutex stateMutex_;
    std::vector<std::string> stateStems_;
    std::string stateCanonical_, stateCore_, stateBase_;
    bool stateMultiDisc_ = false;
    std::vector<std::string> stateDiscs_;  // copy of discPaths_ for the UI thread
    std::string saveIdPath_;               // the disc whose name the game save uses (disc 1)
    std::string sramFile() const;  // the discs the emulator holds, in its order
    std::vector<std::string> readDiscList(const GameEntry& g);
    std::atomic<float> emuFps_{0};
    std::atomic<int> pending_{0};
    int pixelFormat_ = 0;

    // Options: defaults from SET_VARIABLES, overridden by setOption.
    std::mutex optMutex_;
    std::map<std::string, std::string> optDefaults_, optOverrides_;
    std::map<std::string, std::string> optCache_;
    bool optDirty_ = true;

    // Video
    std::mutex frameMutex_;
    std::vector<uint32_t> frame_;
    int frameW_ = 0, frameH_ = 0;
    uint64_t frameSeq_ = 0;
    bool frameIsHw_ = false;
    GLuint hwTex_ = 0;
    GLsync hwFence_ = nullptr;

    // GL (emulator thread)
    EGLDisplay dpy_ = EGL_NO_DISPLAY;
    EGLConfig cfg_ = nullptr;
    EGLContext share_ = EGL_NO_CONTEXT, ctx_ = EGL_NO_CONTEXT;
    EGLSurface surf_ = EGL_NO_SURFACE;
    bool glReady_ = false;
    retro_hw_render_callback hw_{};
    bool hwRequested_ = false, hwActive_ = false;
    GLuint coreFbo_ = 0, coreColor_ = 0, coreDepth_ = 0;
    unsigned fboW_ = 0, fboH_ = 0;
    struct RingTex { GLuint tex = 0, fbo = 0; int w = 0, h = 0; };
    RingTex ring_[4];
    int ringIdx_ = 0;
    struct Dead { GLuint tex, fbo; int frames; };
    std::vector<Dead> graveyard_;

    // Input
    std::mutex inputMutex_;
    InputFrame latest_{};
    bool latchTrigger_[2] = {}, latchReload_[2] = {}, latchA_[2] = {}, latchB_[2] = {};
    InputFrame cur_{};
    int lgPlayer_[4] = {-1, -1, -1, -1};  // which player's gun each port reads
    int lgNext_ = 0;

    AudioOut audio_;
    double resPhase_ = 0;
    int16_t resPrev_[2] = {0, 0};
    std::vector<int16_t> resOut_;

    std::mutex statusMutex_;
    std::string status_;

    // online play
    net::Link link_;
    std::atomic<NetState> netState_{NetState::Off};
    std::atomic<bool> netActive_{false};
    bool netGame_ = false;            // current game was started for online play (no memory card)
    uint32_t session_ = 0;
    uint8_t delay_ = 4;
    uint32_t netFrame_ = 0;
    std::map<uint32_t, net::WireGun> localIn_, remoteIn_;
    std::map<uint32_t, uint64_t> myCsum_, theirCsum_;
    uint64_t lastRecv_ = 0, lastSend_ = 0, lastResend_ = 0, lastPing_ = 0, stallSince_ = 0;
    bool gotRemoteInput_ = false, desync_ = false;
    std::atomic<int> pingMs_{0};
    net::StartInfo hostStart_;        // host: game offered to the guest
    GameEntry hostGame_;
    std::mutex netMutex_;
    std::string netStatus_;
    bool startPending_ = false;
    net::StartInfo guestStart_;
    GunState remoteGun_;
    bool remoteGunValid_ = false;
};
