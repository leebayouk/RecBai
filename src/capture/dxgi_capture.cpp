#include "capture/dxgi_capture.h"
#include "util/clock.h"

#include <cstdio>

namespace fr {

bool DxgiCapture::Initialize(D3DContext& gpu, uint32_t outputIndex, bool captureCursor) {
    gpu_ = &gpu;
    outputIndex_ = outputIndex;
    captureCursor_ = captureCursor;
    return CreateDuplication();
}

bool DxgiCapture::CreateDuplication() {
    ReleaseFrame();
    duplication_.Reset();
    cursorCanvas_.Reset();
    canvasW_ = 0;
    canvasH_ = 0;
    lastCursor_ = nullptr;
    cachedHotX_ = 0;
    cachedHotY_ = 0;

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

    DXGI_OUTPUT_DESC outDesc{};
    if (SUCCEEDED(output->GetDesc(&outDesc))) {
        monitorRect_ = outDesc.DesktopCoordinates;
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

bool DxgiCapture::EnsureCursorCanvas(uint32_t width, uint32_t height) {
    if (cursorCanvas_ && canvasW_ == width && canvasH_ == height) {
        return true;
    }
    cursorCanvas_.Reset();
    canvasW_ = 0;
    canvasH_ = 0;

    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    desc.MiscFlags = D3D11_RESOURCE_MISC_GDI_COMPATIBLE;

    if (FAILED(gpu_->Device()->CreateTexture2D(&desc, nullptr, &cursorCanvas_))) {
        return false;
    }
    canvasW_ = width;
    canvasH_ = height;
    return true;
}

void DxgiCapture::DrawCursorOnCanvas() {
    if (!cursorCanvas_) return;

    CURSORINFO ci{};
    ci.cbSize = sizeof(ci);
    if (!GetCursorInfo(&ci) || (ci.flags & CURSOR_SHOWING) == 0 || !ci.hCursor) {
        return;
    }

    if (ci.hCursor != lastCursor_) {
        lastCursor_ = ci.hCursor;
        cachedHotX_ = 0;
        cachedHotY_ = 0;
        ICONINFO ii{};
        if (GetIconInfo(ci.hCursor, &ii)) {
            cachedHotX_ = static_cast<int>(ii.xHotspot);
            cachedHotY_ = static_cast<int>(ii.yHotspot);
            if (ii.hbmMask) DeleteObject(ii.hbmMask);
            if (ii.hbmColor) DeleteObject(ii.hbmColor);
        }
    }

    const int drawX = static_cast<int>(ci.ptScreenPos.x - monitorRect_.left) - cachedHotX_;
    const int drawY = static_cast<int>(ci.ptScreenPos.y - monitorRect_.top) - cachedHotY_;
    if (drawX < -128 || drawY < -128 ||
        drawX > static_cast<int>(canvasW_) + 128 ||
        drawY > static_cast<int>(canvasH_) + 128) {
        return;  // Cursor is on another monitor
    }

    Microsoft::WRL::ComPtr<IDXGISurface1> surface1;
    if (FAILED(cursorCanvas_.As(&surface1)) || !surface1) {
        return;
    }
    HDC hdc = nullptr;
    if (SUCCEEDED(surface1->GetDC(FALSE, &hdc)) && hdc) {
        DrawIconEx(hdc, drawX, drawY, ci.hCursor, 0, 0, 0, nullptr, DI_NORMAL | DI_DEFAULTSIZE);
        surface1->ReleaseDC(nullptr);
    }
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

    // Skip empty updates when neither pixels nor (if cursor enabled) pointer changed.
    const bool noDesktopChange = (frameInfo.LastPresentTime.QuadPart == 0 && frameInfo.AccumulatedFrames == 0);
    const bool noMouseChange = (!captureCursor_ || frameInfo.LastMouseUpdateTime.QuadPart == 0);
    if (noDesktopChange && noMouseChange) {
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

    ID3D11Texture2D* outputTex = currentTexture_.Get();
    if (captureCursor_ && desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM &&
        EnsureCursorCanvas(width_, height_)) {
        gpu_->ImmediateContext()->CopyResource(cursorCanvas_.Get(), currentTexture_.Get());
        DrawCursorOnCanvas();
        outputTex = cursorCanvas_.Get();
    }

    outFrame.texture = outputTex;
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
