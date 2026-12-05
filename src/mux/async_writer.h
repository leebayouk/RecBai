#pragma once

#include "audio/wasapi_capture.h"
#include "encode/video_encoder.h"
#include "mux/spsc_queue.h"

#include <atomic>
#include <cstdint>
#include <string>
#include <thread>

namespace fr {

struct WriterConfig {
    std::string outputPath;
    EncodeConfig video{};
    AudioFormat audio{};
    uint32_t audioBitrateKbps = 192;
    bool enableAudio = true;
};

class AsyncWriter {
public:
    AsyncWriter();
    ~AsyncWriter();

    bool Start(const WriterConfig& config);
    void Stop();

    bool PushVideo(EncodedPacket&& packet);
    SpscQueue<AudioChunk>& AudioQueue() noexcept { return audioQueue_; }

    uint64_t VideoPacketsWritten() const noexcept {
        return videoWritten_.load(std::memory_order_relaxed);
    }
    uint64_t VideoPacketsDropped() const noexcept {
        return videoDropped_.load(std::memory_order_relaxed);
    }
    uint64_t BytesWritten() const noexcept {
        return bytesWritten_.load(std::memory_order_relaxed);
    }

private:
    void WriterLoop();

    WriterConfig config_{};
    SpscQueue<EncodedPacket> videoQueue_;
    SpscQueue<AudioChunk> audioQueue_;

    std::atomic<bool> running_{false};
    std::atomic<uint64_t> videoWritten_{0};
    std::atomic<uint64_t> videoDropped_{0};
    std::atomic<uint64_t> bytesWritten_{0};
    std::thread worker_;
};

}  // namespace fr
