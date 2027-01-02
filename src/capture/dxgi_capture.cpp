#include "capture/dxgi_capture.h"
#include "util/clock.h"
#include "util/logger.h"

#include <d3dcompiler.h>

#include <algorithm>
#include <cstring>
#include <vector>

namespace fr {
namespace {

constexpr char kCursorShaderHlsl[] = R"(
struct VSOut {
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};
VSOut VSMain(uint id : SV_VertexID) {
    VSOut o;
    float2 uv = float2((id & 1u) ? 1.0 : 0.0, (id & 2u) ? 1.0 : 0.0);
    o.pos = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);
    o.uv = uv;
    return o;
}
Texture2D cursorTex : register(t0);
SamplerState cursorSamp : register(s0);
float4 PSMain(VSOut i) : SV_Target {
    return cursorTex.Sample(cursorSamp, i.uv);
}
)";

}  // namespace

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
    cursorRtv_.Reset();
    cursorTex_.Reset();
    cursorSrv_.Reset();
    canvasW_ = 0;
    canvasH_ = 0;
    cursorW_ = 0;
    cursorH_ = 0;
    lastCursor_ = nullptr;
    cachedHotX_ = 0;
    cachedHotY_ = 0;
    lastMouseOnlyUs_ = 0;

    if (!gpu_ || !gpu_->Adapter()) {
        return false;
    }

    Microsoft::WRL::ComPtr<IDXGIOutput> output;
    HRESULT hr = gpu_->Adapter()->EnumOutputs(outputIndex_, &output);
    if (FAILED(hr)) {
        LogLine("ERROR", "DxgiCapture: EnumOutputs(%u) failed (0x%08X).", outputIndex_, static_cast<unsigned>(hr));
        return false;
    }

    DXGI_OUTPUT_DESC outDesc{};
    if (SUCCEEDED(output->GetDesc(&outDesc))) {
        monitorRect_ = outDesc.DesktopCoordinates;
    }

    Microsoft::WRL::ComPtr<IDXGIOutput1> output1;
    hr = output.As(&output1);
    if (FAILED(hr)) {
        LogLine("ERROR", "DxgiCapture: QueryInterface(IDXGIOutput1) failed (0x%08X).", static_cast<unsigned>(hr));
        return false;
    }

    hr = output1->DuplicateOutput(gpu_->Device(), &duplication_);
    if (FAILED(hr)) {
        const bool transient = (hr == E_ACCESSDENIED ||
                                hr == DXGI_ERROR_NOT_CURRENTLY_AVAILABLE ||
                                hr == DXGI_ERROR_SESSION_DISCONNECTED ||
                                hr == DXGI_ERROR_UNSUPPORTED);
        const int64_t nowUs = NowMicroseconds();
        if (!transient || lastDupWarnUs_ == 0 || (nowUs - lastDupWarnUs_) >= 2'000'000LL) {
            lastDupWarnUs_ = nowUs;
            LogLine(transient ? "WARN" : "ERROR",
                    "DxgiCapture: DuplicateOutput failed (0x%08X)%s",
                    static_cast<unsigned>(hr),
                    transient ? " (transient Alt+Tab/display switch; retrying)." : ".");
        }
        return false;
    }
    lastDupWarnUs_ = 0;

    DXGI_OUTDUPL_DESC duplDesc{};
    duplication_->GetDesc(&duplDesc);
    width_ = duplDesc.ModeDesc.Width;
    height_ = duplDesc.ModeDesc.Height;
    return true;
}

