#pragma once

#include <atomic>
#include <mutex>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

namespace fr {

// Probes the container duration of a media file in seconds using FFmpeg.
bool ProbeVideoDurationSec(const std::string& inputPath, double& outDurationSec);

// Performs a lossless stream-copy trim [startSec, endSec] using FFmpeg libavformat
// with zero re-encoding (adds +faststart for MP4 outputs).
bool LosslessTrimVideo(const std::string& inputPath,
                       const std::string& outputPath,
                       double startSec,
                       double endSec,
                       std::string& outError,
                       uint64_t& outBytes);

// Lightweight FFmpeg video frame decoder for live frame-scrubbing previews.
// Keeps the demuxer and decoder open across scrubs; call Close() before renaming/replacing the file.
class VideoFramePreviewer {
public:
    VideoFramePreviewer() = default;
    ~VideoFramePreviewer();

    VideoFramePreviewer(const VideoFramePreviewer&) = delete;
    VideoFramePreviewer& operator=(const VideoFramePreviewer&) = delete;

    bool Open(const std::string& inputPath, bool useGpuScaler = true);
    void Close();

    // Seeks to `targetSec`, decodes the nearest video frame, and writes a top-down 32-bit BGRA
    // image scaled proportionally to fit inside `maxW x maxH`.
    bool DecodeFrameAt(double targetSec,
                       int maxW,
                       int maxH,
                       std::vector<uint8_t>& outBgra,
                       int& outW,
                       int& outH);

    // Seeks to `targetSec`, decodes the nearest video frame, and outputs its timestamp in `outFrameSec`.
    bool SeekAndDecode(double targetSec,
                       int maxW,
                       int maxH,
                       std::vector<uint8_t>& outBgra,
                       int& outW,
                       int& outH,
                       double& outFrameSec);

    // Decodes sequentially from the current decoder position without seeking.
    // Advances until a frame at or after `minTargetSec` is reached (skipping intermediate high-FPS frames).
    bool DecodeNextFrame(double minTargetSec,
                         int maxW,
                         int maxH,
                         std::vector<uint8_t>& outBgra,
                         int& outW,
                         int& outH,
                         double& outFrameSec);

private:
    void* fmtCtx_ = nullptr;
    void* decCtx_ = nullptr;
    void* frame_ = nullptr;
    void* pkt_ = nullptr;
    void* gpuScaler_ = nullptr;
    bool useGpuScaler_ = true;
    int videoStreamIdx_ = -1;
};

// Lightweight WASAPI + FFmpeg audio playback engine for Trim Studio preview.
class ClipAudioPlayer {
public:
    ClipAudioPlayer() = default;
    ~ClipAudioPlayer();

    ClipAudioPlayer(const ClipAudioPlayer&) = delete;
    ClipAudioPlayer& operator=(const ClipAudioPlayer&) = delete;

    void Start(const std::string& inputPath, double startSec, double endSec, bool muted);
    void Stop();
    void SetMuted(bool muted) noexcept { muted_.store(muted, std::memory_order_relaxed); }
    bool IsMuted() const noexcept { return muted_.load(std::memory_order_relaxed); }
    // Returns QPC-extrapolated WASAPI IAudioClock playback position in seconds, or < 0 if unavailable.
    double GetPlaybackSec() const noexcept;

private:
    std::mutex lifecycleMutex_;
    std::thread worker_;
    std::atomic<bool> stopFlag_{false};
    std::atomic<bool> muted_{false};
    std::atomic<double> clockAnchorSec_{-1.0};
    std::atomic<int64_t> clockAnchorQpcUs_{0};
};


// Decodes a representative 32-bit BGRA thumbnail (~10% into the clip) and probes duration in seconds.
bool ExtractVideoThumbnailAndDuration(const std::string& inputPath,
                                      int maxW,
                                      int maxH,
                                      std::vector<uint8_t>& outBgra,
                                      int& outW,
                                      int& outH,
                                      double& outDurationSec);

// Extracts normalized [0.0..1.0] audio amplitude peaks across `numBins` evenly spaced timeline buckets.
// Returns false if the file has no audio stream or cannot be decoded.
bool ExtractAudioWaveformPeaks(const std::string& inputPath,
                               int numBins,
                               std::vector<float>& outPeaks,
                               const std::atomic<bool>* cancelFlag = nullptr);

}  // namespace fr
