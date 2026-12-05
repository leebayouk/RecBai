#pragma once

#include "encode/video_encoder.h"

#include <Windows.h>
#include <d3d11.h>
#include <wrl/client.h>

#include <cstdint>
#include <vector>

namespace fr {

// Direct AMD AMF backend (dynamically loads amfrt64.dll at runtime).
// Uses AMF-allocated DX11 NV12 surfaces + GPU CopyResource for full Polaris/VCE & RDNA/VCN compatibility.
class AmfEncoder final : public IVideoEncoder {
public:
    ~AmfEncoder() override;

    bool Initialize(ID3D11Device* device, const EncodeConfig& config) override;
    bool EncodeFrame(ID3D11Texture2D* nv12Texture,
                     int64_t ptsUs,
                     std::vector<EncodedPacket>& outPackets) override;
    bool Flush(std::vector<EncodedPacket>& outPackets) override;
    const char* Name() const noexcept override { return "AMD AMF (Direct D3D11)"; }

private:
    HMODULE dll_ = nullptr;
    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> deviceContext_;
    void* context_ = nullptr;
    void* component_ = nullptr;
    EncodeConfig config_{};
    bool firstFrame_ = true;
};

}  // namespace fr
