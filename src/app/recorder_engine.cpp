#include "app/recorder_engine.h"

#include "audio/wasapi_capture.h"
#include "capture/dxgi_capture.h"
#include "capture/game_watcher.h"
#include "capture/wgc_capture.h"
#include "encode/encoder_factory.h"
#include "gpu/color_convert.h"
#include "mux/async_writer.h"
#include "util/clock.h"

#include <winrt/base.h>

#include <algorithm>
#include <memory>
#include <vector>

namespace fr {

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

    framesProcessed_.store(0, std::memory_order_relaxed);
    bytesWritten_.store(0, std::memory_order_relaxed);
    videoDrops_.store(0, std::memory_order_relaxed);
    audioDrops_.store(0, std::memory_order_relaxed);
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
    running_.store(false, std::memory_order_release);
}

RecorderStats RecorderEngine::GetStats() const {
    RecorderStats stats{};
    stats.recording = running_.load(std::memory_order_acquire);
    stats.framesProcessed = framesProcessed_.load(std::memory_order_relaxed);
    stats.bytesWritten = bytesWritten_.load(std::memory_order_relaxed);
    stats.videoDrops = videoDrops_.load(std::memory_order_relaxed);
    stats.audioDrops = audioDrops_.load(std::memory_order_relaxed);

    const int64_t startUs = startTimeUs_.load(std::memory_order_relaxed);
    if (stats.recording && startUs > 0) {
        const int64_t nowUs = NowMicroseconds();
        stats.elapsedSec = std::max(0.0, static_cast<double>(nowUs - startUs) / 1'000'000.0);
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

    auto finishWithError = [&](const std::wstring& msg) {
        SetStatus(msg);
        running_.store(false, std::memory_order_release);
        winrt::uninit_apartment();
    };

    D3DContext gpu;
    if (!gpu.Initialize(config.adapterIndex)) {
        finishWithError(L"Error: Failed to initialize Direct3D 11.");
        return;
    }

    std::unique_ptr<ICaptureSource> capture;
    if (config.mode == CaptureMode::Fullscreen) {
        auto dxgi = std::make_unique<DxgiCapture>();
        if (!dxgi->Initialize(gpu, config.monitorIndex)) {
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

    const uint32_t outW = config.outWidth > 0 ? config.outWidth : capture->Width();
    const uint32_t outH = config.outHeight > 0 ? config.outHeight : capture->Height();

    ColorConverter converter;
    if (!converter.Initialize(gpu, outW, outH)) {
        finishWithError(L"Error: Hardware BGRA->NV12 converter failed.");
        return;
    }

    EncodeConfig encCfg{};
    encCfg.width = converter.OutputWidth();
    encCfg.height = converter.OutputHeight();
    encCfg.fpsNum = std::max(1u, config.fps);
    encCfg.fpsDen = 1;
    encCfg.bitrateKbps = std::max(1000u, config.bitrateKbps);
    encCfg.codec = config.codec;
    encCfg.lowLatency = true;

    auto encoder = CreateHardwareEncoder(gpu, encCfg);
    if (!encoder) {
        finishWithError(L"Error: No hardware encoder available for selected codec.");
        return;
    }

    AsyncWriter writer;
    WasapiCapture audioCapture;

    WriterConfig wCfg{};
    wCfg.outputPath = config.outputPath;
    wCfg.video = encCfg;
    wCfg.enableAudio = config.enableAudio;

    if (config.enableAudio) {
        if (audioCapture.Start(true, writer.AudioQueue())) {
            wCfg.audio = audioCapture.Format();
        } else {
            wCfg.enableAudio = false;
        }
    }

    if (!writer.Start(wCfg)) {
        audioCapture.Stop();
        finishWithError(L"Error: Failed to open output file.");
        return;
    }

    MmcssGuard mmcss(L"Capture");
    startTimeUs_.store(NowMicroseconds(), std::memory_order_relaxed);
    SetStatus(L"Recording");

    std::vector<EncodedPacket> batchPackets;
    batchPackets.reserve(8);

    while (!stopRequested_.load(std::memory_order_acquire)) {
        CapturedFrame frame{};
        const CaptureResult res = capture->AcquireFrame(16, frame);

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

        ID3D11Texture2D* nv12Texture = converter.Convert(frame.texture, frame.width, frame.height);
        if (nv12Texture) {
            batchPackets.clear();
            if (encoder->EncodeFrame(nv12Texture, frame.timestampUs, batchPackets)) {
                for (auto& pkt : batchPackets) {
                    writer.PushVideo(std::move(pkt));
                }
            }
            framesProcessed_.fetch_add(1, std::memory_order_relaxed);
            bytesWritten_.store(writer.BytesWritten(), std::memory_order_relaxed);
            videoDrops_.store(writer.VideoPacketsDropped(), std::memory_order_relaxed);
            audioDrops_.store(audioCapture.DroppedChunks(), std::memory_order_relaxed);
        }

        capture->ReleaseFrame();
    }

    batchPackets.clear();
    encoder->Flush(batchPackets);
    for (auto& pkt : batchPackets) {
        writer.PushVideo(std::move(pkt));
    }

    audioCapture.Stop();
    writer.Stop();

    bytesWritten_.store(writer.BytesWritten(), std::memory_order_relaxed);
    videoDrops_.store(writer.VideoPacketsDropped(), std::memory_order_relaxed);
    audioDrops_.store(audioCapture.DroppedChunks(), std::memory_order_relaxed);

    if (stopRequested_.load(std::memory_order_acquire)) {
        SetStatus(L"Saved cleanly");
    }

    running_.store(false, std::memory_order_release);
    winrt::uninit_apartment();
}

}  // namespace fr
