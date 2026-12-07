#pragma once

#include "audio/wasapi_capture.h"
#include "encode/video_encoder.h"
#include "gpu/d3d_context.h"

#include <Windows.h>

#include <atomic>
#include <cstdint>
#include <deque>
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
    int displayAdapterIndex = -1;  // Explicit DXGI adapter owning the selected monitor (-1 = auto)
    int encodeAdapterIndex = -1;   // -1 = Auto/dedicated GPU, >=0 = user-toggled GPU
    uint32_t monitorIndex = 0;
    HWND targetWindow = nullptr;
    bool captureCursor = true;

    bool enableSystemAudio = true;
    bool enableMic = false;
    bool cleanMic = true;
    bool gameAudioOnly = false;    // Per-app WASAPI Process Loopback
    bool splitAudioTracks = false;
    std::wstring sysAudioDeviceId;
    std::wstring micAudioDeviceId;
    uint32_t audioBitrateKbps = 96;
    float systemVolume = 1.0f;  // 0.0 .. 1.5
    float micVolume = 1.0f;     // 0.0 .. 1.5

    uint32_t outWidth = 0;
    uint32_t outHeight = 0;
    uint32_t fps = 60;
    RateControlMode rateControl = RateControlMode::QVBR;
    uint32_t bitrateKbps = 15000;
    uint32_t qp = 21;
    VideoCodec codec = VideoCodec::HEVC;
    bool tenBitHevc = false;

    uint32_t autoStopSeconds = 0;      // 0 = disabled
    uint64_t autoStopBytes = 0;        // 0 = disabled
    uint32_t replayBufferSeconds = 0;  // 0 = normal recording, >0 = RAM-only Instant Replay buffer

    std::string outputPath;
};

struct RecorderStats {
    bool recording = false;
    bool paused = false;
    bool replayMode = false;
    uint64_t framesProcessed = 0;
    double elapsedSec = 0.0;
    double avgFps = 0.0;
    uint64_t bytesWritten = 0;  // Disk bytes written in normal mode, or RAM buffer bytes in Replay mode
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

    // Snapshots the RAM Replay Buffer and writes the last `replayBufferSeconds` to `clipPath`.
    // Returns true if the clip was written cleanly, and sets `outBytes` to the saved size.
    bool SaveReplayClip(const std::string& clipPath, uint64_t& outBytes);

    // Live volume adjustment while recording (lock-free atomics).
    void SetSystemVolume(float gain) noexcept { systemGain_.store(gain, std::memory_order_relaxed); }
    void SetMicVolume(float gain) noexcept { micGain_.store(gain, std::memory_order_relaxed); }

    bool IsRecording() const noexcept { return running_.load(std::memory_order_acquire); }
    bool IsPaused() const noexcept { return paused_.load(std::memory_order_acquire); }
    bool IsReplayMode() const noexcept { return replayMode_.load(std::memory_order_acquire); }
    RecorderStats GetStats() const;

private:
    void WorkerMain(RecorderConfig config);
    void SetStatus(const std::wstring& text);
    void PushReplayVideo(const EncodedPacket& pkt, uint32_t windowSec);
    void PushReplayAudio(const AudioChunk& chunk, uint32_t windowSec);

    std::thread worker_;
    std::atomic<bool> running_{false};
    std::atomic<bool> stopRequested_{false};
    std::atomic<bool> paused_{false};
    std::atomic<bool> replayMode_{false};

    std::atomic<uint64_t> framesProcessed_{0};
    std::atomic<uint64_t> bytesWritten_{0};
    std::atomic<uint64_t> videoDrops_{0};
    std::atomic<uint64_t> audioDrops_{0};
    std::atomic<int64_t> startTimeUs_{0};
    std::atomic<int64_t> pauseStartUs_{0};
    std::atomic<int64_t> totalPausedUs_{0};

    std::atomic<float> systemGain_{1.0f};
    std::atomic<float> micGain_{1.0f};
    std::atomic<float> sysPeak_{0.0f};
    std::atomic<float> micPeak_{0.0f};

    mutable std::mutex statusMutex_;
    std::wstring statusText_ = L"Idle";

    // RAM-only Instant Replay ring buffer
    mutable std::mutex replayMutex_;
    std::deque<EncodedPacket> replayVideo_;
    std::deque<AudioChunk> replayAudio_;
    uint64_t replayBytes_ = 0;
    EncodeConfig replayEncCfg_{};
    AudioFormat replayAudioFmt_{};
    uint32_t replayAudioBitrateKbps_ = 96;
    bool replayHasAudio_ = false;
    uint32_t replayWindowSec_ = 0;
};

}  // namespace fr
