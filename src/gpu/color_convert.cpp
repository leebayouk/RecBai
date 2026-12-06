#include "gpu/color_convert.h"

#include <algorithm>
#include <cstdio>

namespace fr {
namespace {

uint32_t MakeEvenAtLeast2(uint32_t value) noexcept {
    const uint32_t even = value & ~1u;
    return even >= 2u ? even : 2u;
}

}  // namespace

bool ColorConverter::Initialize(D3DContext& gpu, uint32_t outputWidth, uint32_t outputHeight, bool tenBit) {
    gpu_ = &gpu;
    outWidth_ = MakeEvenAtLeast2(outputWidth);
    outHeight_ = MakeEvenAtLeast2(outputHeight);
    inWidth_ = 0;
    inHeight_ = 0;
    lastCropW_ = 0;
    lastCropH_ = 0;
    poolIndex_ = 0;
    isTenBit_ = tenBit;
    inputViewCache_.clear();

    auto createPool = [&](DXGI_FORMAT fmt) -> bool {
        D3D11_TEXTURE2D_DESC texDesc{};
        texDesc.Width = outWidth_;
        texDesc.Height = outHeight_;
        texDesc.MipLevels = 1;
        texDesc.ArraySize = 1;
        texDesc.Format = fmt;
        texDesc.SampleDesc.Count = 1;
        texDesc.Usage = D3D11_USAGE_DEFAULT;
        texDesc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

        for (size_t i = 0; i < kPoolSize; ++i) {
            nv12Pool_[i].Reset();
            outputViews_[i].Reset();
            const HRESULT hr = gpu_->Device()->CreateTexture2D(&texDesc, nullptr, &nv12Pool_[i]);
            if (FAILED(hr)) {
                return false;
            }
        }
        return true;
    };

    if (isTenBit_) {
        if (!createPool(DXGI_FORMAT_P010) || !EnsureProcessor(outWidth_, outHeight_)) {
            isTenBit_ = false;
            inWidth_ = 0;
            inHeight_ = 0;
        } else {
            return true;
        }
    }

    if (!createPool(DXGI_FORMAT_NV12)) {
        std::fprintf(stderr, "[ColorConverter] CreateTexture2D(NV12) failed.\n");
        return false;
    }
    return EnsureProcessor(outWidth_, outHeight_);
}

bool ColorConverter::EnsureProcessor(uint32_t inWidth, uint32_t inHeight) {
    if (processor_ && inWidth == inWidth_ && inHeight == inHeight_) {
        return true;
    }

    enumerator_.Reset();
    processor_.Reset();
    inputViewCache_.clear();
    lastCropW_ = 0;
    lastCropH_ = 0;

    D3D11_VIDEO_PROCESSOR_CONTENT_DESC contentDesc{};
    contentDesc.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    contentDesc.InputWidth = inWidth;
    contentDesc.InputHeight = inHeight;
    contentDesc.OutputWidth = outWidth_;
    contentDesc.OutputHeight = outHeight_;
    contentDesc.Usage = D3D11_VIDEO_USAGE_OPTIMAL_QUALITY;

    HRESULT hr = gpu_->VideoDevice()->CreateVideoProcessorEnumerator(&contentDesc, &enumerator_);
    if (FAILED(hr)) {
        std::fprintf(stderr, "[ColorConverter] CreateVideoProcessorEnumerator failed: 0x%08X\n",
                     static_cast<unsigned>(hr));
        return false;
    }

    hr = gpu_->VideoDevice()->CreateVideoProcessor(enumerator_.Get(), 0, &processor_);
    if (FAILED(hr)) {
        std::fprintf(stderr, "[ColorConverter] CreateVideoProcessor failed: 0x%08X\n",
                     static_cast<unsigned>(hr));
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
            std::fprintf(stderr, "[ColorConverter] CreateVideoProcessorOutputView failed: 0x%08X\n",
                         static_cast<unsigned>(hr));
            return false;
        }
    }

    inWidth_ = inWidth;
    inHeight_ = inHeight;
    return true;
}

ID3D11Texture2D* ColorConverter::Convert(ID3D11Texture2D* bgraInput,
                                         uint32_t srcWidth,
                                         uint32_t srcHeight) {
    if (!gpu_ || !bgraInput) {
        return nullptr;
    }

    D3D11_TEXTURE2D_DESC srcDesc{};
    bgraInput->GetDesc(&srcDesc);
    if (srcDesc.Width == 0 || srcDesc.Height == 0) {
        return nullptr;
    }

    const uint32_t cropW = (srcWidth > 0) ? std::min(srcWidth, srcDesc.Width) : srcDesc.Width;
    const uint32_t cropH = (srcHeight > 0) ? std::min(srcHeight, srcDesc.Height) : srcDesc.Height;

    if (!EnsureProcessor(srcDesc.Width, srcDesc.Height)) {
        return nullptr;
    }

    if (cropW != lastCropW_ || cropH != lastCropH_) {
        const RECT srcRect{0, 0, static_cast<LONG>(cropW), static_cast<LONG>(cropH)};
        gpu_->VideoContext()->VideoProcessorSetStreamSourceRect(processor_.Get(), 0, TRUE, &srcRect);
        lastCropW_ = cropW;
        lastCropH_ = cropH;
    }

    ID3D11VideoProcessorInputView* cachedView = nullptr;
    auto it = inputViewCache_.find(bgraInput);
    if (it != inputViewCache_.end()) {
        cachedView = it->second.Get();
    } else {
        if (inputViewCache_.size() >= 16) {
            inputViewCache_.clear();
        }
        D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC inViewDesc{};
        inViewDesc.FourCC = 0;
        inViewDesc.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
        inViewDesc.Texture2D.MipSlice = 0;
        inViewDesc.Texture2D.ArraySlice = 0;

        Microsoft::WRL::ComPtr<ID3D11VideoProcessorInputView> inputView;
        const HRESULT hr = gpu_->VideoDevice()->CreateVideoProcessorInputView(
            bgraInput, enumerator_.Get(), &inViewDesc, &inputView);
        if (FAILED(hr)) {
            std::fprintf(stderr, "[ColorConverter] CreateVideoProcessorInputView failed: 0x%08X\n",
                         static_cast<unsigned>(hr));
            return nullptr;
        }
        cachedView = inputView.Get();
        inputViewCache_.emplace(bgraInput, std::move(inputView));
    }

    D3D11_VIDEO_PROCESSOR_STREAM stream{};
    stream.Enable = TRUE;
    stream.pInputSurface = cachedView;

    const size_t slot = poolIndex_;
    poolIndex_ = (poolIndex_ + 1) % kPoolSize;

    const HRESULT hr = gpu_->VideoContext()->VideoProcessorBlt(
        processor_.Get(), outputViews_[slot].Get(), 0, 1, &stream);
    if (FAILED(hr)) {
        std::fprintf(stderr, "[ColorConverter] VideoProcessorBlt failed: 0x%08X\n",
                     static_cast<unsigned>(hr));
        return nullptr;
    }

    return nv12Pool_[slot].Get();
}

}  // namespace fr
