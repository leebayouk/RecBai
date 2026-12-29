#include "gpu/color_convert.h"
#include "util/logger.h"

#include <d3dcompiler.h>

#include <algorithm>
#include <cstring>

namespace fr {
namespace {

uint32_t MakeEvenAtLeast2(uint32_t value) noexcept {
    const uint32_t even = value & ~1u;
    return even >= 2u ? even : 2u;
}

struct alignas(16) DownscaleConstants {
    float uvOffsetX;
    float uvOffsetY;
    float uvScaleX;
    float uvScaleY;
    float srcTexelX;
    float srcTexelY;
    float sharpStrength;
    float pad0;
};

constexpr char kDownscaleShaderHlsl[] = R"(
cbuffer DownscaleCB : register(b0) {
    float2 uvOffset;
    float2 uvScale;
    float2 srcTexel;
    float sharpStrength;
    float pad0;
};
struct VSOut {
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};
VSOut VSMain(uint id : SV_VertexID) {
    VSOut o;
    float2 uv = float2((id & 1u) ? 1.0 : 0.0, (id & 2u) ? 1.0 : 0.0);
    o.pos = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);
    o.uv = uvOffset + uv * uvScale;
    return o;
}
Texture2D srcTex : register(t0);
SamplerState linearSamp : register(s0);
float CatmullRomWeight(float x) {
    float ax = abs(x);
    if (ax < 1.0) {
        return (1.5 * ax - 2.5) * ax * ax + 1.0;
    } else if (ax < 2.0) {
        return ((-0.5 * ax + 2.5) * ax - 4.0) * ax + 2.0;
    }
    return 0.0;
}
float4 PSMain(VSOut i) : SV_Target {
    // 16-tap (4x4) Catmull-Rom Bicubic downscaler with anti-ringing neighborhood clamp.
    float2 minUv = uvOffset + srcTexel * 0.5;
    float2 maxUv = max(minUv, uvOffset + uvScale - srcTexel * 0.5);
    float2 uv = clamp(i.uv, minUv, maxUv);
    float2 texPos = uv / srcTexel - 0.5;
    float2 basePos = floor(texPos);
    float2 fracPos = texPos - basePos;

    float3 sum = float3(0.0, 0.0, 0.0);
    float wSum = 0.0;
    float3 minN = float3(1.0, 1.0, 1.0);
    float3 maxN = float3(0.0, 0.0, 0.0);

    [unroll]
    for (int dy = -1; dy <= 2; ++dy) {
        float wy = CatmullRomWeight(float(dy) - fracPos.y);
        [unroll]
        for (int dx = -1; dx <= 2; ++dx) {
            float wx = CatmullRomWeight(float(dx) - fracPos.x);
            float w = wx * wy;
            float2 sampleUv = clamp((basePos + float2(float(dx), float(dy)) + 0.5) * srcTexel, minUv, maxUv);
            float3 tap = srcTex.SampleLevel(linearSamp, sampleUv, 0).rgb;
            sum += tap * w;
            wSum += w;
            if (dx >= 0 && dx <= 1 && dy >= 0 && dy <= 1) {
                minN = min(minN, tap);
                maxN = max(maxN, tap);
            }
        }
    }
    float3 bicubic = (wSum > 1e-5) ? (sum / wSum) : srcTex.SampleLevel(linearSamp, uv, 0).rgb;
    // Anti-ringing blend prevents bright halos around crisp HUD text while keeping bicubic clarity.
    float3 clamped = clamp(bicubic, minN, maxN);
    float3 finalCol = clamp(lerp(clamped, bicubic, clamp(sharpStrength, 0.0, 0.45)), 0.0, 1.0);
    return float4(finalCol, 1.0);
}
)";

}  // namespace