bool DxgiCapture::EnsureCursorPipeline() {
    if (cursorPipelineReady_) {
        return true;
    }
    if (!gpu_ || !gpu_->Device()) {
        return false;
    }

    Microsoft::WRL::ComPtr<ID3DBlob> vsBlob;
    Microsoft::WRL::ComPtr<ID3DBlob> psBlob;
    HRESULT hr = D3DCompile(kCursorShaderHlsl, std::strlen(kCursorShaderHlsl), nullptr, nullptr, nullptr,
                            "VSMain", "vs_4_0", 0, 0, &vsBlob, nullptr);
    if (FAILED(hr) || !vsBlob) {
        return false;
    }
    hr = D3DCompile(kCursorShaderHlsl, std::strlen(kCursorShaderHlsl), nullptr, nullptr, nullptr,
                    "PSMain", "ps_4_0", 0, 0, &psBlob, nullptr);
    if (FAILED(hr) || !psBlob) {
        return false;
    }

    if (FAILED(gpu_->Device()->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(),
                                                  nullptr, &cursorVs_)) ||
        FAILED(gpu_->Device()->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(),
                                                 nullptr, &cursorPs_))) {
        return false;
    }

    D3D11_SAMPLER_DESC sampDesc{};
    sampDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sampDesc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampDesc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    if (FAILED(gpu_->Device()->CreateSamplerState(&sampDesc, &cursorSampler_))) {
        return false;
    }

    // DrawIconEx outputs premultiplied BGRA into the DIB, so blend with SrcBlend = ONE.
    D3D11_BLEND_DESC blendDesc{};
    blendDesc.RenderTarget[0].BlendEnable = TRUE;
    blendDesc.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
    blendDesc.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    blendDesc.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    blendDesc.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    blendDesc.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    blendDesc.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    blendDesc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (FAILED(gpu_->Device()->CreateBlendState(&blendDesc, &cursorBlend_))) {
        return false;
    }

    cursorPipelineReady_ = true;
    return true;
}

bool DxgiCapture::EnsureCursorCanvas(uint32_t width, uint32_t height) {
    if (cursorCanvas_ && cursorRtv_ && canvasW_ == width && canvasH_ == height) {
        return true;
    }
    cursorCanvas_.Reset();
    cursorRtv_.Reset();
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

    if (FAILED(gpu_->Device()->CreateTexture2D(&desc, nullptr, &cursorCanvas_))) {
        return false;
    }
    if (FAILED(gpu_->Device()->CreateRenderTargetView(cursorCanvas_.Get(), nullptr, &cursorRtv_))) {
        cursorCanvas_.Reset();
        return false;
    }
    canvasW_ = width;
    canvasH_ = height;
    return true;
}

bool DxgiCapture::UploadCursorTexture(HCURSOR hCursor) {
    cursorTex_.Reset();
    cursorSrv_.Reset();
    cursorW_ = 0;
    cursorH_ = 0;
    cachedHotX_ = 0;
    cachedHotY_ = 0;

    ICONINFO ii{};
    if (!GetIconInfo(hCursor, &ii)) {
        return false;
    }
    cachedHotX_ = static_cast<int>(ii.xHotspot);
    cachedHotY_ = static_cast<int>(ii.yHotspot);

    int cw = GetSystemMetrics(SM_CXCURSOR);
    int ch = GetSystemMetrics(SM_CYCURSOR);
    if (ii.hbmColor) {
        BITMAP bm{};
        if (GetObjectW(ii.hbmColor, sizeof(bm), &bm) > 0 && bm.bmWidth > 0 && bm.bmHeight > 0) {
            cw = bm.bmWidth;
            ch = bm.bmHeight;
        }
    } else if (ii.hbmMask) {
        BITMAP bm{};
        if (GetObjectW(ii.hbmMask, sizeof(bm), &bm) > 0 && bm.bmWidth > 0 && bm.bmHeight > 1) {
            cw = bm.bmWidth;
            ch = bm.bmHeight / 2;
        }
    }
    if (ii.hbmMask) DeleteObject(ii.hbmMask);
    if (ii.hbmColor) DeleteObject(ii.hbmColor);
    if (cw <= 0 || ch <= 0 || cw > 256 || ch > 256) {
        return false;
    }

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = cw;
    bmi.bmiHeader.biHeight = -ch;  // top-down BGRA
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* dibBits = nullptr;
    HDC memDc = CreateCompatibleDC(nullptr);
    HBITMAP dib = CreateDIBSection(memDc, &bmi, DIB_RGB_COLORS, &dibBits, nullptr, 0);
    if (!dib || !dibBits) {
        if (dib) DeleteObject(dib);
        if (memDc) DeleteDC(memDc);
        return false;
    }

    const size_t pixelCount = static_cast<size_t>(cw) * static_cast<size_t>(ch);
    std::memset(dibBits, 0, pixelCount * 4);
    HGDIOBJ oldBmp = SelectObject(memDc, dib);
    DrawIconEx(memDc, 0, 0, hCursor, cw, ch, 0, nullptr, DI_NORMAL);
    SelectObject(memDc, oldBmp);

    // If a legacy non-alpha cursor rendered with 0 alpha on visible RGB pixels, reconstruct opaque alpha.
    auto* px = static_cast<uint8_t*>(dibBits);
    bool hasAnyAlpha = false;
    for (size_t i = 0; i < pixelCount; ++i) {
        if (px[i * 4 + 3] != 0) {
            hasAnyAlpha = true;
            break;
        }
    }
    if (!hasAnyAlpha) {
        // Render mask-only to recover transparency for monochrome cursors (e.g. I-beam).
        std::vector<uint8_t> colorCopy(px, px + pixelCount * 4);
        std::memset(dibBits, 0xFF, pixelCount * 4);
        oldBmp = SelectObject(memDc, dib);
        DrawIconEx(memDc, 0, 0, hCursor, cw, ch, 0, nullptr, DI_MASK);
        SelectObject(memDc, oldBmp);
        for (size_t i = 0; i < pixelCount; ++i) {
            const bool opaque = (px[i * 4] == 0) || (colorCopy[i * 4] | colorCopy[i * 4 + 1] | colorCopy[i * 4 + 2]) != 0;
            px[i * 4 + 0] = opaque ? colorCopy[i * 4 + 0] : 0;
            px[i * 4 + 1] = opaque ? colorCopy[i * 4 + 1] : 0;
            px[i * 4 + 2] = opaque ? colorCopy[i * 4 + 2] : 0;
            px[i * 4 + 3] = opaque ? 255 : 0;
        }
    }

    D3D11_TEXTURE2D_DESC td{};
    td.Width = static_cast<UINT>(cw);
    td.Height = static_cast<UINT>(ch);
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    D3D11_SUBRESOURCE_DATA initData{};
    initData.pSysMem = dibBits;
    initData.SysMemPitch = static_cast<UINT>(cw * 4);

    const HRESULT hr = gpu_->Device()->CreateTexture2D(&td, &initData, &cursorTex_);
    DeleteObject(dib);
    DeleteDC(memDc);

    if (FAILED(hr) || !cursorTex_) {
        return false;
    }
    if (FAILED(gpu_->Device()->CreateShaderResourceView(cursorTex_.Get(), nullptr, &cursorSrv_))) {
        cursorTex_.Reset();
        return false;
    }
    cursorW_ = static_cast<UINT>(cw);
    cursorH_ = static_cast<UINT>(ch);
    return true;
}

