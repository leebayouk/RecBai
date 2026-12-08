#pragma once

#include <atomic>
#include <cstdint>
#include <string>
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

    bool Open(const std::string& inputPath);
    void Close();

    // Seeks to `targetSec`, decodes the nearest video frame, and writes a top-down 32-bit BGRA
    // image scaled proportionally to fit inside `maxW x maxH`.
    bool DecodeFrameAt(double targetSec,
                       int maxW,
                       int maxH,
                       std::vector<uint8_t>& outBgra,
                       int& outW,
                       int& outH);

private:
    void* fmtCtx_ = nullptr;
    void* decCtx_ = nullptr;
    void* frame_ = nullptr;
    void* pkt_ = nullptr;
    int videoStreamIdx_ = -1;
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