bool ColorConverter::Initialize(D3DContext& gpu, uint32_t outputWidth, uint32_t outputHeight) {
    gpu_ = &gpu;
    outWidth_ = MakeEvenAtLeast2(outputWidth);
    outHeight_ = MakeEvenAtLeast2(outputHeight);
    inWidth_ = 0;
    inHeight_ = 0;
    lastCropX_ = 0;
    lastCropY_ = 0;
    lastCropW_ = 0;
    lastCropH_ = 0;
    poolIndex_ = 0;
    inputViewCache_.clear();
    downscaleSrvCache_.clear();
    downscaledRtv_.Reset();
    downscaledTex_.Reset();
    downscaleReady_ = false;
    downscaleFailed_ = false;
    downscaleCbValid_ = false;

    D3D11_TEXTURE2D_DESC texDesc{};
    texDesc.Width = outWidth_;
    texDesc.Height = outHeight_;
    texDesc.MipLevels = 1;
    texDesc.ArraySize = 1;
    texDesc.Format = DXGI_FORMAT_NV12;
    texDesc.SampleDesc.Count = 1;
    texDesc.Usage = D3D11_USAGE_DEFAULT;
    texDesc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

    for (size_t i = 0; i < kPoolSize; ++i) {
        nv12Pool_[i].Reset();
        outputViews_[i].Reset();
        const HRESULT hr = gpu_->Device()->CreateTexture2D(&texDesc, nullptr, &nv12Pool_[i]);
        if (FAILED(hr)) {
            LogLine("ERROR", "ColorConverter: CreateTexture2D(NV12) failed (0x%08X).", static_cast<unsigned>(hr));
            return false;
        }
    }
    return EnsureProcessor(outWidth_, outHeight_);
}

bool ColorConverter::EnsureDownscalePipeline() {
    if (downscaleReady_) return true;
    if (downscaleFailed_ || !gpu_ || !gpu_->Device()) return false;

    Microsoft::WRL::ComPtr<ID3DBlob> vsBlob;
    Microsoft::WRL::ComPtr<ID3DBlob> psBlob;
    if (FAILED(D3DCompile(kDownscaleShaderHlsl, std::strlen(kDownscaleShaderHlsl), nullptr, nullptr, nullptr,
                          "VSMain", "vs_4_0", 0, 0, &vsBlob, nullptr)) || !vsBlob ||
        FAILED(D3DCompile(kDownscaleShaderHlsl, std::strlen(kDownscaleShaderHlsl), nullptr, nullptr, nullptr,
                          "PSMain", "ps_4_0", 0, 0, &psBlob, nullptr)) || !psBlob) {
        downscaleFailed_ = true;
        return false;
    }

    if (FAILED(gpu_->Device()->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(),
                                                  nullptr, &downscaleVs_)) ||
        FAILED(gpu_->Device()->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(),
                                                 nullptr, &downscalePs_))) {
        downscaleFailed_ = true;
        return false;
    }

    D3D11_SAMPLER_DESC sampDesc{};
    sampDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampDesc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampDesc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    if (FAILED(gpu_->Device()->CreateSamplerState(&sampDesc, &downscaleSampler_))) {
        downscaleFailed_ = true;
        return false;
    }

    D3D11_BUFFER_DESC cbDesc{};
    cbDesc.ByteWidth = sizeof(DownscaleConstants);
    cbDesc.Usage = D3D11_USAGE_DEFAULT;
    cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (FAILED(gpu_->Device()->CreateBuffer(&cbDesc, nullptr, &downscaleCb_))) {
        downscaleFailed_ = true;
        return false;
    }

    D3D11_TEXTURE2D_DESC rtDesc{};
    rtDesc.Width = outWidth_;
    rtDesc.Height = outHeight_;
    rtDesc.MipLevels = 1;
    rtDesc.ArraySize = 1;
    rtDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    rtDesc.SampleDesc.Count = 1;
    rtDesc.Usage = D3D11_USAGE_DEFAULT;
    rtDesc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(gpu_->Device()->CreateTexture2D(&rtDesc, nullptr, &downscaledTex_)) ||
        FAILED(gpu_->Device()->CreateRenderTargetView(downscaledTex_.Get(), nullptr, &downscaledRtv_))) {
        downscaledRtv_.Reset();
        downscaledTex_.Reset();
        downscaleFailed_ = true;
        return false;
    }

    downscaleReady_ = true;
    return true;
}

