#pragma once

#include "encode/video_encoder.h"
#include "gpu/d3d_context.h"

#include <Windows.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>

namespace fr {

enum class CaptureMode {
    Fullscreen,
    Game,
    Window,
};

struct RecorderConfig {
    CaptureMode mode = CaptureMode::Fullscreen;
    uint32_t adapterIndex = 0;
    uint32_t monitorIndex = 0;
    HWND targetWindow = nullptr;
    bool captureCursor = true;
    bool enableAudio = true;

    uint32_t outWidth = 0;   // 0 = match source width
    uint32_t outHeight = 0;  // 0 = match source height
    uint32_t fps = 60;
    uint32_t bitrateKbps = 15000;
    VideoCodec codec = VideoCodec::H264;

    std::string outputPath;
};

struct RecorderStats {
    bool recording = false;
    uint64_t framesProcessed = 0;
    double elapsedSec = 0.0;
    double avgFps = 0.0;
    uint64_t bytesWritten = 0;
    uint64_t videoDrops = 0;
    uint64_t audioDrops = 0;
    std::wstring statusText;
};

// Runs the zero-copy D3D11 capture -> NV12 -> hardware encode -> async write pipeline
// on a dedicated MMCSS background thread so the Win32 UI stays completely responsive.
class RecorderEngine {
public:
    ~RecorderEngine();

    // Probes primary GPU name and vendor once for display in the UI.
    static bool ProbeGpu(uint32_t adapterIndex, AdapterInfo& outInfo);

    bool Start(const RecorderConfig& config);
    void Stop();

    bool IsRecording() const noexcept { return running_.load(std::memory_order_acquire); }
    RecorderStats GetStats() const;

private:
    void SetStatus(const std::wstring& text);
    void WorkerMain(RecorderConfig config);

    std::atomic<bool> running_{false};
    std::atomic<bool> stopRequested_{false};

    std::atomic<uint64_t> framesProcessed_{0};
    std::atomic<int64_t> startTimeUs_{0};
    std::atomic<uint64_t> bytesWritten_{0};
    std::atomic<uint64_t> videoDrops_{0};
    std::atomic<uint64_t> audioDrops_{0};

    mutable std::mutex statusMutex_;
    std::wstring statusText_ = L"Idle";

    std::thread worker_;
};

}  // namespace fr
