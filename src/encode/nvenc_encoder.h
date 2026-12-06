#pragma once

#include "encode/video_encoder.h"

#include <Windows.h>
#include <d3d11.h>

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace fr {

// Direct NVIDIA NVENC backend (dynamically loads nvEncodeAPI64.dll at runtime).
// Compile with -DNVENC_SDK_DIR="path/to/Video_Codec_SDK/Interface" to enable direct NVENC;
// otherwise EncoderFactory automatically uses MfHwEncoder (which still runs on NVENC silicon).
class NvencEncoder final : public IVideoEncoder {
public:
    ~NvencEncoder() override;

    bool Initialize(ID3D11Device* device, const EncodeConfig& config) override;
    bool EncodeFrame(ID3D11Texture2D* nv12Texture,
                     int64_t ptsUs,
                     std::vector<EncodedPacket>& outPackets) override;
    bool Flush(std::vector<EncodedPacket>& outPackets) override;
    const char* Name() const noexcept override { return "NVIDIA NVENC (Direct D3D11)"; }
    bool UsingTenBit() const noexcept override { return usingTenBit_; }

private:
    HMODULE dll_ = nullptr;
    void* encoder_ = nullptr;
    void* bitstreamBuffer_ = nullptr;
    EncodeConfig config_{};
    bool usingTenBit_ = false;
    std::unordered_map<ID3D11Texture2D*, void*> registeredResources_;
};

}  // namespace fr
