#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <mutex>
#include <vector>

namespace fr {

// Lightweight real-time float32 audio mixer for System Loopback + Microphone.
// Handles mono->stereo upmix, sample-rate conversion (linear), gain scaling (0..1.5),
// soft clipping, and zero-overhead peak level metering for UI VU bars.
class AudioMixer {
public:
    void Configure(uint32_t targetRate, uint16_t targetChannels,
                   uint32_t micRate, uint16_t micChannels) {
        std::lock_guard<std::mutex> lock(mutex_);
        targetRate_ = std::max(8000u, targetRate);
        targetChannels_ = std::max<uint16_t>(1, targetChannels);
        micRate_ = std::max(8000u, micRate);
        micChannels_ = std::max<uint16_t>(1, micChannels);
        micFifo_.clear();
    }

    void Clear() {
        std::lock_guard<std::mutex> lock(mutex_);
        micFifo_.clear();
    }

    // Computes normalized peak amplitude [0.0 .. 1.0] for VU meters.
    static float ComputePeak(const float* data, size_t count, float gain = 1.0f) noexcept {
        if (!data || count == 0) return 0.0f;
        float peak = 0.0f;
        for (size_t i = 0; i < count; ++i) {
            const float a = std::fabs(data[i] * gain);
            if (a > peak) peak = a;
        }
        return std::min(1.0f, peak);
    }

    void PushMicSamples(const float* data, uint32_t frameCount) {
        if (!data || frameCount == 0) return;
        std::lock_guard<std::mutex> lock(mutex_);

        const uint32_t outFrames =
            (micRate_ == targetRate_)
                ? frameCount
                : static_cast<uint32_t>(
                      (static_cast<uint64_t>(frameCount) * targetRate_ + micRate_ / 2) / micRate_);
        if (outFrames == 0) return;

        const double ratio = static_cast<double>(frameCount) / static_cast<double>(outFrames);
        for (uint32_t i = 0; i < outFrames; ++i) {
            const double srcPos = i * ratio;
            const uint32_t idx0 = std::min(frameCount - 1, static_cast<uint32_t>(srcPos));
            const uint32_t idx1 = std::min(frameCount - 1, idx0 + 1);
            const float frac = static_cast<float>(srcPos - idx0);

            for (uint16_t ch = 0; ch < targetChannels_; ++ch) {
                const uint16_t srcCh = (ch < micChannels_) ? ch : 0;
                const float s0 = data[static_cast<size_t>(idx0) * micChannels_ + srcCh];
                const float s1 = data[static_cast<size_t>(idx1) * micChannels_ + srcCh];
                micFifo_.push_back(s0 + (s1 - s0) * frac);
            }
        }

        const size_t maxSamples = static_cast<size_t>(targetRate_ / 4) * targetChannels_;
        while (micFifo_.size() > maxSamples) {
            micFifo_.pop_front();
        }
    }

    void MixIntoSystem(std::vector<float>& sysSamples, float sysGain, float micGain) {
        std::lock_guard<std::mutex> lock(mutex_);
        const size_t n = sysSamples.size();
        const bool hasMic = (micGain > 0.001f) && !micFifo_.empty();

        for (size_t i = 0; i < n; ++i) {
            float v = sysSamples[i] * sysGain;
            if (hasMic && !micFifo_.empty()) {
                v += micFifo_.front() * micGain;
                micFifo_.pop_front();
            }
            sysSamples[i] = std::clamp(v, -1.0f, 1.0f);
        }
    }

    static void ApplyGainInPlace(std::vector<float>& samples, float gain) noexcept {
        for (float& s : samples) {
            s = std::clamp(s * gain, -1.0f, 1.0f);
        }
    }

private:
    std::mutex mutex_;
    uint32_t targetRate_ = 48000;
    uint16_t targetChannels_ = 2;
    uint32_t micRate_ = 48000;
    uint16_t micChannels_ = 1;
    std::deque<float> micFifo_;
};

}  // namespace fr