ID3D11Texture2D* ColorConverter::RunSharpenedDownscale(ID3D11Texture2D* bgraInput,
                                                       uint32_t texW,
                                                       uint32_t texH,
                                                       uint32_t cropX,
                                                       uint32_t cropY,
                                                       uint32_t cropW,
                                                       uint32_t cropH,
                                                       bool cacheInputView) {
    if (!EnsureDownscalePipeline() || !downscaledTex_ || !downscaledRtv_) {
        return nullptr;
    }

    ID3D11ShaderResourceView* activeSrv = nullptr;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> transientSrv;
    if (cacheInputView) {
        auto it = downscaleSrvCache_.find(bgraInput);
        if (it != downscaleSrvCache_.end()) {
            activeSrv = it->second.Get();
        }
    }
    if (!activeSrv) {
        if (FAILED(gpu_->Device()->CreateShaderResourceView(bgraInput, nullptr, &transientSrv)) || !transientSrv) {
            return nullptr;
        }
        activeSrv = transientSrv.Get();
        if (cacheInputView) {
            if (downscaleSrvCache_.size() >= kMaxCachedInputViews) {
                downscaleSrvCache_.clear();
            }
            downscaleSrvCache_.emplace(bgraInput, std::move(transientSrv));
        }
    }

    ID3D11DeviceContext* ctx = gpu_->ImmediateContext();
    if (!downscaleCbValid_ || texW != lastDsTexW_ || texH != lastDsTexH_ ||
        cropX != lastDsCropX_ || cropY != lastDsCropY_ || cropW != lastDsCropW_ || cropH != lastDsCropH_) {
        DownscaleConstants cb{};
        cb.uvOffsetX = static_cast<float>(cropX) / static_cast<float>(texW);
        cb.uvOffsetY = static_cast<float>(cropY) / static_cast<float>(texH);
        cb.uvScaleX = static_cast<float>(cropW) / static_cast<float>(texW);
        cb.uvScaleY = static_cast<float>(cropH) / static_cast<float>(texH);
        cb.srcTexelX = 1.0f / static_cast<float>(texW);
        cb.srcTexelY = 1.0f / static_cast<float>(texH);
        cb.sharpStrength = 0.28f;
        ctx->UpdateSubresource(downscaleCb_.Get(), 0, nullptr, &cb, 0, 0);
        lastDsTexW_ = texW;
        lastDsTexH_ = texH;
        lastDsCropX_ = cropX;
        lastDsCropY_ = cropY;
        lastDsCropW_ = cropW;
        lastDsCropH_ = cropH;
        downscaleCbValid_ = true;
    }

    ID3D11RenderTargetView* rtv = downscaledRtv_.Get();
    ctx->OMSetRenderTargets(1, &rtv, nullptr);
    ctx->OMSetDepthStencilState(nullptr, 0);
    ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFFu);
    ctx->RSSetState(nullptr);

    D3D11_VIEWPORT vp{};
    vp.Width = static_cast<float>(outWidth_);
    vp.Height = static_cast<float>(outHeight_);
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;
    ctx->RSSetViewports(1, &vp);

    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    ctx->VSSetShader(downscaleVs_.Get(), nullptr, 0);
    ctx->PSSetShader(downscalePs_.Get(), nullptr, 0);
    ID3D11Buffer* cbPtr = downscaleCb_.Get();
    ID3D11SamplerState* samp = downscaleSampler_.Get();
    ctx->VSSetConstantBuffers(0, 1, &cbPtr);
    ctx->PSSetConstantBuffers(0, 1, &cbPtr);
    ctx->PSSetShaderResources(0, 1, &activeSrv);
    ctx->PSSetSamplers(0, 1, &samp);

    ctx->Draw(4, 0);

    ID3D11ShaderResourceView* nullSrv = nullptr;
    ID3D11RenderTargetView* nullRtv = nullptr;
    ctx->PSSetShaderResources(0, 1, &nullSrv);
    ctx->OMSetRenderTargets(1, &nullRtv, nullptr);

    return downscaledTex_.Get();
}

