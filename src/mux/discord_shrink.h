#pragma once

#include <cstdint>
#include <string>

namespace fr {

struct ShrinkResult {
    bool ok = false;
    std::wstring outputPath;
    uint64_t outputBytes = 0;
    std::wstring message;
};

// Transcodes an existing MP4 into a compact Discord-ready MP4 under targetMaxBytes
// using Windows Media Foundation hardware transforms (zero external ffmpeg.exe needed).
ShrinkResult ShrinkVideoForDiscord(const std::wstring& inputPath,
                                   uint64_t targetMaxBytes = 24ULL * 1024ULL * 1024ULL);

}  // namespace fr
