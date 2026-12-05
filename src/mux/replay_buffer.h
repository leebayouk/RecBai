#pragma once

#include "audio/wasapi_capture.h"
#include "encode/video_encoder.h"
#include "mux/async_writer.h"

#include <cstdint>
#include <deque>
#include <mutex>
#include <string>

namespace fr {

// Rolling RAM ring buffer of compressed video packets and audio chunks for Instant Replay.
// Trims at keyframe boundaries so saved clips always start cleanly on an IDR frame.
class ReplayBuffer {
public:
    void Configure(uint32_t maxSeconds, const EncodeConfig& videoCfg, const AudioFormat& audioFmt, bool enableAudio);
    void Clear();

    void PushVideo(const EncodedPacket& packet);
    void PushAudio(const AudioChunk& chunk);

    // Snapshots the buffered window (starting from the earliest keyframe) and writes it
    // asynchronously to `outputPath` so live capture never stalls.
    bool SaveSnapshotAsync(const std::string& outputPath);

    uint64_t BufferedBytes() const noexcept;

private:
    void TrimLocked(int64_t latestPtsUs);

    mutable std::mutex mutex_;
    uint32_t maxSeconds_ = 60;
    EncodeConfig videoCfg_{};
    AudioFormat audioFmt_{};
    bool enableAudio_ = true;

    std::deque<EncodedPacket> video_;
    std::deque<AudioChunk> audio_;
    uint64_t bufferedBytes_ = 0;
};

}  // namespace fr
