#pragma once

#include "encode/video_encoder.h"

#include <Windows.h>
#include <d3d11.h>
#include <wrl/client.h>

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace fr {

// Direct NVIDIA NVENC backend (dynamically loads nvEncodeAPI64.dll at runtime).
// Supports zero-copy D3D11 on single-GPU desktops (GTX 1050 Ti / RTX) AND
// cross-GPU Optimus laptops (Intel UHD display capture -> GTX 1650 NVENC).
class NvencEncoder final : public IVideoEncoder {
public:
    ~NvencEncoder() override;

    bool Initialize(ID3D11Device* device, const EncodeConfig& config) override;
    // Optimus hybrid-laptop path: creates an NVENC D3D11 device on `nvidiaAdapterIndex`
    // while accepting NV12 textures produced on `captureDevice` (e.g. Intel UHD).
    bool InitializeCrossGpu(ID3D11Device* captureDevice,
                            uint32_t nvidiaAdapterIndex,
                            const EncodeConfig& config);

    bool EncodeFrame(ID3D11Texture2D* nv12Texture,
                     int64_t ptsUs,
                     std::vector<EncodedPacket>& outPackets) override;
    bool Flush(std::vector<EncodedPacket>& outPackets) override;
    const char* Name() const noexcept override {
        return crossGpu_ ? "NVIDIA NVENC (Optimus Cross-GPU)" : "NVIDIA NVENC (Direct D3D11)";
    }
    bool UsingTenBit() const noexcept override { return usingTenBit_; }

private:
    bool InitOnDevice(ID3D11Device* nvDevice, const EncodeConfig& config);
    ID3D11Texture2D* TransferToNvDevice(ID3D11Texture2D* srcTex);

    HMODULE dll_ = nullptr;
    void* apiTable_ = nullptr;  // Heap-allocated NV_ENCODE_API_FUNCTION_LIST owned by this instance
    void* encoder_ = nullptr;
    void* bitstreamBuffer_ = nullptr;
    EncodeConfig config_{};
    bool usingTenBit_ = false;
    bool crossGpu_ = false;
    uint64_t framesSubmitted_ = 0;
    uint32_t errorLogCount_ = 0;

    // Cross-GPU Optimus resources (only populated when captureDevice != nvDevice)
    Microsoft::WRL::ComPtr<ID3D11Device> captureDevice_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> captureContext_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> captureStaging_;
    Microsoft::WRL::ComPtr<ID3D11Device> ownedNvDevice_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> ownedNvContext_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> nvStagingTex_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> nvUploadTex_;

    std::unordered_map<ID3D11Texture2D*, void*> registeredResources_;
};

}  // namespace fr
