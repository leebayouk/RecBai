#include "app/recorder_engine.h"

#include "audio/audio_mixer.h"
#include "audio/wasapi_capture.h"
#include "capture/dxgi_capture.h"
#include "capture/game_watcher.h"
#include "capture/wgc_capture.h"
#include "encode/encoder_factory.h"
#include "gpu/color_convert.h"
#include "mux/async_writer.h"
#include "mux/nal_utils.h"
#include "util/clock.h"
#include "util/logger.h"

#include <winrt/base.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

namespace fr {
namespace {

uint32_t ResolveTargetAudioPid(const RecorderConfig& config) noexcept {
    if (!config.gameAudioOnly) return 0;

    HWND targetHwnd = nullptr;
    if (config.mode == CaptureMode::Window && config.targetWindow && IsWindow(config.targetWindow)) {
        targetHwnd = config.targetWindow;
    } else {
        targetHwnd = GetForegroundWindow();
    }
    if (!targetHwnd || targetHwnd == GetDesktopWindow() || targetHwnd == GetShellWindow()) {
        return 0;
    }
    DWORD pid = 0;
    GetWindowThreadProcessId(targetHwnd, &pid);
    if (pid == 0 || pid == GetCurrentProcessId()) {
        return 0;
    }
    return static_cast<uint32_t>(pid);
}

}  // namespace

RecorderEngine::~RecorderEngine() {
    Stop();
}

bool RecorderEngine::ProbeGpu(uint32_t adapterIndex, AdapterInfo& outInfo) {
    D3DContext probe;
    if (!probe.Initialize(adapterIndex)) {
        return false;
    }
    outInfo = probe.Info();
    return true;
}

void RecorderEngine::SetStatus(const std::wstring& text) {
    std::lock_guard<std::mutex> lock(statusMutex_);
    statusText_ = text;
}

bool RecorderEngine::Start(const RecorderConfig& config) {
    if (running_.load(std::memory_order_acquire)) {
        return false;
    }
    if (worker_.joinable()) {
        worker_.join();
    }

    systemGain_.store(std::clamp(config.systemVolume, 0.0f, 1.5f), std::memory_order_relaxed);
    micGain_.store(std::clamp(config.micVolume, 0.0f, 1.5f), std::memory_order_relaxed);

    {
        std::lock_guard<std::mutex> lock(replayMutex_);
        replayVideo_.clear();
        replayAudio_.clear();
        replayBytes_ = 0;
        replayWindowSec_ = config.replayBufferSeconds;
        replayHasAudio_ = false;
    }

    framesProcessed_.store(0, std::memory_order_relaxed);
    bytesWritten_.store(0, std::memory_order_relaxed);
    videoDrops_.store(0, std::memory_order_relaxed);
    audioDrops_.store(0, std::memory_order_relaxed);
    totalPausedUs_.store(0, std::memory_order_relaxed);
    pauseStartUs_.store(0, std::memory_order_relaxed);
    paused_.store(false, std::memory_order_release);
    replayMode_.store(config.replayBufferSeconds > 0, std::memory_order_release);
    startTimeUs_.store(NowMicroseconds(), std::memory_order_relaxed);
    stopRequested_.store(false, std::memory_order_release);
    running_.store(true, std::memory_order_release);
    SetStatus(config.replayBufferSeconds > 0 ? L"Starting Replay Buffer..." : L"Starting...");

    worker_ = std::thread(&RecorderEngine::WorkerMain, this, config);
    return true;
}

void RecorderEngine::Stop() {
    stopRequested_.store(true, std::memory_order_release);
    if (worker_.joinable()) {
        worker_.join();
    }
    paused_.store(false, std::memory_order_release);
    replayMode_.store(false, std::memory_order_release);
    sysPeak_.store(0.0f, std::memory_order_relaxed);
    micPeak_.store(0.0f, std::memory_order_relaxed);
    running_.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(replayMutex_);
        replayVideo_.clear();
        replayAudio_.clear();
        replayBytes_ = 0;
    }
}

