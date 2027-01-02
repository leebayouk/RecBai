// leebayouk-recbai-d2d
#include "ui/d2d_renderer.h"
#include "util/logger.h"

#include <d3d11_1.h>
#include <dwmapi.h>
#include <dxgi1_3.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace fr {

D2dRenderer::~D2dRenderer() {
    Shutdown();
}

void D2dRenderer::Shutdown() {
    ClearPreviewFrame();
    previewClipGeom_.Reset();
    previewClipRect_ = {};
    previewClipRad_ = 0.0f;
    thumbClipGeom_.Reset();
    thumbClipW_ = 0.0f;
    thumbClipH_ = 0.0f;
    thumbClipRad_ = 0.0f;
    layoutCache_.clear();
    logoBitmap_.Reset();
    recCoreBlueBrush_.Reset();
    recAuraBlueBrush_.Reset();
    recCoreAmberBrush_.Reset();
    recCoreRedBrush_.Reset();
    recAuraAmberBrush_.Reset();
    recAuraRedBrush_.Reset();
    dashedStroke_.Reset();
    brush_.Reset();
    targetBitmap_.Reset();
    if (d2dCtx_) {
        d2dCtx_->SetTarget(nullptr);
    }
    if (frameLatencyWaitable_) {
        CloseHandle(frameLatencyWaitable_);
        frameLatencyWaitable_ = nullptr;
    }
    waitableSwapChain_ = false;
    swapChain_.Reset();
    d2dCtx_.Reset();
    d2dDevice_.Reset();
    fmtBrand_.Reset();
    fmtTitle_.Reset();
    fmtSection_.Reset();
    fmtBody_.Reset();
    fmtBodyBold_.Reset();
    fmtSmall_.Reset();
    fmtSmallBold_.Reset();
    fmtCaption_.Reset();
    fmtTimer_.Reset();
    ellipsisSign_.Reset();
    dwriteFactory_.Reset();
    d2dFactory_.Reset();
    uiGpu_.Reset();
}

bool D2dRenderer::Initialize(HWND hwnd, uint32_t physWidth, uint32_t physHeight, UINT dpi) {
    Shutdown();
    suspended_ = false;
    hwnd_ = hwnd;
    dpi_ = (dpi > 0) ? dpi : 96u;
    physW_ = std::max(1u, physWidth);
    physH_ = std::max(1u, physHeight);
    dipW_ = static_cast<float>(physW_) * 96.0f / static_cast<float>(dpi_);
    dipH_ = static_cast<float>(physH_) * 96.0f / static_cast<float>(dpi_);

    if (!CreateDeviceResources()) {
        return false;
    }
    if (!CreateTextFormats()) {
        return false;
    }
    if (!CreateSwapChainResources(physW_, physH_)) {
        return false;
    }
    if (!logoPixels_.empty() && logoSize_ > 0) {
        RecreateLogoBitmapFromPixels();
    }
    return true;
}

bool D2dRenderer::CreateDeviceResources() {
    int primaryAdapter = D3DContext::FindDisplayAdapterIndex(0);
    if (primaryAdapter < 0) primaryAdapter = 0;
    if (!uiGpu_.Initialize(static_cast<uint32_t>(primaryAdapter))) {
        if (primaryAdapter == 0 || !uiGpu_.Initialize(0)) {
            LogLine("ERROR", "D2dRenderer: D3DContext initialization failed.");
            return false;
        }
    }

    D2D1_FACTORY_OPTIONS opts{};
    HRESULT hr = D2D1CreateFactory(
        D2D1_FACTORY_TYPE_MULTI_THREADED,
        __uuidof(ID2D1Factory1),
        &opts,
        reinterpret_cast<void**>(d2dFactory_.GetAddressOf()));
    if (FAILED(hr) || !d2dFactory_) {
        LogLine("ERROR", "D2dRenderer: D2D1CreateFactory failed (0x%08X).", static_cast<unsigned>(hr));
        return false;
    }

    {
        Microsoft::WRL::ComPtr<IDXGIDevice1> dxgiDev1;
        if (uiGpu_.DxgiDevice() && SUCCEEDED(uiGpu_.DxgiDevice()->QueryInterface(IID_PPV_ARGS(&dxgiDev1))) && dxgiDev1) {
            dxgiDev1->SetMaximumFrameLatency(1);
        }
    }

    hr = d2dFactory_->CreateDevice(uiGpu_.DxgiDevice(), &d2dDevice_);
    if (FAILED(hr) || !d2dDevice_) {
        LogLine("ERROR", "D2dRenderer: CreateDevice failed (0x%08X).", static_cast<unsigned>(hr));
        return false;
    }

    hr = d2dDevice_->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &d2dCtx_);
    if (FAILED(hr) || !d2dCtx_) {
        LogLine("ERROR", "D2dRenderer: CreateDeviceContext failed (0x%08X).", static_cast<unsigned>(hr));
        return false;
    }

    d2dCtx_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    d2dCtx_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

    hr = d2dCtx_->CreateSolidColorBrush(theme::kText, &brush_);
    if (FAILED(hr) || !brush_) {
        return false;
    }

    auto makeRadial = [&](const D2D1_GRADIENT_STOP* stops, UINT32 count,
                          Microsoft::WRL::ComPtr<ID2D1RadialGradientBrush>& outBrush) {
        Microsoft::WRL::ComPtr<ID2D1GradientStopCollection> coll;
        if (SUCCEEDED(d2dCtx_->CreateGradientStopCollection(stops, count, &coll)) && coll) {
            const D2D1_RADIAL_GRADIENT_BRUSH_PROPERTIES props = D2D1::RadialGradientBrushProperties(
                D2D1::Point2F(0.0f, 0.0f), D2D1::Point2F(0.0f, 0.0f), 1.0f, 1.0f);
            d2dCtx_->CreateRadialGradientBrush(props, coll.Get(), &outBrush);
        }
    };
    const D2D1_GRADIENT_STOP auraRedStops[3] = {
        {0.0f,  theme::Rgba(255, 68, 62, 0.44f)},
        {0.55f, theme::Rgba(235, 55, 55, 0.16f)},
        {1.0f,  theme::Rgba(235, 55, 55, 0.00f)},
    };
    const D2D1_GRADIENT_STOP auraAmberStops[3] = {
        {0.0f,  theme::Rgba(251, 191, 73, 0.42f)},
        {0.55f, theme::Rgba(245, 166, 35, 0.14f)},
        {1.0f,  theme::Rgba(245, 166, 35, 0.00f)},
    };
    const D2D1_GRADIENT_STOP coreRedStops[3] = {
        {0.0f,  theme::Rgba(255, 102, 92, 1.0f)},
        {0.55f, theme::Rgba(235, 55, 55, 1.0f)},
        {1.0f,  theme::Rgba(178, 30, 36, 1.0f)},
    };
    const D2D1_GRADIENT_STOP coreAmberStops[3] = {
        {0.0f,  theme::Rgba(255, 210, 102, 1.0f)},
        {0.55f, theme::Rgba(245, 166, 35, 1.0f)},
        {1.0f,  theme::Rgba(196, 118, 16, 1.0f)},
    };
    makeRadial(auraRedStops, 3, recAuraRedBrush_);
    makeRadial(auraAmberStops, 3, recAuraAmberBrush_);
    makeRadial(coreRedStops, 3, recCoreRedBrush_);
    makeRadial(coreAmberStops, 3, recCoreAmberBrush_);
    const D2D1_GRADIENT_STOP auraBlueStops[3] = {
        {0.0f,  theme::Rgba(56, 168, 255, 0.44f)},
        {0.55f, theme::Rgba(24, 144, 255, 0.16f)},
        {1.0f,  theme::Rgba(24, 144, 255, 0.00f)},
    };
    const D2D1_GRADIENT_STOP coreBlueStops[3] = {
        {0.0f,  theme::Rgba(92, 190, 255, 1.0f)},
        {0.55f, theme::Rgba(24, 144, 255, 1.0f)},
        {1.0f,  theme::Rgba(12, 92, 198, 1.0f)},
    };
    makeRadial(auraBlueStops, 3, recAuraBlueBrush_);
    makeRadial(coreBlueStops, 3, recCoreBlueBrush_);
    if (d2dFactory_) {
        const D2D1_STROKE_STYLE_PROPERTIES ssp = D2D1::StrokeStyleProperties(
            D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT,
            D2D1_LINE_JOIN_MITER, 10.0f, D2D1_DASH_STYLE_DASH, 0.0f);
        d2dFactory_->CreateStrokeStyle(ssp, nullptr, 0, &dashedStroke_);
    }

    hr = DWriteCreateFactory(
        DWRITE_FACTORY_TYPE_SHARED,
        __uuidof(IDWriteFactory),
        reinterpret_cast<IUnknown**>(dwriteFactory_.GetAddressOf()));
    if (FAILED(hr) || !dwriteFactory_) {
        LogLine("ERROR", "D2dRenderer: DWriteCreateFactory failed (0x%08X).", static_cast<unsigned>(hr));
        return false;
    }
    return true;
}

