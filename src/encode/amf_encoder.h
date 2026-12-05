#pragma once

#include "encode/video_encoder.h"

#include <Windows.h>
#include <d3d11.h>

#include <cstdint>
#include <vector>

namespace fr {

// Direct AMD AMF backend (dynamically loads amfrt64.dll at runtime).
// Compile with -DAMF_SDK_DIR="path/to/AMF/amf/public/include" to enable direct AMF;
// otherwise EncoderFactory automatically uses MfHwEncoder (which still runs on AMD VCN silicon).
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
    void* context_ = nullptr;
    void* component_ = nullptr;
    EncodeConfig config_{};
};

}  // namespace fr
