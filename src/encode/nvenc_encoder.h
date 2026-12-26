#pragma once

#include "encode/video_encoder.h"

#include <Windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>
#include <deque>
#include <unordered_map>
#include <vector>

namespace fr {

// Direct NVIDIA NVENC backend (dynamically loads nvEncodeAPI64.dll at runtime).
// Supports zero-copy D3D11 on single-GPU desktops, zero-memcpy DXGI shared-handle transfer
// on Optimus laptops (with automatic 2-slot staging fallback), and a 2-slot async bitstream ring.
class NvencEncoder final : public IVideoEncoder {
public:
    static constexpr size_t kBitstreamSlots = 4;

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
    bool UpdateBitrate(uint32_t bitrateKbps) override;
    void ForceNextKeyframe() override { forceKeyframe_ = true; }
    const char* Name() const noexcept override {
        if (!crossGpu_) return "NVIDIA NVENC (Direct D3D11)";
        return usingSharedHandle_ ? "NVIDIA NVENC (Optimus Shared-GPU)" : "NVIDIA NVENC (Optimus Cross-GPU)";
    }

private:
    struct PendingAsyncFrame {
        size_t slot = 0;
        void* mappedInput = nullptr;
    };

    bool InitOnDevice(ID3D11Device* nvDevice, const EncodeConfig& config);
    bool EnsureCrossGpuSurfaces(const D3D11_TEXTURE2D_DESC& srcDesc);
    bool TryInitSharedHandleSurfaces(const D3D11_TEXTURE2D_DESC& srcDesc);
    void ResetSharedHandleSurfaces();
    ID3D11Texture2D* TransferSharedSlotToNv(ID3D11Texture2D* nv12Texture, size_t uploadSlot);
    ID3D11Texture2D* UploadStagingSlotToNv(size_t stagingSlot, size_t uploadSlot);
    void DrainAsyncSlot(const PendingAsyncFrame& item, std::vector<EncodedPacket>& outPackets);
    bool EncodeNativeTexture(ID3D11Texture2D* encodeTex,
                             int64_t ptsUs,
                             std::vector<EncodedPacket>& outPackets);

    HMODULE dll_ = nullptr;
    void* apiTable_ = nullptr;  // Heap-allocated NV_ENCODE_API_FUNCTION_LIST owned by this instance
    void* encoder_ = nullptr;
    std::array<void*, kBitstreamSlots> bitstreamBuffers_{};
    std::array<HANDLE, kBitstreamSlots> completionEvents_{};
    size_t activeSlotCount_ = 1;
    std::deque<PendingAsyncFrame> pendingAsyncSlots_;
    size_t asyncWriteIdx_ = 0;
    bool asyncMode_ = false;

    EncodeConfig config_{};
    bool crossGpu_ = false;
    bool bFramesActive_ = false;
    bool forceKeyframe_ = false;
    std::vector<uint8_t> savedInitParams_;
    std::vector<uint8_t> savedEncCfg_;
    std::deque<int64_t> dtsQueue_;
    bool usingSharedHandle_ = false;
    uint64_t framesSubmitted_ = 0;
    uint32_t errorLogCount_ = 0;

    // Cross-GPU Optimus resources: DXGI shared-handle fast path + 2-slot staging fallback.
    Microsoft::WRL::ComPtr<ID3D11Device> captureDevice_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> captureContext_;
    std::array<Microsoft::WRL::ComPtr<ID3D11Texture2D>, 2> captureStaging_;
    size_t stagingWriteIdx_ = 0;
    bool hasPendingStaging_ = false;
    int64_t pendingStagingPts_ = 0;
    D3D11_TEXTURE2D_DESC stagingDesc_{};

    Microsoft::WRL::ComPtr<ID3D11Device> ownedNvDevice_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> ownedNvContext_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> nvStagingTex_;
    std::array<Microsoft::WRL::ComPtr<ID3D11Texture2D>, kBitstreamSlots> nvUploadTex_;

    std::array<Microsoft::WRL::ComPtr<ID3D11Texture2D>, kBitstreamSlots> sharedCaptureTex_;
    std::array<Microsoft::WRL::ComPtr<IDXGIKeyedMutex>, kBitstreamSlots> sharedCaptureMutex_;
    std::array<Microsoft::WRL::ComPtr<ID3D11Texture2D>, kBitstreamSlots> sharedNvTex_;
    std::array<Microsoft::WRL::ComPtr<IDXGIKeyedMutex>, kBitstreamSlots> sharedNvMutex_;

    std::unordered_map<ID3D11Texture2D*, void*> registeredResources_;
};

}  // namespace fr