bool D2dRenderer::CreateTextFormats() {
    if (!dwriteFactory_) return false;

    auto makeFmt = [&](float sizeDip, DWRITE_FONT_WEIGHT weight,
                       Microsoft::WRL::ComPtr<IDWriteTextFormat>& outFmt) -> bool {
        outFmt.Reset();
        const HRESULT hr = dwriteFactory_->CreateTextFormat(
            L"Segoe UI",
            nullptr,
            weight,
            DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL,
            sizeDip,
            L"en-us",
            &outFmt);
        if (FAILED(hr) || !outFmt) return false;
        outFmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        return true;
    };

    if (!makeFmt(18.5f, DWRITE_FONT_WEIGHT_BOLD, fmtBrand_) ||
        !makeFmt(15.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, fmtTitle_) ||
        !makeFmt(10.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, fmtSection_) ||
        !makeFmt(12.5f, DWRITE_FONT_WEIGHT_NORMAL, fmtBody_) ||
        !makeFmt(12.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, fmtBodyBold_) ||
        !makeFmt(11.5f, DWRITE_FONT_WEIGHT_NORMAL, fmtSmall_) ||
        !makeFmt(11.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, fmtSmallBold_) ||
        !makeFmt(10.5f, DWRITE_FONT_WEIGHT_NORMAL, fmtCaption_) ||
        !makeFmt(16.5f, DWRITE_FONT_WEIGHT_BOLD, fmtTimer_)) {
        return false;
    }

    dwriteFactory_->CreateEllipsisTrimmingSign(fmtBody_.Get(), &ellipsisSign_);
    return true;
}

bool D2dRenderer::CreateSwapChainResources(uint32_t physWidth, uint32_t physHeight) {
    if (!hwnd_ || !d2dCtx_ || !uiGpu_.Adapter()) return false;

    targetBitmap_.Reset();
    d2dCtx_->SetTarget(nullptr);

    if (!swapChain_) {
        Microsoft::WRL::ComPtr<IDXGIFactory2> factory2;
        HRESULT hr = uiGpu_.Adapter()->GetParent(IID_PPV_ARGS(&factory2));
        if (FAILED(hr) || !factory2) {
            LogLine("ERROR", "D2dRenderer: Failed to query IDXGIFactory2 (0x%08X).", static_cast<unsigned>(hr));
            return false;
        }

        DXGI_SWAP_CHAIN_DESC1 scDesc{};
        scDesc.Width = physWidth;
        scDesc.Height = physHeight;
        scDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        scDesc.SampleDesc.Count = 1;
        scDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        scDesc.BufferCount = 2;
        scDesc.Scaling = DXGI_SCALING_NONE;
        scDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        scDesc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
        scDesc.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;

        waitableSwapChain_ = true;
        hr = factory2->CreateSwapChainForHwnd(uiGpu_.Device(), hwnd_, &scDesc, nullptr, nullptr, &swapChain_);
        if (FAILED(hr) || !swapChain_) {
            waitableSwapChain_ = false;
            scDesc.Flags = 0;
            scDesc.Scaling = DXGI_SCALING_STRETCH;
            scDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
            hr = factory2->CreateSwapChainForHwnd(uiGpu_.Device(), hwnd_, &scDesc, nullptr, nullptr, &swapChain_);
        }
        if (FAILED(hr) || !swapChain_) {
            LogLine("ERROR", "D2dRenderer: CreateSwapChainForHwnd failed (0x%08X).", static_cast<unsigned>(hr));
            return false;
        }
        if (waitableSwapChain_) {
            Microsoft::WRL::ComPtr<IDXGISwapChain2> sc2;
            if (SUCCEEDED(swapChain_.As(&sc2)) && sc2) {
                sc2->SetMaximumFrameLatency(1);
                frameLatencyWaitable_ = sc2->GetFrameLatencyWaitableObject();
            }
        }
        factory2->MakeWindowAssociation(hwnd_, DXGI_MWA_NO_ALT_ENTER);
    } else {
        const UINT scFlags = waitableSwapChain_ ? DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT : 0u;
        const HRESULT rHr = swapChain_->ResizeBuffers(0, physWidth, physHeight, DXGI_FORMAT_UNKNOWN, scFlags);
        if (FAILED(rHr)) {
            LogLine("WARN", "D2dRenderer: ResizeBuffers(%ux%u) failed (0x%08X).",
                    physWidth, physHeight, static_cast<unsigned>(rHr));
            return false;
        }
    }

    Microsoft::WRL::ComPtr<IDXGISurface> backBuffer;
    HRESULT hr = swapChain_->GetBuffer(0, IID_PPV_ARGS(&backBuffer));
    if (FAILED(hr) || !backBuffer) {
        return false;
    }

    const float fDpi = static_cast<float>(dpi_);
    D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE),
        fDpi, fDpi);

    hr = d2dCtx_->CreateBitmapFromDxgiSurface(backBuffer.Get(), &bp, &targetBitmap_);
    if (FAILED(hr) || !targetBitmap_) {
        LogLine("ERROR", "D2dRenderer: CreateBitmapFromDxgiSurface failed (0x%08X).", static_cast<unsigned>(hr));
        return false;
    }

    d2dCtx_->SetTarget(targetBitmap_.Get());
    d2dCtx_->SetDpi(fDpi, fDpi);
    return true;
}

void D2dRenderer::SuspendForHidden() noexcept {
    if (suspended_) return;
    suspended_ = true;
    ClearPreviewFrame();
    layoutCache_.clear();
    targetBitmap_.Reset();
    if (d2dCtx_) {
        d2dCtx_->SetTarget(nullptr);
    }
    if (frameLatencyWaitable_) {
        CloseHandle(frameLatencyWaitable_);
        frameLatencyWaitable_ = nullptr;
    }
    waitableSwapChain_ = false;
    swapChain_.Reset();
    if (uiGpu_.ImmediateContext()) {
        uiGpu_.ImmediateContext()->ClearState();
        uiGpu_.ImmediateContext()->Flush();
    }
    if (uiGpu_.DxgiDevice()) {
        Microsoft::WRL::ComPtr<IDXGIDevice3> dxgi3;
        if (SUCCEEDED(uiGpu_.DxgiDevice()->QueryInterface(IID_PPV_ARGS(&dxgi3))) && dxgi3) {
            dxgi3->Trim();
        }
    }
}

bool D2dRenderer::Resize(uint32_t physWidth, uint32_t physHeight, UINT dpi) {
    const UINT nextDpi = (dpi > 0) ? dpi : 96u;
    if (nextDpi != dpi_) {
        layoutCache_.clear();
    }
    dpi_ = nextDpi;
    physW_ = std::max(1u, physWidth);
    physH_ = std::max(1u, physHeight);
    dipW_ = static_cast<float>(physW_) * 96.0f / static_cast<float>(dpi_);
    dipH_ = static_cast<float>(physH_) * 96.0f / static_cast<float>(dpi_);
    suspended_ = false;
    if (!d2dCtx_) {
        return Initialize(hwnd_, physW_, physH_, dpi_);
    }
    if (!CreateSwapChainResources(physW_, physH_)) {
        return Initialize(hwnd_, physW_, physH_, dpi_);
    }
    return true;
}

bool D2dRenderer::BeginDraw() {
    if (suspended_) {
        suspended_ = false;
        if (!d2dCtx_ || !CreateSwapChainResources(physW_, physH_)) {
            if (!hwnd_ || !Initialize(hwnd_, physW_, physH_, dpi_)) {
                return false;
            }
        }
    } else if (!targetBitmap_) {
        if (!hwnd_ || !Initialize(hwnd_, physW_, physH_, dpi_)) {
            return false;
        }
    }
    d2dCtx_->BeginDraw();
    d2dCtx_->SetTransform(D2D1::Matrix3x2F::Identity());
    return true;
}

bool D2dRenderer::EndDraw() {
    if (!d2dCtx_ || !swapChain_) return false;
    const HRESULT endHr = d2dCtx_->EndDraw();
    if (endHr == D2DERR_RECREATE_TARGET) {
        Initialize(hwnd_, physW_, physH_, dpi_);
        return false;
    }
    const HRESULT presHr = swapChain_->Present(1, 0);
    if (presHr == DXGI_ERROR_DEVICE_REMOVED || presHr == DXGI_ERROR_DEVICE_RESET) {
        Initialize(hwnd_, physW_, physH_, dpi_);
        return false;
    }
    return SUCCEEDED(endHr);
}

void D2dRenderer::WaitForVSync(DWORD timeoutMs) const noexcept {
    if (frameLatencyWaitable_) {
        WaitForSingleObjectEx(frameLatencyWaitable_, timeoutMs, TRUE);
    }
    // On non-waitable fallback swapchains, EndDraw() calls Present(1, 0) which already blocks for VSync;
    // skipping an extra DwmFlush() avoids double-waiting and halving UI smoothness to 30 FPS.
}

void D2dRenderer::RecreateLogoBitmapFromPixels() {
    logoBitmap_.Reset();
    if (!d2dCtx_ || logoPixels_.empty() || logoSize_ == 0) return;
    D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_NONE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    d2dCtx_->CreateBitmap(D2D1::SizeU(logoSize_, logoSize_), logoPixels_.data(), logoSize_ * 4u, &bp, &logoBitmap_);
}

