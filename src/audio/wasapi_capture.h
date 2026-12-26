#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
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
    std::shared_ptr<const std::vector<float>> sharedSamples;  // Zero-copy sharing for Live + Record
    int64_t timestampUs = 0;     // Monotonic QPC microseconds
    uint32_t frameCount = 0;

    const std::vector<float>& Samples() const noexcept {
        return sharedSamples ? *sharedSamples : samples;
    }
};

// Event-driven WASAPI loopback (system audio) or microphone capture on a dedicated MMCSS thread.
class WasapiCapture {
public:
    using ChunkCallback = std::function<void(AudioChunk&&)>;
    using BufferAcquireCallback = std::function<void(std::vector<float>&)>;

    ~WasapiCapture();

    bool Start(bool loopback,
               ChunkCallback onChunk,
               const std::wstring& deviceId = L"",
               BufferAcquireCallback acquireBuffer = nullptr);
    void Stop();

    void SetPaused(bool paused) noexcept { paused_.store(paused, std::memory_order_release); }
    const AudioFormat& Format() const noexcept { return format_; }

private:
    AudioFormat format_{};
    std::atomic<bool> running_{false};
    std::atomic<bool> paused_{false};
    std::thread worker_;
};

}  // namespace fr
