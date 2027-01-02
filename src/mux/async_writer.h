#pragma once

#include "audio/wasapi_capture.h"
#include "encode/video_encoder.h"
#include "mux/spsc_queue.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace fr {

struct WriterConfig {
    std::string outputPath;
    EncodeConfig video{};
    AudioFormat audio{};
    AudioFormat micAudio{};
    uint32_t audioBitrateKbps = 96;
    int32_t audioSyncOffsetMs = 0;
    bool enableAudio = true;
    bool enableSeparateTracks = false;
    bool isStream = false;
};

// Event-driven asynchronous muxer / disk writer thread with lock-free SPSC buffer recycling.
class AsyncWriter {
public:
    AsyncWriter();
    ~AsyncWriter();

    bool Start(const WriterConfig& config);
    void Stop();

    bool PushVideo(EncodedPacket&& packet);
    bool PushAudio(AudioChunk&& chunk);
    bool PushGameAudio(AudioChunk&& chunk);
    bool PushMicAudio(AudioChunk&& chunk);

    // Pop recycled heap buffers returned by the muxer thread to avoid per-frame allocations.
    void AcquireVideoBuffer(std::vector<uint8_t>& outBuf) noexcept;
    void AcquireAudioBuffer(std::vector<float>& outBuf) noexcept;
    void AcquireGameAudioBuffer(std::vector<float>& outBuf) noexcept;
    void AcquireMicAudioBuffer(std::vector<float>& outBuf) noexcept;

    uint64_t VideoPacketsWritten() const noexcept {
        return videoWritten_.load(std::memory_order_relaxed);
    }
    uint64_t VideoPacketsDropped() const noexcept {
        return videoDropped_.load(std::memory_order_relaxed);
    }
    size_t PendingVideoPackets() const noexcept {
        return videoQueue_.Size();
    }
    size_t PendingAudioPackets() const noexcept {
        return audioQueue_.Size();
    }
    bool HasIoError() const noexcept {
        return ioError_.load(std::memory_order_acquire);
    }
    uint64_t BytesWritten() const noexcept {
        return bytesWritten_.load(std::memory_order_relaxed);
    }

private:
    void NotifyWorkerIfSleeping() noexcept;

    WriterConfig config_{};
    SpscQueue<EncodedPacket> videoQueue_;
    SpscQueue<AudioChunk> audioQueue_;
    SpscQueue<AudioChunk> gameAudioQueue_;
    SpscQueue<AudioChunk> micAudioQueue_;
    SpscQueue<std::vector<uint8_t>> freeVideoBufs_;
    SpscQueue<std::vector<float>> freeAudioBufs_;
    SpscQueue<std::vector<float>> freeGameAudioBufs_;
    SpscQueue<std::vector<float>> freeMicAudioBufs_;

    std::mutex wakeMutex_;
    std::condition_variable wakeCv_;

    std::atomic<bool> running_{false};
    std::atomic<bool> workerSleeping_{false};
    std::atomic<uint64_t> videoWritten_{0};
    std::atomic<uint64_t> videoDropped_{0};
    std::atomic<uint64_t> bytesWritten_{0};
    std::atomic<bool> ioError_{false};
    std::thread worker_;
};

}  // namespace fr
