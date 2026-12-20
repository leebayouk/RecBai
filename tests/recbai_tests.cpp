#include <algorithm>
#include <atomic>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#ifndef _WIN32
struct ID3D11Device;
struct ID3D11Texture2D;
#endif

#include "audio/audio_mixer.h"
#include "mux/nal_utils.h"
#include "mux/quick_trim.h"
#include "mux/spsc_queue.h"
#include "util/game_detect.h"

int main() {
    constexpr double kTwoPi = 6.28318530717958647692;

    // 1. SpscQueue multi-threaded stress test (50,000 items)
    {
        fr::SpscQueue<int> q(256);
        constexpr int kN = 50000;
        std::thread prod([&]() {
            for (int i = 1; i <= kN; ++i) {
                int v = i;
                while (!q.TryPush(std::move(v))) {
                    v = i;
                    std::this_thread::yield();
                }
            }
        });
        int got = 0;
        while (got < kN) {
            int x = 0;
            if (q.TryPop(x)) {
                assert(x == got + 1);
                ++got;
            } else {
                std::this_thread::yield();
            }
        }
        prod.join();
    }

    // 2. Lock-free AudioMixer SPSC ring buffer + resampling + underrun decay
    {
        fr::AudioMixer mixer;
        mixer.Configure(48000, 2, 48000, 1);

        std::vector<float> mic44(441 * 2, 0.15f);
        mixer.PushMicSamples(mic44.data(), 441, 44100, 2);
        std::vector<float> sys(480 * 2, 0.10f);
        mixer.MixIntoSystem(sys, 1.0f, 1.0f);
        for (float s : sys) {
            assert(std::fabs(s - 0.25f) < 1e-4f);
        }

        // Underrun smoothing check
        mixer.Configure(48000, 2, 48000, 1);
        std::vector<float> shortMic(10, 0.5f);
        mixer.PushMicSamples(shortMic.data(), 10, 48000, 1);
        std::vector<float> zeroSys(20 * 2, 0.0f);
        mixer.MixIntoSystem(zeroSys, 1.0f, 1.0f);
        assert(std::fabs(zeroSys[20] - 0.45f) < 1e-4f);
        assert(zeroSys[38] < 0.25f);
    }

    // 3. AudioMixer Clean Mic: 60/120 Hz hum + DC rejection, keyboard click attenuation, and 440 Hz voice pass
    {
        fr::AudioMixer mixer;
        mixer.ResetCleanMic();
        const uint32_t fs = 48000;
        const size_t chunkFrames = 480;

        float steadyHumPeak = 0.0f;
        for (int blk = 0; blk < 40; ++blk) {
            std::vector<float> buf(chunkFrames);
            for (size_t i = 0; i < chunkFrames; ++i) {
                const double t = static_cast<double>(blk * chunkFrames + i) / static_cast<double>(fs);
                buf[i] = 0.08f + 0.05f * static_cast<float>(std::sin(kTwoPi * 60.0 * t))
                               + 0.04f * static_cast<float>(std::sin(kTwoPi * 120.0 * t));
            }
            mixer.ProcessCleanMic(buf, fs, 1, 2, 0);
            if (blk >= 25) {
                steadyHumPeak = std::max(steadyHumPeak, fr::AudioMixer::ComputePeak(buf.data(), buf.size(), 1.0f));
            }
        }
        assert(steadyHumPeak < 0.005f);

        // High-frequency keyboard click burst without vocal mid-band should be heavily attenuated
        std::vector<float> clickBuf(chunkFrames, 0.0f);
        for (size_t i = 0; i < 60; ++i) {
            const double t = static_cast<double>(i) / static_cast<double>(fs);
            clickBuf[i] = 0.12f * static_cast<float>(std::sin(kTwoPi * 7000.0 * t));
        }
        mixer.ProcessCleanMic(clickBuf, fs, 1, 2, 0);
        assert(fr::AudioMixer::ComputePeak(clickBuf.data(), clickBuf.size(), 1.0f) < 0.02f);

        // 440 Hz vocal tone should open gate and pass cleanly
        float voicePeak = 0.0f;
        for (int blk = 0; blk < 18; ++blk) {
            std::vector<float> buf(chunkFrames);
            for (size_t i = 0; i < chunkFrames; ++i) {
                const double t = static_cast<double>(blk * chunkFrames + i) / static_cast<double>(fs);
                buf[i] = 0.22f * static_cast<float>(std::sin(kTwoPi * 440.0 * t));
            }
            mixer.ProcessCleanMic(buf, fs, 1, 2, 0);
            if (blk >= 12) {
                voicePeak = std::max(voicePeak, fr::AudioMixer::ComputePeak(buf.data(), buf.size(), 1.0f));
            }
        }
        assert(voicePeak > 0.10f && voicePeak <= 1.0f);
    }

    // 4. NAL Utils: H.264 & HEVC IDR detection and Annex-B extradata extraction
    {
        std::vector<uint8_t> h264Key = {
            0,0,0,1,0x67,0x64,0,0x28,
            0,0,0,1,0x68,0xEE,0x3C,0x80,
            0,0,1,0x65,0x88,0x84
        };
        assert(fr::ContainsIdrNal(h264Key, fr::VideoCodec::H264));
        assert(fr::ExtractAnnexBExtradata(h264Key, fr::VideoCodec::H264).size() == 16);

        std::vector<uint8_t> hevcKey = {
            0,0,0,1,0x40,0x01,0x0C,
            0,0,0,1,0x42,0x01,0x01,
            0,0,0,1,0x44,0x01,0xC0,
            0,0,0,1,0x26,0x01,0xAF
        };
        assert(fr::ContainsIdrNal(hevcKey, fr::VideoCodec::HEVC));
        assert(fr::ExtractAnnexBExtradata(hevcKey, fr::VideoCodec::HEVC).size() == 21);
    }

    // 5. Game window detection & launcher exclusions
    {
        fr::WindowCandidate val{};
        val.title = L"VALORANT  ";
        val.className = L"UnrealWindow";
        val.width = 1920; val.height = 1080; val.isFullscreen = true;
        assert(fr::ScoreGameWindowCandidate(val) >= 150);

        fr::WindowCandidate discord{};
        discord.title = L"Discord";
        discord.className = L"Chrome_WidgetWin_1";
        discord.processName = L"Discord";
        discord.width = 1920; discord.height = 1040;
        assert(fr::ScoreGameWindowCandidate(discord) < 0);
    }

    // 6. ClipAudioPlayer & VideoFramePreviewer lifecycle safety
    {
        fr::ClipAudioPlayer player;
        player.Start("", 0.0, 1.0, false);
        assert(player.GetPlaybackSec() < 0.0);
        player.SetMuted(true);
        assert(player.IsMuted());
        player.Stop();

        fr::VideoFramePreviewer previewer;
        assert(!previewer.Open("", false));
    }

    // 7. Concurrent lock-free AudioMixer SPSC + Clear() stress test & NotifyMuted() gate reset
    {
        fr::AudioMixer mixer;
        mixer.Configure(48000, 2, 48000, 1);
        std::atomic<bool> done{false};
        std::thread micProd([&]() {
            std::vector<float> chunk(480, 0.25f);
            for (int i = 0; i < 4000; ++i) {
                mixer.PushMicSamples(chunk.data(), 480, 48000, 1);
                if ((i % 500) == 250) mixer.Clear();
            }
            done.store(true, std::memory_order_release);
        });
        std::vector<float> sysBuf(960, 0.1f);
        while (!done.load(std::memory_order_acquire)) {
            std::fill(sysBuf.begin(), sysBuf.end(), 0.1f);
            mixer.MixIntoSystem(sysBuf, 1.0f, 1.0f);
            for (float s : sysBuf) {
                assert(std::isfinite(s) && s >= -1.0f && s <= 1.0f);
            }
        }
        micProd.join();

        // NotifyMuted() should immediately close the gate so a subsequent silence block stays silent
        mixer.ResetCleanMic();
        std::vector<float> loud(480, 0.3f);
        for (int i = 0; i < 15; ++i) {
            for (size_t k = 0; k < 480; ++k) loud[k] = 0.25f * static_cast<float>(std::sin(kTwoPi * 440.0 * k / 48000.0));
            mixer.ProcessCleanMic(loud, 48000, 1, 2, 0);
        }
        mixer.NotifyMuted();
        std::vector<float> quiet(480, 0.003f);
        mixer.ProcessCleanMic(quiet, 48000, 1, 2, 0);
        assert(fr::AudioMixer::ComputePeak(quiet.data(), quiet.size(), 1.0f) < 0.001f);
    }

    // 8. AudioMixer 1:1 sample-rate fast path + denormal-free silence stability
    {
        assert(fr::AudioMixer::FlushDenormal(1e-30f) == 0.0f);
        assert(fr::AudioMixer::FlushDenormal(-1e-25f) == 0.0f);
        assert(fr::AudioMixer::FlushDenormal(0.01f) == 0.01f);

        fr::AudioMixer mixer;
        mixer.Configure(48000, 2, 48000, 2);
        std::vector<float> stereoMic = {0.20f, -0.30f, 0.10f, 0.40f};
        mixer.PushMicSamples(stereoMic.data(), 2, 48000, 2);
        std::vector<float> sysStereo(4, 0.05f);
        mixer.MixIntoSystem(sysStereo, 1.0f, 1.0f);
        assert(std::fabs(sysStereo[0] - 0.25f) < 1e-5f);
        assert(std::fabs(sysStereo[1] - (-0.25f)) < 1e-5f);
        assert(std::fabs(sysStereo[2] - 0.15f) < 1e-5f);
        assert(std::fabs(sysStereo[3] - 0.45f) < 1e-5f);

        // Feed impulse followed by 200 blocks of pure silence; confirm zero subnormals/NaN
        mixer.ResetCleanMic();
        std::vector<float> blk(480, 0.0f);
        blk[0] = 0.5f;
        mixer.ProcessCleanMic(blk, 48000, 1, 2, 0);
        for (int b = 0; b < 200; ++b) {
            std::fill(blk.begin(), blk.end(), 0.0f);
            mixer.ProcessCleanMic(blk, 48000, 1, 2, 0);
            for (float s : blk) {
                assert(std::isfinite(s));
                assert(s == 0.0f || std::fabs(s) >= 1e-20f);
            }
        }
    }

    std::cout << "ALL_RECBAI_TESTS_PASSED\n";
    return 0;
}