void DxgiCapture::DrawCursorOnCanvas(const CURSORINFO& ci) {
    if (!cursorRtv_ || !EnsureCursorPipeline() || !ci.hCursor) return;

    if (ci.hCursor != lastCursor_) {
        lastCursor_ = ci.hCursor;
        UploadCursorTexture(ci.hCursor);
    }
    if (!cursorSrv_ || cursorW_ == 0 || cursorH_ == 0) {
        return;
    }

    const int drawX = static_cast<int>(ci.ptScreenPos.x - monitorRect_.left) - cachedHotX_;
    const int drawY = static_cast<int>(ci.ptScreenPos.y - monitorRect_.top) - cachedHotY_;
    if (drawX + static_cast<int>(cursorW_) <= 0 || drawY + static_cast<int>(cursorH_) <= 0 ||
        drawX >= static_cast<int>(canvasW_) || drawY >= static_cast<int>(canvasH_)) {
        return;
    }

    ID3D11DeviceContext* ctx = gpu_->ImmediateContext();
    ID3D11RenderTargetView* rtv = cursorRtv_.Get();
    ctx->OMSetRenderTargets(1, &rtv, nullptr);
    ctx->OMSetDepthStencilState(nullptr, 0);
    ctx->RSSetState(nullptr);

    const float blendFactor[4] = {0.f, 0.f, 0.f, 0.f};
    ctx->OMSetBlendState(cursorBlend_.Get(), blendFactor, 0xFFFFFFFFu);

    D3D11_VIEWPORT vp{};
    vp.TopLeftX = static_cast<float>(drawX);
    vp.TopLeftY = static_cast<float>(drawY);
    vp.Width = static_cast<float>(cursorW_);
    vp.Height = static_cast<float>(cursorH_);
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;
    ctx->RSSetViewports(1, &vp);

    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    ctx->VSSetShader(cursorVs_.Get(), nullptr, 0);
    ctx->PSSetShader(cursorPs_.Get(), nullptr, 0);
    ID3D11ShaderResourceView* srv = cursorSrv_.Get();
    ID3D11SamplerState* samp = cursorSampler_.Get();
    ctx->PSSetShaderResources(0, 1, &srv);
    ctx->PSSetSamplers(0, 1, &samp);

    ctx->Draw(4, 0);

    ID3D11ShaderResourceView* nullSrv = nullptr;
    ID3D11RenderTargetView* nullRtv = nullptr;
    ctx->PSSetShaderResources(0, 1, &nullSrv);
    ctx->OMSetRenderTargets(1, &nullRtv, nullptr);
}

