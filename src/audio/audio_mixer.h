#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <vector>

namespace fr {

#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4324)  // Intentional cache-line alignment for lock-free SPSC indices
#endif

// Lock-free real-time float32 audio mixer for System Loopback + Microphone.
// Uses a fixed-size power-of-two SPSC ring buffer (zero mutexes, zero heap churn on audio threads),
// DC offset removal, 85 Hz HPF, 60/120 Hz mains hum notch, 3-band spectral + transient suppression,
// per-sample smoothed noise gate/AGC, and underrun-safe exponential decay.
class AudioMixer {
public:
    static constexpr size_t kMicRingCapacity = 32768;  // Power of two (~340 ms stereo @ 48 kHz)
    static constexpr size_t kMicRingMask = kMicRingCapacity - 1;

    void Configure(uint32_t targetRate, uint16_t targetChannels,
                   uint32_t micRate, uint16_t micChannels) noexcept {
        const uint32_t safeRate = std::max(8000u, targetRate);
        targetRate_.store(safeRate, std::memory_order_release);
        targetChannels_.store(std::max<uint16_t>(1, targetChannels), std::memory_order_release);
        micRate_.store(std::max(8000u, micRate), std::memory_order_release);
        micChannels_.store(std::max<uint16_t>(1, micChannels), std::memory_order_release);
        duckAttack_.store(1.0f - std::exp(-1.0f / std::max(1.0f, static_cast<float>(safeRate) * 0.020f)),
                          std::memory_order_relaxed);
        duckRelease_.store(1.0f - std::exp(-1.0f / std::max(1.0f, static_cast<float>(safeRate) * 0.350f)),
                           std::memory_order_relaxed);
        Clear();
    }

    void Clear() noexcept {
        clearTargetHead_.store(head_.load(std::memory_order_acquire), std::memory_order_release);
        clearRequested_.store(true, std::memory_order_release);
    }