void D2dRenderer::LoadAppLogoIcon(HICON hIcon) {
    logoBitmap_.Reset();
    logoPixels_.clear();
    logoSize_ = 0;
    if (!hIcon) return;

    constexpr uint32_t kSz = 32;
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = static_cast<LONG>(kSz);
    bmi.bmiHeader.biHeight = -static_cast<LONG>(kSz);
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HDC memDc = CreateCompatibleDC(nullptr);
    HBITMAP dib = CreateDIBSection(memDc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!dib || !bits) {
        if (dib) DeleteObject(dib);
        if (memDc) DeleteDC(memDc);
        return;
    }
    std::memset(bits, 0, kSz * kSz * 4u);
    HGDIOBJ oldBmp = SelectObject(memDc, dib);
    DrawIconEx(memDc, 0, 0, hIcon, static_cast<int>(kSz), static_cast<int>(kSz), 0, nullptr, DI_NORMAL);
    SelectObject(memDc, oldBmp);

    logoPixels_.resize(kSz * kSz * 4u);
    std::memcpy(logoPixels_.data(), bits, logoPixels_.size());
    for (uint32_t i = 0; i < kSz * kSz; ++i) {
        const uint32_t a = logoPixels_[i * 4u + 3u];
        if (a < 255u) {
            logoPixels_[i * 4u + 0u] = static_cast<uint8_t>((logoPixels_[i * 4u + 0u] * a) / 255u);
            logoPixels_[i * 4u + 1u] = static_cast<uint8_t>((logoPixels_[i * 4u + 1u] * a) / 255u);
            logoPixels_[i * 4u + 2u] = static_cast<uint8_t>((logoPixels_[i * 4u + 2u] * a) / 255u);
        }
    }
    logoSize_ = kSz;

    DeleteObject(dib);
    DeleteDC(memDc);
    RecreateLogoBitmapFromPixels();
}

void D2dRenderer::DrawLogo(const D2D1_RECT_F& destRect) {
    if (!d2dCtx_ || !logoBitmap_) return;
    d2dCtx_->DrawBitmap(logoBitmap_.Get(), &destRect, 1.0f, D2D1_INTERPOLATION_MODE_LINEAR);
}

bool D2dRenderer::EnsurePreviewTarget(uint32_t w, uint32_t h) {
    if (!d2dCtx_ || !uiGpu_.Device() || w == 0 || h == 0) return false;
    if (previewTex_ && previewBitmap_ && previewTexW_ == w && previewTexH_ == h) {
        return true;
    }
    ClearPreviewFrame();

    D3D11_TEXTURE2D_DESC dstDesc{};
    dstDesc.Width = w;
    dstDesc.Height = h;
    dstDesc.MipLevels = 1;
    dstDesc.ArraySize = 1;
    dstDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    dstDesc.SampleDesc.Count = 1;
    dstDesc.Usage = D3D11_USAGE_DEFAULT;
    dstDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    if (FAILED(uiGpu_.Device()->CreateTexture2D(&dstDesc, nullptr, &previewTex_)) || !previewTex_) {
        return false;
    }
    Microsoft::WRL::ComPtr<IDXGISurface> surf;
    if (FAILED(previewTex_.As(&surf)) || !surf) {
        ClearPreviewFrame();
        return false;
    }
    D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_NONE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
    if (FAILED(d2dCtx_->CreateBitmapFromDxgiSurface(surf.Get(), &bp, &previewBitmap_)) || !previewBitmap_) {
        ClearPreviewFrame();
        return false;
    }
    previewTexW_ = w;
    previewTexH_ = h;
    return true;
}

void D2dRenderer::ResetCrossGpuPreview() noexcept {
    crossSharedReady_ = false;
    crossSrcDevice_ = nullptr;
    crossDstMutex_.Reset();
    crossDstSharedTex_.Reset();
    crossSrcMutex_.Reset();
    crossSrcSharedTex_.Reset();
    crossSrcStaging_.Reset();
}

bool D2dRenderer::UpdatePreviewFrame(ID3D11Texture2D* srcBgraTex, uint32_t cropW, uint32_t cropH) {
    if (!srcBgraTex || !d2dCtx_ || !uiGpu_.Device() || !uiGpu_.ImmediateContext()) {
        return false;
    }
    D3D11_TEXTURE2D_DESC srcDesc{};
    srcBgraTex->GetDesc(&srcDesc);
    if (srcDesc.Width == 0 || srcDesc.Height == 0 || srcDesc.Format != DXGI_FORMAT_B8G8R8A8_UNORM) {
        return false;
    }
    if (!EnsurePreviewTarget(srcDesc.Width, srcDesc.Height)) {
        return false;
    }

    uiGpu_.ImmediateContext()->CopyResource(previewTex_.Get(), srcBgraTex);
    previewCropW_ = (cropW > 0) ? std::min(cropW, previewTexW_) : previewTexW_;
    previewCropH_ = (cropH > 0) ? std::min(cropH, previewTexH_) : previewTexH_;
    return true;
}

bool D2dRenderer::UpdatePreviewFrameCrossGpu(ID3D11Device* srcDevice,
                                             ID3D11DeviceContext* srcCtx,
                                             ID3D11Texture2D* srcBgraTex,
                                             uint32_t cropW,
                                             uint32_t cropH) {
    if (!srcDevice || !srcCtx || !srcBgraTex || !d2dCtx_ || !uiGpu_.Device() || !uiGpu_.ImmediateContext()) {
        return false;
    }
    D3D11_TEXTURE2D_DESC srcDesc{};
    srcBgraTex->GetDesc(&srcDesc);
    if (srcDesc.Width == 0 || srcDesc.Height == 0 || srcDesc.Format != DXGI_FORMAT_B8G8R8A8_UNORM) {
        return false;
    }
    if (crossSrcDevice_ != srcDevice || previewTexW_ != srcDesc.Width || previewTexH_ != srcDesc.Height) {
        ResetCrossGpuPreview();
    }
    if (!EnsurePreviewTarget(srcDesc.Width, srcDesc.Height)) {
        return false;
    }

    if (crossSrcDevice_ != srcDevice) {
        crossSrcDevice_ = srcDevice;
        Microsoft::WRL::ComPtr<ID3D11Device1> dstDev1;
        if (SUCCEEDED(uiGpu_.Device()->QueryInterface(IID_PPV_ARGS(&dstDev1))) && dstDev1) {
            D3D11_TEXTURE2D_DESC shDesc{};
            shDesc.Width = srcDesc.Width;
            shDesc.Height = srcDesc.Height;
            shDesc.MipLevels = 1;
            shDesc.ArraySize = 1;
            shDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            shDesc.SampleDesc.Count = 1;
            shDesc.Usage = D3D11_USAGE_DEFAULT;
            shDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            shDesc.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;

            Microsoft::WRL::ComPtr<IDXGIResource1> dxgiRes;
            HANDLE sharedHandle = nullptr;
            if (SUCCEEDED(srcDevice->CreateTexture2D(&shDesc, nullptr, &crossSrcSharedTex_)) && crossSrcSharedTex_ &&
                SUCCEEDED(crossSrcSharedTex_.As(&crossSrcMutex_)) && crossSrcMutex_ &&
                SUCCEEDED(crossSrcSharedTex_.As(&dxgiRes)) && dxgiRes &&
                SUCCEEDED(dxgiRes->CreateSharedHandle(
                    nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &sharedHandle)) &&
                sharedHandle) {
                const HRESULT openHr = dstDev1->OpenSharedResource1(sharedHandle, IID_PPV_ARGS(&crossDstSharedTex_));
                CloseHandle(sharedHandle);
                if (SUCCEEDED(openHr) && crossDstSharedTex_ &&
                    SUCCEEDED(crossDstSharedTex_.As(&crossDstMutex_)) && crossDstMutex_) {
                    crossSharedReady_ = true;
                }
            }
            if (!crossSharedReady_) {
                crossDstMutex_.Reset();
                crossDstSharedTex_.Reset();
                crossSrcMutex_.Reset();
                crossSrcSharedTex_.Reset();
            }
        }
    }

    if (crossSharedReady_ && crossSrcSharedTex_ && crossSrcMutex_ && crossDstSharedTex_ && crossDstMutex_) {
        if (crossSrcMutex_->AcquireSync(0, 50) == S_OK) {
            srcCtx->CopyResource(crossSrcSharedTex_.Get(), srcBgraTex);
            srcCtx->Flush();
            crossSrcMutex_->ReleaseSync(1);
            if (crossDstMutex_->AcquireSync(1, 50) == S_OK) {
                uiGpu_.ImmediateContext()->CopyResource(previewTex_.Get(), crossDstSharedTex_.Get());
                crossDstMutex_->ReleaseSync(0);
                previewCropW_ = (cropW > 0) ? std::min(cropW, previewTexW_) : previewTexW_;
                previewCropH_ = (cropH > 0) ? std::min(cropH, previewTexH_) : previewTexH_;
                return true;
            }
        }
        crossSharedReady_ = false;
    }

    // Staging fallback for drivers that do not support cross-adapter keyed mutexes
    if (!crossSrcStaging_) {
        D3D11_TEXTURE2D_DESC stDesc = srcDesc;
        stDesc.Usage = D3D11_USAGE_STAGING;
        stDesc.BindFlags = 0;
        stDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        stDesc.MiscFlags = 0;
        if (FAILED(srcDevice->CreateTexture2D(&stDesc, nullptr, &crossSrcStaging_)) || !crossSrcStaging_) {
            return false;
        }
    }
    srcCtx->CopyResource(crossSrcStaging_.Get(), srcBgraTex);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(srcCtx->Map(crossSrcStaging_.Get(), 0, D3D11_MAP_READ, 0, &mapped))) {
        return false;
    }
    uiGpu_.ImmediateContext()->UpdateSubresource(previewTex_.Get(), 0, nullptr, mapped.pData, mapped.RowPitch, 0);
    srcCtx->Unmap(crossSrcStaging_.Get(), 0);
    previewCropW_ = (cropW > 0) ? std::min(cropW, previewTexW_) : previewTexW_;
    previewCropH_ = (cropH > 0) ? std::min(cropH, previewTexH_) : previewTexH_;
    return true;
}

