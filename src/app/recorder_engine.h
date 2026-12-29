#pragma once

#include "audio/wasapi_capture.h"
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

enum class OutputMode : uint8_t {
    RecordLocal = 0,
    LiveStream = 1,
    StreamAndRecord = 2,
};

enum class StreamHealth : uint8_t {
    Good = 0,
    Congested = 1,
    Reconnecting = 2,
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
    bool separateAudioTracks = false;
    bool startMicMuted = false;
    int cleanMicMode = 2;
    int micBoostDb = 0;
    std::wstring sysAudioDeviceId;
    std::wstring micAudioDeviceId;
    uint32_t audioBitrateKbps = 96;
    int32_t audioSyncOffsetMs = 0;
    float systemVolume = 1.0f;  // 0.0 .. 1.5
    float micVolume = 1.0f;     // 0.0 .. 1.5

    uint32_t outWidth = 0;
    uint32_t outHeight = 0;
    uint32_t fps = 60;
    RateControlMode rateControl = RateControlMode::QVBR;
    uint32_t bitrateKbps = 15000;
    uint32_t qp = 21;
    VideoCodec codec = VideoCodec::HEVC;
    EncoderPreset encoderPreset = EncoderPreset::Auto;
    EncoderBackend encoderBackend = EncoderBackend::Auto;

    uint32_t autoStopSeconds = 0;  // 0 = disabled
    uint64_t autoStopBytes = 0;    // 0 = disabled

    OutputMode outputMode = OutputMode::RecordLocal;
    uint32_t streamBitrateKbps = 4500;
    bool dynamicBitrate = true;
    bool streamAudioDucking = true;
    bool enableReplayBuffer = false;
    uint32_t replayDurationSec = 30;
    std::wstring brbImagePath;
    std::string streamUrl;
    std::string outputPath;
};

struct RecorderStats {
    bool recording = false;
    bool streaming = false;
    bool brbActive = false;
    StreamHealth streamHealth = StreamHealth::Good;
    uint32_t activeBitrateKbps = 0;
    bool paused = false;
    uint64_t framesProcessed = 0;
    uint64_t uniqueFrames = 0;
    double elapsedSec = 0.0;
    double avgFps = 0.0;
    double uniqueFps = 0.0;
    double encodeMs = 0.0;
    double bitrateMbps = 0.0;
    bool micMuted = false;
    uint64_t bytesWritten = 0;
    uint64_t videoDrops = 0;
    uint64_t audioDrops = 0;
    float sysAudioLevel = 0.0f;
    float micAudioLevel = 0.0f;
    std::wstring statusText;
};

class RecorderEngine {
public:
    ~RecorderEngine();

    bool Start(const RecorderConfig& config);
    void Stop();

    bool TogglePause();
    bool ToggleBrb();
    bool SaveReplay(const std::string& outputPath);

    // Live volume adjustment while recording (lock-free atomics).
    void SetSystemVolume(float gain) noexcept { systemGain_.store(gain, std::memory_order_relaxed); }
    void SetMicVolume(float gain) noexcept { micGain_.store(gain, std::memory_order_relaxed); }
    void SetMicMuted(bool muted) noexcept { micMuted_.store(muted, std::memory_order_release); }
    bool IsMicMuted() const noexcept { return micMuted_.load(std::memory_order_acquire); }

    bool IsRecording() const noexcept { return running_.load(std::memory_order_acquire); }
    bool IsStreaming() const noexcept { return streaming_.load(std::memory_order_acquire); }
    bool IsBrbActive() const noexcept { return brbActive_.load(std::memory_order_acquire); }
    bool IsReplayBufferActive() const noexcept { return replayActive_.load(std::memory_order_acquire); }
    bool IsPaused() const noexcept { return paused_.load(std::memory_order_acquire); }
    RecorderStats GetStats() const;

private:
    void WorkerMain(RecorderConfig config);
    void SetStatus(const std::wstring& text);

    std::thread worker_;
    std::atomic<bool> running_{false};
    std::atomic<bool> streaming_{false};
    std::atomic<bool> brbActive_{false};
    std::atomic<uint8_t> streamHealth_{0};
    std::atomic<uint32_t> activeBitrateKbps_{0};
    std::atomic<bool> stopRequested_{false};
    std::atomic<bool> paused_{false};

    std::atomic<uint64_t> framesProcessed_{0};
    std::atomic<uint64_t> uniqueFrames_{0};
    std::atomic<uint64_t> bytesWritten_{0};
    std::atomic<uint64_t> videoDrops_{0};
    std::atomic<uint64_t> audioDrops_{0};
    std::atomic<int64_t> startTimeUs_{0};
    std::atomic<int64_t> pauseStartUs_{0};
    std::atomic<int64_t> totalPausedUs_{0};

    std::atomic<float> systemGain_{1.0f};
    std::atomic<float> micGain_{1.0f};
    std::atomic<bool> micMuted_{false};
    std::atomic<double> liveBitrateMbps_{0.0};
    std::atomic<double> liveEncodedFps_{0.0};
    std::atomic<double> liveUniqueFps_{0.0};
    std::atomic<double> liveEncodeMs_{0.0};
    std::atomic<float> sysPeak_{0.0f};
    std::atomic<float> micPeak_{0.0f};

    mutable std::mutex statusMutex_;
    std::wstring statusText_ = L"Idle";

    ReplayBuffer replayBuffer_;
    std::atomic<bool> replayActive_{false};
    mutable std::mutex replayMetaMutex_;
    EncodeConfig activeEncodeCfg_{};
    AudioFormat activeAudioFmt_{};
    uint32_t activeAudioBitrateKbps_ = 96;
    bool activeHasAudio_ = false;
};

}  // namespace fr
