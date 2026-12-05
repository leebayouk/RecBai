#pragma once

#include <d3d11.h>
#include <cstdint>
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
};

struct EncodeConfig {
    uint32_t width = 1920;
    uint32_t height = 1080;
    uint32_t fpsNum = 60;
    uint32_t fpsDen = 1;
    RateControlMode rateControl = RateControlMode::VBR;
    uint32_t bitrateKbps = 15000;
    uint32_t qp = 22;  // Used when rateControl == CQP (lower = sharper, typical 18-26)
    VideoCodec codec = VideoCodec::H264;
    bool lowLatency = true;
};

struct EncodedPacket {
    std::vector<uint8_t> data;
    int64_t ptsUs = 0;
    int64_t dtsUs = 0;
    bool keyframe = false;
};

class IVideoEncoder {
public:
    virtual ~IVideoEncoder() = default;

    virtual bool Initialize(ID3D11Device* device, const EncodeConfig& config) = 0;
    virtual bool EncodeFrame(ID3D11Texture2D* nv12Texture,
                             int64_t ptsUs,
                             std::vector<EncodedPacket>& outPackets) = 0;
    virtual bool Flush(std::vector<EncodedPacket>& outPackets) = 0;
    virtual const char* Name() const noexcept = 0;
};

}  // namespace fr