void D2dRenderer::ClearPreviewFrame() noexcept {
    ResetCrossGpuPreview();
    previewBitmap_.Reset();
    previewTex_.Reset();
    previewTexW_ = 0;
    previewTexH_ = 0;
    previewCropW_ = 0;
    previewCropH_ = 0;
}

Microsoft::WRL::ComPtr<ID2D1Bitmap1> D2dRenderer::CreateBitmapFromBgra(const uint8_t* bgra, uint32_t w, uint32_t h) {
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> bmp;
    if (!d2dCtx_ || !bgra || w == 0 || h == 0) return bmp;
    D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_NONE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
    d2dCtx_->CreateBitmap(D2D1::SizeU(w, h), bgra, w * 4u, &bp, &bmp);
    return bmp;
}

void D2dRenderer::DrawClipThumbnail(ID2D1Bitmap1* bmp, const D2D1_RECT_F& destRect, float radius, bool aspectFill, float zoom) {
    if (!d2dCtx_ || !bmp) return;
    const D2D1_SIZE_F sz = bmp->GetSize();
    if (sz.width <= 0.0f || sz.height <= 0.0f) return;

    const float boxW = destRect.right - destRect.left;
    const float boxH = destRect.bottom - destRect.top;
    if (boxW <= 1.0f || boxH <= 1.0f) return;

    const float baseScale = aspectFill
                                ? std::max(boxW / sz.width, boxH / sz.height)
                                : std::min(boxW / sz.width, boxH / sz.height);
    const float scale = baseScale * std::clamp(zoom, 1.0f, 1.25f);
    const float drawW = sz.width * scale;
    const float drawH = sz.height * scale;
    const float x = destRect.left + (boxW - drawW) * 0.5f;
    const float y = destRect.top + (boxH - drawH) * 0.5f;
    const D2D1_RECT_F dstRc = D2D1::RectF(x, y, x + drawW, y + drawH);

    if (d2dFactory_ && radius > 0.0f) {
        if (!thumbClipGeom_ ||
            std::fabs(thumbClipW_ - boxW) > 0.25f ||
            std::fabs(thumbClipH_ - boxH) > 0.25f ||
            std::fabs(thumbClipRad_ - radius) > 0.1f) {
            thumbClipGeom_.Reset();
            const D2D1_RECT_F localRc = D2D1::RectF(0.0f, 0.0f, boxW, boxH);
            if (SUCCEEDED(d2dFactory_->CreateRoundedRectangleGeometry(
                    D2D1::RoundedRect(localRc, radius, radius), &thumbClipGeom_))) {
                thumbClipW_ = boxW;
                thumbClipH_ = boxH;
                thumbClipRad_ = radius;
            }
        }
        if (thumbClipGeom_) {
            D2D1_MATRIX_3X2_F prevXf{};
            d2dCtx_->GetTransform(&prevXf);
            d2dCtx_->SetTransform(D2D1::Matrix3x2F::Translation(destRect.left, destRect.top) * prevXf);
            const D2D1_RECT_F localBounds = D2D1::RectF(0.0f, 0.0f, boxW, boxH);
            const D2D1_RECT_F localDst = D2D1::RectF(
                dstRc.left - destRect.left, dstRc.top - destRect.top,
                dstRc.right - destRect.left, dstRc.bottom - destRect.top);
            d2dCtx_->PushLayer(D2D1::LayerParameters1(localBounds, thumbClipGeom_.Get()), nullptr);
            d2dCtx_->DrawBitmap(bmp, &localDst, 1.0f, D2D1_INTERPOLATION_MODE_LINEAR);
            d2dCtx_->PopLayer();
            d2dCtx_->SetTransform(prevXf);
            return;
        }
    }
    d2dCtx_->DrawBitmap(bmp, &dstRc, 1.0f, D2D1_INTERPOLATION_MODE_LINEAR);
}

void D2dRenderer::DrawPreviewFrame(const D2D1_RECT_F& destRect, float cornerRadius) {
    if (!d2dCtx_ || !previewBitmap_ || previewCropW_ == 0 || previewCropH_ == 0) return;

    const float boxW = destRect.right - destRect.left;
    const float boxH = destRect.bottom - destRect.top;
    if (boxW <= 2.0f || boxH <= 2.0f) return;

    const float scale = std::min(boxW / static_cast<float>(previewCropW_),
                                 boxH / static_cast<float>(previewCropH_));
    const float drawW = static_cast<float>(previewCropW_) * scale;
    const float drawH = static_cast<float>(previewCropH_) * scale;
    const float x = destRect.left + (boxW - drawW) * 0.5f;
    const float y = destRect.top + (boxH - drawH) * 0.5f;

    const D2D1_RECT_F dstRc = D2D1::RectF(x, y, x + drawW, y + drawH);
    const D2D1_RECT_F srcRc = D2D1::RectF(0.0f, 0.0f, static_cast<float>(previewCropW_), static_cast<float>(previewCropH_));

    if (d2dFactory_ && cornerRadius > 0.0f) {
        const bool geomChanged =
            !previewClipGeom_ ||
            previewClipRad_ != cornerRadius ||
            previewClipRect_.left != destRect.left ||
            previewClipRect_.top != destRect.top ||
            previewClipRect_.right != destRect.right ||
            previewClipRect_.bottom != destRect.bottom;
        if (geomChanged) {
            previewClipGeom_.Reset();
            if (SUCCEEDED(d2dFactory_->CreateRoundedRectangleGeometry(
                    D2D1::RoundedRect(destRect, cornerRadius, cornerRadius), &previewClipGeom_))) {
                previewClipRect_ = destRect;
                previewClipRad_ = cornerRadius;
            }
        }
        if (previewClipGeom_) {
            d2dCtx_->PushLayer(D2D1::LayerParameters1(destRect, previewClipGeom_.Get()), nullptr);
            d2dCtx_->DrawBitmap(previewBitmap_.Get(), &dstRc, 1.0f, D2D1_INTERPOLATION_MODE_LINEAR, &srcRc);
            d2dCtx_->PopLayer();
            return;
        }
    }

    d2dCtx_->DrawBitmap(previewBitmap_.Get(), &dstRc, 1.0f, D2D1_INTERPOLATION_MODE_LINEAR, &srcRc);
}

void D2dRenderer::Clear(const D2D1_COLOR_F& col) {
    if (d2dCtx_) d2dCtx_->Clear(col);
}

void D2dRenderer::PushClip(const D2D1_RECT_F& rc) {
    if (d2dCtx_) d2dCtx_->PushAxisAlignedClip(rc, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
}

void D2dRenderer::PopClip() {
    if (d2dCtx_) d2dCtx_->PopAxisAlignedClip();
}

void D2dRenderer::SetTranslateY(float dy) {
    if (!d2dCtx_) return;
    d2dCtx_->SetTransform(std::fabs(dy) > 0.05f ? D2D1::Matrix3x2F::Translation(0.0f, dy) : D2D1::Matrix3x2F::Identity());
}

void D2dRenderer::FillRoundRect(const D2D1_RECT_F& rc, float radius, const D2D1_COLOR_F& fill) {
    if (!d2dCtx_ || !brush_) return;
    brush_->SetColor(fill);
    if (radius <= 0.0f) {
        d2dCtx_->FillRectangle(rc, brush_.Get());
    } else {
        d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(rc, radius, radius), brush_.Get());
    }
}

void D2dRenderer::StrokeRoundRect(const D2D1_RECT_F& rc, float radius, const D2D1_COLOR_F& border, float strokeWidth) {
    if (!d2dCtx_ || !brush_) return;
    brush_->SetColor(border);
    const D2D1_RECT_F inset{rc.left + 0.5f, rc.top + 0.5f, rc.right - 0.5f, rc.bottom - 0.5f};
    if (radius <= 0.0f) {
        d2dCtx_->DrawRectangle(inset, brush_.Get(), strokeWidth);
    } else {
        d2dCtx_->DrawRoundedRectangle(D2D1::RoundedRect(inset, radius, radius), brush_.Get(), strokeWidth);
    }
}

void D2dRenderer::StrokeDashedRoundRect(const D2D1_RECT_F& rc, float radius, const D2D1_COLOR_F& border, float strokeWidth) {
    if (!d2dCtx_ || !brush_) return;
    brush_->SetColor(border);
    const D2D1_RECT_F inset{rc.left + 0.5f, rc.top + 0.5f, rc.right - 0.5f, rc.bottom - 0.5f};
    d2dCtx_->DrawRoundedRectangle(D2D1::RoundedRect(inset, radius, radius), brush_.Get(), strokeWidth, dashedStroke_.Get());
}

void D2dRenderer::DrawCard(const D2D1_RECT_F& rc, float radius, const D2D1_COLOR_F& fill, const D2D1_COLOR_F& border) {
    FillRoundRect(rc, radius, fill);
    StrokeRoundRect(rc, radius, border, 1.0f);
    const float w = rc.right - rc.left;
    const float h = rc.bottom - rc.top;
    if (d2dCtx_ && brush_ && h >= 52.0f && w >= radius * 2.0f + 16.0f && fill.a >= 0.95f) {
        brush_->SetColor(theme::Rgba(210, 232, 255, 0.055f));
        const float padX = std::max(radius, 8.0f);
        d2dCtx_->DrawLine(D2D1::Point2F(rc.left + padX, rc.top + 1.0f),
                          D2D1::Point2F(rc.right - padX, rc.top + 1.0f),
                          brush_.Get(), 1.0f);
    }
}