    static float FlushDenormal(float v) noexcept {
        return (std::fabs(v) < 1e-20f) ? 0.0f : v;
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

    // Producer thread (WASAPI mic thread): lock-free SPSC push with linear resampling & upmix.
    void PushMicSamples(const float* data, uint32_t frameCount,
                        uint32_t micRate = 0, uint16_t micChannels = 0) noexcept {
        if (!data || frameCount == 0) return;

        uint32_t curMicRate = micRate_.load(std::memory_order_acquire);
        uint16_t curMicCh = micChannels_.load(std::memory_order_acquire);
        if (micRate >= 8000u && micChannels >= 1u &&
            (micRate != curMicRate || micChannels != curMicCh)) {
            curMicRate = micRate;
            curMicCh = micChannels;
            micRate_.store(curMicRate, std::memory_order_release);
            micChannels_.store(curMicCh, std::memory_order_release);
            clearTargetHead_.store(head_.load(std::memory_order_relaxed), std::memory_order_release);
            clearRequested_.store(true, std::memory_order_release);
        }

        const uint32_t tgtRate = targetRate_.load(std::memory_order_acquire);
        const uint16_t tgtCh = targetChannels_.load(std::memory_order_acquire);
        const uint32_t outFrames =
            (curMicRate == tgtRate)
                ? frameCount
                : static_cast<uint32_t>(
                      (static_cast<uint64_t>(frameCount) * tgtRate + curMicRate / 2u) / curMicRate);
        if (outFrames == 0) return;

        size_t head = head_.load(std::memory_order_relaxed);
        const size_t tail = tail_.load(std::memory_order_acquire);
        const size_t used = (head - tail) & kMicRingMask;
        const size_t freeSpace = (kMicRingCapacity - 1u) - used;
        const size_t needed = static_cast<size_t>(outFrames) * tgtCh;
        if (needed > freeSpace) {
            // Ring is full (consumer stalled): drop incoming chunk rather than blocking real-time mic thread.
            return;
        }

        if (curMicRate == tgtRate) {
            // Fast 1:1 path (e.g. 48 kHz -> 48 kHz): zero interpolation overhead on WASAPI thread.
            for (uint32_t i = 0; i < frameCount; ++i) {
                const size_t base = static_cast<size_t>(i) * curMicCh;
                for (uint16_t ch = 0; ch < tgtCh; ++ch) {
                    micRing_[head] = data[base + ((ch < curMicCh) ? ch : 0u)];
                    head = (head + 1u) & kMicRingMask;
                }
            }
        } else {
            const double ratio = static_cast<double>(frameCount) / static_cast<double>(outFrames);
            for (uint32_t i = 0; i < outFrames; ++i) {
                const double srcPos = static_cast<double>(i) * ratio;
                const uint32_t idx0 = std::min(frameCount - 1u, static_cast<uint32_t>(srcPos));
                const uint32_t idx1 = std::min(frameCount - 1u, idx0 + 1u);
                const float frac = static_cast<float>(srcPos - static_cast<double>(idx0));

                for (uint16_t ch = 0; ch < tgtCh; ++ch) {
                    const uint16_t srcCh = (ch < curMicCh) ? ch : 0;
                    const float s0 = data[static_cast<size_t>(idx0) * curMicCh + srcCh];
                    const float s1 = data[static_cast<size_t>(idx1) * curMicCh + srcCh];
                    micRing_[head] = s0 + (s1 - s0) * frac;
                    head = (head + 1u) & kMicRingMask;
                }
            }
        }
        head_.store(head, std::memory_order_release);
    }

    // Consumer thread (WASAPI system loopback thread): lock-free SPSC pop + bounded 100 ms latency cap.
    void MixIntoSystem(std::vector<float>& sysSamples, float sysGain, float micGain, bool enableDucking = false) noexcept {
        const size_t n = sysSamples.size();
        const uint32_t tgtRate = targetRate_.load(std::memory_order_acquire);
        const size_t chCount = std::clamp<size_t>(targetChannels_.load(std::memory_order_acquire), 1, kMaxDspChannels);

        size_t tail = tail_.load(std::memory_order_relaxed);
        const size_t head = head_.load(std::memory_order_acquire);

        if (clearRequested_.exchange(false, std::memory_order_acq_rel)) {
            tail = clearTargetHead_.load(std::memory_order_acquire);
            lastMicOut_.fill(0.0f);
        }

        // Cap buffered mic latency at 100 ms on the consumer side (strict SPSC: only consumer advances tail_).
        size_t avail = (head - tail) & kMicRingMask;
        const size_t maxSamples = static_cast<size_t>(tgtRate / 10u) * chCount;
        if (avail > maxSamples) {
            const size_t skip = ((avail - maxSamples) / chCount) * chCount;
            tail = (tail + skip) & kMicRingMask;
            avail -= skip;
        }

        const float duckAttack = duckAttack_.load(std::memory_order_relaxed);
        const float duckRelease = duckRelease_.load(std::memory_order_relaxed);
        size_t ch = 0;
        for (size_t i = 0; i < n; ++i) {
            float micSample = 0.0f;
            if (avail > 0) {
                micSample = micRing_[tail];
                tail = (tail + 1u) & kMicRingMask;
                --avail;
                lastMicOut_[ch] = micSample;
            } else {
                // Smoothly decay on brief clock-drift underrun instead of hard-stepping to 0 (prevents 100 Hz buzz).
                lastMicOut_[ch] = FlushDenormal(lastMicOut_[ch] * 0.90f);
                micSample = lastMicOut_[ch];
            }
            float duckMult = 1.0f;
            if (enableDucking && micGain > 0.01f) {
                const float absMic = std::fabs(micSample * micGain);
                if (ch == 0) {
                    const float targetDuck = (absMic > 0.035f) ? 0.56f : 1.0f;  // -5 dB gentle ducking while speaking
                    const float coef = (targetDuck < duckGain_) ? duckAttack : duckRelease;
                    duckGain_ += (targetDuck - duckGain_) * coef;
                }
                duckMult = duckGain_;
            } else if (ch == 0) {
                duckGain_ = 1.0f;
            }
            const float v = sysSamples[i] * sysGain * duckMult + micSample * micGain;
            sysSamples[i] = SoftLimit(v);
            if (++ch == chCount) ch = 0;
        }
        tail_.store(tail, std::memory_order_release);
    }

    static void ApplyGainInPlace(std::vector<float>& samples, float gain) noexcept {
        for (float& s : samples) {
            s = SoftLimit(s * gain);
        }
    }

    // Pure-C++ Clean Mic DSP:
    // - Always removes DC offset so headset mics never click/buzz on start or underrun
    // - Clean Light/Strong: 85 Hz 2nd-order Butterworth high-pass filter + 60/120 Hz mains hum notch
    //   + 3-band spectral noise suppressor (Low <250Hz, Mid 250-3500Hz voice, High >3500Hz)
    //   with adaptive fan noise floor tracking and keyboard-click transient attenuation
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
            size_t c = 0;
            for (size_t i = 0; i < total; ++i) {
                float x = samples[i];
                if (c < chCount) {
                    const float y = FlushDenormal(x - dcPrevX_[c] + 0.995f * dcPrevY_[c]);
                    dcPrevX_[c] = x;
                    dcPrevY_[c] = y;
                    x = y;
                }
                samples[i] = (preBoost > 1.0f) ? SoftLimit(x * preBoost) : x;
                if (++c == channels) c = 0;
            }
            return;
        }

