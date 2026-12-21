#include "app/recorder_engine.h"

#include "audio/audio_mixer.h"
#include "audio/wasapi_capture.h"
#include "capture/dxgi_capture.h"
#include "capture/game_watcher.h"
#include "capture/wgc_capture.h"
#include "encode/encoder_factory.h"
#include "gpu/color_convert.h"
#include "mux/async_writer.h"
#include "util/clock.h"
#include "util/logger.h"
#include "util/window_finder.h"

#include <dwmapi.h>
#include <winrt/base.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

namespace fr {
namespace {

struct MmcssGuard {
    HMODULE avrt = nullptr;
    HANDLE taskHandle = nullptr;
    using RevertFn = BOOL(WINAPI*)(HANDLE);
    RevertFn revertFn = nullptr;

    MmcssGuard() noexcept {
        avrt = LoadLibraryW(L"avrt.dll");
        if (!avrt) return;
        using SetCharsFn = HANDLE(WINAPI*)(LPCWSTR, LPDWORD);
        auto setChars = reinterpret_cast<SetCharsFn>(GetProcAddress(avrt, "AvSetMmThreadCharacteristicsW"));
        revertFn = reinterpret_cast<RevertFn>(GetProcAddress(avrt, "AvRevertMmThreadCharacteristics"));
        if (setChars) {
            DWORD taskIdx = 0;
            taskHandle = setChars(L"Pro Audio", &taskIdx);
            if (!taskHandle) {
                taskIdx = 0;
                taskHandle = setChars(L"Capture", &taskIdx);
            }
        }
    }

