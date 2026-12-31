#include "gpu/color_convert.h"
#include "util/logger.h"

#include <algorithm>

namespace fr {
namespace {

uint32_t MakeEvenAtLeast2(uint32_t value) noexcept {
    const uint32_t even = value & ~1u;
    return even >= 2u ? even : 2u;
}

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
    contentDesc.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;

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

    const uint32_t cropX = (srcX < srcDesc.Width) ? srcX : 0u;
    const uint32_t cropY = (srcY < srcDesc.Height) ? srcY : 0u;
    const uint32_t availW = srcDesc.Width - cropX;
    const uint32_t availH = srcDesc.Height - cropY;
    const uint32_t cropW = (srcWidth > 0) ? std::min(srcWidth, availW) : availW;
    const uint32_t cropH = (srcHeight > 0) ? std::min(srcHeight, availH) : availH;

    if (!EnsureProcessor(srcDesc.Width, srcDesc.Height)) {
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
    if (cacheInputView) {
        auto it = inputViewCache_.find(bgraInput);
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
            bgraInput, enumerator_.Get(), &inViewDesc, &transientView);
        if (FAILED(ivHr) || !transientView) {
            LogLine("ERROR", "ColorConverter: CreateVideoProcessorInputView failed (0x%08X).", static_cast<unsigned>(ivHr));
            return nullptr;
        }
        activeInputView = transientView.Get();
        if (cacheInputView) {
            if (inputViewCache_.size() >= kMaxCachedInputViews) {
                inputViewCache_.clear();
            }
            inputViewCache_.emplace(bgraInput, std::move(transientView));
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