        const bool strong = (mode >= 2);
        const uint32_t frameCount = static_cast<uint32_t>(total / channels);
        double midSumSq = 0.0;
        double fullSumSq = 0.0;

        for (size_t f = 0; f < frameCount; ++f) {
            const size_t base = f * channels;
            for (uint16_t c = 0; c < channels; ++c) {
                float x = samples[base + c];
                if (c < chCount) {
                    // 1. Remove sub-bass rumble & 60/120 Hz mains hum first
                    x = hpf_.Process(hpfState_[c], x);
                    x = notch60_.Process(notch60State_[c], x);
                    if (strong) {
                        x = notch120_.Process(notch120State_[c], x);
                    }

                    // 2. 3-band split: Low (<250 Hz), Mid (250-3200 Hz via 2nd-order Butterworth LP), High (>3200 Hz)
                    lpLowState_[c] = FlushDenormal(lpLowState_[c] + lpLowAlpha_ * (x - lpLowState_[c]));
                    const float lpMid = lpMid_.Process(lpMidState_[c], x);
                    const float low = lpLowState_[c];
                    const float mid = lpMid - low;
                    const float high = x - lpMid;

                    // Track fast band envelopes & slow noise-floor estimates (only adapt floor upward slowly)
                    const float aLow = std::fabs(low);
                    const float aMid = std::fabs(mid);
                    const float aHigh = std::fabs(high);
                    bandEnv_[c][0] = FlushDenormal(bandEnv_[c][0] + 0.05f * (aLow - bandEnv_[c][0]));
                    bandEnv_[c][1] = FlushDenormal(bandEnv_[c][1] + 0.08f * (aMid - bandEnv_[c][1]));
                    bandEnv_[c][2] = FlushDenormal(bandEnv_[c][2] + 0.12f * (aHigh - bandEnv_[c][2]));

                    for (int b = 0; b < 3; ++b) {
                        const float env = bandEnv_[c][b];
                        float& nf = bandNoise_[c][b];
                        if (env < nf) {
                            nf += 0.01f * (env - nf);
                        } else if (!micGateOpen_) {
                            nf += 0.0005f * (env - nf);
                        }
                        nf = std::clamp(nf, 0.0002f, 0.04f);
                    }

                    // Spectral attenuation: suppress steady low-end fan rumble and high-end hiss/clicks
                    const float lowFloor = strong ? 0.18f : 0.40f;
                    const float highFloor = strong ? 0.12f : 0.35f;
                    const float lowSnr = bandEnv_[c][0] / (bandNoise_[c][0] * 2.2f + 1e-5f);
                    const float midSnr = bandEnv_[c][1] / (bandNoise_[c][1] * 1.8f + 1e-5f);
                    const float highSnr = bandEnv_[c][2] / (bandNoise_[c][2] * 2.4f + 1e-5f);

                    float gLow = std::clamp((lowSnr - 0.5f) * 0.8f, lowFloor, 1.0f);
                    float gMid = std::clamp((midSnr - 0.3f) * 1.2f, strong ? 0.25f : 0.45f, 1.0f);
                    float gHigh = std::clamp((highSnr - 0.6f) * 0.8f, highFloor, 1.0f);

                    // Mechanical keyboard click suppression: high-band burst without matching vocal mid-band
                    if ((aHigh > (bandEnv_[c][1] * 2.2f + 0.012f) ||
                         bandEnv_[c][2] > (bandEnv_[c][1] * 1.4f + 0.008f)) &&
                        bandEnv_[c][1] < 0.03f) {
                        gHigh *= strong ? 0.12f : 0.30f;
                    }

                    // Keep sibilance natural when voice is actively present in mid band
                    if (bandEnv_[c][1] > bandNoise_[c][1] * 3.0f) {
                        gHigh = std::max(gHigh, strong ? 0.65f : 0.80f);
                        gLow = std::max(gLow, strong ? 0.55f : 0.75f);
                    }

                    x = low * gLow + mid * gMid + high * gHigh;
                    const float bm = mid * preBoost;
                    midSumSq += static_cast<double>(bm) * static_cast<double>(bm);
                }
                samples[base + c] = x;
                const float bs = x * preBoost;
                fullSumSq += static_cast<double>(bs) * static_cast<double>(bs);
            }
        }

