#pragma once

#include <d3d11.h>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace fr {

enum class GpuVendor : uint32_t {
    Unknown = 0,
    Nvidia = 0x10DE,
    Amd = 0x1002,
    Intel = 0x8086,
};

enum class VideoCodec {
    H264,
    HEVC,
    AV1,
};

enum class RateControlMode {
    VBR,
    CQP,
    QVBR,
    CBR,
};

enum class EncoderPreset : uint8_t {
    Auto = 0,
    Quality = 1,
    Balanced = 2,
    Speed = 3,
};

enum class EncoderBackend : uint8_t {
    Auto = 0,
    GpuHardware = 1,
    CpuSoftware = 2,
};

struct EncodeConfig {
    uint32_t width = 1920;
    uint32_t height = 1080;
    uint32_t fpsNum = 60;
    uint32_t fpsDen = 1;
    uint32_t gopSeconds = 5;
    RateControlMode rateControl = RateControlMode::QVBR;
    uint32_t bitrateKbps = 15000;
    uint32_t qp = 21;
    VideoCodec codec = VideoCodec::HEVC;
    EncoderPreset preset = EncoderPreset::Auto;
    EncoderBackend backend = EncoderBackend::Auto;
    bool lowLatency = true;
};

struct EncodedPacket {
    std::vector<uint8_t> data;
    std::shared_ptr<const std::vector<uint8_t>> sharedData;  // Zero-copy sharing for Live + Record
    int64_t ptsUs = 0;
    int64_t dtsUs = 0;
    bool keyframe = false;

    const std::vector<uint8_t>& Payload() const noexcept {
        return sharedData ? *sharedData : data;
    }
};

class IVideoEncoder {
public:
    using VideoBufferAcquirer = std::function<void(std::vector<uint8_t>&)>;

    virtual ~IVideoEncoder() = default;

    virtual bool Initialize(ID3D11Device* device, const EncodeConfig& config) = 0;
    virtual bool EncodeFrame(ID3D11Texture2D* nv12Texture,
                             int64_t ptsUs,
                             std::vector<EncodedPacket>& outPackets) = 0;
    virtual bool Flush(std::vector<EncodedPacket>& outPackets) = 0;
    virtual bool UpdateBitrate(uint32_t /*bitrateKbps*/) { return false; }
    virtual void ForceNextKeyframe() {}
    virtual const char* Name() const noexcept = 0;

    void SetVideoBufferAcquirer(VideoBufferAcquirer acquirer) {
        bufferAcquirer_ = std::move(acquirer);
    }

protected:
    void PreparePacketBuffer(std::vector<uint8_t>& buf) const {
        if (bufferAcquirer_) {
            bufferAcquirer_(buf);
        }
    }

private:
    VideoBufferAcquirer bufferAcquirer_;
};

}  // namespace fr