bool RecorderEngine::TogglePause() {
    if (!running_.load(std::memory_order_acquire) || replayMode_.load(std::memory_order_acquire)) {
        return false;
    }
    const bool currentlyPaused = paused_.load(std::memory_order_acquire);
    if (!currentlyPaused) {
        pauseStartUs_.store(NowMicroseconds(), std::memory_order_relaxed);
        paused_.store(true, std::memory_order_release);
        SetStatus(L"Paused");
        return true;
    } else {
        const int64_t pauseStart = pauseStartUs_.load(std::memory_order_relaxed);
        if (pauseStart > 0) {
            const int64_t delta = std::max<int64_t>(0, NowMicroseconds() - pauseStart);
            totalPausedUs_.fetch_add(delta, std::memory_order_relaxed);
        }
        paused_.store(false, std::memory_order_release);
        SetStatus(L"Recording");
        return false;
    }
}

void RecorderEngine::PushReplayVideo(const EncodedPacket& pkt, uint32_t windowSec) {
    if (pkt.data.empty() || windowSec == 0) return;
    std::lock_guard<std::mutex> lock(replayMutex_);
    replayVideo_.push_back(pkt);
    replayBytes_ += pkt.data.size();

    // Keep windowSec + 3s so there is always a closed-GOP keyframe at or before the clip start.
    const int64_t keepUs = static_cast<int64_t>(windowSec + 3u) * 1'000'000LL;
    const int64_t cutoffPts = pkt.ptsUs - keepUs;
    while (replayVideo_.size() > 2 && replayVideo_.front().ptsUs < cutoffPts) {
        replayBytes_ -= replayVideo_.front().data.size();
        replayVideo_.pop_front();
    }
}

void RecorderEngine::PushReplayAudio(const AudioChunk& chunk, uint32_t windowSec) {
    if (chunk.frameCount == 0 || windowSec == 0) return;
    std::lock_guard<std::mutex> lock(replayMutex_);
    replayAudio_.push_back(chunk);

    const int64_t keepUs = static_cast<int64_t>(windowSec + 4u) * 1'000'000LL;
    const int64_t cutoffPts = chunk.timestampUs - keepUs;
    while (replayAudio_.size() > 4 && replayAudio_.front().timestampUs < cutoffPts) {
        replayAudio_.pop_front();
    }
}

bool RecorderEngine::SaveReplayClip(const std::string& clipPath, uint64_t& outBytes) {
    outBytes = 0;
    if (!running_.load(std::memory_order_acquire) || !replayMode_.load(std::memory_order_acquire)) {
        return false;
    }

    std::vector<EncodedPacket> videoSnap;
    std::vector<AudioChunk> audioSnap;
    WriterConfig wCfg{};
    uint32_t windowSec = 0;

    {
        std::lock_guard<std::mutex> lock(replayMutex_);
        if (replayVideo_.empty()) {
            return false;
        }
        windowSec = replayWindowSec_;
        const int64_t latestPts = replayVideo_.back().ptsUs;
        const int64_t targetStartPts = latestPts - static_cast<int64_t>(windowSec) * 1'000'000LL;

        // Find the best IDR keyframe at or just before targetStartPts; otherwise first available keyframe.
        size_t startIdx = replayVideo_.size();
        for (size_t i = 0; i < replayVideo_.size(); ++i) {
            const auto& p = replayVideo_[i];
            const bool isKey = p.keyframe || ContainsIdrNal(p.data, replayEncCfg_.codec);
            if (!isKey) continue;
            if (p.ptsUs <= targetStartPts) {
                startIdx = i;
            } else {
                if (startIdx == replayVideo_.size()) startIdx = i;
                break;
            }
        }
        if (startIdx >= replayVideo_.size()) {
            return false;
        }

        const int64_t clipStartPts = replayVideo_[startIdx].ptsUs;
        videoSnap.reserve(replayVideo_.size() - startIdx);
        for (size_t i = startIdx; i < replayVideo_.size(); ++i) {
            videoSnap.push_back(replayVideo_[i]);
        }

        for (const auto& a : replayAudio_) {
            if (a.timestampUs + 50'000LL >= clipStartPts) {
                audioSnap.push_back(a);
            }
        }

        wCfg.outputPath = clipPath;
        wCfg.video = replayEncCfg_;
        wCfg.audio = replayAudioFmt_;
        wCfg.audioBitrateKbps = replayAudioBitrateKbps_;
        wCfg.enableAudio = replayHasAudio_;
        wCfg.splitAudioTracks = false;
    }

    AsyncWriter clipWriter;
    if (!clipWriter.Start(wCfg)) {
        LogLine("ERROR", "ReplayBuffer: Failed to open clip file %s", clipPath.c_str());
        return false;
    }

    size_t vIdx = 0;
    size_t aIdx = 0;
    while (vIdx < videoSnap.size() || aIdx < audioSnap.size()) {
        const bool pushVid = (vIdx < videoSnap.size()) &&
                             (aIdx >= audioSnap.size() || videoSnap[vIdx].ptsUs <= audioSnap[aIdx].timestampUs);
        if (pushVid) {
            while (!clipWriter.PushVideo(std::move(videoSnap[vIdx]))) {
                Sleep(1);
            }
            ++vIdx;
        } else {
            while (!clipWriter.PushAudio(std::move(audioSnap[aIdx]))) {
                Sleep(1);
            }
            ++aIdx;
        }
    }

    clipWriter.Stop();
    outBytes = clipWriter.BytesWritten();
    LogLine("INFO", "ReplayBuffer: Saved %us clip -> %s (%llu bytes, %llu video pkts).",
            windowSec, clipPath.c_str(),
            static_cast<unsigned long long>(outBytes),
            static_cast<unsigned long long>(clipWriter.VideoPacketsWritten()));
    return outBytes > 0;
}

