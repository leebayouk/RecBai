#pragma once

#include "gpu/d3d_context.h"

#include <d3d11.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>
#include <unordered_map>

namespace fr {

// Zero-copy hardware BGRA -> NV12 converter & GPU scaler using ID3D11VideoProcessor.
// Pre-allocates a fixed ring of NV12 textures and caches input views for persistent textures.
class ColorConverter {
public:
    static constexpr size_t kPoolSize = 6;
    static constexpr size_t kMaxCachedInputViews = 8;

    bool Initialize(D3DContext& gpu, uint32_t outputWidth, uint32_t outputHeight);

    ID3D11Texture2D* Convert(ID3D11Texture2D* bgraInput,
                             uint32_t srcWidth = 0,
                             uint32_t srcHeight = 0,
                             bool cacheInputView = false);

    void ClearInputViewCache() noexcept { inputViewCache_.clear(); }

private:
    bool EnsureProcessor(uint32_t inWidth, uint32_t inHeight);

    D3DContext* gpu_ = nullptr;
    uint32_t outWidth_ = 0;
    uint32_t outHeight_ = 0;
    uint32_t inWidth_ = 0;
    uint32_t inHeight_ = 0;
    uint32_t lastCropW_ = 0;
    uint32_t lastCropH_ = 0;

    Microsoft::WRL::ComPtr<ID3D11VideoProcessorEnumerator> enumerator_;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessor> processor_;

    std::array<Microsoft::WRL::ComPtr<ID3D11Texture2D>, kPoolSize> nv12Pool_;
    std::array<Microsoft::WRL::ComPtr<ID3D11VideoProcessorOutputView>, kPoolSize> outputViews_;
    std::unordered_map<ID3D11Texture2D*, Microsoft::WRL::ComPtr<ID3D11VideoProcessorInputView>> inputViewCache_;
    size_t poolIndex_ = 0;
};

}  // namespace fr