bool DxgiCapture::Recreate() {
    return CreateDuplication();
}

CaptureResult DxgiCapture::AcquireFrame(uint32_t timeoutMs, CapturedFrame& outFrame) {
    if (!duplication_) {
        // Duplication was cleared during a transient Alt+Tab / mode switch; keep signaling AccessLost so
        // RecorderEngine retries Recreate() cleanly instead of terminating the recording/live stream.
        return CaptureResult::AccessLost;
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
    if (hr == DXGI_ERROR_ACCESS_LOST ||
        hr == DXGI_ERROR_SESSION_DISCONNECTED ||
        hr == DXGI_ERROR_INVALID_CALL ||
        hr == E_ACCESSDENIED) {
        return CaptureResult::AccessLost;
    }
    if (FAILED(hr)) {
        LogLine("ERROR", "DxgiCapture: AcquireNextFrame failed (0x%08X).", static_cast<unsigned>(hr));
        return CaptureResult::Error;
    }

    frameAcquired_ = true;

    const bool noDesktopChange = (frameInfo.LastPresentTime.QuadPart == 0 && frameInfo.AccumulatedFrames == 0);
    const bool noMouseChange = (!captureCursor_ || frameInfo.LastMouseUpdateTime.QuadPart == 0);
    if (noDesktopChange && noMouseChange) {
        ReleaseFrame();
        return CaptureResult::Timeout;
    }
    const int64_t nowUs = NowMicroseconds();
    int64_t frameUs = nowUs;
    if (!noDesktopChange && frameInfo.LastPresentTime.QuadPart > 0) {
        const int64_t hwUs = QpcTicksToMicroseconds(frameInfo.LastPresentTime.QuadPart);
        if (hwUs > 0 && hwUs <= nowUs + 50'000LL && hwUs >= nowUs - 250'000LL) {
            frameUs = std::min(hwUs, nowUs);
        }
    }
    if (noDesktopChange && !noMouseChange) {
        // Static desktop/browser where only the cursor moved: cap cursor-only frames to ~20 FPS to keep files tiny.
        if (lastMouseOnlyUs_ > 0 && (frameUs - lastMouseOnlyUs_) < 50'000LL) {
            ReleaseFrame();
            return CaptureResult::Timeout;
        }
        lastMouseOnlyUs_ = frameUs;
    } else {
        lastMouseOnlyUs_ = frameUs;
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
    currentFormat_ = desc.Format;

    outFrame.texture = currentTexture_.Get();
    outFrame.timestampUs = frameUs;
    outFrame.width = width_;
    outFrame.height = height_;
    outFrame.persistentTexture = false;
    return CaptureResult::Frame;
}

void DxgiCapture::PrepareFrameForEncode(CapturedFrame& frame) {
    if (!captureCursor_ || !currentTexture_ || currentFormat_ != DXGI_FORMAT_B8G8R8A8_UNORM) {
        return;
    }
    CURSORINFO ci{};
    ci.cbSize = sizeof(ci);
    const bool cursorVisibleOnMonitor =
        GetCursorInfo(&ci) && (ci.flags & CURSOR_SHOWING) != 0 && ci.hCursor != nullptr &&
        ci.ptScreenPos.x >= monitorRect_.left - 64 && ci.ptScreenPos.x <= monitorRect_.right + 64 &&
        ci.ptScreenPos.y >= monitorRect_.top - 64 && ci.ptScreenPos.y <= monitorRect_.bottom + 64;
    if (cursorVisibleOnMonitor && EnsureCursorCanvas(width_, height_)) {
        gpu_->ImmediateContext()->CopyResource(cursorCanvas_.Get(), currentTexture_.Get());
        DrawCursorOnCanvas(ci);
        frame.texture = cursorCanvas_.Get();
        frame.persistentTexture = true;
    }
}

void DxgiCapture::ReleaseFrame() {
    currentTexture_.Reset();
    currentFormat_ = DXGI_FORMAT_UNKNOWN;
    if (frameAcquired_ && duplication_) {
        duplication_->ReleaseFrame();
        frameAcquired_ = false;
    }
}

}  // namespace fr
