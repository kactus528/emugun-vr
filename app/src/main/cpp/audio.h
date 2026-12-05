// AAudio output fed from a lock-free ring buffer (emulator thread writes, audio callback reads).
#pragma once
#include <aaudio/AAudio.h>
#include <atomic>
#include <cstdint>
#include <vector>

class AudioOut {
public:
    bool start(int sampleRate);
    void stop();
    // Interleaved stereo frames. Returns frames written (drops overflow).
    size_t write(const int16_t* data, size_t frames);
    size_t queuedFrames() const;
    bool running() const { return stream_ != nullptr; }
    int sampleRate() const { return rate_; }
    std::atomic<bool> disconnected{false};

private:
    static aaudio_data_callback_result_t onData(AAudioStream*, void* user, void* audioData, int32_t numFrames);
    static void onError(AAudioStream*, void* user, aaudio_result_t error);

    AAudioStream* stream_ = nullptr;
    int rate_ = 0;
    std::vector<int16_t> ring_;  // stereo samples
    size_t capFrames_ = 0;
    std::atomic<size_t> head_{0};  // write position (frames)
    std::atomic<size_t> tail_{0};  // read position (frames)
};
