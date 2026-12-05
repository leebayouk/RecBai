#pragma once

#include "encode/video_encoder.h"
#include "gpu/d3d_context.h"
#include "mux/replay_buffer.h"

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

    bool enableSystemAudio = true;
    bool enableMic = false;
    uint32_t audioBitrateKbps = 192;
    float systemVolume = 1.0f;  // 0.0 .. 1.5
    float micVolume = 1.0f;     // 0.0 .. 1.5

    uint32_t outWidth = 0;
    uint32_t outHeight = 0;
    uint32_t fps = 60;
    RateControlMode rateControl = RateControlMode::CQP;
    uint32_t bitrateKbps = 15000;
    uint32_t qp = 21;
    VideoCodec codec = VideoCodec::HEVC;

    bool writeRecordingFile = true;
    bool enableReplayBuffer = false;
    uint32_t replaySeconds = 60;

    std::string outputPath;
};

struct RecorderStats {
    bool recording = false;
    bool paused = false;
    bool replayActive = false;
    uint64_t framesProcessed = 0;
    double elapsedSec = 0.0;
    double avgFps = 0.0;
    uint64_t bytesWritten = 0;
    uint64_t replayBytes = 0;
    uint64_t videoDrops = 0;
    uint64_t audioDrops = 0;
    float sysAudioLevel = 0.0f;
    float micAudioLevel = 0.0f;
    std::wstring statusText;
};

class RecorderEngine {
public:
    ~RecorderEngine();

    static bool ProbeGpu(uint32_t adapterIndex, AdapterInfo& outInfo);

    bool Start(const RecorderConfig& config);
    void Stop();

    bool TogglePause();
    bool SaveReplay(const std::string& clipOutputPath);

    // Live volume adjustment while recording (lock-free atomics).
    void SetSystemVolume(float gain) noexcept { systemGain_.store(gain, std::memory_order_relaxed); }
    void SetMicVolume(float gain) noexcept { micGain_.store(gain, std::memory_order_relaxed); }

    bool IsRecording() const noexcept { return running_.load(std::memory_order_acquire); }
    bool IsPaused() const noexcept { return paused_.load(std::memory_order_acquire); }
    RecorderStats GetStats() const;

private:
    void SetStatus(const std::wstring& text);
    void WorkerMain(RecorderConfig config);

    std::atomic<bool> running_{false};
    std::atomic<bool> stopRequested_{false};
    std::atomic<bool> paused_{false};
    std::atomic<bool> replayActive_{false};

    std::atomic<float> systemGain_{1.0f};
    std::atomic<float> micGain_{1.0f};
    std::atomic<float> sysPeak_{0.0f};
    std::atomic<float> micPeak_{0.0f};

    std::atomic<uint64_t> framesProcessed_{0};
    std::atomic<int64_t> startTimeUs_{0};
    std::atomic<int64_t> pauseStartUs_{0};
    std::atomic<int64_t> totalPausedUs_{0};
    std::atomic<uint64_t> bytesWritten_{0};
    std::atomic<uint64_t> videoDrops_{0};
    std::atomic<uint64_t> audioDrops_{0};

    ReplayBuffer replayBuffer_;

    mutable std::mutex statusMutex_;
    std::wstring statusText_ = L"Idle";

    std::thread worker_;
};

}  // namespace fr
