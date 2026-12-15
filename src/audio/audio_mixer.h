#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <deque>
#include <mutex>
#include <vector>

namespace fr {

// Lightweight real-time float32 audio mixer for System Loopback + Microphone.
// Handles mono->stereo upmix, sample-rate conversion (linear), gain scaling (0..1.5),
// C1-continuous soft limiting, hum/buzz filtering, underrun smoothing, and peak metering.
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
        lastMicOut_.assign(targetChannels_, 0.0f);
    }

    void Clear() {
        std::lock_guard<std::mutex> lock(mutex_);
        micFifo_.clear();
        std::fill(lastMicOut_.begin(), lastMicOut_.end(), 0.0f);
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
        const size_t chCount = std::max<size_t>(1, targetChannels_);
        if (lastMicOut_.size() != chCount) {
            lastMicOut_.assign(chCount, 0.0f);
        }

        for (size_t i = 0; i < n; ++i) {
            const size_t ch = i % chCount;
            float v = sysSamples[i] * sysGain;
            float micSample = 0.0f;
            if (!micFifo_.empty()) {
                micSample = micFifo_.front();
                micFifo_.pop_front();
                lastMicOut_[ch] = micSample;
            } else {
                // Smoothly decay on brief clock-drift underrun instead of hard-stepping to 0 (prevents 100 Hz buzz).
                lastMicOut_[ch] *= 0.90f;
                micSample = lastMicOut_[ch];
            }
            v += micSample * micGain;
            sysSamples[i] = SoftLimit(v);
        }
    }

    static void ApplyGainInPlace(std::vector<float>& samples, float gain) noexcept {
        for (float& s : samples) {
            s = SoftLimit(s * gain);
        }
    }

    // Pure-C++ Clean Mic DSP:
    // - Always removes DC offset so headset mics never click/buzz on start or underrun
    // - Clean Light/Strong: 85 Hz 2nd-order Butterworth high-pass filter + 60/120 Hz mains hum notch
    //   applied BEFORE RMS/AGC so ground-loop buzz never holds the gate open or gets amplified
    // - Per-sample smoothed noise gate & AGC with C1-continuous soft limiting (zero block-edge zipper buzz)
    void ProcessCleanMic(std::vector<float>& samples,
                         uint32_t sampleRate,
                         uint16_t channels,
                         int mode = 2,
                         int boostDb = 0) noexcept {
        if (samples.empty() || sampleRate == 0 || channels == 0) return;

        EnsureFilterState(sampleRate, channels);

        const float preBoost = (boostDb >= 12) ? 3.98107f
                             : (boostDb >= 6)  ? 1.99526f
                                               : 1.0f;

        const size_t chCount = std::min<size_t>(channels, kMaxDspChannels);
        const size_t total = samples.size();

        if (mode <= 0) {
            // Lightweight 20 Hz DC blocker even when Clean Mic is Off
            for (size_t i = 0; i < total; ++i) {
                const size_t c = i % channels;
                float x = samples[i];
                if (c < chCount) {
                    const float y = x - dcPrevX_[c] + 0.995f * dcPrevY_[c];
                    dcPrevX_[c] = x;
                    dcPrevY_[c] = y;
                    x = y;
                }
                samples[i] = (preBoost > 1.0f) ? SoftLimit(x * preBoost) : x;
            }
            return;
        }

        const bool strong = (mode >= 2);
        double sumSq = 0.0;
        for (size_t i = 0; i < total; ++i) {
            const size_t c = i % channels;
            float x = samples[i];
            if (c < chCount) {
                x = hpf_.Process(hpfState_[c], x);
                x = notch60_.Process(notch60State_[c], x);
                if (strong) {
                    x = notch120_.Process(notch120State_[c], x);
                }
            }
            samples[i] = x;
            const float bs = x * preBoost;
            sumSq += static_cast<double>(bs) * static_cast<double>(bs);
        }

        const float rms = static_cast<float>(std::sqrt(sumSq / static_cast<double>(total)));
        const uint32_t frameCount = static_cast<uint32_t>(total / channels);

        const float openThresh = strong ? 0.016f : 0.009f;   // Light: -41 dBFS, Strong: -36 dBFS
        const float closeThresh = strong ? 0.009f : 0.005f;
        const uint32_t holdLimit = strong ? (sampleRate / 5u) : ((sampleRate * 7u) / 25u);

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

        const float targetGate = micGateOpen_ ? 1.0f : (strong ? 0.0f : 0.04f);
        const float gateAlpha = micGateOpen_ ? 0.012f : (strong ? 0.003f : 0.002f);

        float targetAgc = micAgcGain_;
        if (micGateOpen_ && rms > openThresh) {
            const float maxAgc = strong ? 2.2f : 1.7f;
            targetAgc = std::clamp(0.24f / rms, 0.55f, maxAgc);
        }

        // Smooth gain per frame so gate/AGC transitions never produce 100 Hz block-boundary buzz
        for (size_t f = 0; f < frameCount; ++f) {
            micGateGain_ += (targetGate - micGateGain_) * gateAlpha;
            micAgcGain_ += (targetAgc - micAgcGain_) * 0.0004f;
            const float totalGain = preBoost * micGateGain_ * micAgcGain_;
            const size_t base = f * channels;
            for (uint16_t c = 0; c < channels; ++c) {
                samples[base + c] = SoftLimit(samples[base + c] * totalGain);
            }
        }
    }

    void ResetCleanMic() noexcept {
        micGateOpen_ = false;
        micHoldRemaining_ = 0;
        micGateGain_ = 0.0f;
        micAgcGain_ = 1.0f;
        dspSampleRate_ = 0;
        dcPrevX_.fill(0.0f);
        dcPrevY_.fill(0.0f);
        for (auto& s : hpfState_) s = {};
        for (auto& s : notch60State_) s = {};
        for (auto& s : notch120State_) s = {};
    }