    ~MmcssGuard() {
        if (taskHandle && revertFn) {
            revertFn(taskHandle);
        }
        if (avrt) {
            FreeLibrary(avrt);
        }
    }
};

}  // namespace

RecorderEngine::~RecorderEngine() {
    Stop();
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
    micMuted_.store(config.startMicMuted, std::memory_order_release);
    liveBitrateMbps_.store(0.0, std::memory_order_relaxed);
    sysPeak_.store(0.0f, std::memory_order_relaxed);
    micPeak_.store(0.0f, std::memory_order_relaxed);

    framesProcessed_.store(0, std::memory_order_relaxed);
    bytesWritten_.store(0, std::memory_order_relaxed);
    videoDrops_.store(0, std::memory_order_relaxed);
    audioDrops_.store(0, std::memory_order_relaxed);
    totalPausedUs_.store(0, std::memory_order_relaxed);
    pauseStartUs_.store(0, std::memory_order_relaxed);
    paused_.store(false, std::memory_order_release);
    startTimeUs_.store(NowMicroseconds(), std::memory_order_relaxed);
    stopRequested_.store(false, std::memory_order_release);
    running_.store(true, std::memory_order_release);
    SetStatus(L"Starting...");

    worker_ = std::thread(&RecorderEngine::WorkerMain, this, config);
    return true;
}

void RecorderEngine::Stop() {
    stopRequested_.store(true, std::memory_order_release);
    if (worker_.joinable()) {
        worker_.join();
    }
    paused_.store(false, std::memory_order_release);
    sysPeak_.store(0.0f, std::memory_order_relaxed);
    micPeak_.store(0.0f, std::memory_order_relaxed);
    liveBitrateMbps_.store(0.0, std::memory_order_relaxed);
    running_.store(false, std::memory_order_release);
}

bool RecorderEngine::TogglePause() {
    if (!running_.load(std::memory_order_acquire)) {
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

RecorderStats RecorderEngine::GetStats() const {
    RecorderStats stats{};
    stats.recording = running_.load(std::memory_order_acquire);
    stats.paused = paused_.load(std::memory_order_acquire);
    stats.framesProcessed = framesProcessed_.load(std::memory_order_relaxed);
    stats.bytesWritten = bytesWritten_.load(std::memory_order_relaxed);
    stats.bitrateMbps = liveBitrateMbps_.load(std::memory_order_relaxed);
    stats.micMuted = micMuted_.load(std::memory_order_acquire);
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
    LogLine("INFO", "=== Session Start (mode=%d, out=%s) ===",
            static_cast<int>(config.mode), config.outputPath.c_str());

    auto finishWithError = [&](const std::wstring& msg) {
        SetStatus(msg);
        running_.store(false, std::memory_order_release);
        winrt::uninit_apartment();
    };
    try {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    MmcssGuard mmcssGuard;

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
    (void)gpu.SetGpuThreadPriority(1);

    std::unique_ptr<ICaptureSource> capture;
    bool windowMonitorFallback = false;
    HWND fallbackWindowHwnd = nullptr;
    RECT fallbackMonitorRect{0, 0, 0, 0};

    auto computeWindowCropOnMonitor = [](HWND hwnd,
                                         const RECT& monRect,
                                         uint32_t frameW,
                                         uint32_t frameH,
                                         uint32_t& outX,
                                         uint32_t& outY,
                                         uint32_t& outW,
                                         uint32_t& outH) -> bool {
        if (!hwnd || !IsWindow(hwnd) || !IsWindowVisible(hwnd) || IsIconic(hwnd) ||
            frameW < 2u || frameH < 2u) {
            return false;
        }
        RECT wr{};
        if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &wr, sizeof(wr)))) {
            if (!GetWindowRect(hwnd, &wr)) return false;
        }
        const LONG relL = std::clamp<LONG>(wr.left - monRect.left, 0, static_cast<LONG>(frameW));
        const LONG relT = std::clamp<LONG>(wr.top - monRect.top, 0, static_cast<LONG>(frameH));
        const LONG relR = std::clamp<LONG>(wr.right - monRect.left, 0, static_cast<LONG>(frameW));
        const LONG relB = std::clamp<LONG>(wr.bottom - monRect.top, 0, static_cast<LONG>(frameH));
        if (relR - relL < 64 || relB - relT < 64) {
            return false;
        }
        outX = static_cast<uint32_t>(relL);
        outY = static_cast<uint32_t>(relT);
        outW = static_cast<uint32_t>(relR - relL);
        outH = static_cast<uint32_t>(relB - relT);
        return true;
    };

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
        HWND rootHwnd = GetAncestor(config.targetWindow, GA_ROOT);
        HWND targetHwnd = (rootHwnd && IsWindow(rootHwnd)) ? rootHwnd : config.targetWindow;

        // Always try WGC window capture first for non-minimized windows so Discord, browsers, and
        // maximized/fullscreen desktop apps stay strictly window-isolated.
        if (!IsIconic(targetHwnd)) {
            auto wgc = std::make_unique<WgcCapture>();
            if (wgc->InitializeForWindow(gpu, targetHwnd, config.captureCursor, config.fps)) {
                capture = std::move(wgc);
            }
        }

        // Elevated apps (e.g. Discord running as Admin), anti-cheat games (Valorant under Vanguard),
        // or minimized windows that UIPI cannot restore return 0x80070057 from CreateForWindow.
        // Fall back to monitor capture on that window's display with live GPU window cropping.
        if (!capture) {
            HMONITOR hMon = MonitorFromWindow(targetHwnd, MONITOR_DEFAULTTONEAREST);
            MONITORINFO mi{};
            mi.cbSize = sizeof(mi);
            const bool hasMonInfo = hMon && GetMonitorInfoW(hMon, &mi);

            uint32_t monAdapter = gpu.Info().adapterIndex;
            uint32_t monOutput = 0;
            bool foundMon = false;
            const auto mons = D3DContext::ListDisplayMonitors();
            if (hasMonInfo) {
                fallbackMonitorRect = mi.rcMonitor;
                for (const auto& m : mons) {
                    if (m.desktopRect.left == mi.rcMonitor.left &&
                        m.desktopRect.top == mi.rcMonitor.top &&
                        m.desktopRect.right == mi.rcMonitor.right &&
                        m.desktopRect.bottom == mi.rcMonitor.bottom) {
                        monAdapter = m.adapterIndex;
                        monOutput = m.outputIndex;
                        foundMon = true;
                        break;
                    }
                }
            }
            if (!foundMon && !mons.empty()) {
                monAdapter = mons[0].adapterIndex;
                monOutput = mons[0].outputIndex;
                fallbackMonitorRect = mons[0].desktopRect;
            }

            LogLine("INFO", "Window WGC unavailable for HWND 0x%p (elevated/anti-cheat/minimized); falling back to cropped monitor capture (adapter=%u, output=%u).",
                    static_cast<void*>(targetHwnd), monAdapter, monOutput);

            if (monAdapter != gpu.Info().adapterIndex) {
                if (!gpu.Initialize(monAdapter) && !gpu.Initialize(activeAdapter)) {
                    finishWithError(L"Error: Failed to reinitialize Direct3D 11 for monitor capture.");
                    return;
                }
                (void)gpu.SetGpuThreadPriority(1);
            }

            auto dxgi = std::make_unique<DxgiCapture>();
            if (dxgi->Initialize(gpu, monOutput, config.captureCursor)) {
                capture = std::move(dxgi);
            } else if (hMon) {
                auto wgcMon = std::make_unique<WgcCapture>();
                if (wgcMon->InitializeForMonitor(gpu, hMon, config.captureCursor, config.fps)) {
                    capture = std::move(wgcMon);
                }
            }
            if (!capture) {
                finishWithError(L"Error: Window and monitor capture fallback both failed.");
                return;
            }
            windowMonitorFallback = true;
            fallbackWindowHwnd = targetHwnd;
        }
    } else {
        auto game = std::make_unique<GameCaptureSource>();
        if (!game->Initialize(gpu, config.monitorIndex, config.captureCursor, config.fps)) {
            finishWithError(L"Error: Game Capture initialization failed.");
            return;
        }
        capture = std::move(game);
    }