        const float fullRms = static_cast<float>(std::sqrt(fullSumSq / static_cast<double>(total)));
        const float midRms = static_cast<float>(std::sqrt(midSumSq / static_cast<double>(total)));
        // Key the gate on voice-band energy (250-3200 Hz) so high-frequency clicks and low thumps cannot open it
        const float detectRms = strong ? (midRms * 1.15f)
                                       : std::max(midRms * 1.15f, std::min(fullRms * 0.55f, midRms * 2.0f));

        const float openThresh = strong ? 0.015f : 0.0085f;
        const float closeThresh = strong ? 0.008f : 0.0045f;
        const uint32_t holdLimit = strong ? (sampleRate / 5u) : ((sampleRate * 7u) / 25u);
        const uint32_t attackReq = strong ? (sampleRate / 64u) : (sampleRate / 120u);  // ~15 ms Strong / ~8 ms Light

        if (detectRms >= openThresh) {
            if (micGateOpen_) {
                micHoldRemaining_ = holdLimit;
            } else {
                micAttackAccum_ += frameCount;
                if (micAttackAccum_ >= attackReq) {
                    micGateOpen_ = true;
                    micHoldRemaining_ = holdLimit;
                    micAttackAccum_ = 0;
                }
            }
        } else if (detectRms < closeThresh) {
            micAttackAccum_ = 0;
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
        if (micGateOpen_ && fullRms > openThresh) {
            const float maxAgc = strong ? 2.2f : 1.7f;
            targetAgc = std::clamp(0.24f / fullRms, 0.55f, maxAgc);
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

    // Called on the mic capture thread while muted so unmuting never triggers a stale-gate pop.
    void NotifyMuted() noexcept {
        micGateOpen_ = false;
        micHoldRemaining_ = 0;
        micAttackAccum_ = 0;
        micGateGain_ = 0.0f;
    }

    void ResetCleanMic() noexcept {
        micGateOpen_ = false;
        micHoldRemaining_ = 0;
        micAttackAccum_ = 0;
        micGateGain_ = 0.0f;
        micAgcGain_ = 1.0f;
        dspSampleRate_ = 0;
        dcPrevX_.fill(0.0f);
        dcPrevY_.fill(0.0f);
        lpLowState_.fill(0.0f);
        for (auto& s : lpMidState_) s = {};
        for (auto& s : hpfState_) s = {};
        for (auto& s : notch60State_) s = {};
        for (auto& s : notch120State_) s = {};
        for (auto& e : bandEnv_) e.fill(0.0f);
        for (auto& n : bandNoise_) n.fill(0.002f);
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
            st.z1 = FlushDenormal(b1 * x - a1 * y + st.z2);
            st.z2 = FlushDenormal(b2 * x - a2 * y);
            return FlushDenormal(y);
        }
    };

    static BiquadCoeffs MakeLowPass(double fs, double fc, double q = 0.70710678) noexcept {
        constexpr double kPi = 3.14159265358979323846;
        const double w0 = 2.0 * kPi * fc / fs;
        const double cw = std::cos(w0);
        const double alpha = std::sin(w0) / (2.0 * q);
        const double a0 = 1.0 + alpha;
        BiquadCoeffs c{};
        c.b0 = static_cast<float>(((1.0 - cw) * 0.5) / a0);
        c.b1 = static_cast<float>((1.0 - cw) / a0);
        c.b2 = static_cast<float>(((1.0 - cw) * 0.5) / a0);
        c.a1 = static_cast<float>((-2.0 * cw) / a0);
        c.a2 = static_cast<float>((1.0 - alpha) / a0);
        return c;
    }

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
        constexpr double kTwoPi = 6.28318530717958647692;
        const double fs = static_cast<double>(std::max(8000u, sampleRate));
        hpf_ = MakeHighPass(fs, 85.0, 0.70710678);
        notch60_ = MakeNotch(fs, 60.0, 6.0);
        notch120_ = MakeNotch(fs, 120.0, 8.0);
        lpLowAlpha_ = static_cast<float>(1.0 - std::exp(-kTwoPi * 250.0 / fs));
        lpMid_ = MakeLowPass(fs, 3200.0, 0.70710678);
        dcPrevX_.fill(0.0f);
        dcPrevY_.fill(0.0f);
        lpLowState_.fill(0.0f);
        for (auto& s : lpMidState_) s = {};
        for (auto& s : hpfState_) s = {};
        for (auto& s : notch60State_) s = {};
        for (auto& s : notch120State_) s = {};
        for (auto& e : bandEnv_) e.fill(0.0f);
        for (auto& n : bandNoise_) n.fill(0.002f);
    }

