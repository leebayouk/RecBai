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
// C1-continuous soft limiting, and zero-overhead peak level metering for UI VU bars.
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

    static float SoftLimit(float v) noexcept {
        constexpr float kKnee = 0.90f;
        const float a = std::fabs(v);
        if (a <= kKnee) return v;
        const float limited = kKnee + (1.0f - kKnee) * std::tanh((a - kKnee) / (1.0f - kKnee));
        return (v >= 0.0f) ? limited : -limited;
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

    void PushMicSamples(const float* data, uint32_t frameCount,
                        uint32_t micRate = 0, uint16_t micChannels = 0) {
        if (!data || frameCount == 0) return;
        std::lock_guard<std::mutex> lock(mutex_);
        if (micRate >= 8000u && micChannels >= 1u &&
            (micRate != micRate_ || micChannels != micChannels_)) {
            micRate_ = micRate;
            micChannels_ = micChannels;
            micFifo_.clear();
        }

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

        const size_t maxSamples = static_cast<size_t>(targetRate_ / 10) * targetChannels_;
        while (micFifo_.size() > maxSamples) {
            micFifo_.pop_front();
        }
    }

    void MixIntoSystem(std::vector<float>& sysSamples, float sysGain, float micGain) {
        std::lock_guard<std::mutex> lock(mutex_);
        const size_t n = sysSamples.size();

        for (size_t i = 0; i < n; ++i) {
            float v = sysSamples[i] * sysGain;
            if (!micFifo_.empty()) {
                v += micFifo_.front() * micGain;
                micFifo_.pop_front();
            }
            sysSamples[i] = SoftLimit(v);
        }
    }

    static void ApplyGainInPlace(std::vector<float>& samples, float gain) noexcept {
        for (float& s : samples) {
            s = SoftLimit(s * gain);
        }
    }

    // Pure-C++ Clean Mic DSP: optional +6/+12 dB pre-boost + tunable noise gate
    // (0=Off, 1=Light, 2=Strong) + gentle auto-leveler (AGC) with C1-continuous soft limiting.
    void ProcessCleanMic(std::vector<float>& samples,
                         uint32_t sampleRate,
                         uint16_t channels,
                         int mode = 2,
                         int boostDb = 0) noexcept {
        if (samples.empty() || sampleRate == 0 || channels == 0) return;

        const float preBoost = (boostDb >= 12) ? 3.98107f
                             : (boostDb >= 6)  ? 1.99526f
                                               : 1.0f;
        if (mode <= 0) {
            if (preBoost > 1.0f) {
                for (float& s : samples) {
                    s = SoftLimit(s * preBoost);
                }
            }
            return;
        }

        double sumSq = 0.0;
        for (float s : samples) {
            const float bs = s * preBoost;
            sumSq += static_cast<double>(bs) * static_cast<double>(bs);
        }
        const float rms = static_cast<float>(std::sqrt(sumSq / static_cast<double>(samples.size())));
        const uint32_t frameCount = static_cast<uint32_t>(samples.size() / channels);

        const bool light = (mode == 1);
        const float openThresh = light ? 0.008f : 0.015f;   // Light: -42 dBFS, Strong: -36 dBFS
        const float closeThresh = light ? 0.004f : 0.008f;  // Hysteresis prevents chatter
        const uint32_t holdLimit = light ? ((sampleRate * 7u) / 25u) : (sampleRate / 5u);

        if (rms >= openThresh) {
            micGateOpen_ = true;
            micHoldRemaining_ = holdLimit;
        } else if (rms < closeThresh) {
            if (micHoldRemaining_ > frameCount) {
                micHoldRemaining_ -= frameCount;
            } else {
                micHoldRemaining_ = 0;
                micGateOpen_ = false;
            }
        }

        const float targetGate = micGateOpen_ ? 1.0f : (light ? 0.05f : 0.0f);
        const float gateCoeff = micGateOpen_ ? 0.45f : (light ? 0.10f : 0.14f);
        micGateGain_ += (targetGate - micGateGain_) * gateCoeff;

        if (micGateOpen_ && rms > openThresh) {
            const float maxAgc = light ? 1.8f : 2.4f;
            const float desiredGain = std::clamp(0.24f / rms, 0.55f, maxAgc);
            micAgcGain_ += (desiredGain - micAgcGain_) * 0.08f;
        }

        const float totalGain = preBoost * micGateGain_ * micAgcGain_;
        for (float& s : samples) {
            s = SoftLimit(s * totalGain);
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