void D2dRenderer::DrawFocusRing(const D2D1_RECT_F& rc, float radius) {
    const D2D1_RECT_F out{rc.left - 1.5f, rc.top - 1.5f, rc.right + 1.5f, rc.bottom + 1.5f};
    StrokeRoundRect(out, radius + 1.5f, theme::kAccentAmberHi, 1.6f);
}

void D2dRenderer::DrawButton(const D2D1_RECT_F& rc,
                             float radius,
                             const std::wstring& label,
                             const D2D1_COLOR_F& fill,
                             const D2D1_COLOR_F& border,
                             const D2D1_COLOR_F& textCol,
                             TextStyle style,
                             bool disabled) {
    DrawCard(rc, radius, disabled ? theme::kDisabledBg : fill, disabled ? theme::kCardBorder : border);
    if (!label.empty()) {
        const D2D1_RECT_F pad{rc.left + 6.0f, rc.top, rc.right - 6.0f, rc.bottom};
        DrawLabel(label, pad, style, disabled ? theme::kDisabledText : textCol,
                  DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
    }
}

void D2dRenderer::DrawToggleSwitchAnimated(const D2D1_RECT_F& rc,
                                           float animT,
                                           bool hovered,
                                           bool disabled,
                                           const D2D1_COLOR_F& onColor,
                                           const D2D1_COLOR_F& onHoverColor) {
    if (!d2dCtx_ || !brush_) return;
    const float t = std::clamp(animT, 0.0f, 1.0f);
    const float h = rc.bottom - rc.top;
    const float rad = h * 0.5f;

    const D2D1_COLOR_F offFill = hovered ? theme::kSurfaceHover : theme::kSurface;
    const D2D1_COLOR_F onFill = hovered ? onHoverColor : onColor;
    D2D1_COLOR_F trackFill = theme::LerpColor(offFill, onFill, t);
    D2D1_COLOR_F trackBorder = theme::LerpColor(theme::kCardBorder, onFill, t);
    if (disabled) {
        trackFill = theme::kDisabledBg;
        trackBorder = theme::kCardBorder;
    }
    FillRoundRect(rc, rad, trackFill);
    StrokeRoundRect(rc, rad, trackBorder, 1.0f);

    const float baseR = (h - 6.0f) * 0.5f;
    const float thumbR = (hovered && !disabled) ? (baseR + 0.55f) : baseR;
    const float leftCx = rc.left + 3.0f + baseR;
    const float rightCx = rc.right - 3.0f - baseR;
    const float cx = leftCx + (rightCx - leftCx) * t;
    const float cy = (rc.top + rc.bottom) * 0.5f;

    // Subtle elastic horizontal pill-stretch mid-transition for silky macOS/Fluent feel
    const float stretch = std::sin(t * 3.14159265f) * 2.2f;
    brush_->SetColor(disabled ? theme::kDisabledText : theme::kText);
    if (stretch > 0.15f) {
        const D2D1_RECT_F pill{cx - thumbR - stretch, cy - thumbR, cx + thumbR + stretch, cy + thumbR};
        d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(pill, thumbR, thumbR), brush_.Get());
    } else {
        d2dCtx_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), thumbR, thumbR), brush_.Get());
    }
}

void D2dRenderer::DrawCheckbox(const D2D1_RECT_F& rc, bool checked, bool hovered) {
    if (!d2dCtx_ || !brush_) return;
    const D2D1_COLOR_F fill = checked ? (hovered ? theme::kAccentAmberHi : theme::kAccentAmber)
                                      : (hovered ? theme::kSurfaceHover : theme::kWell);
    const D2D1_COLOR_F border = checked ? fill : (hovered ? theme::kAccentAmber : theme::kCardBorder);
    DrawCard(rc, 4.0f, fill, border);
    if (checked) {
        brush_->SetColor(theme::kDarkText);
        const float w = rc.right - rc.left;
        const float h = rc.bottom - rc.top;
        d2dCtx_->DrawLine(D2D1::Point2F(rc.left + w * 0.24f, rc.top + h * 0.52f),
                          D2D1::Point2F(rc.left + w * 0.44f, rc.top + h * 0.72f), brush_.Get(), 1.7f);
        d2dCtx_->DrawLine(D2D1::Point2F(rc.left + w * 0.44f, rc.top + h * 0.72f),
                          D2D1::Point2F(rc.left + w * 0.78f, rc.top + h * 0.30f), brush_.Get(), 1.7f);
    }
}

void D2dRenderer::DrawSlider(const D2D1_RECT_F& rc,
                             float normValue,
                             const D2D1_COLOR_F& accent,
                             bool hovered,
                             bool disabled) {
    if (!d2dCtx_ || !brush_) return;
    const float t = std::clamp(normValue, 0.0f, 1.0f);
    const float cy = (rc.top + rc.bottom) * 0.5f;
    const float thumbR = (hovered && !disabled) ? 6.5f : 5.5f;
    const float trackL = rc.left + 7.0f;
    const float trackR = std::max(trackL + 4.0f, rc.right - 7.0f);
    const float trackH = 4.0f;
    const D2D1_RECT_F trackRc{trackL, cy - trackH * 0.5f, trackR, cy + trackH * 0.5f};

    FillRoundRect(trackRc, 2.0f, theme::kWell);
    StrokeRoundRect(trackRc, 2.0f, theme::kCardBorder, 1.0f);

    const float thumbX = trackL + (trackR - trackL) * t;
    if (thumbX > trackL + 1.0f) {
        const D2D1_RECT_F fillRc{trackL, trackRc.top, thumbX, trackRc.bottom};
        FillRoundRect(fillRc, 2.0f, disabled ? theme::kDisabledText : accent);
    }

    if (hovered && !disabled) {
        D2D1_COLOR_F halo = accent;
        halo.a = 0.24f;
        brush_->SetColor(halo);
        d2dCtx_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(thumbX, cy), thumbR + 4.0f, thumbR + 4.0f), brush_.Get());
    }
    brush_->SetColor(disabled ? theme::kDisabledText : (hovered ? theme::kText : theme::Rgba(226, 232, 240)));
    d2dCtx_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(thumbX, cy), thumbR, thumbR), brush_.Get());
    if (!disabled) {
        brush_->SetColor(accent);
        d2dCtx_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(thumbX, cy), thumbR * 0.45f, thumbR * 0.45f), brush_.Get());
    }
}

void D2dRenderer::DrawSegmentedVuMeter(const D2D1_RECT_F& rc, float peakLevel, int segments, float peakHold) {
    if (!d2dCtx_ || !brush_ || segments <= 0) return;
    const float clamped = std::clamp(peakLevel, 0.0f, 1.0f);
    const float totalW = rc.right - rc.left;
    const float gap = 2.0f;
    const float segW = std::max(2.0f, (totalW - gap * static_cast<float>(segments - 1)) / static_cast<float>(segments));
    const int litCount = static_cast<int>(std::lround(clamped * static_cast<float>(segments)));
    const int holdIdx = (peakHold > 0.03f)
                            ? std::clamp(static_cast<int>(std::lround(std::clamp(peakHold, 0.0f, 1.0f) * static_cast<float>(segments))) - 1,
                                         0, segments - 1)
                            : -1;

    for (int i = 0; i < segments; ++i) {
        const float x0 = rc.left + static_cast<float>(i) * (segW + gap);
        const D2D1_RECT_F segRc{x0, rc.top, std::min(rc.right, x0 + segW), rc.bottom};
        const float ratio = static_cast<float>(i + 1) / static_cast<float>(segments);
        D2D1_COLOR_F col = theme::Rgba(28, 31, 38);
        if (i < litCount || i == holdIdx) {
            if (ratio > 0.88f) col = theme::kAccentRedHi;
            else if (ratio > 0.68f) col = theme::kAccentAmber;
            else col = theme::kAccentGreen;
        }
        FillRoundRect(segRc, 1.5f, col);
    }
}

void D2dRenderer::DrawDropdownField(const D2D1_RECT_F& rc,
                                    const std::wstring& text,
                                    bool hovered,
                                    bool open,
                                    bool disabled) {
    const D2D1_COLOR_F fill = disabled ? theme::kDisabledBg : (open || hovered ? theme::kSurfaceHover : theme::kSurface);
    const D2D1_COLOR_F border = disabled ? theme::kCardBorder : (open ? theme::kAccentAmber : theme::kCardBorder);
    DrawCard(rc, 7.0f, fill, border);

    const D2D1_RECT_F txtRc{rc.left + 10.0f, rc.top, rc.right - 24.0f, rc.bottom};
    DrawLabel(text, txtRc, TextStyle::Small, disabled ? theme::kDisabledText : theme::kText,
              DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);

    const D2D1_RECT_F chevRc{rc.right - 20.0f, rc.top + 6.0f, rc.right - 8.0f, rc.bottom - 6.0f};
    DrawIcon(VectorIcon::ChevronDown, chevRc, disabled ? theme::kDisabledText : theme::kTextSec, 1.4f);
}

