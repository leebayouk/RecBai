#pragma once

#include <atomic>
#include <mutex>
#include <cstdint>
#include <functional>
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

// Evaluates whether a demuxed packet should be kept during lossless stream-copy trim.
// Uses DTS for the loop-exit check with a 0.25s reorder grace window so trailing B-frames
// (whose PTS is still inside [baseSec, endSec]) and interleaved audio are never prematurely cut off.
inline bool ShouldKeepTrimPacket(double pktSec,
                                 double dtsSec,
                                 double baseSec,
                                 double endSec,
                                 bool isVideo,
                                 bool hasVideo,
                                 bool& outBreakLoop) noexcept {
    outBreakLoop = false;
    if (pktSec < baseSec - 0.005) {
        return false;
    }
    if (pktSec > endSec + 0.02) {
        if ((!hasVideo || isVideo) && dtsSec > endSec + 0.25) {
            outBreakLoop = true;
        }
        return false;
    }
    return true;
}

// Picks a non-colliding filename stem for Save Copy: tries `baseStem`, then `_trim`..`_trim99`,
// and finally `_trim_<fallbackSuffix>` so Save Copy never overwrites an existing recording.
inline std::wstring PickUniqueCopyStem(const std::wstring& dir,
                                       const std::wstring& baseStem,
                                       const std::wstring& ext,
                                       uint64_t fallbackSuffix,
                                       const std::function<bool(const std::wstring&)>& pathExists) {
    auto joinPath = [&](const std::wstring& stem) -> std::wstring {
        return dir.empty() ? (stem + ext) : (dir + L"\\" + stem + ext);
    };
    if (!pathExists(joinPath(baseStem))) {
        return baseStem;
    }
    for (int n = 1; n <= 99; ++n) {
        const std::wstring tryStem = (n == 1) ? (baseStem + L"_trim")
                                              : (baseStem + L"_trim" + std::to_wstring(n));
        if (!pathExists(joinPath(tryStem))) {
            return tryStem;
        }
    }
    return baseStem + L"_trim_" + std::to_wstring(fallbackSuffix);
}

}  // namespace fr