private:
    static constexpr size_t kMaxDspChannels = 8;

    struct BiquadState {
        float z1 = 0.0f;
        float z2 = 0.0f;
    };

    struct BiquadCoeffs {
        float b0 = 1.0f, b1 = 0.0f, b2 = 0.0f;
        float a1 = 0.0f, a2 = 0.0f;

        float Process(BiquadState& st, float x) const noexcept {
            const float y = b0 * x + st.z1;
            st.z1 = b1 * x - a1 * y + st.z2;
            st.z2 = b2 * x - a2 * y;
            return y;
        }
    };

    static BiquadCoeffs MakeHighPass(double fs, double fc, double q = 0.70710678) noexcept {
        constexpr double kPi = 3.14159265358979323846;
        const double w0 = 2.0 * kPi * fc / fs;
        const double cw = std::cos(w0);
        const double alpha = std::sin(w0) / (2.0 * q);
        const double a0 = 1.0 + alpha;
        BiquadCoeffs c{};
        c.b0 = static_cast<float>(((1.0 + cw) * 0.5) / a0);
        c.b1 = static_cast<float>((-(1.0 + cw)) / a0);
        c.b2 = static_cast<float>(((1.0 + cw) * 0.5) / a0);
        c.a1 = static_cast<float>((-2.0 * cw) / a0);
        c.a2 = static_cast<float>((1.0 - alpha) / a0);
        return c;
    }

    static BiquadCoeffs MakeNotch(double fs, double fc, double q = 8.0) noexcept {
        constexpr double kPi = 3.14159265358979323846;
        const double w0 = 2.0 * kPi * fc / fs;
        const double cw = std::cos(w0);
        const double alpha = std::sin(w0) / (2.0 * q);
        const double a0 = 1.0 + alpha;
        BiquadCoeffs c{};
        c.b0 = static_cast<float>(1.0 / a0);
        c.b1 = static_cast<float>((-2.0 * cw) / a0);
        c.b2 = static_cast<float>(1.0 / a0);
        c.a1 = static_cast<float>((-2.0 * cw) / a0);
        c.a2 = static_cast<float>((1.0 - alpha) / a0);
        return c;
    }

    void EnsureFilterState(uint32_t sampleRate, uint16_t /*channels*/) noexcept {
        if (dspSampleRate_ == sampleRate) return;
        dspSampleRate_ = sampleRate;
        const double fs = static_cast<double>(std::max(8000u, sampleRate));
        hpf_ = MakeHighPass(fs, 85.0, 0.70710678);
        notch60_ = MakeNotch(fs, 60.0, 6.0);
        notch120_ = MakeNotch(fs, 120.0, 8.0);
        dcPrevX_.fill(0.0f);
        dcPrevY_.fill(0.0f);
        for (auto& s : hpfState_) s = {};
        for (auto& s : notch60State_) s = {};
        for (auto& s : notch120State_) s = {};
    }

    std::mutex mutex_;
    uint32_t targetRate_ = 48000;
    uint16_t targetChannels_ = 2;
    uint32_t micRate_ = 48000;
    uint16_t micChannels_ = 1;
    std::deque<float> micFifo_;
    std::vector<float> lastMicOut_;

    uint32_t dspSampleRate_ = 0;
    BiquadCoeffs hpf_{};
    BiquadCoeffs notch60_{};
    BiquadCoeffs notch120_{};
    std::array<float, kMaxDspChannels> dcPrevX_{};
    std::array<float, kMaxDspChannels> dcPrevY_{};
    std::array<BiquadState, kMaxDspChannels> hpfState_{};
    std::array<BiquadState, kMaxDspChannels> notch60State_{};
    std::array<BiquadState, kMaxDspChannels> notch120State_{};

    bool micGateOpen_ = false;
    uint32_t micHoldRemaining_ = 0;
    float micGateGain_ = 0.0f;
    float micAgcGain_ = 1.0f;
};

}  // namespace fr
