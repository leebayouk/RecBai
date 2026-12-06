#pragma once

#include "gpu/d3d_context.h"

#include <d3d11.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>
#include <unordered_map>

namespace fr {

// Zero-copy hardware BGRA -> NV12/P010 converter & GPU scaler using ID3D11VideoProcessor.
// Pre-allocates a fixed ring of textures and caches input views so there are zero allocations per frame.
class ColorConverter {
public:
    static constexpr size_t kPoolSize = 4;

    bool Initialize(D3DContext& gpu, uint32_t outputWidth, uint32_t outputHeight, bool tenBit = false);

    ID3D11Texture2D* Convert(ID3D11Texture2D* bgraInput,
                             uint32_t srcWidth = 0,
                             uint32_t srcHeight = 0);

    uint32_t OutputWidth() const noexcept { return outWidth_; }
    uint32_t OutputHeight() const noexcept { return outHeight_; }
    bool IsTenBit() const noexcept { return isTenBit_; }

    const std::array<Microsoft::WRL::ComPtr<ID3D11Texture2D>, kPoolSize>&
    Nv12Pool() const noexcept {
        return nv12Pool_;
    }

private:
    bool EnsureProcessor(uint32_t inWidth, uint32_t inHeight);

    D3DContext* gpu_ = nullptr;
    uint32_t outWidth_ = 0;
    uint32_t outHeight_ = 0;
    uint32_t inWidth_ = 0;
    uint32_t inHeight_ = 0;
    uint32_t lastCropW_ = 0;
    uint32_t lastCropH_ = 0;
    bool isTenBit_ = false;

    Microsoft::WRL::ComPtr<ID3D11VideoProcessorEnumerator> enumerator_;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessor> processor_;

    std::array<Microsoft::WRL::ComPtr<ID3D11Texture2D>, kPoolSize> nv12Pool_;
    std::array<Microsoft::WRL::ComPtr<ID3D11VideoProcessorOutputView>, kPoolSize> outputViews_;
    std::unordered_map<ID3D11Texture2D*, Microsoft::WRL::ComPtr<ID3D11VideoProcessorInputView>> inputViewCache_;
    size_t poolIndex_ = 0;
};

}  // namespace fr