bool ColorConverter::EnsureProcessor(uint32_t inWidth, uint32_t inHeight) {
    if (processor_ && inWidth == inWidth_ && inHeight == inHeight_) {
        return true;
    }

    inputViewCache_.clear();
    enumerator_.Reset();
    processor_.Reset();
    lastCropX_ = 0;
    lastCropY_ = 0;
    lastCropW_ = 0;
    lastCropH_ = 0;

    D3D11_VIDEO_PROCESSOR_CONTENT_DESC contentDesc{};
    contentDesc.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    contentDesc.InputWidth = inWidth;
    contentDesc.InputHeight = inHeight;
    contentDesc.OutputWidth = outWidth_;
    contentDesc.OutputHeight = outHeight_;
    contentDesc.Usage = (inWidth == outWidth_ && inHeight == outHeight_)
                            ? D3D11_VIDEO_USAGE_PLAYBACK_NORMAL
                            : D3D11_VIDEO_USAGE_OPTIMAL_QUALITY;

    HRESULT hr = gpu_->VideoDevice()->CreateVideoProcessorEnumerator(&contentDesc, &enumerator_);
    if (FAILED(hr)) {
        LogLine("ERROR", "ColorConverter: CreateVideoProcessorEnumerator failed (0x%08X).", static_cast<unsigned>(hr));
        return false;
    }

    hr = gpu_->VideoDevice()->CreateVideoProcessor(enumerator_.Get(), 0, &processor_);
    if (FAILED(hr)) {
        LogLine("ERROR", "ColorConverter: CreateVideoProcessor failed (0x%08X).", static_cast<unsigned>(hr));
        return false;
    }

    D3D11_VIDEO_PROCESSOR_COLOR_SPACE inSpace{};
    inSpace.Usage = 0;
    inSpace.RGB_Range = 0;
    inSpace.YCbCr_Matrix = 1;  // BT.709
    inSpace.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255;
    gpu_->VideoContext()->VideoProcessorSetStreamColorSpace(processor_.Get(), 0, &inSpace);

    D3D11_VIDEO_PROCESSOR_COLOR_SPACE outSpace{};
    outSpace.Usage = 0;
    outSpace.RGB_Range = 0;
    outSpace.YCbCr_Matrix = 1;  // BT.709
    outSpace.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
    gpu_->VideoContext()->VideoProcessorSetOutputColorSpace(processor_.Get(), &outSpace);

    gpu_->VideoContext()->VideoProcessorSetStreamAutoProcessingMode(processor_.Get(), 0, FALSE);

    const RECT dstRect{0, 0, static_cast<LONG>(outWidth_), static_cast<LONG>(outHeight_)};
    gpu_->VideoContext()->VideoProcessorSetStreamDestRect(processor_.Get(), 0, TRUE, &dstRect);
    gpu_->VideoContext()->VideoProcessorSetOutputTargetRect(processor_.Get(), TRUE, &dstRect);

    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC outViewDesc{};
    outViewDesc.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    outViewDesc.Texture2D.MipSlice = 0;

    for (size_t i = 0; i < kPoolSize; ++i) {
        outputViews_[i].Reset();
        hr = gpu_->VideoDevice()->CreateVideoProcessorOutputView(
            nv12Pool_[i].Get(), enumerator_.Get(), &outViewDesc, &outputViews_[i]);
        if (FAILED(hr)) {
            LogLine("ERROR", "ColorConverter: CreateVideoProcessorOutputView failed (0x%08X).", static_cast<unsigned>(hr));
            return false;
        }
    }

    inWidth_ = inWidth;
    inHeight_ = inHeight;
    return true;
}

