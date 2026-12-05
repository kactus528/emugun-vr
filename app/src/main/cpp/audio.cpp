#include "audio.h"
#include "log.h"
#include <algorithm>
#include <cstring>

bool AudioOut::start(int sampleRate) {
    stop();
    rate_ = sampleRate;
    capFrames_ = (size_t)sampleRate / 2;  // 0.5 s
    ring_.assign(capFrames_ * 2, 0);
    head_ = 0;
    tail_ = 0;

    AAudioStreamBuilder* b = nullptr;
    if (AAudio_createStreamBuilder(&b) != AAUDIO_OK) return false;
    AAudioStreamBuilder_setDirection(b, AAUDIO_DIRECTION_OUTPUT);
    AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_I16);
    AAudioStreamBuilder_setChannelCount(b, 2);
    AAudioStreamBuilder_setSampleRate(b, sampleRate);
    AAudioStreamBuilder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    AAudioStreamBuilder_setSharingMode(b, AAUDIO_SHARING_MODE_SHARED);
    AAudioStreamBuilder_setDataCallback(b, &AudioOut::onData, this);
    AAudioStreamBuilder_setErrorCallback(b, &AudioOut::onError, this);
    aaudio_result_t r = AAudioStreamBuilder_openStream(b, &stream_);
    AAudioStreamBuilder_delete(b);
    if (r != AAUDIO_OK) {
        LOGE("AAudio open failed: %s", AAudio_convertResultToText(r));
        stream_ = nullptr;
        return false;
    }
    if (AAudioStream_getSampleRate(stream_) != sampleRate)
        LOGW("AAudio running at %d Hz (asked %d)", AAudioStream_getSampleRate(stream_), sampleRate);
    AAudioStream_requestStart(stream_);
    LOGI("audio started at %d Hz", sampleRate);
    return true;
}

void AudioOut::stop() {
    if (stream_) {
        AAudioStream_requestStop(stream_);
        AAudioStream_close(stream_);
        stream_ = nullptr;
    }
}

size_t AudioOut::queuedFrames() const {
    return head_.load(std::memory_order_acquire) - tail_.load(std::memory_order_acquire);
}

size_t AudioOut::write(const int16_t* data, size_t frames) {
    if (!capFrames_) return 0;
    size_t h = head_.load(std::memory_order_relaxed);
    size_t t = tail_.load(std::memory_order_acquire);
    size_t space = capFrames_ - (h - t);
    size_t n = std::min(frames, space);
    for (size_t i = 0; i < n; ++i) {
        size_t slot = (h + i) % capFrames_;
        ring_[slot * 2] = data[i * 2];
        ring_[slot * 2 + 1] = data[i * 2 + 1];
    }
    head_.store(h + n, std::memory_order_release);
    return n;
}

aaudio_data_callback_result_t AudioOut::onData(AAudioStream*, void* user, void* audioData, int32_t numFrames) {
    auto* self = static_cast<AudioOut*>(user);
    auto* out = static_cast<int16_t*>(audioData);
    size_t t = self->tail_.load(std::memory_order_relaxed);
    size_t h = self->head_.load(std::memory_order_acquire);
    size_t avail = h - t;
    size_t n = std::min((size_t)numFrames, avail);
    for (size_t i = 0; i < n; ++i) {
        size_t slot = (t + i) % self->capFrames_;
        out[i * 2] = self->ring_[slot * 2];
        out[i * 2 + 1] = self->ring_[slot * 2 + 1];
    }
    if (n < (size_t)numFrames) std::memset(out + n * 2, 0, ((size_t)numFrames - n) * 4);
    self->tail_.store(t + n, std::memory_order_release);
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

void AudioOut::onError(AAudioStream*, void* user, aaudio_result_t error) {
    LOGW("AAudio error %s", AAudio_convertResultToText(error));
    // Disconnects (e.g. headset audio route change) are handled by the host restarting audio.
    static_cast<AudioOut*>(user)->disconnected = true;
}
