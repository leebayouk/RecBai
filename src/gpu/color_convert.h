#pragma once

#include "gpu/d3d_context.h"

#include <d3d11.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>

namespace fr {

// Zero-copy hardware BGRA -> NV12 converter & optional scaler using ID3D11VideoProcessor.
// Pre-allocates a fixed ring of NV12 textures so there are zero VRAM allocations per frame.
class ColorConverter {
public:
    static constexpr size_t kPoolSize = 4;

    bool Initialize(D3DContext& gpu, uint32_t outputWidth, uint32_t outputHeight);

    // Converts `bgraInput` (optionally cropping to srcWidth x srcHeight for WGC resize padding)
    // into the next NV12 texture in the pre-allocated pool.
    ID3D11Texture2D* Convert(ID3D11Texture2D* bgraInput,
                             uint32_t srcWidth = 0,
                             uint32_t srcHeight = 0);

    uint32_t OutputWidth() const noexcept { return outWidth_; }
    uint32_t OutputHeight() const noexcept { return outHeight_; }

    // Exposes the fixed NV12 pool so NVENC/AMF can pre-register textures once at startup.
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

    Microsoft::WRL::ComPtr<ID3D11VideoProcessorEnumerator> enumerator_;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessor> processor_;

    std::array<Microsoft::WRL::ComPtr<ID3D11Texture2D>, kPoolSize> nv12Pool_;
    std::array<Microsoft::WRL::ComPtr<ID3D11VideoProcessorOutputView>, kPoolSize> outputViews_;
    size_t poolIndex_ = 0;
};

}  // namespace fr
