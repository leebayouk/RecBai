#include "capture/dxgi_capture.h"
#include "util/clock.h"

#include <cstdio>

namespace fr {

bool DxgiCapture::Initialize(D3DContext& gpu, uint32_t outputIndex) {
    gpu_ = &gpu;
    outputIndex_ = outputIndex;
    return CreateDuplication();
}

bool DxgiCapture::CreateDuplication() {
    ReleaseFrame();
    duplication_.Reset();

    if (!gpu_ || !gpu_->Adapter()) {
        return false;
    }

    Microsoft::WRL::ComPtr<IDXGIOutput> output;
    HRESULT hr = gpu_->Adapter()->EnumOutputs(outputIndex_, &output);
    if (FAILED(hr)) {
        std::fprintf(stderr, "[DxgiCapture] EnumOutputs(%u) failed: 0x%08X\n",
                     outputIndex_, static_cast<unsigned>(hr));
        return false;
    }

    Microsoft::WRL::ComPtr<IDXGIOutput1> output1;
    hr = output.As(&output1);
    if (FAILED(hr)) {
        std::fprintf(stderr, "[DxgiCapture] QueryInterface(IDXGIOutput1) failed: 0x%08X\n",
                     static_cast<unsigned>(hr));
        return false;
    }

    hr = output1->DuplicateOutput(gpu_->Device(), &duplication_);
    if (FAILED(hr)) {
        std::fprintf(stderr, "[DxgiCapture] DuplicateOutput failed: 0x%08X\n",
                     static_cast<unsigned>(hr));
        return false;
    }

    DXGI_OUTDUPL_DESC duplDesc{};
    duplication_->GetDesc(&duplDesc);
    width_ = duplDesc.ModeDesc.Width;
    height_ = duplDesc.ModeDesc.Height;
    return true;
}

bool DxgiCapture::Recreate() {
    return CreateDuplication();
}

CaptureResult DxgiCapture::AcquireFrame(uint32_t timeoutMs, CapturedFrame& outFrame) {
    if (!duplication_) {
        return CaptureResult::Error;
    }

    if (frameAcquired_) {
        ReleaseFrame();
    }

    DXGI_OUTDUPL_FRAME_INFO frameInfo{};
    Microsoft::WRL::ComPtr<IDXGIResource> desktopResource;
    const HRESULT hr = duplication_->AcquireNextFrame(timeoutMs, &frameInfo, &desktopResource);

    if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
        return CaptureResult::Timeout;
    }
    if (hr == DXGI_ERROR_ACCESS_LOST) {
        return CaptureResult::AccessLost;
    }
    if (FAILED(hr)) {
        std::fprintf(stderr, "[DxgiCapture] AcquireNextFrame failed: 0x%08X\n",
                     static_cast<unsigned>(hr));
        return CaptureResult::Error;
    }

    frameAcquired_ = true;

    // Skip pointer-only updates where no desktop pixels changed to avoid wasted encodes.
    if (frameInfo.LastPresentTime.QuadPart == 0 && frameInfo.AccumulatedFrames == 0) {
        ReleaseFrame();
        return CaptureResult::Timeout;
    }

    const HRESULT qiHr = desktopResource.As(&currentTexture_);
    if (FAILED(qiHr) || !currentTexture_) {
        ReleaseFrame();
        return CaptureResult::Error;
    }

    D3D11_TEXTURE2D_DESC desc{};
    currentTexture_->GetDesc(&desc);
    width_ = desc.Width;
    height_ = desc.Height;

    outFrame.texture = currentTexture_.Get();
    outFrame.timestampUs = NowMicroseconds();
    outFrame.width = width_;
    outFrame.height = height_;
    return CaptureResult::Frame;
}

void DxgiCapture::ReleaseFrame() {
    currentTexture_.Reset();
    if (frameAcquired_ && duplication_) {
        duplication_->ReleaseFrame();
        frameAcquired_ = false;
    }
}

}  // namespace fr
