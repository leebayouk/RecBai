#pragma once

#include "audio/wasapi_capture.h"
#include "encode/video_encoder.h"
#include "mux/async_writer.h"

#include <cstdint>
#include <deque>
#include <mutex>
#include <string>

namespace fr {

class ReplayBuffer {
public:
    void Configure(uint32_t maxSeconds,
                   const EncodeConfig& videoCfg,
                   const AudioFormat& audioFmt,
                   uint32_t audioBitrateKbps,
                   bool enableAudio);
    void Clear();

    void PushVideo(const EncodedPacket& packet);
    void PushAudio(const AudioChunk& chunk);

    bool SaveSnapshotAsync(const std::string& outputPath);
    uint64_t BufferedBytes() const noexcept;

private:
    void TrimLocked(int64_t latestPtsUs);

    mutable std::mutex mutex_;
    uint32_t maxSeconds_ = 60;
    EncodeConfig videoCfg_{};
    AudioFormat audioFmt_{};
    uint32_t audioBitrateKbps_ = 192;
    bool enableAudio_ = true;

    std::deque<EncodedPacket> video_;
    std::deque<AudioChunk> audio_;
    uint64_t bufferedBytes_ = 0;
};

}  // namespace fr
