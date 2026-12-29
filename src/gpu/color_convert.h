#pragma once

#include "gpu/d3d_context.h"

#include <d3d11.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>
#include <unordered_map>

namespace fr {

// Zero-copy hardware BGRA -> NV12 converter & GPU scaler using ID3D11VideoProcessor,
// with a lightweight D3D11 sharpened area-downscale shader when scaling below native resolution.
class ColorConverter {
public:
    static constexpr size_t kPoolSize = 6;
    static constexpr size_t kMaxCachedInputViews = 12;

    bool Initialize(D3DContext& gpu, uint32_t outputWidth, uint32_t outputHeight);

    ID3D11Texture2D* Convert(ID3D11Texture2D* bgraInput,
                             uint32_t srcWidth = 0,
                             uint32_t srcHeight = 0,
                             bool cacheInputView = false,
                             uint32_t srcX = 0,
                             uint32_t srcY = 0);

    void ClearInputViewCache() noexcept {
        inputViewCache_.clear();
        downscaleSrvCache_.clear();
    }

private:
    bool EnsureProcessor(uint32_t inWidth, uint32_t inHeight);
    bool EnsureDownscalePipeline();
    ID3D11Texture2D* RunSharpenedDownscale(ID3D11Texture2D* bgraInput,
                                           uint32_t texW,
                                           uint32_t texH,
                                           uint32_t cropX,
                                           uint32_t cropY,
                                           uint32_t cropW,
                                           uint32_t cropH,
                                           bool cacheInputView);

    D3DContext* gpu_ = nullptr;
    uint32_t outWidth_ = 0;
    uint32_t outHeight_ = 0;
    uint32_t inWidth_ = 0;
    uint32_t inHeight_ = 0;
    uint32_t lastCropX_ = 0;
    uint32_t lastCropY_ = 0;
    uint32_t lastCropW_ = 0;
    uint32_t lastCropH_ = 0;

    Microsoft::WRL::ComPtr<ID3D11VideoProcessorEnumerator> enumerator_;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessor> processor_;

    // GPU sharpened downscale pass (used only when cropW > outWidth_ || cropH > outHeight_)
    Microsoft::WRL::ComPtr<ID3D11VertexShader> downscaleVs_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> downscalePs_;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> downscaleSampler_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> downscaleCb_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> downscaledTex_;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> downscaledRtv_;
    std::unordered_map<ID3D11Texture2D*, Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>> downscaleSrvCache_;
    bool downscaleReady_ = false;
    bool downscaleFailed_ = false;
    bool downscaleCbValid_ = false;
    uint32_t lastDsTexW_ = 0;
    uint32_t lastDsTexH_ = 0;
    uint32_t lastDsCropX_ = 0;
    uint32_t lastDsCropY_ = 0;
    uint32_t lastDsCropW_ = 0;
    uint32_t lastDsCropH_ = 0;

    std::array<Microsoft::WRL::ComPtr<ID3D11Texture2D>, kPoolSize> nv12Pool_;
    std::array<Microsoft::WRL::ComPtr<ID3D11VideoProcessorOutputView>, kPoolSize> outputViews_;
    std::unordered_map<ID3D11Texture2D*, Microsoft::WRL::ComPtr<ID3D11VideoProcessorInputView>> inputViewCache_;
    size_t poolIndex_ = 0;
};

}  // namespace fr