IDWriteTextFormat* D2dRenderer::GetTextFormat(TextStyle style) const noexcept {
    switch (style) {
        case TextStyle::Brand:      return fmtBrand_.Get();
        case TextStyle::Title:      return fmtTitle_.Get();
        case TextStyle::Section:    return fmtSection_.Get();
        case TextStyle::Body:       return fmtBody_.Get();
        case TextStyle::BodyBold:   return fmtBodyBold_.Get();
        case TextStyle::Small:      return fmtSmall_.Get();
        case TextStyle::SmallBold:  return fmtSmallBold_.Get();
        case TextStyle::Caption:    return fmtCaption_.Get();
        case TextStyle::Timer:      return fmtTimer_.Get();
    }
    return fmtBody_.Get();
}

void D2dRenderer::DrawLabel(const std::wstring& text,
                            const D2D1_RECT_F& rc,
                            TextStyle style,
                            const D2D1_COLOR_F& color,
                            DWRITE_TEXT_ALIGNMENT hAlign,
                            DWRITE_PARAGRAPH_ALIGNMENT vAlign,
                            bool ellipsis,
                            bool wordWrap,
                            bool cacheLayout) {
    if (!d2dCtx_ || !dwriteFactory_ || !brush_ || text.empty()) return;
    IDWriteTextFormat* fmt = GetTextFormat(style);
    if (!fmt) return;

    const float maxW = std::max(1.0f, rc.right - rc.left);
    const float maxH = std::max(1.0f, rc.bottom - rc.top);

    auto buildLayout = [&]() -> Microsoft::WRL::ComPtr<IDWriteTextLayout> {
        Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
        if (FAILED(dwriteFactory_->CreateTextLayout(
                text.c_str(), static_cast<UINT32>(text.size()), fmt, maxW, maxH, &layout)) || !layout) {
            return nullptr;
        }
        layout->SetTextAlignment(hAlign);
        layout->SetParagraphAlignment(vAlign);
        layout->SetWordWrapping(wordWrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
        DWRITE_TRIMMING trim{};
        trim.granularity = (ellipsis && !wordWrap) ? DWRITE_TRIMMING_GRANULARITY_CHARACTER : DWRITE_TRIMMING_GRANULARITY_NONE;
        layout->SetTrimming(&trim, (ellipsis && !wordWrap) ? ellipsisSign_.Get() : nullptr);
        return layout;
    };

    Microsoft::WRL::ComPtr<IDWriteTextLayout> transientLayout;
    IDWriteTextLayout* layoutPtr = nullptr;

    if (!cacheLayout) {
        transientLayout = buildLayout();
        if (!transientLayout) return;
        layoutPtr = transientLayout.Get();
    } else {
        LayoutKey key{};
        key.text = text;
        key.maxW = static_cast<uint32_t>(std::lround(maxW));
        key.maxH = static_cast<uint32_t>(std::lround(maxH));
        key.flags = static_cast<uint32_t>(style) |
                    (static_cast<uint32_t>(hAlign) << 8) |
                    (static_cast<uint32_t>(vAlign) << 12) |
                    (ellipsis ? (1u << 16) : 0u) |
                    (wordWrap ? (1u << 17) : 0u);

        auto it = layoutCache_.find(key);
        if (it != layoutCache_.end()) {
            layoutPtr = it->second.Get();
        } else {
            auto layout = buildLayout();
            if (!layout) return;
            if (layoutCache_.size() >= 512) {
                layoutCache_.clear();
            }
            layoutPtr = layout.Get();
            layoutCache_.emplace(std::move(key), std::move(layout));
        }
    }

    brush_->SetColor(color);
    d2dCtx_->DrawTextLayout(D2D1::Point2F(rc.left, rc.top), layoutPtr, brush_.Get(),
                            D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

void D2dRenderer::DrawIcon(VectorIcon icon, const D2D1_RECT_F& rc, const D2D1_COLOR_F& color, float strokeWidth) {
    if (!d2dCtx_ || !brush_) return;
    brush_->SetColor(color);
    const float w = rc.right - rc.left;
    const float h = rc.bottom - rc.top;
    const float cx = (rc.left + rc.right) * 0.5f;
    const float cy = (rc.top + rc.bottom) * 0.5f;

    switch (icon) {
        case VectorIcon::Monitor: {
            const D2D1_RECT_F scr{rc.left + 1.0f, rc.top + 1.0f, rc.right - 1.0f, rc.bottom - h * 0.28f};
            d2dCtx_->DrawRoundedRectangle(D2D1::RoundedRect(scr, 2.0f, 2.0f), brush_.Get(), strokeWidth);
            d2dCtx_->DrawLine(D2D1::Point2F(cx, scr.bottom), D2D1::Point2F(cx, rc.bottom - 1.5f), brush_.Get(), strokeWidth);
            d2dCtx_->DrawLine(D2D1::Point2F(cx - w * 0.25f, rc.bottom - 1.5f),
                              D2D1::Point2F(cx + w * 0.25f, rc.bottom - 1.5f), brush_.Get(), strokeWidth);
            break;
        }
        case VectorIcon::Gamepad: {
            const D2D1_RECT_F body{rc.left + 1.0f, rc.top + h * 0.22f, rc.right - 1.0f, rc.bottom - h * 0.16f};
            d2dCtx_->DrawRoundedRectangle(D2D1::RoundedRect(body, 4.0f, 4.0f), brush_.Get(), strokeWidth);
            const float lx = rc.left + w * 0.30f;
            d2dCtx_->DrawLine(D2D1::Point2F(lx - 2.5f, cy), D2D1::Point2F(lx + 2.5f, cy), brush_.Get(), strokeWidth);
            d2dCtx_->DrawLine(D2D1::Point2F(lx, cy - 2.5f), D2D1::Point2F(lx, cy + 2.5f), brush_.Get(), strokeWidth);
            d2dCtx_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(rc.right - w * 0.32f, cy - 1.5f), 1.3f, 1.3f), brush_.Get());
            d2dCtx_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(rc.right - w * 0.22f, cy + 1.5f), 1.3f, 1.3f), brush_.Get());
            break;
        }
        case VectorIcon::Window: {
            const D2D1_RECT_F box{rc.left + 1.0f, rc.top + 1.5f, rc.right - 1.0f, rc.bottom - 1.5f};
            d2dCtx_->DrawRoundedRectangle(D2D1::RoundedRect(box, 2.0f, 2.0f), brush_.Get(), strokeWidth);
            d2dCtx_->DrawLine(D2D1::Point2F(box.left, box.top + 4.0f),
                              D2D1::Point2F(box.right, box.top + 4.0f), brush_.Get(), strokeWidth * 0.85f);
            break;
        }
        case VectorIcon::RecordDot: {
            const float r = std::min(w, h) * 0.36f;
            d2dCtx_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r, r), brush_.Get());
            break;
        }
        case VectorIcon::StopSquare: {
            const float r = std::min(w, h) * 0.30f;
            d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - r, cy - r, cx + r, cy + r), 2.0f, 2.0f), brush_.Get());
            break;
        }
        case VectorIcon::Scissors: {
            const float r = 2.3f;
            d2dCtx_->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(rc.left + 3.5f, rc.top + 3.5f), r, r), brush_.Get(), strokeWidth);
            d2dCtx_->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(rc.left + 3.5f, rc.bottom - 3.5f), r, r), brush_.Get(), strokeWidth);
            d2dCtx_->DrawLine(D2D1::Point2F(rc.left + 5.5f, rc.top + 4.5f), D2D1::Point2F(rc.right - 1.5f, rc.bottom - 3.0f), brush_.Get(), strokeWidth);
            d2dCtx_->DrawLine(D2D1::Point2F(rc.left + 5.5f, rc.bottom - 4.5f), D2D1::Point2F(rc.right - 1.5f, rc.top + 3.0f), brush_.Get(), strokeWidth);
            break;
        }
        case VectorIcon::Folder: {
            const D2D1_RECT_F body{rc.left + 1.0f, rc.top + h * 0.28f, rc.right - 1.0f, rc.bottom - 1.5f};
            d2dCtx_->DrawRoundedRectangle(D2D1::RoundedRect(body, 2.0f, 2.0f), brush_.Get(), strokeWidth);
            d2dCtx_->DrawLine(D2D1::Point2F(rc.left + 2.0f, rc.top + h * 0.28f),
                              D2D1::Point2F(rc.left + w * 0.45f, rc.top + h * 0.14f), brush_.Get(), strokeWidth);
            break;
        }
        case VectorIcon::Film: {
            const D2D1_RECT_F box{rc.left + 1.0f, rc.top + 2.0f, rc.right - 1.0f, rc.bottom - 2.0f};
            d2dCtx_->DrawRoundedRectangle(D2D1::RoundedRect(box, 2.0f, 2.0f), brush_.Get(), strokeWidth);
            d2dCtx_->DrawLine(D2D1::Point2F(box.left + 3.5f, box.top), D2D1::Point2F(box.left + 3.5f, box.bottom), brush_.Get(), 1.0f);
            d2dCtx_->DrawLine(D2D1::Point2F(box.right - 3.5f, box.top), D2D1::Point2F(box.right - 3.5f, box.bottom), brush_.Get(), 1.0f);
            break;
        }
        case VectorIcon::Refresh: {
            const float r = std::min(w, h) * 0.34f;
            d2dCtx_->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r, r), brush_.Get(), strokeWidth);
            d2dCtx_->DrawLine(D2D1::Point2F(cx + r - 2.5f, cy - r + 1.0f), D2D1::Point2F(cx + r + 1.5f, cy - r + 2.5f), brush_.Get(), strokeWidth);
            break;
        }
        case VectorIcon::ChevronDown: {
            d2dCtx_->DrawLine(D2D1::Point2F(cx - 3.5f, cy - 1.5f), D2D1::Point2F(cx, cy + 2.0f), brush_.Get(), strokeWidth);
            d2dCtx_->DrawLine(D2D1::Point2F(cx, cy + 2.0f), D2D1::Point2F(cx + 3.5f, cy - 1.5f), brush_.Get(), strokeWidth);
            break;
        }
        case VectorIcon::Minimize: {
            d2dCtx_->DrawLine(D2D1::Point2F(cx - 4.5f, cy), D2D1::Point2F(cx + 4.5f, cy), brush_.Get(), strokeWidth);
            break;
        }
        case VectorIcon::Close: {
            d2dCtx_->DrawLine(D2D1::Point2F(cx - 4.0f, cy - 4.0f), D2D1::Point2F(cx + 4.0f, cy + 4.0f), brush_.Get(), strokeWidth);
            d2dCtx_->DrawLine(D2D1::Point2F(cx + 4.0f, cy - 4.0f), D2D1::Point2F(cx - 4.0f, cy + 4.0f), brush_.Get(), strokeWidth);
            break;
        }
        case VectorIcon::Search: {
            const float r = std::min(w, h) * 0.30f;
            const float sx = cx - 1.5f;
            const float sy = cy - 1.5f;
            d2dCtx_->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(sx, sy), r, r), brush_.Get(), strokeWidth);
            d2dCtx_->DrawLine(D2D1::Point2F(sx + r * 0.72f, sy + r * 0.72f),
                              D2D1::Point2F(rc.right - 1.5f, rc.bottom - 1.5f), brush_.Get(), strokeWidth);
            break;
        }
        case VectorIcon::Mic:
        case VectorIcon::MicOff: {
            const float cw = std::min(w, h) * 0.30f;
            const D2D1_RECT_F cap{cx - cw * 0.5f, rc.top + 1.5f, cx + cw * 0.5f, cy + h * 0.08f};
            d2dCtx_->DrawRoundedRectangle(D2D1::RoundedRect(cap, cw * 0.5f, cw * 0.5f), brush_.Get(), strokeWidth);
            const float arcR = std::min(w, h) * 0.31f;
            d2dCtx_->DrawLine(D2D1::Point2F(cx - arcR, cy - 0.5f), D2D1::Point2F(cx - arcR, cy + arcR * 0.55f), brush_.Get(), strokeWidth);
            d2dCtx_->DrawLine(D2D1::Point2F(cx + arcR, cy - 0.5f), D2D1::Point2F(cx + arcR, cy + arcR * 0.55f), brush_.Get(), strokeWidth);
            d2dCtx_->DrawLine(D2D1::Point2F(cx - arcR, cy + arcR * 0.55f), D2D1::Point2F(cx + arcR, cy + arcR * 0.55f), brush_.Get(), strokeWidth);
            d2dCtx_->DrawLine(D2D1::Point2F(cx, cy + arcR * 0.55f), D2D1::Point2F(cx, rc.bottom - 1.5f), brush_.Get(), strokeWidth);
            d2dCtx_->DrawLine(D2D1::Point2F(cx - 2.8f, rc.bottom - 1.5f), D2D1::Point2F(cx + 2.8f, rc.bottom - 1.5f), brush_.Get(), strokeWidth);
            if (icon == VectorIcon::MicOff) {
                d2dCtx_->DrawLine(D2D1::Point2F(rc.left + 1.5f, rc.top + 1.5f),
                                  D2D1::Point2F(rc.right - 1.5f, rc.bottom - 1.5f), brush_.Get(), strokeWidth);
            }
            break;
        }
        case VectorIcon::Volume: {
            const float spL = rc.left + 1.5f;
            const float spM = cx - 1.0f;
            d2dCtx_->DrawRectangle(D2D1::RectF(spL, cy - 2.2f, spL + 2.5f, cy + 2.2f), brush_.Get(), strokeWidth);
            d2dCtx_->DrawLine(D2D1::Point2F(spL + 2.5f, cy - 2.2f), D2D1::Point2F(spM, rc.top + 2.0f), brush_.Get(), strokeWidth);
            d2dCtx_->DrawLine(D2D1::Point2F(spM, rc.top + 2.0f), D2D1::Point2F(spM, rc.bottom - 2.0f), brush_.Get(), strokeWidth);
            d2dCtx_->DrawLine(D2D1::Point2F(spM, rc.bottom - 2.0f), D2D1::Point2F(spL + 2.5f, cy + 2.2f), brush_.Get(), strokeWidth);
            d2dCtx_->DrawLine(D2D1::Point2F(spM + 3.0f, cy - 2.4f), D2D1::Point2F(spM + 3.0f, cy + 2.4f), brush_.Get(), strokeWidth);
            d2dCtx_->DrawLine(D2D1::Point2F(spM + 5.5f, cy - 4.2f), D2D1::Point2F(spM + 5.5f, cy + 4.2f), brush_.Get(), strokeWidth);
            break;
        }
        case VectorIcon::Sliders: {
            const float y1 = rc.top + h * 0.25f;
            const float y2 = cy;
            const float y3 = rc.bottom - h * 0.25f;
            d2dCtx_->DrawLine(D2D1::Point2F(rc.left + 1.5f, y1), D2D1::Point2F(rc.right - 1.5f, y1), brush_.Get(), strokeWidth);
            d2dCtx_->DrawLine(D2D1::Point2F(rc.left + 1.5f, y2), D2D1::Point2F(rc.right - 1.5f, y2), brush_.Get(), strokeWidth);
            d2dCtx_->DrawLine(D2D1::Point2F(rc.left + 1.5f, y3), D2D1::Point2F(rc.right - 1.5f, y3), brush_.Get(), strokeWidth);
            d2dCtx_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(rc.left + w * 0.32f, y1), 1.9f, 1.9f), brush_.Get());
            d2dCtx_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(rc.left + w * 0.68f, y2), 1.9f, 1.9f), brush_.Get());
            d2dCtx_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(rc.left + w * 0.44f, y3), 1.9f, 1.9f), brush_.Get());
            break;
        }
        case VectorIcon::Eye: {
            const float rx = w * 0.44f;
            const float ry = h * 0.28f;
            d2dCtx_->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rx, ry), brush_.Get(), strokeWidth);
            d2dCtx_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), std::min(w, h) * 0.16f, std::min(w, h) * 0.16f), brush_.Get());
            break;
        }
        case VectorIcon::Play: {
            const float l = rc.left + w * 0.28f;
            const float r = rc.right - w * 0.20f;
            const float t = rc.top + h * 0.20f;
            const float b = rc.bottom - h * 0.20f;
            d2dCtx_->DrawLine(D2D1::Point2F(l, t), D2D1::Point2F(r, cy), brush_.Get(), strokeWidth);
            d2dCtx_->DrawLine(D2D1::Point2F(r, cy), D2D1::Point2F(l, b), brush_.Get(), strokeWidth);
            d2dCtx_->DrawLine(D2D1::Point2F(l, b), D2D1::Point2F(l, t), brush_.Get(), strokeWidth);
            break;
        }
        case VectorIcon::Pause: {
            const float barW = std::max(2.0f, w * 0.18f);
            const float t = rc.top + h * 0.22f;
            const float b = rc.bottom - h * 0.22f;
            d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - barW - 1.5f, t, cx - 1.5f, b), 1.0f, 1.0f), brush_.Get());
            d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx + 1.5f, t, cx + barW + 1.5f, b), 1.0f, 1.0f), brush_.Get());
            break;
        }
    }
}