ID3D11Texture2D* ColorConverter::Convert(ID3D11Texture2D* bgraInput,
                                         uint32_t srcWidth,
                                         uint32_t srcHeight,
                                         bool cacheInputView,
                                         uint32_t srcX,
                                         uint32_t srcY) {
    if (!gpu_ || !bgraInput) {
        return nullptr;
    }

    D3D11_TEXTURE2D_DESC srcDesc{};
    bgraInput->GetDesc(&srcDesc);
    if (srcDesc.Width == 0 || srcDesc.Height == 0) {
        return nullptr;
    }

    uint32_t cropX = (srcX < srcDesc.Width) ? srcX : 0u;
    uint32_t cropY = (srcY < srcDesc.Height) ? srcY : 0u;
    const uint32_t availW = srcDesc.Width - cropX;
    const uint32_t availH = srcDesc.Height - cropY;
    uint32_t cropW = (srcWidth > 0) ? std::min(srcWidth, availW) : availW;
    uint32_t cropH = (srcHeight > 0) ? std::min(srcHeight, availH) : availH;

    ID3D11Texture2D* procInput = bgraInput;
    uint32_t procInW = srcDesc.Width;
    uint32_t procInH = srcDesc.Height;
    bool procCacheView = cacheInputView;

    if ((cropW > outWidth_ || cropH > outHeight_) && srcDesc.Format == DXGI_FORMAT_B8G8R8A8_UNORM &&
        (srcDesc.BindFlags & D3D11_BIND_SHADER_RESOURCE) != 0) {
        if (ID3D11Texture2D* sharpened = RunSharpenedDownscale(bgraInput, srcDesc.Width, srcDesc.Height, cropX, cropY, cropW, cropH, cacheInputView)) {
            procInput = sharpened;
            procInW = outWidth_;
            procInH = outHeight_;
            cropX = 0;
            cropY = 0;
            cropW = outWidth_;
            cropH = outHeight_;
            procCacheView = true;
        }
    }

    if (!EnsureProcessor(procInW, procInH)) {
        return nullptr;
    }

    if (cropX != lastCropX_ || cropY != lastCropY_ || cropW != lastCropW_ || cropH != lastCropH_) {
        const RECT srcRect{
            static_cast<LONG>(cropX),
            static_cast<LONG>(cropY),
            static_cast<LONG>(cropX + cropW),
            static_cast<LONG>(cropY + cropH)
        };
        gpu_->VideoContext()->VideoProcessorSetStreamSourceRect(processor_.Get(), 0, TRUE, &srcRect);
        lastCropX_ = cropX;
        lastCropY_ = cropY;
        lastCropW_ = cropW;
        lastCropH_ = cropH;
    }

    ID3D11VideoProcessorInputView* activeInputView = nullptr;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessorInputView> transientView;
    if (procCacheView) {
        auto it = inputViewCache_.find(procInput);
        if (it != inputViewCache_.end()) {
            activeInputView = it->second.Get();
        }
    }
    if (!activeInputView) {
        D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC inViewDesc{};
        inViewDesc.FourCC = 0;
        inViewDesc.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
        inViewDesc.Texture2D.MipSlice = 0;
        inViewDesc.Texture2D.ArraySlice = 0;

        const HRESULT ivHr = gpu_->VideoDevice()->CreateVideoProcessorInputView(
            procInput, enumerator_.Get(), &inViewDesc, &transientView);
        if (FAILED(ivHr) || !transientView) {
            LogLine("ERROR", "ColorConverter: CreateVideoProcessorInputView failed (0x%08X).", static_cast<unsigned>(ivHr));
            return nullptr;
        }
        activeInputView = transientView.Get();
        if (procCacheView) {
            if (inputViewCache_.size() >= kMaxCachedInputViews) {
                inputViewCache_.clear();
            }
            inputViewCache_.emplace(procInput, std::move(transientView));
        }
    }

    D3D11_VIDEO_PROCESSOR_STREAM stream{};
    stream.Enable = TRUE;
    stream.pInputSurface = activeInputView;

    const size_t slot = poolIndex_;
    poolIndex_ = (poolIndex_ + 1) % kPoolSize;

    const HRESULT hr = gpu_->VideoContext()->VideoProcessorBlt(
        processor_.Get(), outputViews_[slot].Get(), 0, 1, &stream);
    if (FAILED(hr)) {
        LogLine("ERROR", "ColorConverter: VideoProcessorBlt failed (0x%08X).", static_cast<unsigned>(hr));
        return nullptr;
    }

    return nv12Pool_[slot].Get();
}

}  // namespace fr
