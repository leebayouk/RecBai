#pragma once

#include "mux/spsc_queue.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <thread>
#include <vector>

namespace fr {

struct AudioDeviceInfo {
    std::wstring id;
    std::wstring name;
};

// Enumerates active Windows audio output (loopback=true) or microphone (loopback=false) endpoints.
std::vector<AudioDeviceInfo> ListAudioDevices(bool loopback);

struct AudioFormat {
    uint32_t sampleRate = 48000;
    uint16_t channels = 2;
    uint16_t bitsPerSample = 32;
    bool isFloat = true;
};

struct AudioChunk {
    std::vector<float> samples;  // Interleaved float32 PCM
    int64_t timestampUs = 0;     // Monotonic QPC microseconds
    uint32_t frameCount = 0;
};

// Event-driven WASAPI loopback (system audio or per-process game audio) or microphone capture
// on a dedicated MMCSS thread.
class WasapiCapture {
public:
    using ChunkCallback = std::function<void(AudioChunk&&)>;

    ~WasapiCapture();

    // When `loopback` is true and `targetPid != 0`, attempts Windows 10/11 WASAPI Process Loopback
    // to capture only that process tree (falling back cleanly to standard system loopback if unavailable).
    bool Start(bool loopback,
               ChunkCallback onChunk,
               const std::wstring& deviceId = L"",
               uint32_t targetPid = 0);
    void Stop();

    void SetPaused(bool paused) noexcept { paused_.store(paused, std::memory_order_release); }
    const AudioFormat& Format() const noexcept { return format_; }
    bool UsingProcessLoopback() const noexcept { return usingProcessLoopback_.load(std::memory_order_acquire); }
    uint64_t DroppedChunks() const noexcept { return dropped_.load(std::memory_order_relaxed); }

private:
    AudioFormat format_{};
    std::atomic<bool> running_{false};
    std::atomic<bool> paused_{false};
    std::atomic<bool> usingProcessLoopback_{false};
    std::atomic<uint64_t> dropped_{0};
    std::thread worker_;
};

}  // namespace fr