void D2dRenderer::DrawHeroRecordButton(D2D1_POINT_2F center,
                                       float baseRadius,
                                       bool recording,
                                       bool paused,
                                       float hoverT,
                                       float pressT,
                                       float recT,
                                       float pulsePhase,
                                       float ripplePhase,
                                       bool liveMode,
                                       const wchar_t* customIdleLabel) {
    if (!d2dCtx_ || !brush_) return;

    const float h = std::clamp(hoverT, 0.0f, 1.0f);
    const float p = std::clamp(pressT, 0.0f, 1.0f);
    const float rt = std::clamp(recT, 0.0f, 1.0f);
    const float breathe = 0.5f - 0.5f * std::cos(pulsePhase * 6.2831853f);

    const float scale = 1.0f + 0.055f * h - 0.045f * p + (recording && !paused ? 0.020f * breathe : 0.008f * breathe);
    const float r = baseRadius * scale;

    const bool useBlue = liveMode && !recording;
    ID2D1RadialGradientBrush* auraBrush = (recording && paused) ? recAuraAmberBrush_.Get()
                                        : (useBlue ? recAuraBlueBrush_.Get() : recAuraRedBrush_.Get());
    if (auraBrush) {
        const float auraR = r * (1.58f + 0.22f * breathe + 0.18f * h + (recording && !paused ? 0.14f : 0.0f));
        auraBrush->SetCenter(center);
        auraBrush->SetGradientOriginOffset(D2D1::Point2F(0.0f, 0.0f));
        auraBrush->SetRadiusX(auraR);
        auraBrush->SetRadiusY(auraR);
        auraBrush->SetOpacity(0.55f + 0.28f * breathe + 0.17f * h);
        d2dCtx_->FillEllipse(D2D1::Ellipse(center, auraR, auraR), auraBrush);
    }

    if (recording && !paused) {
        for (int k = 0; k < 2; ++k) {
            const float ph = std::fmod(ripplePhase + (k == 1 ? 0.5f : 0.0f), 1.0f);
            const float eased = 1.0f - (1.0f - ph) * (1.0f - ph);
            const float ripR = r + 6.0f + eased * (baseRadius * 0.72f);
            const float alpha = (1.0f - ph) * (1.0f - ph) * 0.58f;
            if (alpha > 0.01f) {
                brush_->SetColor(liveMode ? theme::Rgba(74, 178, 255, alpha) : theme::Rgba(255, 82, 76, alpha));
                d2dCtx_->DrawEllipse(D2D1::Ellipse(center, ripR, ripR), brush_.Get(), 1.8f * (1.0f - ph * 0.4f));
            }
        }
    }

    const float haloPad = (baseRadius <= 26.0f) ? 4.5f : 8.5f;
    const float haloR = r + haloPad + 1.5f * h;
    brush_->SetColor((recording && paused)
                         ? theme::Rgba(245, 166, 35, 0.12f + 0.08f * breathe + 0.08f * h)
                         : (useBlue ? theme::Rgba(24, 144, 255, 0.14f + 0.07f * breathe + 0.09f * h)
                                    : theme::Rgba(235, 55, 55, 0.12f + 0.07f * breathe + 0.09f * h)));
    d2dCtx_->FillEllipse(D2D1::Ellipse(center, haloR, haloR), brush_.Get());
    brush_->SetColor((recording && paused)
                         ? theme::Rgba(251, 191, 73, 0.30f + 0.24f * h)
                         : (useBlue ? theme::Rgba(92, 190, 255, 0.30f + 0.28f * h)
                                    : theme::Rgba(255, 92, 86, 0.26f + 0.28f * h + (recording ? 0.18f * breathe : 0.0f))));
    d2dCtx_->DrawEllipse(D2D1::Ellipse(center, haloR, haloR), brush_.Get(), 1.25f);

    ID2D1RadialGradientBrush* coreBrush = (recording && paused) ? recCoreAmberBrush_.Get()
                                        : (useBlue ? recCoreBlueBrush_.Get() : recCoreRedBrush_.Get());
    if (coreBrush) {
        coreBrush->SetCenter(center);
        coreBrush->SetGradientOriginOffset(D2D1::Point2F(-r * 0.24f, -r * 0.28f));
        coreBrush->SetRadiusX(r * 1.15f);
        coreBrush->SetRadiusY(r * 1.15f);
        coreBrush->SetOpacity(1.0f);
        d2dCtx_->FillEllipse(D2D1::Ellipse(center, r, r), coreBrush);
    } else {
        brush_->SetColor((recording && paused) ? theme::kAccentAmber : theme::kAccentRed);
        d2dCtx_->FillEllipse(D2D1::Ellipse(center, r, r), brush_.Get());
    }

    brush_->SetColor(theme::Rgba(255, 255, 255, 0.22f + 0.14f * h));
    d2dCtx_->DrawEllipse(D2D1::Ellipse(center, r - 0.8f, r - 0.8f), brush_.Get(), 1.2f);

    const bool compact = (baseRadius <= 26.0f);
    const float iconSize = compact ? 10.0f : 14.0f;
    const float iconCx = center.x;
    const float iconCy = compact ? center.y : (center.y - 10.5f);
    const float cornerRad = (iconSize * 0.5f) * (1.0f - rt) + 2.5f * rt;

    if (rt < 0.5f) {
        brush_->SetColor(theme::Rgba(255, 255, 255, 0.38f * (1.0f - rt * 2.0f)));
        const float ringR = compact ? 7.0f : 10.0f;
        d2dCtx_->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(iconCx, iconCy), ringR, ringR), brush_.Get(), 1.6f);
    }
    brush_->SetColor((recording && paused) ? theme::kDarkText : theme::kText);
    const float halfS = (iconSize * 0.5f) * (0.82f + 0.18f * rt);
    const D2D1_RECT_F glyphRc{iconCx - halfS, iconCy - halfS, iconCx + halfS, iconCy + halfS};
    d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(glyphRc, cornerRad, cornerRad), brush_.Get());

    if (!compact) {
        const D2D1_RECT_F lblRc{center.x - r + 6.0f, center.y + 3.0f, center.x + r - 6.0f, center.y + 25.0f};
        const wchar_t* btnLbl = recording ? (liveMode ? L"END" : L"STOP")
                                          : (customIdleLabel ? customIdleLabel : (liveMode ? L"LIVE" : L"REC"));
        DrawLabel(btnLbl, lblRc, (customIdleLabel && !recording) ? TextStyle::SmallBold : TextStyle::BodyBold,
                  (recording && paused) ? theme::kDarkText : theme::kText,
                  DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, false);
    }
}

