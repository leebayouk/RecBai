#include "app/recorder_engine.h"

#include "audio/audio_mixer.h"
#include "audio/wasapi_capture.h"
#include "capture/dxgi_capture.h"
#include "capture/game_watcher.h"
#include "capture/wgc_capture.h"
#include "encode/encoder_factory.h"
#include "gpu/color_convert.h"
#include "mux/async_writer.h"
#include "mux/av_sync.h"
#include "util/clock.h"
#include "util/logger.h"
#include "util/window_finder.h"

#include <dwmapi.h>
#include <wincodec.h>
#include <winrt/base.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cwchar>
#include <memory>
#include <string>
#include <vector>

namespace fr {

Microsoft::WRL::ComPtr<ID3D11Texture2D> CreateBrbStandbyNv12Texture(ID3D11Device* device, uint32_t width, uint32_t height) {
    if (!device || width < 2 || height < 2) return nullptr;
    const uint32_t w = width & ~1u;
    const uint32_t h = height & ~1u;
    std::vector<uint8_t> nv12(static_cast<size_t>(w) * h * 3u / 2u, 128u);
    uint8_t* yPlane = nv12.data();
    uint8_t* uvPlane = yPlane + static_cast<size_t>(w) * h;

    // Subtle dark charcoal-blue studio backdrop with a centered geometric standby emblem
    const float cx = static_cast<float>(w) * 0.5f;
    const float cy = static_cast<float>(h) * 0.5f;
    const float ringR = static_cast<float>(std::min(w, h)) * 0.11f;
    const float barW = ringR * 0.24f;
    const float barH = ringR * 0.72f;
    const float barGap = ringR * 0.26f;

    for (uint32_t y = 0; y < h; ++y) {
        const float dy = static_cast<float>(y) - cy;
        for (uint32_t x = 0; x < w; ++x) {
            const float dx = static_cast<float>(x) - cx;
            const float dist = std::sqrt(dx * dx + dy * dy);
            uint8_t luma = 24u;  // Deep neutral dark
            if (dist >= ringR * 0.90f && dist <= ringR * 1.04f) {
                luma = 165u;  // Crisp circular ring
            } else if (dist < ringR * 0.90f) {
                luma = 36u;
                // Two centered vertical standby bars inside the circle
                if (std::fabs(dy) <= barH * 0.5f &&
                    ((dx >= -barGap - barW && dx <= -barGap) || (dx >= barGap && dx <= barGap + barW))) {
                    luma = 228u;
                }
            }
            yPlane[static_cast<size_t>(y) * w + x] = luma;
        }
    }
    // Cool winter-blue chroma tint (U=138, V=122)
    const size_t uvRows = h / 2u;
    for (size_t row = 0; row < uvRows; ++row) {
        uint8_t* dst = uvPlane + row * w;
        for (uint32_t x = 0; x < w; x += 2) {
            dst[x] = 138u;
            dst[x + 1] = 122u;
        }
    }

    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = w;
    desc.Height = h;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_NV12;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    D3D11_SUBRESOURCE_DATA initData{};
    initData.pSysMem = nv12.data();
    initData.SysMemPitch = w;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> tex;
    if (FAILED(device->CreateTexture2D(&desc, &initData, &tex))) {
        return nullptr;
    }
    return tex;
}


Microsoft::WRL::ComPtr<ID3D11Texture2D> LoadCustomBrbImageNv12(D3DContext& gpu,
                                                               ColorConverter& converter,
                                                               const std::wstring& imagePath,
                                                               uint32_t outW,
                                                               uint32_t outH) {
    if (imagePath.empty() || !gpu.Device() || !gpu.ImmediateContext() || outW < 2 || outH < 2) {
        return nullptr;
    }
    Microsoft::WRL::ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) || !wic) {
        return nullptr;
    }
    Microsoft::WRL::ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(wic->CreateDecoderFromFilename(imagePath.c_str(), nullptr, GENERIC_READ,
                                              WICDecodeMetadataCacheOnLoad, &decoder)) || !decoder) {
        LogLine("WARN", "BRB image decode failed; falling back to default standby screen.");
        return nullptr;
    }
    Microsoft::WRL::ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, &frame)) || !frame) return nullptr;

    UINT imgW = 0, imgH = 0;
    if (FAILED(frame->GetSize(&imgW, &imgH)) || imgW < 2 || imgH < 2 || imgW > 8192 || imgH > 8192) {
        return nullptr;
    }

    Microsoft::WRL::ComPtr<IWICFormatConverter> fmtConv;
    if (FAILED(wic->CreateFormatConverter(&fmtConv)) || !fmtConv) return nullptr;
    if (FAILED(fmtConv->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA,
                                   WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
        return nullptr;
    }

    const UINT stride = imgW * 4u;
    std::vector<uint8_t> pixels(static_cast<size_t>(stride) * imgH);
    if (FAILED(fmtConv->CopyPixels(nullptr, stride, static_cast<UINT>(pixels.size()), pixels.data()))) {
        return nullptr;
    }

    D3D11_TEXTURE2D_DESC bgraDesc{};
    bgraDesc.Width = imgW;
    bgraDesc.Height = imgH;
    bgraDesc.MipLevels = 1;
    bgraDesc.ArraySize = 1;
    bgraDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    bgraDesc.SampleDesc.Count = 1;
    bgraDesc.Usage = D3D11_USAGE_IMMUTABLE;
    bgraDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    D3D11_SUBRESOURCE_DATA initData{};
    initData.pSysMem = pixels.data();
    initData.SysMemPitch = stride;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> bgraTex;
    if (FAILED(gpu.Device()->CreateTexture2D(&bgraDesc, &initData, &bgraTex)) || !bgraTex) {
        return nullptr;
    }

    // Centered aspect-fill crop matching outW:outH so non-16:9 banners stay undistorted.
    uint32_t cropX = 0, cropY = 0, cropW = imgW, cropH = imgH;
    const double srcAspect = static_cast<double>(imgW) / static_cast<double>(imgH);
    const double dstAspect = static_cast<double>(outW) / static_cast<double>(outH);
    if (srcAspect > dstAspect) {
        cropW = std::max<uint32_t>(2u, static_cast<uint32_t>(std::lround(static_cast<double>(imgH) * dstAspect)) & ~1u);
        cropW = std::min(cropW, imgW);
        cropX = (imgW - cropW) / 2u;
    } else if (srcAspect < dstAspect) {
        cropH = std::max<uint32_t>(2u, static_cast<uint32_t>(std::lround(static_cast<double>(imgW) / dstAspect)) & ~1u);
        cropH = std::min(cropH, imgH);
        cropY = (imgH - cropH) / 2u;
    }

    ID3D11Texture2D* convertedNv12 = converter.Convert(bgraTex.Get(), cropW, cropH, false, cropX, cropY);
    if (!convertedNv12) return nullptr;

    D3D11_TEXTURE2D_DESC nv12Desc{};
    convertedNv12->GetDesc(&nv12Desc);
    nv12Desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    nv12Desc.Usage = D3D11_USAGE_DEFAULT;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> ownedNv12;
    if (FAILED(gpu.Device()->CreateTexture2D(&nv12Desc, nullptr, &ownedNv12)) || !ownedNv12) {
        return nullptr;
    }
    gpu.ImmediateContext()->CopyResource(ownedNv12.Get(), convertedNv12);
    gpu.ImmediateContext()->Flush();
    LogLine("INFO", "Loaded custom BRB image (%ux%u crop %ux%u -> %ux%u NV12).", imgW, imgH, cropW, cropH, outW, outH);
    return ownedNv12;
}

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
    liveEncodedFps_.store(0.0, std::memory_order_relaxed);
    liveUniqueFps_.store(0.0, std::memory_order_relaxed);
    liveEncodeMs_.store(0.0, std::memory_order_relaxed);
    sysPeak_.store(0.0f, std::memory_order_relaxed);
    micPeak_.store(0.0f, std::memory_order_relaxed);

    framesProcessed_.store(0, std::memory_order_relaxed);
    uniqueFrames_.store(0, std::memory_order_relaxed);
    liveEncodedFps_.store(0.0, std::memory_order_relaxed);
    liveUniqueFps_.store(0.0, std::memory_order_relaxed);
    liveEncodeMs_.store(0.0, std::memory_order_relaxed);
    bytesWritten_.store(0, std::memory_order_relaxed);
    videoDrops_.store(0, std::memory_order_relaxed);
    audioDrops_.store(0, std::memory_order_relaxed);
    totalPausedUs_.store(0, std::memory_order_relaxed);
    pauseStartUs_.store(0, std::memory_order_relaxed);
    paused_.store(false, std::memory_order_release);
    startTimeUs_.store(NowMicroseconds(), std::memory_order_relaxed);
    stopRequested_.store(false, std::memory_order_release);
    streaming_.store(config.outputMode != OutputMode::RecordLocal, std::memory_order_release);
    brbActive_.store(false, std::memory_order_release);
    replayActive_.store(false, std::memory_order_release);
    replayBuffer_.Clear();
    streamHealth_.store(static_cast<uint8_t>(StreamHealth::Good), std::memory_order_release);
    activeBitrateKbps_.store(config.streamBitrateKbps, std::memory_order_relaxed);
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
    liveEncodedFps_.store(0.0, std::memory_order_relaxed);
    liveUniqueFps_.store(0.0, std::memory_order_relaxed);
    liveEncodeMs_.store(0.0, std::memory_order_relaxed);
    streaming_.store(false, std::memory_order_release);
    brbActive_.store(false, std::memory_order_release);
    replayActive_.store(false, std::memory_order_release);
    replayBuffer_.Clear();
    streamHealth_.store(static_cast<uint8_t>(StreamHealth::Good), std::memory_order_release);
    running_.store(false, std::memory_order_release);
}