RecorderStats RecorderEngine::GetStats() const {
    RecorderStats stats{};
    stats.recording = running_.load(std::memory_order_acquire);
    stats.paused = paused_.load(std::memory_order_acquire);
    stats.replayMode = replayMode_.load(std::memory_order_acquire);
    stats.framesProcessed = framesProcessed_.load(std::memory_order_relaxed);
    stats.bytesWritten = bytesWritten_.load(std::memory_order_relaxed);
    stats.videoDrops = videoDrops_.load(std::memory_order_relaxed);
    stats.audioDrops = audioDrops_.load(std::memory_order_relaxed);
    stats.sysAudioLevel = stats.recording ? sysPeak_.load(std::memory_order_relaxed) : 0.0f;
    stats.micAudioLevel = stats.recording ? micPeak_.load(std::memory_order_relaxed) : 0.0f;

    const int64_t startUs = startTimeUs_.load(std::memory_order_relaxed);
    if (stats.recording && startUs > 0) {
        const int64_t nowUs = stats.paused ? pauseStartUs_.load(std::memory_order_relaxed) : NowMicroseconds();
        const int64_t activeUs = std::max<int64_t>(0, nowUs - startUs - totalPausedUs_.load(std::memory_order_relaxed));
        stats.elapsedSec = static_cast<double>(activeUs) / 1'000'000.0;
        if (stats.elapsedSec > 0.05) {
            stats.avgFps = static_cast<double>(stats.framesProcessed) / stats.elapsedSec;
        }
    }

    std::lock_guard<std::mutex> lock(statusMutex_);
    stats.statusText = statusText_;
    return stats;
}

