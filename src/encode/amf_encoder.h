#pragma once

#include "encode/video_encoder.h"

#include <Windows.h>
#include <d3d11.h>
#include <wrl/client.h>

#include <cstdint>
#include <deque>
#include <vector>

namespace fr {

// Direct AMD AMF backend (dynamically loads amfrt64.dll at runtime).
// Uses a pre-allocated ring pool of AMF DX11 NV12 surfaces + GPU CopyResource for
// zero per-frame allocations and full Polaris/VCE through RDNA/VCN compatibility.
class AmfEncoder final : public IVideoEncoder {
public:
    ~AmfEncoder() override;

    bool Initialize(ID3D11Device* device, const EncodeConfig& config) override;
    bool EncodeFrame(ID3D11Texture2D* nv12Texture,
                     int64_t ptsUs,
                     std::vector<EncodedPacket>& outPackets) override;
    bool Flush(std::vector<EncodedPacket>& outPackets) override;
    bool UpdateBitrate(uint32_t bitrateKbps) override;
    void ForceNextKeyframe() override { forceKeyframe_ = true; }
    const char* Name() const noexcept override { return "AMD AMF (Direct D3D11)"; }

private:
    void Cleanup() noexcept;

    HMODULE dll_ = nullptr;
    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> deviceContext_;
    void* context_ = nullptr;
    void* component_ = nullptr;
    EncodeConfig config_{};
    bool firstFrame_ = true;
    bool forceKeyframe_ = false;
    bool bFramesActive_ = false;
    std::deque<int64_t> dtsQueue_;
    std::vector<void*> surfacePool_;              // Pre-allocated amf::AMFSurface* ring pool
    std::vector<ID3D11Texture2D*> surfaceTexes_;  // Cached native DX11 textures for surfacePool_
    size_t surfacePoolIdx_ = 0;
};

}  // namespace fr
