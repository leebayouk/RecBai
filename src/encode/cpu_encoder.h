#pragma once

#include "encode/video_encoder.h"

#include <d3d11.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>
#include <string>
#include <vector>

struct AVCodecContext;
struct AVFrame;
struct AVPacket;

namespace fr {

// CPU H.264 software encoder backed by FFmpeg libx264 (with automatic libopenh264 fallback).
// Uses a 2-slot D3D11 NV12 staging ring to copy directly from ColorConverter's NV12 GPU output
// with zero extra CPU color conversion, capping worker threads so games stay responsive.
class CpuSoftwareEncoder final : public IVideoEncoder {
public:
    CpuSoftwareEncoder() = default;
    ~CpuSoftwareEncoder() override;

    static bool IsAvailable() noexcept;

    bool Initialize(ID3D11Device* device, const EncodeConfig& config) override;
    bool EncodeFrame(ID3D11Texture2D* nv12Texture,
                     int64_t ptsUs,
                     std::vector<EncodedPacket>& outPackets) override;
    bool Flush(std::vector<EncodedPacket>& outPackets) override;
    bool UpdateBitrate(uint32_t bitrateKbps) override;
    void ForceNextKeyframe() override { forceKeyframe_ = true; }
    const char* Name() const noexcept override { return name_.c_str(); }

private:
    void Cleanup() noexcept;
    bool EncodeStagingSlot(size_t slotIdx, std::vector<EncodedPacket>& outPackets);
    void DrainPackets(std::vector<EncodedPacket>& outPackets);

    EncodeConfig config_{};
    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> ctx_;
    std::array<Microsoft::WRL::ComPtr<ID3D11Texture2D>, 2> staging_;
    std::array<int64_t, 2> pendingPts_{0, 0};
    std::array<bool, 2> pendingForceKey_{false, false};
    std::array<bool, 2> pendingValid_{false, false};
    size_t writeIdx_ = 0;
    size_t readIdx_ = 0;
    size_t pendingCount_ = 0;

    AVCodecContext* avCtx_ = nullptr;
    AVFrame* avFrame_ = nullptr;
    AVPacket* avPkt_ = nullptr;
    bool forceKeyframe_ = true;
    int64_t lastPtsUs_ = -1;
    std::string name_ = "CPU Software (x264)";
};

}  // namespace fr