    // Scale proportionally inside target bounds without upscaling or distorting non-16:9 windows/ultrawides.
    uint32_t srcW = std::max(2u, capture->Width());
    uint32_t srcH = std::max(2u, capture->Height());
    if (windowMonitorFallback && fallbackWindowHwnd) {
        uint32_t cx = 0, cy = 0, cw = 0, ch = 0;
        if (computeWindowCropOnMonitor(fallbackWindowHwnd, fallbackMonitorRect, srcW, srcH, cx, cy, cw, ch)) {
            srcW = std::max(2u, cw);
            srcH = std::max(2u, ch);
        }
    }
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
    encCfg.gopSeconds = 5u;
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
    encCfg.preset = config.encoderPreset;
    encCfg.lowLatency = false;

    auto encoder = CreateHardwareEncoder(gpu, encCfg, config.encodeAdapterIndex);
    if (!encoder) {
        finishWithError(L"Error: No hardware encoder available for selected codec.");
        return;
    }

    ColorConverter converter;
    if (!converter.Initialize(gpu, outW, outH)) {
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
    encoder->SetVideoBufferAcquirer([&](std::vector<uint8_t>& buf) { writer.AcquireVideoBuffer(buf); });
    WasapiCapture sysAudio;
    WasapiCapture micAudio;
    AudioFormat activeAudioFmt{};
    AudioFormat micAudioFmt{};
    bool sysRunning = false;
    std::atomic<bool> micRunning{false};
    const bool wantSepTracks = config.separateAudioTracks && config.enableSystemAudio && config.enableMic;

    if (config.enableSystemAudio) {
        sysRunning = sysAudio.Start(true, [&](AudioChunk&& chunk) {
            if (paused_.load(std::memory_order_acquire)) return;
            chunk.timestampUs = std::max<int64_t>(
                0, chunk.timestampUs - sessionStartUs - totalPausedUs_.load(std::memory_order_relaxed));
            const float sg = systemGain_.load(std::memory_order_relaxed);
            sysPeak_.store(AudioMixer::ComputePeak(chunk.samples.data(), chunk.samples.size(), sg), std::memory_order_relaxed);
            const bool micActive = micRunning.load(std::memory_order_acquire);
            if (wantSepTracks && micActive) {
                AudioChunk gameCopy{};
                writer.AcquireGameAudioBuffer(gameCopy.samples);
                gameCopy.samples.assign(chunk.samples.begin(), chunk.samples.end());
                gameCopy.timestampUs = chunk.timestampUs;
                gameCopy.frameCount = chunk.frameCount;
                AudioMixer::ApplyGainInPlace(gameCopy.samples, sg);
                (void)writer.PushGameAudio(std::move(gameCopy));
            }
            const float mixMicGain = (micActive && !micMuted_.load(std::memory_order_acquire))
                                         ? micGain_.load(std::memory_order_relaxed)
                                         : 0.0f;
            mixer.MixIntoSystem(chunk.samples, sg, mixMicGain);
            if (!writer.PushAudio(std::move(chunk))) {
                audioDrops_.fetch_add(1, std::memory_order_relaxed);
            }
        }, config.sysAudioDeviceId, [&](std::vector<float>& buf) {
            writer.AcquireAudioBuffer(buf);
        });
        if (sysRunning) {
            activeAudioFmt = sysAudio.Format();
            mixer.Configure(activeAudioFmt.sampleRate, activeAudioFmt.channels, 48000u, 1);
            LogLine("INFO", "WASAPI System Audio started (%u Hz, %u ch).",
                    activeAudioFmt.sampleRate, activeAudioFmt.channels);
        } else {
            LogLine("WARN", "WASAPI System Audio failed to start.");
        }
    }

    if (config.enableMic) {
        const bool micOk = micAudio.Start(false, [&](AudioChunk&& chunk) {
            if (paused_.load(std::memory_order_acquire)) return;
            const AudioFormat mf = micAudio.Format();
            const bool muted = micMuted_.load(std::memory_order_acquire);
            if (muted) {
                mixer.NotifyMuted();
                std::fill(chunk.samples.begin(), chunk.samples.end(), 0.0f);
            } else if (mf.sampleRate > 0) {
                mixer.ProcessCleanMic(chunk.samples, mf.sampleRate, mf.channels, config.cleanMicMode, config.micBoostDb);
            }
            const float mg = muted ? 0.0f : micGain_.load(std::memory_order_relaxed);
            micPeak_.store(AudioMixer::ComputePeak(chunk.samples.data(), chunk.samples.size(), mg), std::memory_order_relaxed);
            if (sysRunning) {
                mixer.PushMicSamples(chunk.samples.data(), chunk.frameCount, mf.sampleRate, mf.channels);
                if (wantSepTracks) {
                    chunk.timestampUs = std::max<int64_t>(
                        0, chunk.timestampUs - sessionStartUs - totalPausedUs_.load(std::memory_order_relaxed));
                    AudioMixer::ApplyGainInPlace(chunk.samples, mg);
                    (void)writer.PushMicAudio(std::move(chunk));
                }
            } else {
                chunk.timestampUs = std::max<int64_t>(
                    0, chunk.timestampUs - sessionStartUs - totalPausedUs_.load(std::memory_order_relaxed));
                AudioMixer::ApplyGainInPlace(chunk.samples, mg);
                if (!writer.PushAudio(std::move(chunk))) {
                    audioDrops_.fetch_add(1, std::memory_order_relaxed);
                }
            }
        }, config.micAudioDeviceId, (!sysRunning || wantSepTracks)
            ? WasapiCapture::BufferAcquireCallback([&](std::vector<float>& buf) {
                  if (!sysRunning) writer.AcquireAudioBuffer(buf);
                  else writer.AcquireMicAudioBuffer(buf);
              })
            : nullptr);
        if (micOk) {
            const AudioFormat mf = micAudio.Format();
            micAudioFmt = mf;
            if (sysRunning) {
                mixer.Configure(activeAudioFmt.sampleRate, activeAudioFmt.channels,
                                mf.sampleRate, mf.channels);
            } else {
                activeAudioFmt = mf;
            }
            micRunning.store(true, std::memory_order_release);
            LogLine("INFO", "WASAPI Microphone started (%u Hz, %u ch, cleanMicMode=%d, boost=%+ddB).",
                    mf.sampleRate, mf.channels, config.cleanMicMode, config.micBoostDb);
        } else {
            LogLine("WARN", "WASAPI Microphone failed to start.");
        }
    }

    const bool micStarted = micRunning.load(std::memory_order_acquire);
    const bool anyAudio = sysRunning || micStarted;

    WriterConfig wCfg{};
    wCfg.outputPath = config.outputPath;
    wCfg.video = encCfg;
    wCfg.audio = activeAudioFmt;
    wCfg.micAudio = micAudioFmt;
    wCfg.audioBitrateKbps = config.audioBitrateKbps;
    wCfg.enableAudio = anyAudio;
    wCfg.enableSeparateTracks = (wantSepTracks && sysRunning && micStarted);
    if (!writer.Start(wCfg)) {
        sysAudio.Stop();
        micAudio.Stop();
        finishWithError(L"Error: Failed to open output file.");
        return;
    }

    MmcssGuard mmcss(L"Capture");
    TimerResolutionGuard timerRes(1);
    SetStatus(L"Recording");

    const int64_t minFrameIntervalUs = 1'000'000LL / static_cast<int64_t>(std::max(1u, config.fps));
    const int64_t jitterToleranceUs = minFrameIntervalUs / 4;
    int64_t nextFrameDueUs = 0;
    int64_t lastRateSampleUs = sessionStartUs;
    uint64_t lastRateBytes = 0;
    uint64_t totalEncodedPackets = 0;
    bool autoStopped = false;
    bool wasLoopPaused = false;

    const uint64_t effectiveMaxBytes = (config.autoStopBytes > 0)
                                           ? (config.autoStopBytes * 96ULL) / 100ULL
                                           : 0ULL;

    std::vector<EncodedPacket> batchPackets;
    batchPackets.reserve(8);

    while (!stopRequested_.load(std::memory_order_acquire)) {
        const bool isPaused = paused_.load(std::memory_order_acquire);
        if (isPaused) {
            if (!wasLoopPaused) {
                sysAudio.SetPaused(true);
                micAudio.SetPaused(true);
                mixer.Clear();
                wasLoopPaused = true;
            }
            Sleep(15);
            continue;
        }
        if (wasLoopPaused) {
            wasLoopPaused = false;
            mixer.Clear();
            sysAudio.SetPaused(false);
            micAudio.SetPaused(false);
            nextFrameDueUs = 0;
            lastRateSampleUs = NowMicroseconds();
            lastRateBytes = writer.BytesWritten();
        }

        if (config.autoStopSeconds > 0) {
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
            converter.ClearInputViewCache();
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

        uint32_t cropX = 0;
        uint32_t cropY = 0;
        uint32_t cropW = frame.width;
        uint32_t cropH = frame.height;
        if (windowMonitorFallback && fallbackWindowHwnd) {
            uint32_t cx = 0, cy = 0, cw = 0, ch = 0;
            if (computeWindowCropOnMonitor(fallbackWindowHwnd, fallbackMonitorRect, frame.width, frame.height, cx, cy, cw, ch)) {
                cropX = cx;
                cropY = cy;
                cropW = cw;
                cropH = ch;
            }
        }
        ID3D11Texture2D* nv12Texture = converter.Convert(frame.texture, cropW, cropH, frame.persistentTexture, cropX, cropY);
        if (nv12Texture) {
            batchPackets.clear();
            if (encoder->EncodeFrame(nv12Texture, relPtsUs, batchPackets)) {
                for (auto& pkt : batchPackets) {
                    if (totalEncodedPackets == 0) {
                        LogLine("INFO", "First encoded video packet (%zu bytes, key=%d).",
                                pkt.data.size(), pkt.keyframe ? 1 : 0);
                    }
                    ++totalEncodedPackets;
                    writer.PushVideo(std::move(pkt));
                }
            }
            framesProcessed_.fetch_add(1, std::memory_order_relaxed);
            const uint64_t curBytes = writer.BytesWritten();
            bytesWritten_.store(curBytes, std::memory_order_relaxed);
            videoDrops_.store(writer.VideoPacketsDropped(), std::memory_order_relaxed);
            const int64_t rateNowUs = NowMicroseconds();
            const int64_t rateDtUs = rateNowUs - lastRateSampleUs;
            if (rateDtUs >= 500'000LL) {
                const uint64_t deltaB = (curBytes >= lastRateBytes) ? (curBytes - lastRateBytes) : 0ULL;
                const double mbps = (static_cast<double>(deltaB) * 8.0) / static_cast<double>(rateDtUs);
                const double prev = liveBitrateMbps_.load(std::memory_order_relaxed);
                liveBitrateMbps_.store((prev > 0.01) ? (prev * 0.4 + mbps * 0.6) : mbps, std::memory_order_relaxed);
                lastRateSampleUs = rateNowUs;
                lastRateBytes = curBytes;
            }
        }

        capture->ReleaseFrame();
    }

    batchPackets.clear();
    encoder->Flush(batchPackets);
    for (auto& pkt : batchPackets) {
        ++totalEncodedPackets;
        writer.PushVideo(std::move(pkt));
    }

    sysAudio.Stop();
    micAudio.Stop();
    encoder->SetVideoBufferAcquirer(nullptr);
    writer.Stop();
    bytesWritten_.store(writer.BytesWritten(), std::memory_order_relaxed);
    videoDrops_.store(writer.VideoPacketsDropped(), std::memory_order_relaxed);

    LogLine("INFO", "=== Session End: frames=%llu, encoded=%llu, written=%llu, bytes=%llu ===",
            static_cast<unsigned long long>(framesProcessed_.load()),
            static_cast<unsigned long long>(totalEncodedPackets),
            static_cast<unsigned long long>(writer.VideoPacketsWritten()),
            static_cast<unsigned long long>(bytesWritten_.load()));

    if (stopRequested_.load(std::memory_order_acquire) && !autoStopped) {
        SetStatus(L"Saved cleanly");
    }

    sysPeak_.store(0.0f, std::memory_order_relaxed);
    micPeak_.store(0.0f, std::memory_order_relaxed);
    running_.store(false, std::memory_order_release);
    winrt::uninit_apartment();
    } catch (const winrt::hresult_error& err) {
        LogLine("ERROR", "RecorderEngine: Unhandled WinRT error 0x%08X: %ls",
                static_cast<unsigned>(err.code().value), err.message().c_str());
        finishWithError(L"Error: Capture session interrupted (WinRT error).");
    } catch (const std::exception& ex) {
        LogLine("ERROR", "RecorderEngine: Unhandled exception: %s", ex.what());
        finishWithError(L"Error: Capture session interrupted.");
    } catch (...) {
        LogLine("ERROR", "RecorderEngine: Unknown unhandled exception.");
        finishWithError(L"Error: Capture session interrupted.");
    }
}

}  // namespace fr
