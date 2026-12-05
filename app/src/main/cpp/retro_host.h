// Minimal libretro frontend. All core calls happen on one emulator thread.
#pragma once
#include "audio.h"
#include "input_frame.h"
#include "library.h"
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

class RetroHost {
public:
    struct Paths {
        std::string libDir;     // APK native library dir (cores live here)
        std::string systemDir;  // BIOS files
        std::string saveDir;    // memory cards
    };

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
    // go by, so at 120 Hz every game frame is shown exactly twice (no judder/flicker).
    void grantFrames(int n);
    double fps() const { return fps_.load(); }

    // Render thread: latest input. Button presses are latched so a quick tap
    // between two emulated frames is never lost.
    void submitInput(const InputFrame& f);

    // Render thread: copy out the newest frame if it changed. Pixels are XRGB8888 (BGRX bytes).
    bool fetchFrame(uint64_t& lastSeq, const std::function<void(const uint32_t*, int w, int h)>& upload);

    bool running() const { return loaded_; }
    std::string status();
    std::string loadedTitle();

    // libretro callbacks (static trampolines use the single instance).
    bool env(unsigned cmd, void* data);
    void video(const void* data, unsigned w, unsigned h, size_t pitch);
    size_t audioBatch(const int16_t* data, size_t frames);
    void audioSample(int16_t l, int16_t r);
    void inputPoll();
    int16_t inputState(unsigned port, unsigned device, unsigned index, unsigned id);

private:
    struct Core;
    void threadMain();
    void doLoad(const GameEntry& g, bool p2);
    void doUnload();
    void applyPorts();
    void saveSram();
    void loadSram();
    void setStatus(const std::string& s);
    Core* getCore(const std::string& name);

    Paths paths_;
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
    std::atomic<int> pending_{0};
    double resPhase_ = 0;
    int16_t resPrev_[2] = {0, 0};
    std::vector<int16_t> resOut_;
    int pixelFormat_ = 0;  // RETRO_PIXEL_FORMAT_*

    // Options: defaults from SET_VARIABLES, overridden by setOption.
    std::mutex optMutex_;
    std::map<std::string, std::string> optDefaults_, optOverrides_;
    std::map<std::string, std::string> optCache_;  // stable c_str storage
    bool optDirty_ = true;

    // Video
    std::mutex frameMutex_;
    std::vector<uint32_t> frame_;
    int frameW_ = 0, frameH_ = 0;
    uint64_t frameSeq_ = 0;

    // Input
    std::mutex inputMutex_;
    InputFrame latest_{};
    bool latchTrigger_[2] = {}, latchReload_[2] = {}, latchA_[2] = {}, latchB_[2] = {};
    InputFrame cur_{};

    AudioOut audio_;
    std::vector<int16_t> sampleScratch_;

    std::mutex statusMutex_;
    std::string status_;
};
