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
            sysSamples[i] = (std::fabs(v) > 0.92f) ? std::tanh(v) : v;
        }
    }

    static void ApplyGainInPlace(std::vector<float>& samples, float gain) noexcept {
        for (float& s : samples) {
            s = std::clamp(s * gain, -1.0f, 1.0f);
        }
    }

    // Pure-C++ Clean Mic DSP: smooth noise gate (cuts fan hum / keyboard ticks)
    // + gentle auto-leveler (AGC) with soft limiting. Called on mic capture thread.
    void ProcessCleanMic(std::vector<float>& samples, uint32_t sampleRate, uint16_t channels) noexcept {
        if (samples.empty() || sampleRate == 0 || channels == 0) return;

        double sumSq = 0.0;
        for (float s : samples) {
            sumSq += static_cast<double>(s) * static_cast<double>(s);
        }
        const float rms = static_cast<float>(std::sqrt(sumSq / static_cast<double>(samples.size())));
        const uint32_t frameCount = static_cast<uint32_t>(samples.size() / channels);

        constexpr float kOpenThresh = 0.014f;   // ~ -37 dBFS (voice opens gate)
        constexpr float kCloseThresh = 0.007f;  // ~ -43 dBFS (hysteresis prevents chatter)
        const uint32_t holdLimit = sampleRate / 5u;  // 200 ms hold so word tails stay intact

        if (rms >= kOpenThresh) {
            micGateOpen_ = true;
            micHoldRemaining_ = holdLimit;
        } else if (rms < kCloseThresh) {
            if (micHoldRemaining_ > frameCount) {
                micHoldRemaining_ -= frameCount;
            } else {
                micHoldRemaining_ = 0;
                micGateOpen_ = false;
            }
        }

        // Smooth gate ramp & gentle AGC toward comfortable -12 dBFS (rms ~ 0.25)
        const float targetGate = micGateOpen_ ? 1.0f : 0.0f;
        const float gateCoeff = micGateOpen_ ? 0.45f : 0.12f;
        micGateGain_ += (targetGate - micGateGain_) * gateCoeff;

        if (micGateOpen_ && rms > 0.015f) {
            const float desiredGain = std::clamp(0.24f / rms, 0.55f, 2.4f);
            micAgcGain_ += (desiredGain - micAgcGain_) * 0.08f;
        }

        const float totalGain = micGateGain_ * micAgcGain_;
        for (float& s : samples) {
            const float v = s * totalGain;
            // Soft limiter prevents harsh digital clipping on loud voice peaks
            s = (std::fabs(v) > 0.90f) ? std::tanh(v) : v;
        }
    }

    void ResetCleanMic() noexcept {
        micGateOpen_ = false;
        micHoldRemaining_ = 0;
        micGateGain_ = 0.0f;
        micAgcGain_ = 1.0f;
    }

private:
    std::mutex mutex_;
    uint32_t targetRate_ = 48000;
    uint16_t targetChannels_ = 2;
    uint32_t micRate_ = 48000;
    uint16_t micChannels_ = 1;
    std::deque<float> micFifo_;

    bool micGateOpen_ = false;
    uint32_t micHoldRemaining_ = 0;
    float micGateGain_ = 0.0f;
    float micAgcGain_ = 1.0f;
};

}  // namespace fr