bool RecorderEngine::TogglePause() {
    if (!running_.load(std::memory_order_acquire) || streaming_.load(std::memory_order_acquire)) {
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

bool RecorderEngine::ToggleBrb() {
    if (!running_.load(std::memory_order_acquire) || !streaming_.load(std::memory_order_acquire)) {
        return false;
    }
    const bool next = !brbActive_.load(std::memory_order_acquire);
    brbActive_.store(next, std::memory_order_release);
    SetStatus(next ? L"BRB Privacy Active" : L"LIVE");
    return next;
}

bool RecorderEngine::SaveReplay(const std::string& outputPath) {
    if (outputPath.empty() || !replayActive_.load(std::memory_order_acquire)) {
        return false;
    }
    std::vector<EncodedPacket> snapV;
    std::vector<ReplayAudioPacket> snapA;
    if (!replayBuffer_.ExtractSnapshot(snapV, snapA) || snapV.empty()) {
        return false;
    }

    WriterConfig rCfg{};
    {
        std::lock_guard<std::mutex> lock(replayMetaMutex_);
        rCfg.outputPath = outputPath;
        rCfg.video = activeEncodeCfg_;
        rCfg.audio = activeAudioFmt_;
        rCfg.audioBitrateKbps = activeAudioBitrateKbps_;
        rCfg.enableAudio = activeHasAudio_ && !snapA.empty();
        rCfg.enableSeparateTracks = false;
        rCfg.isStream = false;
    }

    AsyncWriter replayWriter;
    if (!replayWriter.Start(rCfg)) {
        return false;
    }

    // Backpressure-aware helpers: wait cleanly if the 512-video / 1024-audio SPSC queues fill
    // during a 30s-90s snapshot dump so zero packets or audio chunks are dropped.
    auto pushVideoBackpressure = [&](EncodedPacket&& pkt) -> bool {
        for (int wait = 0; wait < 5000 && !replayWriter.HasIoError(); ++wait) {
            if (replayWriter.PendingVideoPackets() < 480u && replayWriter.PushVideo(std::move(pkt))) {
                return true;
            }
            Sleep(1);
        }
        return false;
    };
    auto pushAudioBackpressure = [&](AudioChunk&& ac) -> bool {
        for (int wait = 0; wait < 5000 && !replayWriter.HasIoError(); ++wait) {
            if (replayWriter.PendingAudioPackets() < 960u && replayWriter.PushAudio(std::move(ac))) {
                return true;
            }
            Sleep(1);
        }
        return false;
    };

    size_t aIdx = 0;
    for (auto& vp : snapV) {
        while (aIdx < snapA.size() && snapA[aIdx].timestampUs <= vp.ptsUs) {
            if (snapA[aIdx].frameCount > 0 && !snapA[aIdx].Samples().empty()) {
                AudioChunk ac{};
                ac.sharedSamples = snapA[aIdx].sharedSamples;
                if (!ac.sharedSamples) ac.samples = std::move(snapA[aIdx].samples);
                ac.timestampUs = snapA[aIdx].timestampUs;
                ac.frameCount = snapA[aIdx].frameCount;
                (void)pushAudioBackpressure(std::move(ac));
            }
            ++aIdx;
        }
        if (!pushVideoBackpressure(std::move(vp))) break;
    }
    while (aIdx < snapA.size()) {
        if (snapA[aIdx].frameCount > 0 && !snapA[aIdx].Samples().empty()) {
            AudioChunk ac{};
            ac.sharedSamples = snapA[aIdx].sharedSamples;
            if (!ac.sharedSamples) ac.samples = std::move(snapA[aIdx].samples);
            ac.timestampUs = snapA[aIdx].timestampUs;
            ac.frameCount = snapA[aIdx].frameCount;
            if (!pushAudioBackpressure(std::move(ac))) break;
        }
        ++aIdx;
    }

    replayWriter.Stop();
    const uint64_t written = replayWriter.BytesWritten();
    LogLine("INFO", "Instant Replay saved (%llu bytes, %zu video packets, %zu audio chunks, drops=%llu).",
            static_cast<unsigned long long>(written), snapV.size(), snapA.size(),
            static_cast<unsigned long long>(replayWriter.VideoPacketsDropped()));
    return written > 0;
}


RecorderStats RecorderEngine::GetStats() const {
    RecorderStats stats{};
    stats.recording = running_.load(std::memory_order_acquire);
    stats.paused = paused_.load(std::memory_order_acquire);
    stats.framesProcessed = framesProcessed_.load(std::memory_order_relaxed);
    stats.uniqueFrames = uniqueFrames_.load(std::memory_order_relaxed);
    stats.bytesWritten = bytesWritten_.load(std::memory_order_relaxed);
    stats.bitrateMbps = liveBitrateMbps_.load(std::memory_order_relaxed);
    stats.uniqueFps = liveUniqueFps_.load(std::memory_order_relaxed);
    stats.encodeMs = liveEncodeMs_.load(std::memory_order_relaxed);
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
        const double winFps = liveEncodedFps_.load(std::memory_order_relaxed);
        if (winFps > 0.1) {
            stats.avgFps = winFps;
        } else if (stats.elapsedSec > 0.05) {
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
        streaming_.store(false, std::memory_order_release);
    brbActive_.store(false, std::memory_order_release);
    replayActive_.store(false, std::memory_order_release);
    replayBuffer_.Clear();
    streamHealth_.store(static_cast<uint8_t>(StreamHealth::Good), std::memory_order_release);
    running_.store(false, std::memory_order_release);
        winrt::uninit_apartment();
    };
    try {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);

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
    GameCaptureSource* gameCapturePtr = nullptr;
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
        gameCapturePtr = game.get();
        capture = std::move(game);
    }

    // Scale proportionally inside target bounds without upscaling or distorting non-16:9 windows/ultrawides.
    uint32_t srcW = std::max(2u, capture->Width());
    uint32_t srcH = std::max(2u, capture->Height());
    if (gameCapturePtr && gameCapturePtr->UsingDxgi() && gameCapturePtr->TrackedWindow()) {
        uint32_t cx = 0, cy = 0, cw = 0, ch = 0;
        if (computeWindowCropOnMonitor(gameCapturePtr->TrackedWindow(), gameCapturePtr->ActiveMonitorRect(), srcW, srcH, cx, cy, cw, ch)) {
            srcW = cw;
            srcH = ch;
        }
    }
    if (windowMonitorFallback && fallbackWindowHwnd) {
        uint32_t cx = 0, cy = 0, cw = 0, ch = 0;
        if (computeWindowCropOnMonitor(fallbackWindowHwnd, fallbackMonitorRect, srcW, srcH, cx, cy, cw, ch)) {
            srcW = std::max(2u, cw);
            srcH = std::max(2u, ch);
        }
    }
    const bool wantStream = (config.outputMode == OutputMode::LiveStream || config.outputMode == OutputMode::StreamAndRecord);
    uint32_t rawOutW = srcW;
    uint32_t rawOutH = srcH;
    if (wantStream && config.outWidth > 0 && config.outHeight > 0) {
        // Facebook Live requires exact standard dimensions (e.g. 1920x1080) to unlock the 1080p tier;
        // even a 4px border crop (1916x1076) causes Facebook to downscale the broadcast to 720p.
        rawOutW = config.outWidth;
        rawOutH = config.outHeight;
    } else if (config.outWidth > 0 && config.outHeight > 0 &&
               (srcW > config.outWidth || srcH > config.outHeight)) {
        const double scaleW = static_cast<double>(config.outWidth) / static_cast<double>(srcW);
        const double scaleH = static_cast<double>(config.outHeight) / static_cast<double>(srcH);
        const double scale = std::min(1.0, std::min(scaleW, scaleH));
        rawOutW = static_cast<uint32_t>(std::lround(static_cast<double>(srcW) * scale));
        rawOutH = static_cast<uint32_t>(std::lround(static_cast<double>(srcH) * scale));
    }
    const uint32_t outW = std::max(2u, rawOutW & ~1u);
    const uint32_t outH = std::max(2u, rawOutH & ~1u);
    const bool wantLocalFile = (config.outputMode == OutputMode::RecordLocal || config.outputMode == OutputMode::StreamAndRecord);
    const bool wantReplay = config.enableReplayBuffer;
    if (wantReplay) {
        const int64_t durUs = static_cast<int64_t>(std::clamp(config.replayDurationSec, 15u, 120u)) * 1'000'000LL;
        replayBuffer_.Configure(durUs, 256ULL * 1024ULL * 1024ULL);
        replayBuffer_.Clear();
    }

    EncodeConfig encCfg{};
    encCfg.width = outW;
    encCfg.height = outH;
    encCfg.fpsNum = wantStream ? std::min<uint32_t>(60u, std::max(1u, config.fps)) : std::max(1u, config.fps);
    encCfg.fpsDen = 1;
    encCfg.gopSeconds = (wantStream || wantReplay) ? 2u : 5u;
    encCfg.rateControl = wantStream ? RateControlMode::CBR : config.rateControl;
    encCfg.qp = std::clamp(config.qp, 16u, 38u);
    const double pixelScale = (static_cast<double>(encCfg.width) * static_cast<double>(encCfg.height)) / (1920.0 * 1080.0);
    const double fpsScale = static_cast<double>(encCfg.fpsNum) / 60.0;
    const double qualScale = std::pow(2.0, (21.0 - static_cast<double>(encCfg.qp)) / 6.0);
    const double codecBaseKbps = (config.codec == VideoCodec::HEVC || config.codec == VideoCodec::AV1) ? 7500.0 : 11000.0;
    const uint32_t smartCapKbps = static_cast<uint32_t>(
        std::clamp(codecBaseKbps * std::max(0.25, pixelScale) * std::max(0.55, fpsScale) * qualScale, 800.0, 60000.0));
    encCfg.bitrateKbps = wantStream
                             ? std::clamp(config.streamBitrateKbps, 1500u, 15000u)
                             : ((config.rateControl == RateControlMode::QVBR) ? smartCapKbps : std::max(500u, config.bitrateKbps));
    encCfg.codec = wantStream ? VideoCodec::H264 : config.codec;
    encCfg.preset = config.encoderPreset;
    encCfg.backend = config.encoderBackend;
    encCfg.lowLatency = wantStream;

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

    std::atomic<int64_t> sessionStartUsAtom{NowMicroseconds()};
    startTimeUs_.store(sessionStartUsAtom.load(std::memory_order_relaxed), std::memory_order_relaxed);

    // Declare mixer & writer before audio capture threads so destruction order is strictly reverse-safe.
    AudioMixer mixer;
    mixer.ResetCleanMic();
    AsyncWriter writer;
    AsyncWriter streamWriter;
    std::atomic<bool> streamActive{wantStream};
    std::atomic<bool> captureReady{false};
    std::atomic<bool> streamReconnecting{false};
    auto sharedVideoPool = std::make_shared<SharedBufferPool<uint8_t>>(48);
    auto sharedAudioPool = std::make_shared<SharedBufferPool<float>>(64);
    const bool useSharedVideoPool = (wantReplay || (wantStream && wantLocalFile));
    const bool useSharedAudioPool = (wantReplay || (wantStream && wantLocalFile));
    encoder->SetVideoBufferAcquirer([&](std::vector<uint8_t>& buf) {
        if (useSharedVideoPool) sharedVideoPool->Acquire(buf);
        else if (wantLocalFile) writer.AcquireVideoBuffer(buf);
        else streamWriter.AcquireVideoBuffer(buf);
    });
    WasapiCapture sysAudio;
    WasapiCapture micAudio;
    AudioFormat activeAudioFmt{};
    AudioFormat micAudioFmt{};
    bool sysRunning = false;
    std::atomic<bool> micRunning{false};
    const bool wantSepTracks = config.separateAudioTracks && config.enableSystemAudio && config.enableMic;

    if (config.enableSystemAudio) {
        sysRunning = sysAudio.Start(true, [&](AudioChunk&& chunk) {
            if (paused_.load(std::memory_order_acquire) || !captureReady.load(std::memory_order_acquire)) return;
            chunk.timestampUs = std::max<int64_t>(
                0, chunk.timestampUs - sessionStartUsAtom.load(std::memory_order_acquire) - totalPausedUs_.load(std::memory_order_relaxed));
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
            const bool brbNow = brbActive_.load(std::memory_order_acquire);
            const float mixSysGain = brbNow ? 0.0f : sg;
            const float mixMicGain = (micActive && !micMuted_.load(std::memory_order_acquire) && !brbNow)
                                         ? micGain_.load(std::memory_order_relaxed)
                                         : 0.0f;
            mixer.MixIntoSystem(chunk.samples, mixSysGain, mixMicGain, wantStream && config.streamAudioDucking);
            if (wantReplay || (wantStream && wantLocalFile)) {
                auto sharedAudio = sharedAudioPool->MakeShared(std::move(chunk.samples));
                if (wantReplay && chunk.frameCount > 0) {
                    ReplayAudioPacket rp{};
                    rp.sharedSamples = sharedAudio;
                    rp.timestampUs = chunk.timestampUs;
                    rp.frameCount = chunk.frameCount;
                    replayBuffer_.PushAudio(rp);
                }
                if (wantStream) {
                    AudioChunk streamChunk{};
                    streamChunk.sharedSamples = sharedAudio;
                    streamChunk.timestampUs = chunk.timestampUs;
                    streamChunk.frameCount = chunk.frameCount;
                    if (streamActive.load(std::memory_order_acquire) && !streamReconnecting.load(std::memory_order_acquire)) {
                        if (!streamWriter.PushAudio(std::move(streamChunk))) audioDrops_.fetch_add(1, std::memory_order_relaxed);
                    }
                }
                if (wantLocalFile) {
                    chunk.sharedSamples = std::move(sharedAudio);
                    if (!writer.PushAudio(std::move(chunk))) audioDrops_.fetch_add(1, std::memory_order_relaxed);
                }
            } else if (wantStream) {
                if (streamActive.load(std::memory_order_acquire) && !streamReconnecting.load(std::memory_order_acquire)) {
                    if (!streamWriter.PushAudio(std::move(chunk))) audioDrops_.fetch_add(1, std::memory_order_relaxed);
                }
            } else {
                if (!writer.PushAudio(std::move(chunk))) audioDrops_.fetch_add(1, std::memory_order_relaxed);
            }
        }, config.sysAudioDeviceId, [&](std::vector<float>& buf) {
            if (useSharedAudioPool) sharedAudioPool->Acquire(buf);
            else if (wantLocalFile) writer.AcquireAudioBuffer(buf);
            else streamWriter.AcquireAudioBuffer(buf);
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

    std::vector<float> micScratchBuf;
    if (config.enableMic && sysRunning && !wantSepTracks) {
        micScratchBuf.reserve(2048);
    }

    if (config.enableMic) {
        const bool reuseMicScratch = sysRunning && !wantSepTracks;
        const bool micOk = micAudio.Start(false, [&](AudioChunk&& chunk) {
            auto recycleScratch = [&]() {
                if (reuseMicScratch && chunk.samples.capacity() > 0) {
                    chunk.samples.clear();
                    micScratchBuf.swap(chunk.samples);
                }
            };
            if (paused_.load(std::memory_order_acquire) || !captureReady.load(std::memory_order_acquire)) {
                recycleScratch();
                return;
            }
            const AudioFormat mf = micAudio.Format();
            const bool muted = micMuted_.load(std::memory_order_acquire) || brbActive_.load(std::memory_order_acquire);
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
                        0, chunk.timestampUs - sessionStartUsAtom.load(std::memory_order_acquire) - totalPausedUs_.load(std::memory_order_relaxed));
                    AudioMixer::ApplyGainInPlace(chunk.samples, mg);
                    (void)writer.PushMicAudio(std::move(chunk));
                } else {
                    recycleScratch();
                }
            } else {
                chunk.timestampUs = std::max<int64_t>(
                    0, chunk.timestampUs - sessionStartUsAtom.load(std::memory_order_acquire) - totalPausedUs_.load(std::memory_order_relaxed));
                AudioMixer::ApplyGainInPlace(chunk.samples, mg);
                if (wantReplay || (wantStream && wantLocalFile)) {
                    auto sharedAudio = sharedAudioPool->MakeShared(std::move(chunk.samples));
                    if (wantReplay && chunk.frameCount > 0) {
                        ReplayAudioPacket rp{};
                        rp.sharedSamples = sharedAudio;
                        rp.timestampUs = chunk.timestampUs;
                        rp.frameCount = chunk.frameCount;
                        replayBuffer_.PushAudio(rp);
                    }
                    if (wantStream) {
                        AudioChunk streamChunk{};
                        streamChunk.sharedSamples = sharedAudio;
                        streamChunk.timestampUs = chunk.timestampUs;
                        streamChunk.frameCount = chunk.frameCount;
                        if (streamActive.load(std::memory_order_acquire) && !streamReconnecting.load(std::memory_order_acquire)) {
                            if (!streamWriter.PushAudio(std::move(streamChunk))) audioDrops_.fetch_add(1, std::memory_order_relaxed);
                        }
                    }
                    if (wantLocalFile) {
                        chunk.sharedSamples = std::move(sharedAudio);
                        if (!writer.PushAudio(std::move(chunk))) audioDrops_.fetch_add(1, std::memory_order_relaxed);
                    }
                } else if (wantStream) {
                    if (streamActive.load(std::memory_order_acquire) && !streamReconnecting.load(std::memory_order_acquire)) {
                        if (!streamWriter.PushAudio(std::move(chunk))) audioDrops_.fetch_add(1, std::memory_order_relaxed);
                    }
                } else {
                    if (!writer.PushAudio(std::move(chunk))) audioDrops_.fetch_add(1, std::memory_order_relaxed);
                }
            }
        }, config.micAudioDeviceId,
            WasapiCapture::BufferAcquireCallback([&](std::vector<float>& buf) {
                if (!sysRunning) {
                    if (useSharedAudioPool) sharedAudioPool->Acquire(buf);
                    else if (wantLocalFile) writer.AcquireAudioBuffer(buf);
                    else streamWriter.AcquireAudioBuffer(buf);
                } else if (wantSepTracks) {
                    if (wantLocalFile) writer.AcquireMicAudioBuffer(buf);
                } else {
                    buf.swap(micScratchBuf);
                }
            }));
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
    if (wantReplay) {
        {
            std::lock_guard<std::mutex> lock(replayMetaMutex_);
            activeEncodeCfg_ = encCfg;
            activeAudioFmt_ = activeAudioFmt;
            activeAudioBitrateKbps_ = config.audioBitrateKbps;
            activeHasAudio_ = anyAudio;
        }
        replayActive_.store(true, std::memory_order_release);
    }

    if (wantLocalFile) {
        WriterConfig wCfg{};
        wCfg.outputPath = config.outputPath;
        wCfg.video = encCfg;
        wCfg.audio = activeAudioFmt;
        wCfg.micAudio = micAudioFmt;
        wCfg.audioBitrateKbps = config.audioBitrateKbps;
        wCfg.audioSyncOffsetMs = std::clamp<int32_t>(config.audioSyncOffsetMs, -250, 250);
        wCfg.enableAudio = anyAudio;
        wCfg.enableSeparateTracks = (wantSepTracks && sysRunning && micStarted);
        wCfg.isStream = false;
        if (!writer.Start(wCfg)) {
            sysAudio.Stop();
            micAudio.Stop();
            finishWithError(L"Error: Failed to open output file.");
            return;
        }
    }

    WriterConfig sCfg{};
    if (wantStream) {
        SetStatus(L"Connecting to Live Server...");
        sCfg.outputPath = config.streamUrl;
        sCfg.video = encCfg;
        sCfg.audio = activeAudioFmt;
        sCfg.audioBitrateKbps = 128u;
        sCfg.audioSyncOffsetMs = std::clamp<int32_t>(config.audioSyncOffsetMs, -250, 250);
        sCfg.enableAudio = anyAudio;
        sCfg.enableSeparateTracks = false;
        sCfg.isStream = true;
        if (!streamWriter.Start(sCfg)) {
            if (wantLocalFile) writer.Stop();
            sysAudio.Stop();
            micAudio.Stop();
            finishWithError(L"Error: Could not connect to RTMPS server (check URL & Stream Key).");
            return;
        }
    }

    const int64_t sessionStartUs = NowMicroseconds();
    sessionStartUsAtom.store(sessionStartUs, std::memory_order_release);
    startTimeUs_.store(sessionStartUs, std::memory_order_relaxed);
    captureReady.store(true, std::memory_order_release);

    MmcssGuard mmcss(L"Capture");
    TimerResolutionGuard timerRes(1);
    if (wantStream) {
        const bool isCpuEnc = (std::strncmp(encoder->Name(), "CPU", 3) == 0);
        SetThreadPriority(GetCurrentThread(), isCpuEnc ? THREAD_PRIORITY_ABOVE_NORMAL : THREAD_PRIORITY_HIGHEST);
        LogLine("INFO", "RecorderEngine: Contention-free zero-copy %u.00 Hz live pipeline ready.", encCfg.fpsNum);
    }
    SetStatus(wantStream ? (wantLocalFile ? L"LIVE + REC" : L"LIVE") : L"Recording");

    CfrPacer cfrPacer(encCfg.fpsNum);
    HighResWaitableTimer brbPacerTimer;
    const int64_t minFrameIntervalUs = cfrPacer.frameIntervalUs;
    const int64_t jitterToleranceUs = cfrPacer.jitterToleranceUs;
    int64_t nextFrameDueUs = 0;
    ID3D11Texture2D* lastLiveNv12Ptr = nullptr;  // Zero-copy pointer into ColorConverter's 6-slot NV12 pool
    int64_t lastRateSampleUs = sessionStartUs;
    int64_t lastDiagLogUs = sessionStartUs;
    uint64_t lastRateBytes = 0;
    uint64_t lastRateFrames = 0;
    uint64_t lastRateUnique = 0;
    double emaEncodeMs = 0.0;
    uint64_t totalEncodedPackets = 0;
    uint64_t priorStreamBytes = 0;
    uint64_t priorStreamWritten = 0;
    bool inAccessLost = false;
    int64_t lastRecreateTryUs = 0;
    struct WindowCropCache {
        HWND hwnd = nullptr;
        RECT monRect{0, 0, 0, 0};
        uint32_t frameW = 0, frameH = 0;
        uint64_t epoch = 0;
        int64_t lastCheckUs = 0;
        bool valid = false;
        uint32_t x = 0, y = 0, w = 0, h = 0;
    } cropCache{};
    bool autoStopped = false;
    bool wasLoopPaused = false;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> brbNv12Tex;
    if (wantStream) {
        if (!config.brbImagePath.empty()) {
            brbNv12Tex = LoadCustomBrbImageNv12(gpu, converter, config.brbImagePath, encCfg.width, encCfg.height);
        }
        if (!brbNv12Tex) {
            brbNv12Tex = CreateBrbStandbyNv12Texture(gpu.Device(), encCfg.width, encCfg.height);
        }
    }
    bool wasBrb = false;

    const uint64_t effectiveMaxBytes = (config.autoStopBytes > 0)
                                           ? (config.autoStopBytes * 96ULL) / 100ULL
                                           : 0ULL;

    std::vector<EncodedPacket> batchPackets;
    batchPackets.reserve(8);

    AdaptiveBitrateController abrCtrl;
    abrCtrl.Configure(encCfg.bitrateKbps);
    int64_t lastAbrCheckUs = sessionStartUs;
    uint64_t lastStreamDrops = 0;

    int reconnectAttempts = 0;
    int64_t nextReconnectUs = 0;
    constexpr int kMaxReconnectAttempts = 6;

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
            lastRateBytes = wantStream ? (priorStreamBytes + streamWriter.BytesWritten()) : writer.BytesWritten();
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
        if (wantLocalFile && effectiveMaxBytes > 0 && writer.BytesWritten() >= effectiveMaxBytes) {
            autoStopped = true;
            SetStatus(L"Auto-stopped (size limit reached)");
            break;
        }

        // Auto-Reconnect with exponential backoff (3s -> 6s -> 12s) while keeping capture & local recording alive
        if (streamActive.load(std::memory_order_acquire) && streamReconnecting.load(std::memory_order_acquire)) {
            const int64_t nowUs = NowMicroseconds();
            if (nowUs >= nextReconnectUs) {
                ++reconnectAttempts;
                wchar_t rMsg[96]{};
                std::swprintf(rMsg, 96, L"Reconnecting (%d/%d)...", reconnectAttempts, kMaxReconnectAttempts);
                SetStatus(rMsg);
                sCfg.video.bitrateKbps = abrCtrl.CurrentKbps();
                if (streamWriter.Start(sCfg)) {
                    streamReconnecting.store(false, std::memory_order_release);
                    reconnectAttempts = 0;
                    lastStreamDrops = 0;
                    streamHealth_.store(static_cast<uint8_t>(StreamHealth::Good), std::memory_order_release);
                    encoder->ForceNextKeyframe();
                    SetStatus(brbActive_.load(std::memory_order_acquire) ? L"BRB Privacy Active"
                                                                         : (wantLocalFile ? L"LIVE + REC" : L"LIVE"));
                } else if (reconnectAttempts >= kMaxReconnectAttempts) {
                    SetStatus(wantLocalFile ? L"Stream lost (recording locally)" : L"Stream disconnected (max reconnects reached)");
                    streamActive.store(false, std::memory_order_release);
                    streamReconnecting.store(false, std::memory_order_release);
                    streaming_.store(false, std::memory_order_release);
                    if (!wantLocalFile) break;
                } else {
                    const int64_t backoffSec = std::min<int64_t>(12, 3LL << std::min(2, reconnectAttempts - 1));
                    nextReconnectUs = nowUs + backoffSec * 1'000'000LL;
                }
            }
        }

        // Adaptive Bitrate with learned safe ceiling (eliminates 10-second sawtooth drop loops)
        if (streamActive.load(std::memory_order_acquire) && config.dynamicBitrate && !streamReconnecting.load(std::memory_order_acquire)) {
            const int64_t nowUs = NowMicroseconds();
            if (nowUs - lastAbrCheckUs >= 1'500'000LL) {
                lastAbrCheckUs = nowUs;
                const size_t pending = streamWriter.PendingVideoPackets();
                const uint64_t curDropCount = streamWriter.VideoPacketsDropped();
                const bool hadDrop = (curDropCount > lastStreamDrops);
                lastStreamDrops = curDropCount;
                uint32_t newKbps = abrCtrl.CurrentKbps();
                bool isCongested = false;
                if (abrCtrl.Update(nowUs, pending, hadDrop, newKbps, isCongested)) {
                    if (encoder->UpdateBitrate(newKbps)) {
                        activeBitrateKbps_.store(newKbps, std::memory_order_relaxed);
                        LogLine(hadDrop || pending >= 50u ? "WARN" : "INFO",
                                "DynamicBitrate: CBR -> %u Kbps (safeCeiling=%u Kbps, pending=%zu).",
                                newKbps, abrCtrl.SafeCeilingKbps(), pending);
                    }
                }
                streamHealth_.store(static_cast<uint8_t>(isCongested ? StreamHealth::Congested : StreamHealth::Good),
                                    std::memory_order_release);
            }
        }

        const bool isBrb = wantStream && brbActive_.load(std::memory_order_acquire);
        if (isBrb != wasBrb) {
            wasBrb = isBrb;
            nextFrameDueUs = 0;
            encoder->ForceNextKeyframe();
        }
        if (isBrb) {
            if (!brbNv12Tex) {
                brbNv12Tex = CreateBrbStandbyNv12Texture(gpu.Device(), encCfg.width, encCfg.height);
            }
            if (nextFrameDueUs > 0) {
                brbPacerTimer.WaitUntilUs(nextFrameDueUs, stopRequested_);
                if (stopRequested_.load(std::memory_order_acquire)) break;
            }
            const int64_t nowUs = NowMicroseconds();
            nextFrameDueUs = (nextFrameDueUs > 0 && (nowUs - nextFrameDueUs) < (minFrameIntervalUs * 2))
                                 ? (nextFrameDueUs + minFrameIntervalUs)
                                 : (nowUs + minFrameIntervalUs);
            if (brbNv12Tex) {
                const int64_t elapsedUs = std::max<int64_t>(0, nowUs - sessionStartUs - totalPausedUs_.load(std::memory_order_relaxed));
                int64_t relPtsUs = elapsedUs;
                (void)cfrPacer.OnCapturedFrame(elapsedUs, relPtsUs);
                batchPackets.clear();
                if (encoder->EncodeFrame(brbNv12Tex.Get(), relPtsUs, batchPackets)) {
                    for (auto& pkt : batchPackets) {
                        ++totalEncodedPackets;
                        if (wantReplay || (wantStream && wantLocalFile)) {
                            auto sharedBuf = sharedVideoPool->MakeShared(std::move(pkt.data));
                            if (wantReplay) {
                                EncodedPacket rp{};
                                rp.sharedData = sharedBuf;
                                rp.ptsUs = pkt.ptsUs;
                                rp.dtsUs = pkt.dtsUs;
                                rp.keyframe = pkt.keyframe;
                                replayBuffer_.PushVideo(rp);
                            }
                            if (wantStream) {
                                EncodedPacket streamPkt{};
                                streamPkt.sharedData = sharedBuf;
                                streamPkt.ptsUs = pkt.ptsUs;
                                streamPkt.dtsUs = pkt.dtsUs;
                                streamPkt.keyframe = pkt.keyframe;
                                if (streamActive.load(std::memory_order_acquire) && !streamReconnecting.load(std::memory_order_acquire)) streamWriter.PushVideo(std::move(streamPkt));
                            }
                            if (wantLocalFile) {
                                pkt.sharedData = std::move(sharedBuf);
                                writer.PushVideo(std::move(pkt));
                            }
                        } else if (wantStream) {
                            if (streamActive.load(std::memory_order_acquire) && !streamReconnecting.load(std::memory_order_acquire)) streamWriter.PushVideo(std::move(pkt));
                        }
                    }
                    framesProcessed_.fetch_add(1, std::memory_order_relaxed);
                }
            }
            if (streamActive.load(std::memory_order_acquire) && !streamReconnecting.load(std::memory_order_acquire) && streamWriter.HasIoError()) {
                LogLine("WARN", "RecorderEngine: RTMPS connection dropped during BRB; starting auto-reconnect.");
                streamReconnecting.store(true, std::memory_order_release);
                streamHealth_.store(static_cast<uint8_t>(StreamHealth::Reconnecting), std::memory_order_release);
                priorStreamBytes += streamWriter.BytesWritten();
                priorStreamWritten += streamWriter.VideoPacketsWritten();
                streamWriter.Stop();
                reconnectAttempts = 0;
                nextReconnectUs = NowMicroseconds() + 3'000'000LL;
                SetStatus(L"Reconnecting to Live Server...");
            }
            const uint64_t brbFileBytes = wantLocalFile ? writer.BytesWritten() : (priorStreamBytes + streamWriter.BytesWritten());
            const uint64_t brbRateBytes = wantStream ? (priorStreamBytes + streamWriter.BytesWritten()) : brbFileBytes;
            const uint64_t brbDrops = (wantLocalFile ? writer.VideoPacketsDropped() : 0ULL) +
                                      (wantStream ? streamWriter.VideoPacketsDropped() : 0ULL);
            bytesWritten_.store(brbFileBytes, std::memory_order_relaxed);
            videoDrops_.store(brbDrops, std::memory_order_relaxed);
            const int64_t brbRateNowUs = NowMicroseconds();
            const int64_t brbRateDtUs = brbRateNowUs - lastRateSampleUs;
            if (brbRateDtUs >= 500'000LL) {
                const uint64_t deltaB = (brbRateBytes >= lastRateBytes) ? (brbRateBytes - lastRateBytes) : 0ULL;
                const double mbps = (static_cast<double>(deltaB) * 8.0) / static_cast<double>(brbRateDtUs);
                liveBitrateMbps_.store(mbps, std::memory_order_relaxed);
                lastRateSampleUs = brbRateNowUs;
                lastRateBytes = brbRateBytes;
            }
            continue;
        }

        CapturedFrame frame{};
        const uint32_t acquireTimeoutMs = (wantStream || cfrPacer.targetFps >= 60) ? 4u : 8u;
        const CaptureResult res = capture->AcquireFrame(acquireTimeoutMs, frame);

        ID3D11Texture2D* nv12Texture = nullptr;
        int64_t relPtsUs = 0;

        if (res == CaptureResult::Timeout) {
            if (wantStream && lastLiveNv12Ptr) {
                const int64_t nowUs = NowMicroseconds();
                const int64_t elapsedUs = std::max<int64_t>(0, nowUs - sessionStartUs - totalPausedUs_.load(std::memory_order_relaxed));
                if (cfrPacer.OnTimeout(elapsedUs, relPtsUs)) {
                    nv12Texture = lastLiveNv12Ptr;
                }
            }
            if (!nv12Texture) {
                continue;
            }
        } else if (res == CaptureResult::AccessLost) {
            const int64_t nowUs = NowMicroseconds();
            if (!inAccessLost) {
                inAccessLost = true;
                cropCache.hwnd = nullptr;
                converter.ClearInputViewCache();
                LogLine("INFO", "RecorderEngine: Capture access lost (Alt+Tab / display switch); keeping session alive while recovering...");
            }
            if ((nowUs - lastRecreateTryUs) >= 100'000LL) {
                lastRecreateTryUs = nowUs;
                if (capture->Recreate()) {
                    inAccessLost = false;
                    LogLine("INFO", "RecorderEngine: Capture recovered cleanly after Alt+Tab / display switch.");
                    continue;
                }
            }
            // Keep Facebook Live alive at exact 60 FPS CFR during Alt+Tab / UAC transitions using the
            // last converted NV12 frame (or BRB standby texture) instead of stalling or disconnecting.
            if (wantStream) {
                ID3D11Texture2D* holdTex = lastLiveNv12Ptr ? lastLiveNv12Ptr : brbNv12Tex.Get();
                if (holdTex) {
                    const int64_t elapsedUs = std::max<int64_t>(0, nowUs - sessionStartUs - totalPausedUs_.load(std::memory_order_relaxed));
                    if (cfrPacer.OnTimeout(elapsedUs, relPtsUs)) {
                        nv12Texture = holdTex;
                    }
                }
            }
            if (!nv12Texture) {
                Sleep(8);
                continue;
            }
        } else if (res == CaptureResult::Closed) {
            SetStatus(L"Stopped (target window closed)");
            break;
        } else if (res != CaptureResult::Frame) {
            SetStatus(L"Stopped (capture error)");
            break;
        } else {
            // Fresh captured frame arrived
            if (inAccessLost) {
                inAccessLost = false;
                LogLine("INFO", "RecorderEngine: Capture resumed cleanly.");
            }
            bool shouldEncode = true;
            if (wantStream) {
                const int64_t elapsedUs = std::max<int64_t>(
                    0, frame.timestampUs - sessionStartUs - totalPausedUs_.load(std::memory_order_relaxed));
                shouldEncode = cfrPacer.OnCapturedFrame(elapsedUs, relPtsUs);
            } else {
                if (nextFrameDueUs > 0 && frame.timestampUs < (nextFrameDueUs - jitterToleranceUs)) {
                    shouldEncode = false;
                } else {
                    if (nextFrameDueUs == 0 || (frame.timestampUs - nextFrameDueUs) > (minFrameIntervalUs * 2)) {
                        nextFrameDueUs = frame.timestampUs + minFrameIntervalUs;
                    } else {
                        nextFrameDueUs += minFrameIntervalUs;
                    }
                    relPtsUs = std::max<int64_t>(
                        0, frame.timestampUs - sessionStartUs - totalPausedUs_.load(std::memory_order_relaxed));
                }
            }

            if (!shouldEncode) {
                capture->ReleaseFrame();
                continue;
            }
            capture->PrepareFrameForEncode(frame);

            uint32_t cropX = 0, cropY = 0;
            uint32_t cropW = frame.width;
            uint32_t cropH = frame.height;
            HWND cropHwnd = nullptr;
            RECT cropMonRect{0, 0, 0, 0};
            if (windowMonitorFallback && fallbackWindowHwnd) {
                cropHwnd = fallbackWindowHwnd;
                cropMonRect = fallbackMonitorRect;
            } else if (gameCapturePtr && gameCapturePtr->UsingDxgi() && gameCapturePtr->TrackedWindow()) {
                cropHwnd = gameCapturePtr->TrackedWindow();
                cropMonRect = gameCapturePtr->ActiveMonitorRect();
            }
            if (cropHwnd) {
                const uint64_t winEpoch = GetWindowStateEpoch();
                const int64_t cropNowUs = frame.timestampUs;
                const bool cacheHit = (cropCache.hwnd == cropHwnd &&
                                       cropCache.monRect.left == cropMonRect.left &&
                                       cropCache.monRect.top == cropMonRect.top &&
                                       cropCache.monRect.right == cropMonRect.right &&
                                       cropCache.monRect.bottom == cropMonRect.bottom &&
                                       cropCache.frameW == frame.width &&
                                       cropCache.frameH == frame.height &&
                                       cropCache.epoch == winEpoch &&
                                       (cropNowUs - cropCache.lastCheckUs) < 500'000LL);
                if (!cacheHit) {
                    cropCache.hwnd = cropHwnd;
                    cropCache.monRect = cropMonRect;
                    cropCache.frameW = frame.width;
                    cropCache.frameH = frame.height;
                    cropCache.epoch = winEpoch;
                    cropCache.lastCheckUs = cropNowUs;
                    cropCache.valid = computeWindowCropOnMonitor(
                        cropHwnd, cropMonRect, frame.width, frame.height,
                        cropCache.x, cropCache.y, cropCache.w, cropCache.h);
                }
                if (cropCache.valid) {
                    cropX = cropCache.x; cropY = cropCache.y; cropW = cropCache.w; cropH = cropCache.h;
                }
            }
            nv12Texture = converter.Convert(frame.texture, cropW, cropH, frame.persistentTexture, cropX, cropY);
            // Release DXGI/WGC desktop surface IMMEDIATELY after GPU BGRA->NV12 conversion (before encoding)
            // so the desktop compositor is never blocked while AMF/NVENC encodes.
            capture->ReleaseFrame();
            if (nv12Texture) {
                uniqueFrames_.fetch_add(1, std::memory_order_relaxed);
                if (wantStream) {
                    lastLiveNv12Ptr = nv12Texture;
                }
            }
        }
        if (nv12Texture) {
            batchPackets.clear();
            const int64_t encStartUs = NowMicroseconds();
            const bool encOk = encoder->EncodeFrame(nv12Texture, relPtsUs, batchPackets);
            const double encMs = static_cast<double>(std::max<int64_t>(0, NowMicroseconds() - encStartUs)) * 0.001;
            emaEncodeMs = (emaEncodeMs <= 0.001) ? encMs : (emaEncodeMs * 0.85 + encMs * 0.15);
            liveEncodeMs_.store(emaEncodeMs, std::memory_order_relaxed);
            if (encOk) {
                for (auto& pkt : batchPackets) {
                    if (totalEncodedPackets == 0) {
                        LogLine("INFO", "First encoded video packet (%zu bytes, key=%d).",
                                pkt.data.size(), pkt.keyframe ? 1 : 0);
                    }
                    ++totalEncodedPackets;
                    if (wantReplay || (wantStream && wantLocalFile)) {
                        auto sharedBuf = sharedVideoPool->MakeShared(std::move(pkt.data));
                        if (wantReplay) {
                            EncodedPacket rp{};
                            rp.sharedData = sharedBuf;
                            rp.ptsUs = pkt.ptsUs;
                            rp.dtsUs = pkt.dtsUs;
                            rp.keyframe = pkt.keyframe;
                            replayBuffer_.PushVideo(rp);
                        }
                        if (wantStream) {
                            EncodedPacket streamPkt{};
                            streamPkt.sharedData = sharedBuf;
                            streamPkt.ptsUs = pkt.ptsUs;
                            streamPkt.dtsUs = pkt.dtsUs;
                            streamPkt.keyframe = pkt.keyframe;
                            if (streamActive.load(std::memory_order_acquire) && !streamReconnecting.load(std::memory_order_acquire)) {
                                streamWriter.PushVideo(std::move(streamPkt));
                            }
                        }
                        if (wantLocalFile) {
                            pkt.sharedData = std::move(sharedBuf);
                            writer.PushVideo(std::move(pkt));
                        }
                    } else if (wantStream) {
                        if (streamActive.load(std::memory_order_acquire) && !streamReconnecting.load(std::memory_order_acquire)) {
                            streamWriter.PushVideo(std::move(pkt));
                        }
                    } else {
                        writer.PushVideo(std::move(pkt));
                    }
                }
            }
            framesProcessed_.fetch_add(1, std::memory_order_relaxed);
            if (streamActive.load(std::memory_order_acquire) && !streamReconnecting.load(std::memory_order_acquire) && streamWriter.HasIoError()) {
                LogLine("WARN", "RecorderEngine: RTMPS connection dropped; starting auto-reconnect.");
                streamReconnecting.store(true, std::memory_order_release);
                streamHealth_.store(static_cast<uint8_t>(StreamHealth::Reconnecting), std::memory_order_release);
                priorStreamBytes += streamWriter.BytesWritten();
                priorStreamWritten += streamWriter.VideoPacketsWritten();
                streamWriter.Stop();
                reconnectAttempts = 0;
                nextReconnectUs = NowMicroseconds() + 3'000'000LL;
                SetStatus(L"Reconnecting to Live Server...");
            }
            const uint64_t curFileBytes = wantLocalFile ? writer.BytesWritten() : (priorStreamBytes + streamWriter.BytesWritten());
            // When streaming (including Live + Rec), measure bitrate from the live RTMPS socket
            // rather than local fragmented MP4 disk flushes so telemetry reflects true network CBR.
            const uint64_t curRateBytes = wantStream ? (priorStreamBytes + streamWriter.BytesWritten()) : curFileBytes;
            const uint64_t curDrops = (wantLocalFile ? writer.VideoPacketsDropped() : 0ULL) +
                                      (wantStream ? streamWriter.VideoPacketsDropped() : 0ULL);
            bytesWritten_.store(curFileBytes, std::memory_order_relaxed);
            videoDrops_.store(curDrops, std::memory_order_relaxed);
            const int64_t rateNowUs = NowMicroseconds();
            const int64_t rateDtUs = rateNowUs - lastRateSampleUs;
            if (rateDtUs >= 1'000'000LL) {
                const uint64_t curFrames = framesProcessed_.load(std::memory_order_relaxed);
                const uint64_t curUnique = uniqueFrames_.load(std::memory_order_relaxed);
                const double sec = static_cast<double>(rateDtUs) / 1'000'000.0;
                const uint64_t deltaB = (curRateBytes >= lastRateBytes) ? (curRateBytes - lastRateBytes) : 0ULL;
                const uint64_t deltaF = (curFrames >= lastRateFrames) ? (curFrames - lastRateFrames) : 0ULL;
                const uint64_t deltaU = (curUnique >= lastRateUnique) ? (curUnique - lastRateUnique) : 0ULL;
                const double mbps = (static_cast<double>(deltaB) * 8.0) / static_cast<double>(rateDtUs);
                const double encFps = static_cast<double>(deltaF) / sec;
                const double capFps = static_cast<double>(deltaU) / sec;
                const double prev = liveBitrateMbps_.load(std::memory_order_relaxed);
                const double smoothedMbps = (prev > 0.01) ? (prev * 0.4 + mbps * 0.6) : mbps;
                liveBitrateMbps_.store(smoothedMbps, std::memory_order_relaxed);
                liveEncodedFps_.store(encFps, std::memory_order_relaxed);
                liveUniqueFps_.store(capFps, std::memory_order_relaxed);
                if (wantStream && (rateNowUs - lastDiagLogUs) >= 10'000'000LL) {
                    lastDiagLogUs = rateNowUs;
                    LogLine("INFO", "Live Telemetry: enc=%.1f fps, cap=%.1f fps, encode=%.2f ms, bitrate=%.2f Mbps, drops=%llu",
                            encFps, capFps, emaEncodeMs, smoothedMbps,
                            static_cast<unsigned long long>(videoDrops_.load(std::memory_order_relaxed)));
                }
                lastRateSampleUs = rateNowUs;
                lastRateBytes = curRateBytes;
                lastRateFrames = curFrames;
                lastRateUnique = curUnique;
            }
        }

    }

    batchPackets.clear();
    encoder->Flush(batchPackets);
    for (auto& pkt : batchPackets) {
        ++totalEncodedPackets;
        if (wantStream && wantLocalFile) {
            auto sharedBuf = sharedVideoPool->MakeShared(std::move(pkt.data));
            pkt.sharedData = sharedBuf;
            EncodedPacket streamPkt{};
            streamPkt.sharedData = std::move(sharedBuf);
            streamPkt.ptsUs = pkt.ptsUs;
            streamPkt.dtsUs = pkt.dtsUs;
            streamPkt.keyframe = pkt.keyframe;
            if (streamActive.load(std::memory_order_acquire) && !streamReconnecting.load(std::memory_order_acquire)) streamWriter.PushVideo(std::move(streamPkt));
            writer.PushVideo(std::move(pkt));
        } else if (wantStream) {
            if (streamActive.load(std::memory_order_acquire) && !streamReconnecting.load(std::memory_order_acquire)) streamWriter.PushVideo(std::move(pkt));
        } else {
            writer.PushVideo(std::move(pkt));
        }
    }

    sysAudio.Stop();
    micAudio.Stop();
    encoder->SetVideoBufferAcquirer(nullptr);
    if (wantStream) streamWriter.Stop();
    if (wantLocalFile) writer.Stop();
    bytesWritten_.store(wantLocalFile ? writer.BytesWritten() : (priorStreamBytes + streamWriter.BytesWritten()), std::memory_order_relaxed);
    videoDrops_.store((wantLocalFile ? writer.VideoPacketsDropped() : 0ULL) +
                      (wantStream ? streamWriter.VideoPacketsDropped() : 0ULL),
                      std::memory_order_relaxed);

    LogLine("INFO", "=== Session End: frames=%llu (unique=%llu, avgEnc=%.2f ms), encoded=%llu, written=%llu, bytes=%llu ===",
            static_cast<unsigned long long>(framesProcessed_.load()),
            static_cast<unsigned long long>(uniqueFrames_.load()),
            emaEncodeMs,
            static_cast<unsigned long long>(totalEncodedPackets),
            static_cast<unsigned long long>(wantLocalFile ? writer.VideoPacketsWritten() : (priorStreamWritten + streamWriter.VideoPacketsWritten())),
            static_cast<unsigned long long>(bytesWritten_.load()));

    if (stopRequested_.load(std::memory_order_acquire) && !autoStopped) {
        SetStatus(L"Saved cleanly");
    }

    sysPeak_.store(0.0f, std::memory_order_relaxed);
    micPeak_.store(0.0f, std::memory_order_relaxed);
    streaming_.store(false, std::memory_order_release);
    brbActive_.store(false, std::memory_order_release);
    replayActive_.store(false, std::memory_order_release);
    replayBuffer_.Clear();
    streamHealth_.store(static_cast<uint8_t>(StreamHealth::Good), std::memory_order_release);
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
