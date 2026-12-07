#pragma once

#include <cstdint>
#include <string>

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

}  // namespace fr