    std::atomic<uint32_t> targetRate_{48000};
    std::atomic<uint16_t> targetChannels_{2};
    std::atomic<uint32_t> micRate_{48000};
    std::atomic<uint16_t> micChannels_{1};
    std::atomic<float> duckAttack_{0.00104112f};
    std::atomic<float> duckRelease_{0.00005952f};
    std::atomic<bool> clearRequested_{false};
    std::atomic<size_t> clearTargetHead_{0};

    std::array<float, kMicRingCapacity> micRing_{};
    alignas(64) std::atomic<size_t> head_{0};
    alignas(64) std::atomic<size_t> tail_{0};
    std::array<float, kMaxDspChannels> lastMicOut_{};

    uint32_t dspSampleRate_ = 0;
    BiquadCoeffs hpf_{};
    BiquadCoeffs notch60_{};
    BiquadCoeffs notch120_{};
    BiquadCoeffs lpMid_{};
    float lpLowAlpha_ = 0.03f;
    std::array<float, kMaxDspChannels> dcPrevX_{};
    std::array<float, kMaxDspChannels> dcPrevY_{};
    std::array<float, kMaxDspChannels> lpLowState_{};
    std::array<BiquadState, kMaxDspChannels> lpMidState_{};
    std::array<BiquadState, kMaxDspChannels> hpfState_{};
    std::array<BiquadState, kMaxDspChannels> notch60State_{};
    std::array<BiquadState, kMaxDspChannels> notch120State_{};
    std::array<std::array<float, 3>, kMaxDspChannels> bandEnv_{};
    std::array<std::array<float, 3>, kMaxDspChannels> bandNoise_{};

    bool micGateOpen_ = false;
    uint32_t micHoldRemaining_ = 0;
    uint32_t micAttackAccum_ = 0;
    float micGateGain_ = 0.0f;
    float micAgcGain_ = 1.0f;
    float duckGain_ = 1.0f;
};

#ifdef _MSC_VER
#pragma warning(pop)
#endif

}  // namespace fr