void RecorderEngine::WorkerMain(RecorderConfig config) {
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    const bool isReplay = (config.replayBufferSeconds > 0);
    LogLine("INFO", "=== Session Start (mode=%d, replay=%us, out=%s) ===",
            static_cast<int>(config.mode), config.replayBufferSeconds,
            isReplay ? "<RAM Replay Buffer>" : config.outputPath.c_str());

    auto finishWithError = [&](const std::wstring& msg) {
        SetStatus(msg);
        replayMode_.store(false, std::memory_order_release);
        running_.store(false, std::memory_order_release);
        winrt::uninit_apartment();
    };

    uint32_t activeAdapter = config.adapterIndex;
    if (config.mode == CaptureMode::Window && config.encodeAdapterIndex >= 0) {
        // WGC window capture works on any GPU adapter, so run directly on the user's selected GPU (zero-copy).
        activeAdapter = static_cast<uint32_t>(config.encodeAdapterIndex);
    } else if (config.mode == CaptureMode::Fullscreen || config.mode == CaptureMode::Game) {
        if (config.displayAdapterIndex >= 0) {
            activeAdapter = static_cast<uint32_t>(config.displayAdapterIndex);
        } else {
            const int displayAdapter = D3DContext::FindDisplayAdapterIndex(config.monitorIndex);
            if (displayAdapter >= 0 && static_cast<uint32_t>(displayAdapter) != activeAdapter) {
                LogLine("INFO", "Optimus/Hybrid GPU detected: using display-owning adapter %d for DXGI capture.",
                        displayAdapter);
                activeAdapter = static_cast<uint32_t>(displayAdapter);
            }
        }
    }

    D3DContext gpu;
    if (!gpu.Initialize(activeAdapter)) {
        if (activeAdapter == config.adapterIndex || !gpu.Initialize(config.adapterIndex)) {
            finishWithError(L"Error: Failed to initialize Direct3D 11.");
            return;
        }
        LogLine("WARN", "Fallback to primary adapter %u after adapter %u failed D3D11 init.",
                config.adapterIndex, activeAdapter);
    }

    std::unique_ptr<ICaptureSource> capture;
    if (config.mode == CaptureMode::Fullscreen) {
        auto dxgi = std::make_unique<DxgiCapture>();
        if (!dxgi->Initialize(gpu, config.monitorIndex, config.captureCursor)) {
            finishWithError(L"Error: DXGI Desktop Duplication failed.");
            return;
        }
        capture = std::move(dxgi);
    } else if (config.mode == CaptureMode::Window) {
        if (!config.targetWindow || !IsWindow(config.targetWindow)) {
            finishWithError(L"Error: Selected window is invalid or closed.");
            return;
        }
        auto wgc = std::make_unique<WgcCapture>();
        if (!wgc->InitializeForWindow(gpu, config.targetWindow, config.captureCursor)) {
            finishWithError(L"Error: Windows.Graphics.Capture failed.");
            return;
        }
        capture = std::move(wgc);
    } else {
        auto game = std::make_unique<GameCaptureSource>();
        if (!game->Initialize(gpu, config.monitorIndex, config.captureCursor)) {
            finishWithError(L"Error: Game Capture initialization failed.");
            return;
        }
        capture = std::move(game);
    }

    // Scale proportionally inside target bounds without upscaling or distorting non-16:9 windows/ultrawides.
    const uint32_t srcW = std::max(2u, capture->Width());
    const uint32_t srcH = std::max(2u, capture->Height());
    uint32_t rawOutW = srcW;
    uint32_t rawOutH = srcH;
    if (config.outWidth > 0 && config.outHeight > 0 &&
        (srcW > config.outWidth || srcH > config.outHeight)) {
        const double scaleW = static_cast<double>(config.outWidth) / static_cast<double>(srcW);
        const double scaleH = static_cast<double>(config.outHeight) / static_cast<double>(srcH);
        const double scale = std::min(1.0, std::min(scaleW, scaleH));
        rawOutW = static_cast<uint32_t>(std::lround(static_cast<double>(srcW) * scale));
        rawOutH = static_cast<uint32_t>(std::lround(static_cast<double>(srcH) * scale));
    }
    const uint32_t outW = std::max(2u, rawOutW & ~1u);
    const uint32_t outH = std::max(2u, rawOutH & ~1u);

    EncodeConfig encCfg{};
    encCfg.width = outW;
    encCfg.height = outH;
    encCfg.fpsNum = std::max(1u, config.fps);
    encCfg.fpsDen = 1;
    // 2s GOP in Replay Buffer mode for crisp clip boundaries; 5s closed-GOP for normal recording.
    encCfg.gopSeconds = isReplay ? 2u : 5u;
    encCfg.rateControl = config.rateControl;
    encCfg.qp = std::clamp(config.qp, 16u, 38u);
    const double pixelScale = (static_cast<double>(encCfg.width) * static_cast<double>(encCfg.height)) / (1920.0 * 1080.0);
    const double fpsScale = static_cast<double>(encCfg.fpsNum) / 60.0;
    const double qualScale = std::pow(2.0, (21.0 - static_cast<double>(encCfg.qp)) / 6.0);
    const double codecBaseKbps = (config.codec == VideoCodec::HEVC || config.codec == VideoCodec::AV1) ? 7500.0 : 11000.0;
    const uint32_t smartCapKbps = static_cast<uint32_t>(
        std::clamp(codecBaseKbps * std::max(0.25, pixelScale) * std::max(0.55, fpsScale) * qualScale, 800.0, 60000.0));
    encCfg.bitrateKbps = (config.rateControl == RateControlMode::QVBR) ? smartCapKbps : std::max(500u, config.bitrateKbps);
    encCfg.codec = config.codec;
    encCfg.lowLatency = false;
    encCfg.tenBit = false;

    auto encoder = CreateHardwareEncoder(gpu, encCfg, config.encodeAdapterIndex);
    if (!encoder) {
        finishWithError(L"Error: No hardware encoder available for selected codec.");
        return;
    }

    ColorConverter converter;
    if (!converter.Initialize(gpu, outW, outH, false)) {
        finishWithError(L"Error: Hardware BGRA->NV12 converter failed.");
        return;
    }
    LogLine("INFO", "Using encoder: %s (%ux%u @ %u fps, gop=%us)",
            encoder->Name(), encCfg.width, encCfg.height, encCfg.fpsNum, encCfg.gopSeconds);

    const int64_t sessionStartUs = NowMicroseconds();
    startTimeUs_.store(sessionStartUs, std::memory_order_relaxed);

    // Declare mixer & writer before audio capture threads so destruction order is strictly reverse-safe.
    AudioMixer mixer;
    mixer.ResetCleanMic();
    AsyncWriter writer;
    WasapiCapture sysAudio;
    WasapiCapture micAudio;
    AudioFormat activeAudioFmt{};
    AudioFormat micAudioFmt{};
    bool sysRunning = false;
    std::atomic<bool> micRunning{false};

    const uint32_t targetPid = ResolveTargetAudioPid(config);

    if (config.enableSystemAudio) {
        sysRunning = sysAudio.Start(true, [&](AudioChunk&& chunk) {
            chunk.timestampUs = std::max<int64_t>(
                0, chunk.timestampUs - sessionStartUs - totalPausedUs_.load(std::memory_order_relaxed));
            const float sg = systemGain_.load(std::memory_order_relaxed);
            sysPeak_.store(AudioMixer::ComputePeak(chunk.samples.data(), chunk.samples.size(), sg), std::memory_order_relaxed);
            const bool micActive = micRunning.load(std::memory_order_acquire);
            mixer.MixIntoSystem(chunk.samples, sg, micActive ? micGain_.load(std::memory_order_relaxed) : 0.0f);
            if (isReplay) {
                PushReplayAudio(chunk, config.replayBufferSeconds);
            } else if (!writer.PushAudio(std::move(chunk))) {
                audioDrops_.fetch_add(1, std::memory_order_relaxed);
            }
        }, config.sysAudioDeviceId, targetPid);
        if (sysRunning) {
            activeAudioFmt = sysAudio.Format();
            mixer.Configure(activeAudioFmt.sampleRate, activeAudioFmt.channels, 48000u, 1);
            LogLine("INFO", "WASAPI %s started (%u Hz, %u ch, pid=%u).",
                    sysAudio.UsingProcessLoopback() ? "Process Loopback (Game-Only)" : "System Audio",
                    activeAudioFmt.sampleRate, activeAudioFmt.channels,
                    sysAudio.UsingProcessLoopback() ? targetPid : 0u);
        } else {
            LogLine("WARN", "WASAPI System Audio failed to start.");
        }
    }

    if (config.enableMic) {
        const bool micOk = micAudio.Start(false, [&](AudioChunk&& chunk) {
            const AudioFormat mf = micAudio.Format();
            if (config.cleanMic && mf.sampleRate > 0) {
                mixer.ProcessCleanMic(chunk.samples, mf.sampleRate, mf.channels);
            }
            const float mg = micGain_.load(std::memory_order_relaxed);
            micPeak_.store(AudioMixer::ComputePeak(chunk.samples.data(), chunk.samples.size(), mg), std::memory_order_relaxed);
            if (sysRunning) {
                mixer.PushMicSamples(chunk.samples.data(), chunk.frameCount);
            } else {
                chunk.timestampUs = std::max<int64_t>(
                    0, chunk.timestampUs - sessionStartUs - totalPausedUs_.load(std::memory_order_relaxed));
                AudioMixer::ApplyGainInPlace(chunk.samples, mg);
                if (isReplay) {
                    PushReplayAudio(chunk, config.replayBufferSeconds);
                } else if (!writer.PushAudio(std::move(chunk))) {
                    audioDrops_.fetch_add(1, std::memory_order_relaxed);
                }
            }
        }, config.micAudioDeviceId, 0);
        if (micOk) {
            micAudioFmt = micAudio.Format();
            if (sysRunning) {
                mixer.Configure(activeAudioFmt.sampleRate, activeAudioFmt.channels,
                                micAudioFmt.sampleRate, micAudioFmt.channels);
            } else {
                activeAudioFmt = micAudioFmt;
            }
            micRunning.store(true, std::memory_order_release);
            LogLine("INFO", "WASAPI Microphone started (%u Hz, %u ch, cleanMic=%d).",
                    micAudioFmt.sampleRate, micAudioFmt.channels, config.cleanMic ? 1 : 0);
        } else {
            LogLine("WARN", "WASAPI Microphone failed to start.");
        }
    }

    const bool micStarted = micRunning.load(std::memory_order_acquire);
    const bool anyAudio = sysRunning || micStarted;

    if (isReplay) {
        std::lock_guard<std::mutex> lock(replayMutex_);
        replayEncCfg_ = encCfg;
        replayAudioFmt_ = activeAudioFmt;
        replayAudioBitrateKbps_ = config.audioBitrateKbps;
        replayHasAudio_ = anyAudio;
        replayWindowSec_ = config.replayBufferSeconds;
    } else {
        WriterConfig wCfg{};
        wCfg.outputPath = config.outputPath;
        wCfg.video = encCfg;
        wCfg.audio = activeAudioFmt;
        wCfg.micAudio = micAudioFmt;
        wCfg.audioBitrateKbps = config.audioBitrateKbps;
        wCfg.enableAudio = anyAudio;
        wCfg.splitAudioTracks = false;
        if (!writer.Start(wCfg)) {
            sysAudio.Stop();
            micAudio.Stop();
            finishWithError(L"Error: Failed to open output file.");
            return;
        }
    }

    MmcssGuard mmcss(L"Capture");
    TimerResolutionGuard timerRes(1);
    SetStatus(isReplay ? L"Replay Buffer Active" : L"Recording");

    const int64_t minFrameIntervalUs = 1'000'000LL / static_cast<int64_t>(std::max(1u, config.fps));
    const int64_t jitterToleranceUs = minFrameIntervalUs / 4;
    int64_t nextFrameDueUs = 0;
    uint64_t totalEncodedPackets = 0;
    bool autoStopped = false;

    const uint64_t effectiveMaxBytes = (!isReplay && config.autoStopBytes > 0)
                                           ? (config.autoStopBytes * 96ULL) / 100ULL
                                           : 0ULL;

    std::vector<EncodedPacket> batchPackets;
    batchPackets.reserve(8);

    while (!stopRequested_.load(std::memory_order_acquire)) {
        const bool isPaused = !isReplay && paused_.load(std::memory_order_acquire);
        sysAudio.SetPaused(isPaused);
        micAudio.SetPaused(isPaused);
        if (isPaused) {
            Sleep(15);
            continue;
        }

        if (!isReplay && config.autoStopSeconds > 0) {
            const int64_t activeUs = std::max<int64_t>(
                0, NowMicroseconds() - sessionStartUs - totalPausedUs_.load(std::memory_order_relaxed));
            if (activeUs >= static_cast<int64_t>(config.autoStopSeconds) * 1'000'000LL) {
                autoStopped = true;
                SetStatus(L"Auto-stopped (time limit reached)");
                break;
            }
        }
        if (effectiveMaxBytes > 0 && writer.BytesWritten() >= effectiveMaxBytes) {
            autoStopped = true;
            SetStatus(L"Auto-stopped (size limit reached)");
            break;
        }

        CapturedFrame frame{};
        const uint32_t acquireTimeoutMs = (config.fps >= 120u) ? 4u : 8u;
        const CaptureResult res = capture->AcquireFrame(acquireTimeoutMs, frame);

        if (res == CaptureResult::Timeout) {
            continue;
        }
        if (res == CaptureResult::AccessLost) {
            if (!capture->Recreate()) {
                Sleep(50);
            }
            continue;
        }
        if (res == CaptureResult::Closed) {
            SetStatus(L"Stopped (target window closed)");
            break;
        }
        if (res != CaptureResult::Frame) {
            SetStatus(L"Stopped (capture error)");
            break;
        }

        if (nextFrameDueUs > 0 && frame.timestampUs < (nextFrameDueUs - jitterToleranceUs)) {
            capture->ReleaseFrame();
            continue;
        }
        if (nextFrameDueUs == 0 || (frame.timestampUs - nextFrameDueUs) > (minFrameIntervalUs * 2)) {
            nextFrameDueUs = frame.timestampUs + minFrameIntervalUs;
        } else {
            nextFrameDueUs += minFrameIntervalUs;
        }

        const int64_t relPtsUs = std::max<int64_t>(
            0, frame.timestampUs - sessionStartUs - totalPausedUs_.load(std::memory_order_relaxed));

        ID3D11Texture2D* nv12Texture = converter.Convert(frame.texture, frame.width, frame.height);
        if (nv12Texture) {
            batchPackets.clear();
            if (encoder->EncodeFrame(nv12Texture, relPtsUs, batchPackets)) {
                for (auto& pkt : batchPackets) {
                    if (totalEncodedPackets == 0) {
                        LogLine("INFO", "First encoded video packet (%zu bytes, key=%d).",
                                pkt.data.size(), pkt.keyframe ? 1 : 0);
                    }
                    ++totalEncodedPackets;
                    if (isReplay) {
                        PushReplayVideo(pkt, config.replayBufferSeconds);
                    } else {
                        writer.PushVideo(std::move(pkt));
                    }
                }
            }
            framesProcessed_.fetch_add(1, std::memory_order_relaxed);
            if (isReplay) {
                std::lock_guard<std::mutex> lock(replayMutex_);
                bytesWritten_.store(replayBytes_, std::memory_order_relaxed);
            } else {
                bytesWritten_.store(writer.BytesWritten(), std::memory_order_relaxed);
                videoDrops_.store(writer.VideoPacketsDropped(), std::memory_order_relaxed);
            }
        }

        capture->ReleaseFrame();
    }

    batchPackets.clear();
    encoder->Flush(batchPackets);
    for (auto& pkt : batchPackets) {
        ++totalEncodedPackets;
        if (!isReplay) {
            writer.PushVideo(std::move(pkt));
        }
    }

    sysAudio.Stop();
    micAudio.Stop();
    if (!isReplay) {
        writer.Stop();
        bytesWritten_.store(writer.BytesWritten(), std::memory_order_relaxed);
        videoDrops_.store(writer.VideoPacketsDropped(), std::memory_order_relaxed);
    }

    LogLine("INFO", "=== Session End: frames=%llu, encoded=%llu, written=%llu, bytes=%llu ===",
            static_cast<unsigned long long>(framesProcessed_.load()),
            static_cast<unsigned long long>(totalEncodedPackets),
            static_cast<unsigned long long>(isReplay ? 0ULL : writer.VideoPacketsWritten()),
            static_cast<unsigned long long>(bytesWritten_.load()));

    if (stopRequested_.load(std::memory_order_acquire) && !autoStopped) {
        SetStatus(isReplay ? L"Replay Buffer stopped" : L"Saved cleanly");
    }

    sysPeak_.store(0.0f, std::memory_order_relaxed);
    micPeak_.store(0.0f, std::memory_order_relaxed);
    replayMode_.store(false, std::memory_order_release);
    running_.store(false, std::memory_order_release);
    winrt::uninit_apartment();
}

}  // namespace fr