void D2dRenderer::DrawMiniBarMeter(const D2D1_RECT_F& rc, float level, const D2D1_COLOR_F& color) {
    if (!d2dCtx_ || !brush_) return;
    const float clamped = std::clamp(level, 0.0f, 1.0f);
    const float w = rc.right - rc.left;
    const float h = rc.bottom - rc.top;
    if (w <= 2.0f || h <= 0.5f) return;
    FillRoundRect(rc, h * 0.5f, theme::Rgba(255, 255, 255, 0.05f));
    const float fillW = w * clamped;
    if (fillW > 1.5f) {
        FillRoundRect(D2D1::RectF(rc.left, rc.top, rc.left + fillW, rc.bottom), h * 0.5f, color);
    }
}

void D2dRenderer::DrawWinterSnowOverlay(float timeSec) {
    if (!d2dCtx_ || !brush_ || dipW_ <= 1.0f || dipH_ <= 1.0f) return;

    // Subtle frosted icy-blue atmosphere along top edge
    brush_->SetColor(theme::Rgba(147, 197, 253, 0.045f));
    d2dCtx_->FillRectangle(D2D1::RectF(0.0f, 0.0f, dipW_, 50.0f), brush_.Get());
    brush_->SetColor(theme::Rgba(186, 230, 253, 0.14f));
    d2dCtx_->FillRectangle(D2D1::RectF(0.0f, 49.0f, dipW_, 50.0f), brush_.Get());

    struct SnowFlake {
        float uX, uY, uPhase, speedY, radius, swayAmp, swayFreq, driftX, alpha;
        bool nearLayer;
    };
    constexpr int kFlakes = 48;
    static const auto kTable = []() {
        std::array<SnowFlake, kFlakes> t{};
        for (int i = 0; i < kFlakes; ++i) {
            const uint32_t h1 = static_cast<uint32_t>(i * 2654435761u + 1013904223u);
            const uint32_t h2 = static_cast<uint32_t>(h1 * 1664525u + 1013904223u);
            const uint32_t h3 = static_cast<uint32_t>(h2 * 1664525u + 1013904223u);
            const float uS = static_cast<float>(h2 & 0xFFFFu) / 65535.0f;
            const int layer = (i % 6 == 0) ? 2 : ((i % 2 == 0) ? 1 : 0);
            SnowFlake& f = t[static_cast<size_t>(i)];
            f.uX = static_cast<float>(h1 & 0xFFFFu) / 65535.0f;
            f.uY = static_cast<float>((h1 >> 16) & 0xFFFFu) / 65535.0f;
            f.uPhase = static_cast<float>(h3 & 0xFFFFu) / 65535.0f * 6.2831853f;
            f.speedY = (layer == 2) ? (38.0f + 14.0f * uS) : (layer == 1 ? (24.0f + 10.0f * uS) : (13.0f + 7.0f * uS));
            f.radius = (layer == 2) ? (2.2f + 0.7f * uS) : (layer == 1 ? (1.5f + 0.5f * uS) : (1.0f + 0.35f * uS));
            f.swayAmp = (layer == 2) ? 18.0f : (layer == 1 ? 12.0f : 7.0f);
            f.swayFreq = (layer == 2) ? 0.95f : (layer == 1 ? 0.72f : 0.50f);
            f.driftX = (layer == 2) ? 5.0f : 2.5f;
            f.alpha = (layer == 2) ? (0.36f + 0.14f * uS) : (layer == 1 ? (0.24f + 0.10f * uS) : (0.14f + 0.08f * uS));
            f.nearLayer = (layer == 2);
        }
        return t;
    }();

    const float spanH = dipH_ + 24.0f;
    const float spanW = dipW_ + 20.0f;
    const float gustX = std::sin(timeSec * 0.24f) * 5.5f;
    for (const auto& f : kTable) {
        const float y = std::fmod(f.uY * spanH + timeSec * f.speedY, spanH) - 12.0f;
        const float depthScale = f.nearLayer ? 1.35f : 0.75f;
        float x = std::fmod(f.uX * dipW_ + std::sin(timeSec * f.swayFreq + f.uPhase) * f.swayAmp +
                            timeSec * f.driftX + gustX * depthScale, spanW);
        if (x < 0.0f) x += spanW;
        x -= 10.0f;

        if (f.nearLayer) {
            brush_->SetColor(theme::Rgba(186, 230, 253, f.alpha * 0.28f));
            d2dCtx_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x, y), f.radius * 2.2f, f.radius * 2.2f), brush_.Get());
        }
        brush_->SetColor(theme::Rgba(232, 244, 255, f.alpha));
        d2dCtx_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x, y), f.radius, f.radius), brush_.Get());
    }
}
}  // namespace fr
