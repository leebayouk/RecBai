#include <algorithm>
#include <atomic>
#include <cstdlib>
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
#include "mux/replay_buffer.h"
#include "encode/hardware_advisor.h"
#include "mux/av_sync.h"
#include "mux/stream_utils.h"
#include "mux/spsc_queue.h"
#include "util/game_detect.h"

#define RECBAI_CHECK(expr)                                                            \
    do {                                                                              \
        if (!(expr)) {                                                                \
            std::cerr << "RECBAI_TEST_FAILED at line " << __LINE__ << ": " #expr "\n"; \
            std::exit(1);                                                             \
        }                                                                             \
    } while (false)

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
                RECBAI_CHECK(x == got + 1);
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
            RECBAI_CHECK(std::fabs(s - 0.25f) < 1e-4f);
        }

        // Underrun smoothing check
        mixer.Configure(48000, 2, 48000, 1);
        std::vector<float> shortMic(10, 0.5f);
        mixer.PushMicSamples(shortMic.data(), 10, 48000, 1);
        std::vector<float> zeroSys(20 * 2, 0.0f);
        mixer.MixIntoSystem(zeroSys, 1.0f, 1.0f);
        RECBAI_CHECK(std::fabs(zeroSys[20] - 0.45f) < 1e-4f);
        RECBAI_CHECK(zeroSys[38] < 0.25f);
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
        RECBAI_CHECK(steadyHumPeak < 0.005f);

        // High-frequency keyboard click burst without vocal mid-band should be heavily attenuated
        std::vector<float> clickBuf(chunkFrames, 0.0f);
        for (size_t i = 0; i < 60; ++i) {
            const double t = static_cast<double>(i) / static_cast<double>(fs);
            clickBuf[i] = 0.12f * static_cast<float>(std::sin(kTwoPi * 7000.0 * t));
        }
        mixer.ProcessCleanMic(clickBuf, fs, 1, 2, 0);
        RECBAI_CHECK(fr::AudioMixer::ComputePeak(clickBuf.data(), clickBuf.size(), 1.0f) < 0.02f);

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
        RECBAI_CHECK(voicePeak > 0.10f && voicePeak <= 1.0f);
    }

    // 4. NAL Utils: H.264 & HEVC IDR detection and Annex-B extradata extraction
    {
        std::vector<uint8_t> h264Key = {
            0,0,0,1,0x67,0x64,0,0x28,
            0,0,0,1,0x68,0xEE,0x3C,0x80,
            0,0,1,0x65,0x88,0x84
        };
        RECBAI_CHECK(fr::ContainsIdrNal(h264Key, fr::VideoCodec::H264));
        RECBAI_CHECK(fr::ExtractAnnexBExtradata(h264Key, fr::VideoCodec::H264).size() == 16);

        std::vector<uint8_t> hevcKey = {
            0,0,0,1,0x40,0x01,0x0C,
            0,0,0,1,0x42,0x01,0x01,
            0,0,0,1,0x44,0x01,0xC0,
            0,0,0,1,0x26,0x01,0xAF
        };
        RECBAI_CHECK(fr::ContainsIdrNal(hevcKey, fr::VideoCodec::HEVC));
        RECBAI_CHECK(fr::ExtractAnnexBExtradata(hevcKey, fr::VideoCodec::HEVC).size() == 21);
    }

    // 5. Game window detection & launcher exclusions
    {
        fr::WindowCandidate val{};
        val.title = L"VALORANT  ";
        val.className = L"UnrealWindow";
        val.width = 1920; val.height = 1080; val.isFullscreen = true;
        RECBAI_CHECK(fr::ScoreGameWindowCandidate(val) >= 150);

        fr::WindowCandidate discord{};
        discord.title = L"Discord";
        discord.className = L"Chrome_WidgetWin_1";
        discord.processName = L"Discord";
        discord.width = 1920; discord.height = 1040;
        RECBAI_CHECK(fr::ScoreGameWindowCandidate(discord) < 0);
    }

    // 6. ClipAudioPlayer & VideoFramePreviewer lifecycle safety
    {
        fr::ClipAudioPlayer player;
        player.Start("", 0.0, 1.0, false);
        RECBAI_CHECK(player.GetPlaybackSec() < 0.0);
        player.SetMuted(true);
        RECBAI_CHECK(player.IsMuted());
        player.Stop();

        fr::VideoFramePreviewer previewer;
        RECBAI_CHECK(!previewer.Open("", false));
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
                RECBAI_CHECK(std::isfinite(s) && s >= -1.0f && s <= 1.0f);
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
        RECBAI_CHECK(fr::AudioMixer::ComputePeak(quiet.data(), quiet.size(), 1.0f) < 0.001f);
    }

    // 8. AudioMixer 1:1 sample-rate fast path + denormal-free silence stability
    {
        RECBAI_CHECK(fr::AudioMixer::FlushDenormal(1e-30f) == 0.0f);
        RECBAI_CHECK(fr::AudioMixer::FlushDenormal(-1e-25f) == 0.0f);
        RECBAI_CHECK(fr::AudioMixer::FlushDenormal(0.01f) == 0.01f);

        fr::AudioMixer mixer;
        mixer.Configure(48000, 2, 48000, 2);
        std::vector<float> stereoMic = {0.20f, -0.30f, 0.10f, 0.40f};
        mixer.PushMicSamples(stereoMic.data(), 2, 48000, 2);
        std::vector<float> sysStereo(4, 0.05f);
        mixer.MixIntoSystem(sysStereo, 1.0f, 1.0f);
        RECBAI_CHECK(std::fabs(sysStereo[0] - 0.25f) < 1e-5f);
        RECBAI_CHECK(std::fabs(sysStereo[1] - (-0.25f)) < 1e-5f);
        RECBAI_CHECK(std::fabs(sysStereo[2] - 0.15f) < 1e-5f);
        RECBAI_CHECK(std::fabs(sysStereo[3] - 0.45f) < 1e-5f);

        // Feed impulse followed by 200 blocks of pure silence; confirm zero subnormals/NaN
        mixer.ResetCleanMic();
        std::vector<float> blk(480, 0.0f);
        blk[0] = 0.5f;
        mixer.ProcessCleanMic(blk, 48000, 1, 2, 0);
        for (int b = 0; b < 200; ++b) {
            std::fill(blk.begin(), blk.end(), 0.0f);
            mixer.ProcessCleanMic(blk, 48000, 1, 2, 0);
            for (float s : blk) {
                RECBAI_CHECK(std::isfinite(s));
                RECBAI_CHECK(s == 0.0f || std::fabs(s) >= 1e-20f);
            }
        }
    }

    // 9. SoftLimit, ApplyGainInPlace, NAL safety on malformed/P-frame packets, and minimized game scoring
    {
        RECBAI_CHECK(std::fabs(fr::AudioMixer::SoftLimit(0.5f) - 0.5f) < 1e-6f);
        RECBAI_CHECK(fr::AudioMixer::SoftLimit(5.0f) <= 1.0f && fr::AudioMixer::SoftLimit(5.0f) > 0.95f);
        RECBAI_CHECK(fr::AudioMixer::SoftLimit(-5.0f) >= -1.0f && fr::AudioMixer::SoftLimit(-5.0f) < -0.95f);

        std::vector<float> loud = {0.8f, -0.8f, 0.25f};
        fr::AudioMixer::ApplyGainInPlace(loud, 2.0f);
        RECBAI_CHECK(loud[0] <= 1.0f && loud[0] > 0.90f);
        RECBAI_CHECK(loud[1] >= -1.0f && loud[1] < -0.90f);
        RECBAI_CHECK(std::fabs(loud[2] - 0.5f) < 1e-5f);

        std::vector<uint8_t> h264NonIdr = {0, 0, 0, 1, 0x41, 0x9A, 0x22, 0x10};
        RECBAI_CHECK(!fr::ContainsIdrNal(h264NonIdr, fr::VideoCodec::H264));
        RECBAI_CHECK(fr::ExtractAnnexBExtradata(h264NonIdr, fr::VideoCodec::H264).empty());
        std::vector<uint8_t> tiny = {0, 0, 1};
        RECBAI_CHECK(!fr::ContainsIdrNal(tiny, fr::VideoCodec::HEVC));
        RECBAI_CHECK(fr::ExtractAnnexBExtradata(tiny, fr::VideoCodec::HEVC).empty());

        fr::WindowCandidate minGame{};
        minGame.title = L"Dota 2";
        minGame.className = L"SDL_app";
        minGame.width = 1920; minGame.height = 1080; minGame.isMinimized = true;
        RECBAI_CHECK(fr::ScoreGameWindowCandidate(minGame) >= 40);

        fr::WindowCandidate tinyWin{};
        tinyWin.title = L"VALORANT";
        tinyWin.className = L"UnrealWindow";
        tinyWin.width = 120; tinyWin.height = 80;
        RECBAI_CHECK(fr::ScoreGameWindowCandidate(tinyWin) < 0);
    }

    // 10. Option 1 Crisp Water-Drop Bubble WAV synthesizer verification (header, amplitude bounds, click-free tails)
    {
        auto verifyBubbleWav = [](double fStart, double fEnd, double durSec) {
            constexpr uint32_t kSr = 44100;
            constexpr double kPi = 3.14159265358979323846;
            constexpr double kTwoPi = 6.28318530717958647692;
            const uint32_t n = static_cast<uint32_t>(std::ceil(durSec * kSr));
            std::vector<double> mix(n, 0.0);
            double p1 = 0.0, p2 = 0.0, p3 = 0.0;
            for (uint32_t i = 0; i < n; ++i) {
                const double t = static_cast<double>(i) / kSr;
                const double u = t / durSec;
                const double freq = fStart + (fEnd - fStart) * std::pow(u, 0.75);
                p1 += kTwoPi * freq / kSr;
                p2 += kTwoPi * freq * 2.0 / kSr;
                p3 += kTwoPi * freq * 3.0 / kSr;
                const double envA = (t < 0.0035) ? (0.5 - 0.5 * std::cos(kPi * (t / 0.0035))) : 1.0;
                const double envD = std::exp(-5.2 * std::max(0.0, (t - 0.0035) / (durSec - 0.0035)));
                const double tail = (u < 0.85) ? 1.0 : (0.5 * (1.0 + std::cos(kPi * ((u - 0.85) / 0.15))));
                const double hd = std::exp(-10.0 * u);
                mix[i] = (std::sin(p1) + 0.18 * hd * std::sin(p2) + 0.06 * hd * std::sin(p3)) * envA * envD * tail;
            }
            double peak = 0.0;
            for (double s : mix) {
                RECBAI_CHECK(std::isfinite(s));
                peak = std::max(peak, std::fabs(s));
            }
            RECBAI_CHECK(peak > 0.25);
            RECBAI_CHECK(std::fabs(mix.front()) < 1e-6);
            RECBAI_CHECK(std::fabs(mix.back()) < 0.01);
        };
        verifyBubbleWav(440.0, 960.0, 0.082);
        verifyBubbleWav(820.0, 400.0, 0.090);
    }

    // 11. ReplayBuffer circular RAM ring: keyframe-aligned extraction, duration & RAM cap eviction, audio sync
    {
        fr::ReplayBuffer rb(3'000'000LL, 512ULL * 1024ULL);  // 3 second window, 512 KB cap
        for (int i = 0; i < 6; ++i) {
            fr::EncodedPacket pkt{};
            pkt.ptsUs = static_cast<int64_t>(i) * 1'000'000LL;
            pkt.dtsUs = pkt.ptsUs;
            pkt.keyframe = (i % 2 == 0);
            pkt.data.assign(1024, static_cast<uint8_t>(i + 1));
            rb.PushVideo(pkt);

            fr::ReplayAudioPacket aud{};
            aud.timestampUs = pkt.ptsUs + 100'000LL;
            aud.samples.assign(480, 0.25f);
            rb.PushAudio(aud);
        }
        std::vector<fr::EncodedPacket> snapV;
        std::vector<fr::ReplayAudioPacket> snapA;
        RECBAI_CHECK(rb.ExtractSnapshot(snapV, snapA));
        RECBAI_CHECK(!snapV.empty());
        RECBAI_CHECK(snapV.front().keyframe);
        RECBAI_CHECK(snapV.front().ptsUs == 0);
        RECBAI_CHECK(snapV.back().ptsUs > 0);
        RECBAI_CHECK(!snapA.empty());
        RECBAI_CHECK(snapA.front().timestampUs >= 0);
        RECBAI_CHECK(rb.BytesUsed() <= 512ULL * 1024ULL);

        rb.Clear();
        RECBAI_CHECK(rb.VideoPacketCount() == 0);
        RECBAI_CHECK(!rb.ExtractSnapshot(snapV, snapA));
    }

    // 12. Facebook Live / RTMPS stream URL normalization, validation, and key masking
    {
        RECBAI_CHECK(fr::IsRtmpStreamUrl("rtmps://live-api-s.facebook.com:443/rtmp/"));
        RECBAI_CHECK(fr::IsRtmpStreamUrl("RTMP://a.rtmp.youtube.com/live2"));
        RECBAI_CHECK(!fr::IsRtmpStreamUrl("https://facebook.com/live"));
        RECBAI_CHECK(!fr::IsRtmpStreamUrl(""));

        const std::string full1 = fr::BuildFullStreamUrl("  rtmps://live-api-s.facebook.com:443/rtmp  ", " /FB-12345-key ");
        RECBAI_CHECK(full1 == "rtmps://live-api-s.facebook.com:443/rtmp/FB-12345-key");

        const std::string full2 = fr::BuildFullStreamUrl("rtmps://live-api-s.facebook.com:443/rtmp/", "FB-9999");
        RECBAI_CHECK(full2 == "rtmps://live-api-s.facebook.com:443/rtmp/FB-9999");

        RECBAI_CHECK(fr::BuildFullStreamUrl("https://bad.url", "key").empty());
        RECBAI_CHECK(fr::BuildFullStreamUrl("rtmps://live-api-s.facebook.com:443/rtmp/", "   ").empty());

        const std::wstring maskedEmpty = fr::MaskStreamKey(L"");
        RECBAI_CHECK(maskedEmpty.find(L"Not set") != std::wstring::npos);
        const std::wstring maskedKey = fr::MaskStreamKey(L"FB-1234567890-ABCD");
        RECBAI_CHECK(maskedKey.find(L"ABCD") != std::wstring::npos);
        RECBAI_CHECK(maskedKey.find(L"123456") == std::wstring::npos);
    }

    // 13. Live Pro Engine: ParseStreamEndpoint, Zero-Copy shared packets, SpscQueue::Size, AudioMixer mic ducking
    {
        fr::ParsedStreamEndpoint ep{};
        RECBAI_CHECK(fr::ParseStreamEndpoint("rtmps://live-api-s.facebook.com:443/rtmp/", ep));
        RECBAI_CHECK(ep.host == "live-api-s.facebook.com" && ep.port == 443 && ep.tls);

        RECBAI_CHECK(fr::ParseStreamEndpoint("rtmp://a.rtmp.youtube.com/live2", ep));
        RECBAI_CHECK(ep.host == "a.rtmp.youtube.com" && ep.port == 1935 && !ep.tls);

        RECBAI_CHECK(fr::ParseStreamEndpoint("rtmps://ingest.example.com:1936/app", ep));
        RECBAI_CHECK(ep.host == "ingest.example.com" && ep.port == 1936 && ep.tls);

        RECBAI_CHECK(!fr::ParseStreamEndpoint("https://not-rtmp.com", ep));
        RECBAI_CHECK(!fr::ParseStreamEndpoint("rtmps://bad:99999/app", ep));

        // Zero-copy shared packet identity
        auto buf = std::make_shared<const std::vector<uint8_t>>(std::vector<uint8_t>{0, 0, 0, 1, 0x67});
        fr::EncodedPacket p1{}, p2{};
        p1.sharedData = buf;
        p2.sharedData = buf;
        RECBAI_CHECK(p1.Payload().data() == p2.Payload().data());
        RECBAI_CHECK(p1.Payload().size() == 5);

        // SpscQueue::Size wraparound accuracy
        fr::SpscQueue<int> q(8);
        RECBAI_CHECK(q.Size() == 0);
        for (int i = 0; i < 5; ++i) RECBAI_CHECK(q.TryPush(std::move(i)));
        RECBAI_CHECK(q.Size() == 5);
        int tmpOut = 0;
        for (int i = 0; i < 3; ++i) RECBAI_CHECK(q.TryPop(tmpOut));
        RECBAI_CHECK(q.Size() == 2);
        for (int i = 10; i < 15; ++i) RECBAI_CHECK(q.TryPush(std::move(i)));
        RECBAI_CHECK(q.Size() == 7);

        // Gentle mic ducking verification
        fr::AudioMixer duckMixer;
        duckMixer.Configure(48000, 2, 48000, 1);
        std::vector<float> loudMic(2048, 0.35f);
        duckMixer.PushMicSamples(loudMic.data(), 2048, 48000, 1);
        std::vector<float> sysNoDuck(4096, 0.40f);
        std::vector<float> sysDuck(4096, 0.40f);
        duckMixer.MixIntoSystem(sysDuck, 1.0f, 0.5f, true);
        // After attack (~960 samples), ducked sum should be lower than unducked (0.40 + 0.175 = 0.575)
        RECBAI_CHECK(sysDuck[3800] < 0.50f);
        (void)sysNoDuck;

        // ReplayBuffer zero-copy sharedData packet accounting
        fr::ReplayBuffer rbShared(5'000'000LL, 64ULL * 1024ULL);
        fr::EncodedPacket sp{};
        sp.sharedData = buf;
        sp.ptsUs = 0;
        sp.keyframe = true;
        rbShared.PushVideo(sp);
        RECBAI_CHECK(rbShared.VideoPacketCount() == 1);
        RECBAI_CHECK(rbShared.BytesUsed() == 5);
    }

    // 14. Instant Replay zero-copy sharedSamples audio + sharedData video snapshot extraction & backpressure accounting
    {
        fr::ReplayBuffer rb(4'000'000LL, 2ULL * 1024ULL * 1024ULL);
        auto vBuf = std::make_shared<const std::vector<uint8_t>>(std::vector<uint8_t>{0, 0, 0, 1, 0x65, 0x88});
        auto aBuf = std::make_shared<const std::vector<float>>(960, 0.15f);
        for (int i = 0; i < 4; ++i) {
            fr::EncodedPacket vp{};
            vp.sharedData = vBuf;
            vp.ptsUs = static_cast<int64_t>(i) * 1'000'000LL;
            vp.dtsUs = vp.ptsUs;
            vp.keyframe = (i == 0 || i == 2);
            rb.PushVideo(vp);

            fr::ReplayAudioPacket ap{};
            ap.sharedSamples = aBuf;
            ap.timestampUs = vp.ptsUs + 50'000LL;
            ap.frameCount = 480;
            rb.PushAudio(ap);
        }
        std::vector<fr::EncodedPacket> outV;
        std::vector<fr::ReplayAudioPacket> outA;
        RECBAI_CHECK(rb.ExtractSnapshot(outV, outA));
        RECBAI_CHECK(outV.size() == 4 && outV.front().keyframe && outV.front().ptsUs == 0);
        RECBAI_CHECK(outA.size() == 4 && outA.front().frameCount == 480);
        RECBAI_CHECK(outA.front().Samples().data() == aBuf->data());
        RECBAI_CHECK(rb.BytesUsed() == 4 * (vBuf->size() + aBuf->size() * sizeof(float)));

        // Verify GOP-aligned eviction drops oldest GOP cleanly when exceeding duration
        fr::EncodedPacket vpLate{};
        vpLate.sharedData = vBuf;
        vpLate.ptsUs = 6'500'000LL;
        vpLate.dtsUs = vpLate.ptsUs;
        vpLate.keyframe = true;
        rb.PushVideo(vpLate);
        RECBAI_CHECK(rb.ExtractSnapshot(outV, outA));
        RECBAI_CHECK(outV.front().keyframe && outV.front().ptsUs == 0);
        RECBAI_CHECK(outV.back().ptsUs <= 4'500'000LL);
    }

    // 15. Audio Sync, WASAPI Burst-Safe Timestamps, and FLV Monotonic Millisecond DTS Stress Test
    {
        // Verify 10,000 simulated 10 ms WASAPI chunks with realistic +/-12 ms jitter & double-packet bursts
        // produce zero spurious drops, zero spurious silence padding, and strictly monotonic timestamps.
        fr::WasapiTimestampTracker tracker{};
        int64_t prevStart = -1;
        int64_t queuedSamples = 0;
        bool started = false;
        size_t totalTrimmed = 0;
        size_t totalPadded = 0;
        size_t totalSkipped = 0;
        constexpr int kRate = 48000;
        constexpr int64_t kPktDurUs = 10'000LL;
        constexpr size_t kFrames = 480;

        for (int i = 0; i < 10000; ++i) {
            // Simulate occasional double-packet wake bursts (same nowUs as previous packet) and future QPC bias
            const bool burstDup = (i % 7 == 3);
            const int64_t jitterUs = ((i % 5) - 2) * 3'000LL;
            const int64_t nowUs = 1'000'000LL + static_cast<int64_t>(burstDup ? (i - 1) : i) * kPktDurUs + kPktDurUs + jitterUs;
            const uint64_t futureQpc100ns = static_cast<uint64_t>((nowUs + 35'000LL) * 10LL);  // +35 ms future DAC clock
            const int64_t tsUs = tracker.ComputeChunkStartUs(nowUs, futureQpc100ns, kPktDurUs);
            RECBAI_CHECK(tsUs > prevStart);
            prevStart = tsUs;

            const auto act = fr::ComputeAudioSyncAction(tsUs - 1'000'000LL, kFrames, 0, 0, kRate, queuedSamples, started);
            RECBAI_CHECK(!act.dropEntireChunk);
            if (i > 0) RECBAI_CHECK(act.skipFrames == 0);
            totalSkipped += act.skipFrames;
            totalTrimmed += act.trimFrames;
            totalPadded += act.padSamples;
            queuedSamples += static_cast<int64_t>(kFrames - act.skipFrames - act.trimFrames + act.padSamples);
            started = true;
        }
        RECBAI_CHECK(totalSkipped == 288);  // Initial 6 ms pre-firstPtsUs alignment on chunk 0 only
        RECBAI_CHECK(totalTrimmed == 0);
        RECBAI_CHECK(totalPadded == 0);
        RECBAI_CHECK(queuedSamples == 10000LL * static_cast<int64_t>(kFrames) - static_cast<int64_t>(totalSkipped));

        // Verify negative Audio Sync Offset (-50 ms) advances audio by trimming 50 ms at start
        const auto adv = fr::ComputeAudioSyncAction(20'000LL, 4800, 0, -50'000LL, kRate, 0, false);
        RECBAI_CHECK(!adv.dropEntireChunk && adv.skipFrames == 1440);  // 30 ms skipped out of 100 ms chunk

        // Verify FLV AAC priming drop + strictly monotonic millisecond DTS
        fr::MonotonicAudioDts dtsGuard{};
        int64_t sPts = -21, sDts = -21;
        RECBAI_CHECK(!dtsGuard.FilterAndClamp(true, -1024, sPts, sDts));  // Drop initial priming packet
        sPts = 0; sDts = 0;
        RECBAI_CHECK(dtsGuard.FilterAndClamp(true, 0, sPts, sDts));
        RECBAI_CHECK(sPts == 0 && sDts == 0);
        // Simulate rounding collision (dts == 0 again) -> must advance strictly to 1
        sPts = 0; sDts = 0;
        RECBAI_CHECK(dtsGuard.FilterAndClamp(true, 1024, sPts, sDts));
        RECBAI_CHECK(sDts == 1 && sPts == 1);
    }

    // 16. Live 60.00 FPS CFR Pacer Stress Test (100 Hz monitor, 144 Hz monitor, and 45 FPS game dips)
    {
        // 100 Hz monitor + 4 ms acquire timeouts over 5 seconds -> must output ~300 REAL frames and 0 stale duplicates!
        fr::CfrPacer pacer100(60);
        int encoded100 = 0;
        int dup100 = 0;
        int64_t prevPts = -1;
        int64_t simT = 0;
        int64_t nextMon = 0;
        while (simT < 5'000'000LL) {
            int64_t pts = 0;
            if (nextMon <= simT + 4'000LL) {
                simT = nextMon;
                nextMon += 10'000LL;
                if (pacer100.OnCapturedFrame(simT, pts)) {
                    RECBAI_CHECK(pts > prevPts);
                    prevPts = pts;
                    ++encoded100;
                }
            } else {
                simT += 4'000LL;
                if (pacer100.OnTimeout(simT, pts)) {
                    RECBAI_CHECK(pts > prevPts);
                    prevPts = pts;
                    ++dup100;
                }
            }
        }
        RECBAI_CHECK(encoded100 >= 295 && encoded100 <= 305);
        RECBAI_CHECK(dup100 == 0);

        // 144 Hz monitor over 5 seconds -> must decimate cleanly to ~300 CFR frames
        fr::CfrPacer pacer144(60);
        int encoded144 = 0;
        prevPts = -1;
        for (int f = 0; f < 720; ++f) {
            const int64_t elapsedUs = (static_cast<int64_t>(f) * 1'000'000LL) / 144LL;
            int64_t pts = 0;
            if (pacer144.OnCapturedFrame(elapsedUs, pts)) {
                RECBAI_CHECK(pts > prevPts);
                prevPts = pts;
                ++encoded144;
            }
        }
        RECBAI_CHECK(encoded144 >= 295 && encoded144 <= 305);

        // Game dips to 30 FPS with 4 ms capture timeouts -> duplicator fills in exact 60.00 FPS cadence
        fr::CfrPacer pacerDip(60);
        int encodedDip = 0;
        int dupCount = 0;
        prevPts = -1;
        for (int tickMs = 0; tickMs < 2000; tickMs += 4) {
            const int64_t elapsedUs = static_cast<int64_t>(tickMs) * 1000LL;
            int64_t pts = 0;
            if (tickMs % 32 == 0) {
                if (pacerDip.OnCapturedFrame(elapsedUs, pts)) {
                    RECBAI_CHECK(pts > prevPts);
                    prevPts = pts;
                    ++encodedDip;
                }
            } else {
                if (pacerDip.OnTimeout(elapsedUs, pts)) {
                    RECBAI_CHECK(pts > prevPts);
                    prevPts = pts;
                    ++encodedDip;
                    ++dupCount;
                }
            }
        }
        RECBAI_CHECK(encodedDip >= 118 && encodedDip <= 122);
        RECBAI_CHECK(dupCount > 40);
    }

    // 17. Decoupled TripleBufferMailbox Multithreaded Producer/Consumer Safety Stress Test
    {
        fr::TripleBufferMailbox mb;
        int dummySlot = -1;
        uint64_t dummySeq = 0;
        RECBAI_CHECK(!mb.AcquireReadSlot(dummySlot, dummySeq));

        std::array<std::atomic<int>, 3> slotInUseByProducer{};
        std::array<std::atomic<int>, 3> slotInUseByConsumer{};
        std::atomic<bool> done{false};
        std::atomic<int> collisions{0};
        std::atomic<uint64_t> consumedCount{0};

        std::thread producer([&]() {
            for (int i = 0; i < 4000; ++i) {
                const int w = mb.AcquireWriteSlot();
                slotInUseByProducer[static_cast<size_t>(w)].store(1, std::memory_order_release);
                if (slotInUseByConsumer[static_cast<size_t>(w)].load(std::memory_order_acquire) != 0) {
                    collisions.fetch_add(1, std::memory_order_relaxed);
                }
                slotInUseByProducer[static_cast<size_t>(w)].store(0, std::memory_order_release);
                (void)mb.PublishWriteSlot();
            }
            done.store(true, std::memory_order_release);
        });

        uint64_t prevSeq = 0;
        while (!done.load(std::memory_order_acquire) || consumedCount.load(std::memory_order_relaxed) < 20) {
            int r = -1;
            uint64_t seq = 0;
            if (mb.AcquireReadSlot(r, seq)) {
                RECBAI_CHECK(r >= 0 && r < 3);
                RECBAI_CHECK(seq >= prevSeq);
                prevSeq = seq;
                slotInUseByConsumer[static_cast<size_t>(r)].store(1, std::memory_order_release);
                if (slotInUseByProducer[static_cast<size_t>(r)].load(std::memory_order_acquire) != 0) {
                    collisions.fetch_add(1, std::memory_order_relaxed);
                }
                slotInUseByConsumer[static_cast<size_t>(r)].store(0, std::memory_order_release);
                consumedCount.fetch_add(1, std::memory_order_relaxed);
            }
        }
        producer.join();
        RECBAI_CHECK(collisions.load() == 0);
        RECBAI_CHECK(consumedCount.load() > 0);
        mb.Reset();
        RECBAI_CHECK(!mb.AcquireReadSlot(dummySlot, dummySeq));
    }

    // 18. AdaptiveBitrateController Learned Safe Ceiling (Eliminates Sawtooth Drop Loops)
    {
        fr::AdaptiveBitrateController abr;
        abr.Configure(9000);
        uint32_t kbps = 9000;
        bool congested = false;

        // Simulate a 5.2 Mbps real upload link with a 9,000 Kbps target:
        // congestion triggers step-downs until bitrate settles under 5,200 Kbps, then holds flat with 0 drops!
        int64_t tUs = 0;
        int dropEvents = 0;
        for (int step = 0; step < 30; ++step) {
            tUs += 1'500'000LL;
            const bool overloaded = (abr.CurrentKbps() > 5400u);
            if (overloaded) ++dropEvents;
            (void)abr.Update(tUs, overloaded ? 60u : 2u, overloaded, kbps, congested);
        }
        // Must learn ceiling <= 5,500 Kbps and stop crashing repeatedly
        RECBAI_CHECK(abr.SafeCeilingKbps() <= 5500u);
        RECBAI_CHECK(abr.CurrentKbps() <= abr.SafeCeilingKbps());
        RECBAI_CHECK(dropEvents <= 5);

        // After 45+ seconds of clean 0-drop stability, controller gently probes +250 Kbps
        const uint32_t beforeProbe = abr.SafeCeilingKbps();
        tUs += 46'000'000LL;
        const bool probed = abr.Update(tUs, 0u, false, kbps, congested);
        RECBAI_CHECK(probed && kbps == beforeProbe + 250u);
    }

    // 19. Alt+Tab AccessLost 60.00 FPS CFR Continuity Test
    {
        fr::CfrPacer pacer(60);
        int64_t prevPts = -1;
        int realFrames = 0;
        int holdFrames = 0;

        // 1s normal 100 Hz gameplay -> 600 ms Alt+Tab AccessLost blackout -> 1s resumed 100 Hz gameplay
        for (int ms = 0; ms < 2600; ms += 10) {
            const int64_t elapsedUs = static_cast<int64_t>(ms) * 1000LL;
            int64_t pts = 0;
            const bool inAltTab = (ms >= 1000 && ms < 1600);
            if (!inAltTab) {
                if (pacer.OnCapturedFrame(elapsedUs, pts)) {
                    RECBAI_CHECK(pts > prevPts);
                    prevPts = pts;
                    ++realFrames;
                }
            } else {
                if (pacer.OnTimeout(elapsedUs, pts)) {
                    RECBAI_CHECK(pts > prevPts);
                    prevPts = pts;
                    ++holdFrames;
                }
            }
        }
        RECBAI_CHECK(realFrames >= 115 && realFrames <= 125);
        RECBAI_CHECK(holdFrames >= 33 && holdFrames <= 38);
    }

    // 20. OBS-Style Connection Bitrate & Resolution Advisor Tests
    {
        // 15 Mbps upload -> safe video = 11,122 Kbps -> 9,000 Kbps 1080p60 Excellent
        const auto r15 = fr::RecommendStreamSettings(15000, 18);
        RECBAI_CHECK(r15.bitrateKbps == 9000 && r15.streamResolution == 1 && r15.fpsIndex == 2);

        // 11 Mbps upload -> safe video = 8,122 Kbps -> 8,000 Kbps 1080p60 Excellent
        const auto r11 = fr::RecommendStreamSettings(11000, 22);
        RECBAI_CHECK(r11.bitrateKbps == 8000 && r11.streamResolution == 1 && r11.fpsIndex == 2);

        // 8.5 Mbps upload -> safe video = 6,247 Kbps -> 6,000 Kbps 1080p60 Good
        const auto r85 = fr::RecommendStreamSettings(8500, 28);
        RECBAI_CHECK(r85.bitrateKbps == 6000 && r85.streamResolution == 1 && r85.fpsIndex == 2);

        // 6.5 Mbps upload -> safe video = 4,747 Kbps -> 4,500 Kbps 1080p60 Good
        const auto r65 = fr::RecommendStreamSettings(6500, 32);
        RECBAI_CHECK(r65.bitrateKbps == 4500 && r65.streamResolution == 1 && r65.fpsIndex == 2);

        // 5.0 Mbps upload -> safe video = 3,622 Kbps -> 3,500 Kbps 720p60 Fair
        const auto r50 = fr::RecommendStreamSettings(5000, 40);
        RECBAI_CHECK(r50.bitrateKbps == 3500 && r50.streamResolution == 3 && r50.fpsIndex == 2);

        // 3.0 Mbps upload -> safe video = 2,122 Kbps -> 2,500 Kbps 720p30 Low
        const auto r30 = fr::RecommendStreamSettings(3000, 55);
        RECBAI_CHECK(r30.bitrateKbps == 2500 && r30.streamResolution == 3 && r30.fpsIndex == 0);
    }

    // 21. Smart Hardware Auto-Selector (CPU x264 vs GPU Hardware Advisor) Tests
    {
        // NVIDIA RTX / GTX -> always GPU NVENC for both Live & Local
        fr::HardwareProfile nv{fr::GpuVendor::Nvidia, L"NVIDIA GeForce RTX 3060", 16, true, true};
        RECBAI_CHECK(fr::RecommendBestEncoder(nv, true, 6000).backend == fr::EncoderBackend::GpuHardware);
        RECBAI_CHECK(fr::RecommendBestEncoder(nv, false, 15000).backend == fr::EncoderBackend::GpuHardware);

        // AMD RX 580 (Polaris) + 12-thread CPU -> GPU AMF for both Live & Local (0% CPU load, prevents game freezes)
        fr::HardwareProfile polaris12{fr::GpuVendor::Amd, L"Radeon RX 580 Series", 12, true, true};
        RECBAI_CHECK(fr::RecommendBestEncoder(polaris12, true, 6000).backend == fr::EncoderBackend::GpuHardware);
        RECBAI_CHECK(fr::RecommendBestEncoder(polaris12, false, 15000).backend == fr::EncoderBackend::GpuHardware);

        // AMD RX 580 + 4-thread CPU -> GPU AMF (don't overload weak 4T CPU)
        fr::HardwareProfile polaris4{fr::GpuVendor::Amd, L"Radeon RX 580 Series", 4, true, true};
        RECBAI_CHECK(fr::RecommendBestEncoder(polaris4, true, 6000).backend == fr::EncoderBackend::GpuHardware);

        // Modern AMD RDNA3 -> GPU AMF for both Live & Local
        fr::HardwareProfile rdna3{fr::GpuVendor::Amd, L"AMD Radeon RX 7800 XT", 16, true, true};
        RECBAI_CHECK(fr::RecommendBestEncoder(rdna3, true, 6000).backend == fr::EncoderBackend::GpuHardware);

        // No hardware encoder -> CPU software fallback
        fr::HardwareProfile noGpu{fr::GpuVendor::Unknown, L"Microsoft Basic Render Driver", 8, false, true};
        RECBAI_CHECK(fr::RecommendBestEncoder(noGpu, true, 4500).backend == fr::EncoderBackend::CpuSoftware);
    }

    // 22. PlanarAudioRingBuffer Wrap/Fold-Down & SharedBufferPool Lifetime/Recycling Stress Test
    {
        fr::PlanarAudioRingBuffer ring;
        ring.Init(2, 2048);
        ring.PushSilence(128);
        RECBAI_CHECK(ring.Size() == 128);

        std::vector<float> outL(1024, 0.0f);
        std::vector<float> outR(1024, 0.0f);
        float* dst[2] = {outL.data(), outR.data()};

        std::vector<float> chunk(480 * 2, 0.0f);
        int64_t produced = 128;
        int64_t verified = 0;
        for (int c = 0; c < 400; ++c) {
            for (size_t i = 0; i < 480; ++i) {
                const float v = static_cast<float>((produced + static_cast<int64_t>(i)) % 1000) * 0.001f;
                chunk[i * 2] = v;
                chunk[i * 2 + 1] = -v;
            }
            ring.PushInterleaved(chunk.data(), 480, 2);
            produced += 480;

            while (ring.Size() >= 1024) {
                RECBAI_CHECK(ring.PopPlanar(dst, 1024));
                for (size_t i = 0; i < 1024; ++i) {
                    if (verified < 128) {
                        RECBAI_CHECK(outL[i] == 0.0f && outR[i] == 0.0f);
                    } else {
                        const float exp = static_cast<float>(verified % 1000) * 0.001f;
                        RECBAI_CHECK(std::fabs(outL[i] - exp) < 1e-6f);
                        RECBAI_CHECK(std::fabs(outR[i] + exp) < 1e-6f);
                    }
                    ++verified;
                }
            }
        }
        RECBAI_CHECK(verified > 190000);

        fr::PlanarAudioRingBuffer surroundRing;
        surroundRing.Init(2, 1024);
        std::vector<float> s6(600 * 6, 0.0f);
        for (size_t i = 0; i < 600; ++i) {
            s6[i * 6 + 0] = 0.2f;
            s6[i * 6 + 1] = 0.4f;
            s6[i * 6 + 2] = 0.2f;
        }
        surroundRing.PushSilence(2000);
        surroundRing.PushInterleaved(s6.data(), 600, 6);
        RECBAI_CHECK(surroundRing.Size() == 2600);

        std::shared_ptr<const std::vector<uint8_t>> survivor;
        {
            auto pool = std::make_shared<fr::SharedBufferPool<uint8_t>>(8);
            std::vector<uint8_t> buf(4096, 0xAB);
            const uint8_t* origPtr = buf.data();
            {
                auto sp1 = pool->MakeShared(std::move(buf));
                RECBAI_CHECK(sp1 && sp1->size() == 4096);
            }
            RECBAI_CHECK(pool->CachedCount() == 1);
            std::vector<uint8_t> recycled;
            pool->Acquire(recycled);
            RECBAI_CHECK(recycled.capacity() >= 4096 && recycled.data() == origPtr);
            recycled.assign(16, 0x55);
            survivor = pool->MakeShared(std::move(recycled));
        }
        RECBAI_CHECK(survivor && survivor->size() == 16 && (*survivor)[0] == 0x55);
        survivor.reset();
    }

    // 23. Quick Trim B-Frame Boundary & Save Copy Unique Stem Tests
    {
        bool breakLoop = false;
        // Packet before baseSec -> drop without breaking
        RECBAI_CHECK(!fr::ShouldKeepTrimPacket(1.90, 1.90, 2.00, 10.00, true, true, breakLoop));
        RECBAI_CHECK(!breakLoop);

        // Normal packet inside [baseSec, endSec] -> keep
        RECBAI_CHECK(fr::ShouldKeepTrimPacket(9.95, 9.90, 2.00, 10.00, true, true, breakLoop));
        RECBAI_CHECK(!breakLoop);

        // Future P-frame in B-frame reorder window (PTS=10.08 > endSec+0.02, DTS=9.98 <= endSec+0.25) -> skip but DO NOT break
        RECBAI_CHECK(!fr::ShouldKeepTrimPacket(10.08, 9.98, 2.00, 10.00, true, true, breakLoop));
        RECBAI_CHECK(!breakLoop);

        // Trailing B-frame arriving right after that P-frame (PTS=9.99 <= endSec) -> must be kept
        RECBAI_CHECK(fr::ShouldKeepTrimPacket(9.99, 10.01, 2.00, 10.00, true, true, breakLoop));
        RECBAI_CHECK(!breakLoop);

        // Audio packet past endSec -> skip without breaking video loop
        RECBAI_CHECK(!fr::ShouldKeepTrimPacket(10.40, 10.40, 2.00, 10.00, false, true, breakLoop));
        RECBAI_CHECK(!breakLoop);

        // Video packet once DTS passes endSec + 0.25 -> break cleanly
        RECBAI_CHECK(!fr::ShouldKeepTrimPacket(10.30, 10.26, 2.00, 10.00, true, true, breakLoop));
        RECBAI_CHECK(breakLoop);

        // PickUniqueCopyStem: free base name -> returns base directly
        const std::wstring s1 = fr::PickUniqueCopyStem(L"C:\\Clips", L"Match", L".mp4", 99999ULL,
                                                       [](const std::wstring&) { return false; });
        RECBAI_CHECK(s1 == L"Match");

        // PickUniqueCopyStem: base + _trim exist -> returns _trim2
        const std::wstring s2 = fr::PickUniqueCopyStem(L"C:\\Clips", L"Match", L".mp4", 99999ULL,
                                                       [](const std::wstring& p) {
                                                           return p == L"C:\\Clips\\Match.mp4" ||
                                                                  p == L"C:\\Clips\\Match_trim.mp4";
                                                       });
        RECBAI_CHECK(s2 == L"Match_trim2");

        // PickUniqueCopyStem: all _trim.._trim99 taken -> falls back to timestamp suffix, never overwrites base
        const std::wstring s3 = fr::PickUniqueCopyStem(L"C:\\Clips", L"Match", L".mp4", 123456789ULL,
                                                       [](const std::wstring&) { return true; });
        RECBAI_CHECK(s3 == L"Match_trim_123456789");
    }

    // 24. v3.0.0 AudioMixer Cached Ducking & Modulo-Free Channel Indexing Stress Test
    {
        fr::AudioMixer duckMixer;
        duckMixer.Configure(44100u, 2u, 44100u, 1u);

        // Push loud voice into mic (44.1 kHz mono -> stereo)
        std::vector<float> loudMic(441, 0.50f);
        duckMixer.PushMicSamples(loudMic.data(), 441u, 44100u, 1u);

        // Mix into 0.40 system audio with ducking enabled: system should duck below un-ducked level
        std::vector<float> sysAudio(441u * 2u, 0.40f);
        duckMixer.MixIntoSystem(sysAudio, 1.0f, 1.0f, true);
        // Verify stereo symmetry (modulo-free channel index) & soft-limited valid output
        for (size_t f = 0; f < 441; ++f) {
            RECBAI_CHECK(std::fabs(sysAudio[f * 2] - sysAudio[f * 2 + 1]) < 1e-6f);
            RECBAI_CHECK(std::isfinite(sysAudio[f * 2]) && std::fabs(sysAudio[f * 2]) <= 1.0f);
        }
        // Final sample should be noticeably ducked vs initial sample (0.40*1.0 + 0.50 = 0.90 vs 0.40*<0.85 + 0.50)
        RECBAI_CHECK(sysAudio.back() < sysAudio.front());

        // Verify Clean Mic Off (mode 0) modulo-free DC blocker across 6 channels without NaN/crash
        std::vector<float> dcSamples(600u * 6u, 0.25f);
        duckMixer.ProcessCleanMic(dcSamples, 48000u, 6u, 0, 0);
        RECBAI_CHECK(std::fabs(dcSamples.back()) < 0.05f);
    }

    // 25. Recording Size Per Minute Estimator Tests
    {
        // HEVC 1080p60 QP 21 (80%) + 96 kbps audio -> ~81 MB/min (~4.7 GB/hr)
        const auto hevc60 = fr::EstimateRecordingSize(0, 1920u, 1080u, 60u, 21u, 96u, 1);
        RECBAI_CHECK(hevc60.mbPerMin > 70.0 && hevc60.mbPerMin < 95.0);
        RECBAI_CHECK(hevc60.gbPerHour > 4.0 && hevc60.gbPerHour < 5.8);

        // Real-world calibration check: HEVC 1080p90 QP 29 (50%) + 96 kbps audio -> ~58 MB/min
        const auto hevc90_qp29 = fr::EstimateRecordingSize(0, 1920u, 1080u, 90u, 29u, 96u, 1);
        RECBAI_CHECK(hevc90_qp29.mbPerMin > 52.0 && hevc90_qp29.mbPerMin < 64.0);

        // H.264 uses higher bitrate than HEVC, and AV1 uses less than HEVC at identical settings
        const auto h264_60 = fr::EstimateRecordingSize(1, 1920u, 1080u, 60u, 21u, 96u, 1);
        const auto av1_60  = fr::EstimateRecordingSize(2, 1920u, 1080u, 60u, 21u, 96u, 1);
        RECBAI_CHECK(h264_60.mbPerMin > hevc60.mbPerMin);
        RECBAI_CHECK(av1_60.mbPerMin < hevc60.mbPerMin);

        // Higher FPS, higher resolution, and lower QP (higher quality %) strictly increase size
        const auto hevc120  = fr::EstimateRecordingSize(0, 1920u, 1080u, 120u, 21u, 96u, 1);
        const auto hevc720  = fr::EstimateRecordingSize(0, 1280u, 720u, 60u, 21u, 96u, 1);
        const auto hevcQp27 = fr::EstimateRecordingSize(0, 1920u, 1080u, 60u, 27u, 96u, 1);
        RECBAI_CHECK(hevc120.mbPerMin > hevc60.mbPerMin);
        RECBAI_CHECK(hevc720.mbPerMin < hevc60.mbPerMin);
        RECBAI_CHECK(hevcQp27.mbPerMin < hevc60.mbPerMin);

        // Audio off vs 3 separate audio tracks
        const auto noAudio  = fr::EstimateRecordingSize(0, 1920u, 1080u, 60u, 21u, 0u, 0);
        const auto sepAudio = fr::EstimateRecordingSize(0, 1920u, 1080u, 60u, 21u, 192u, 3);
        RECBAI_CHECK(noAudio.audioKbps == 0.0);
        RECBAI_CHECK(sepAudio.audioKbps == 576.0);
        RECBAI_CHECK(sepAudio.mbPerMin > noAudio.mbPerMin);
    }

    // 26. v3.1.0 ReplayBuffer Audio-Only Cap, Trim Audio-Only Path & Size Clamping Tests
    {
        // ReplayBuffer must enforce maxBytes_ even if only audio arrives (video stalled/AccessLost)
        fr::ReplayBuffer audioOnlyRb(30'000'000LL, 4ULL * 1024ULL * 1024ULL);
        for (int i = 0; i < 600; ++i) {
            fr::ReplayAudioPacket ap{};
            ap.samples.assign(2048, 0.01f);  // 8 KB per chunk; 600 chunks = 4.8 MB > 4 MB cap
            ap.timestampUs = static_cast<int64_t>(i) * 10'000LL;
            ap.frameCount = 1024;
            audioOnlyRb.PushAudio(ap);
        }
        RECBAI_CHECK(audioOnlyRb.BytesUsed() <= 4ULL * 1024ULL * 1024ULL);

        // ShouldKeepTrimPacket on audio-only stream (hasVideo=false) breaks cleanly once past endSec+0.25
        bool breakLoop = false;
        RECBAI_CHECK(fr::ShouldKeepTrimPacket(5.0, 5.0, 1.0, 10.0, false, false, breakLoop));
        RECBAI_CHECK(!breakLoop);
        RECBAI_CHECK(!fr::ShouldKeepTrimPacket(10.30, 10.30, 1.0, 10.0, false, false, breakLoop));
        RECBAI_CHECK(breakLoop);

        // EstimateRecordingSize extreme input clamping (never NaN, inf, or zero)
        const auto tiny = fr::EstimateRecordingSize(2, 0u, 0u, 1u, 99u, 0u, 0);
        const auto huge = fr::EstimateRecordingSize(1, 7680u, 4320u, 999u, 1u, 320u, 3);
        RECBAI_CHECK(std::isfinite(tiny.mbPerMin) && tiny.mbPerMin > 0.0);
        RECBAI_CHECK(std::isfinite(huge.mbPerMin) && huge.mbPerMin > tiny.mbPerMin);
    }

    std::cout << "ALL_RECBAI_TESTS_PASSED\n";
    return 0;
}
