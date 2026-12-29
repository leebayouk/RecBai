#pragma once

#include "gpu/d3d_context.h"

#include <Windows.h>
#include <d2d1_1.h>
#include <d2d1_1helper.h>
#include <d3d11.h>
#include <dwrite.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace fr {

// Fluent Dark Mica color palette in linear-friendly D2D1::ColorF form.
namespace theme {

inline D2D1_COLOR_F Rgba(uint8_t r, uint8_t g, uint8_t b, float a = 1.0f) noexcept {
    return D2D1::ColorF(r / 255.0f, g / 255.0f, b / 255.0f, a);
}

inline const D2D1_COLOR_F kBg           = Rgba(14, 15, 18);
inline const D2D1_COLOR_F kSidebar      = Rgba(18, 19, 23);
inline const D2D1_COLOR_F kCard         = Rgba(22, 24, 28);
inline const D2D1_COLOR_F kCardHover    = Rgba(29, 31, 37);
inline const D2D1_COLOR_F kCardBorder   = Rgba(38, 41, 48);
inline const D2D1_COLOR_F kSurface      = Rgba(28, 30, 36);
inline const D2D1_COLOR_F kSurfaceHover = Rgba(38, 41, 50);
inline const D2D1_COLOR_F kSurfacePress = Rgba(21, 23, 28);
inline const D2D1_COLOR_F kWell         = Rgba(11, 12, 15);
inline const D2D1_COLOR_F kAccentRed    = Rgba(235, 55, 55);
inline const D2D1_COLOR_F kAccentRedHi  = Rgba(255, 82, 76);
inline const D2D1_COLOR_F kAccentRedDk  = Rgba(178, 32, 38);
inline const D2D1_COLOR_F kAccentGreen  = Rgba(46, 204, 138);
inline const D2D1_COLOR_F kAccentAmber  = Rgba(245, 166, 35);
inline const D2D1_COLOR_F kAccentAmberHi= Rgba(251, 191, 73);
inline const D2D1_COLOR_F kAccentBlue   = Rgba(24, 144, 255);
inline const D2D1_COLOR_F kAccentBlueHi = Rgba(74, 178, 255);
inline const D2D1_COLOR_F kText         = Rgba(244, 245, 248);
inline const D2D1_COLOR_F kTextSec      = Rgba(160, 166, 178);
inline const D2D1_COLOR_F kTextMuted    = Rgba(106, 112, 124);
inline const D2D1_COLOR_F kDisabledBg   = Rgba(23, 25, 31);
inline const D2D1_COLOR_F kDisabledText = Rgba(82, 88, 100);
inline const D2D1_COLOR_F kDarkText     = Rgba(16, 18, 22);

inline D2D1_COLOR_F LerpColor(const D2D1_COLOR_F& a, const D2D1_COLOR_F& b, float t) noexcept {
    const float u = (t < 0.0f) ? 0.0f : (t > 1.0f ? 1.0f : t);
    return D2D1::ColorF(a.r + (b.r - a.r) * u, a.g + (b.g - a.g) * u,
                        a.b + (b.b - a.b) * u, a.a + (b.a - a.a) * u);
}

}  // namespace theme

enum class TextStyle : uint8_t {
    Brand,
    Title,
    Section,
    Body,
    BodyBold,
    Small,
    SmallBold,
    Caption,
    Timer,
};

enum class VectorIcon : uint8_t {
    Monitor,
    Gamepad,
    Window,
    RecordDot,
    StopSquare,
    Scissors,
    Folder,
    Film,
    Refresh,
    ChevronDown,
    Minimize,
    Close,
    Search,
    Mic,
    MicOff,
    Volume,
    Sliders,
    Eye,
    Play,
    Pause,
};

// Direct3D 11 + DXGI Flip-Model SwapChain + Direct2D 1.1 + DirectWrite UI renderer.
// Also bridges zero-copy D3D11 capture textures directly into Direct2D for Live Confidence Preview.
class D2dRenderer {
public:
    ~D2dRenderer();

    bool Initialize(HWND hwnd, uint32_t physWidth, uint32_t physHeight, UINT dpi);
    void Shutdown();

    bool Resize(uint32_t physWidth, uint32_t physHeight, UINT dpi);
    // Releases swap-chain backbuffers and trims DXGI VRAM while hidden in system tray.
    void SuspendForHidden() noexcept;
    bool BeginDraw();
    // Returns false if the device was lost and recreated (caller should schedule a repaint).
    bool EndDraw();
    // Blocks until the DXGI flip-model swapchain signals the next VSync frame slot.
    void WaitForVSync(DWORD timeoutMs = 17) const noexcept;

    bool IsReady() const noexcept { return d2dCtx_ != nullptr && (targetBitmap_ != nullptr || suspended_); }
    ID2D1Factory1* Factory() const noexcept { return d2dFactory_.Get(); }
    IDWriteFactory* DWrite() const noexcept { return dwriteFactory_.Get(); }
    D3DContext& Gpu() noexcept { return uiGpu_; }
    const D3DContext& Gpu() const noexcept { return uiGpu_; }

    float DipWidth() const noexcept { return dipW_; }
    float DipHeight() const noexcept { return dipH_; }

    void LoadAppLogoIcon(HICON hIcon);
    void DrawLogo(const D2D1_RECT_F& destRect);

    // Zero-copy VRAM update of the live preview bitmap (same-GPU or cross-GPU via shared handle).
    bool UpdatePreviewFrame(ID3D11Texture2D* srcBgraTex, uint32_t cropW, uint32_t cropH);
    bool UpdatePreviewFrameCrossGpu(ID3D11Device* srcDevice,
                                    ID3D11DeviceContext* srcCtx,
                                    ID3D11Texture2D* srcBgraTex,
                                    uint32_t cropW,
                                    uint32_t cropH);
    void ClearPreviewFrame() noexcept;
    bool HasPreviewFrame() const noexcept { return previewBitmap_ != nullptr && previewCropW_ > 0 && previewCropH_ > 0; }
    void DrawPreviewFrame(const D2D1_RECT_F& destRect, float cornerRadius);

    // Clip thumbnail bitmap creation & rounded drawing.
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> CreateBitmapFromBgra(const uint8_t* bgra, uint32_t w, uint32_t h);
    void DrawClipThumbnail(ID2D1Bitmap1* bmp, const D2D1_RECT_F& destRect, float radius, bool aspectFill = false, float zoom = 1.0f);

    // Core Fluent drawing primitives (all coordinates in DIPs)
    void Clear(const D2D1_COLOR_F& col);
    void PushClip(const D2D1_RECT_F& rc);
    void PopClip();
    void SetTranslateY(float dy);
    void FillRoundRect(const D2D1_RECT_F& rc, float radius, const D2D1_COLOR_F& fill);
    void StrokeRoundRect(const D2D1_RECT_F& rc, float radius, const D2D1_COLOR_F& border, float strokeWidth = 1.0f);
    void StrokeDashedRoundRect(const D2D1_RECT_F& rc, float radius, const D2D1_COLOR_F& border, float strokeWidth = 1.0f);
    void DrawCard(const D2D1_RECT_F& rc, float radius, const D2D1_COLOR_F& fill, const D2D1_COLOR_F& border);
    void DrawFocusRing(const D2D1_RECT_F& rc, float radius);
    void DrawButton(const D2D1_RECT_F& rc,
                    float radius,
                    const std::wstring& label,
                    const D2D1_COLOR_F& fill,
                    const D2D1_COLOR_F& border,
                    const D2D1_COLOR_F& textCol,
                    TextStyle style = TextStyle::Body,
                    bool disabled = false);
    void DrawToggleSwitchAnimated(const D2D1_RECT_F& rc, float animT, bool hovered, bool disabled,
                                  const D2D1_COLOR_F& onColor = theme::kAccentAmber,
                                  const D2D1_COLOR_F& onHoverColor = theme::kAccentAmberHi);
    void DrawCheckbox(const D2D1_RECT_F& rc, bool checked, bool hovered);
    void DrawSlider(const D2D1_RECT_F& rc, float normValue, const D2D1_COLOR_F& accent, bool hovered, bool disabled);
    void DrawSegmentedVuMeter(const D2D1_RECT_F& rc, float peakLevel, int segments = 24, float peakHold = -1.0f);
    void DrawDropdownField(const D2D1_RECT_F& rc, const std::wstring& text, bool hovered, bool open, bool disabled);
    void DrawLabel(const std::wstring& text,
                   const D2D1_RECT_F& rc,
                   TextStyle style,
                   const D2D1_COLOR_F& color,
                   DWRITE_TEXT_ALIGNMENT hAlign = DWRITE_TEXT_ALIGNMENT_LEADING,
                   DWRITE_PARAGRAPH_ALIGNMENT vAlign = DWRITE_PARAGRAPH_ALIGNMENT_CENTER,
                   bool ellipsis = true,
                   bool wordWrap = false,
                   bool cacheLayout = true);
    void DrawIcon(VectorIcon icon, const D2D1_RECT_F& rc, const D2D1_COLOR_F& color, float strokeWidth = 1.5f);
    void DrawHeroRecordButton(D2D1_POINT_2F center,
                              float baseRadius,
                              bool recording,
                              bool paused,
                              float hoverT,
                              float pressT,
                              float recT,
                              float pulsePhase,
                              float ripplePhase,
                              bool liveMode = false,
                              const wchar_t* customIdleLabel = nullptr);
    void DrawMiniBarMeter(const D2D1_RECT_F& rc, float level, const D2D1_COLOR_F& color);
    void DrawWinterSnowOverlay(float timeSec);

    IDWriteTextFormat* GetTextFormat(TextStyle style) const noexcept;

private:
    struct LayoutKey {
        std::wstring text;
        uint32_t maxW = 0;
        uint32_t maxH = 0;
        uint32_t flags = 0;

        bool operator==(const LayoutKey& o) const noexcept {
            return maxW == o.maxW && maxH == o.maxH && flags == o.flags && text == o.text;
        }
    };

    struct LayoutKeyHash {
        size_t operator()(const LayoutKey& k) const noexcept {
            size_t h = std::hash<std::wstring>{}(k.text);
            h ^= static_cast<size_t>(k.maxW) + 0x9e3779b9u + (h << 6) + (h >> 2);
            h ^= static_cast<size_t>(k.maxH) + 0x9e3779b9u + (h << 6) + (h >> 2);
            h ^= static_cast<size_t>(k.flags) + 0x9e3779b9u + (h << 6) + (h >> 2);
            return h;
        }
    };

    bool CreateDeviceResources();
    bool CreateSwapChainResources(uint32_t physWidth, uint32_t physHeight);
    bool CreateTextFormats();
    void RecreateLogoBitmapFromPixels();

    HWND hwnd_ = nullptr;
    UINT dpi_ = 96;
    bool suspended_ = false;
    uint32_t physW_ = 1;
    uint32_t physH_ = 1;
    float dipW_ = 1.0f;
    float dipH_ = 1.0f;

    D3DContext uiGpu_;
    Microsoft::WRL::ComPtr<ID2D1Factory1> d2dFactory_;
    Microsoft::WRL::ComPtr<ID2D1Device> d2dDevice_;
    Microsoft::WRL::ComPtr<ID2D1DeviceContext> d2dCtx_;
    Microsoft::WRL::ComPtr<IDXGISwapChain1> swapChain_;
    HANDLE frameLatencyWaitable_ = nullptr;
    bool waitableSwapChain_ = false;
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> targetBitmap_;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush_;
    Microsoft::WRL::ComPtr<ID2D1StrokeStyle> dashedStroke_;
    Microsoft::WRL::ComPtr<ID2D1RadialGradientBrush> recAuraRedBrush_;
    Microsoft::WRL::ComPtr<ID2D1RadialGradientBrush> recAuraAmberBrush_;
    Microsoft::WRL::ComPtr<ID2D1RadialGradientBrush> recCoreRedBrush_;
    Microsoft::WRL::ComPtr<ID2D1RadialGradientBrush> recCoreAmberBrush_;
    Microsoft::WRL::ComPtr<ID2D1RadialGradientBrush> recAuraBlueBrush_;
    Microsoft::WRL::ComPtr<ID2D1RadialGradientBrush> recCoreBlueBrush_;
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> logoBitmap_;
    std::vector<uint8_t> logoPixels_;
    uint32_t logoSize_ = 0;

    Microsoft::WRL::ComPtr<IDWriteFactory> dwriteFactory_;
    Microsoft::WRL::ComPtr<IDWriteInlineObject> ellipsisSign_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmtBrand_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmtTitle_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmtSection_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmtBody_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmtBodyBold_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmtSmall_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmtSmallBold_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmtCaption_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmtTimer_;
    std::unordered_map<LayoutKey, Microsoft::WRL::ComPtr<IDWriteTextLayout>, LayoutKeyHash> layoutCache_;

    // Zero-copy D3D11 -> D2D1 Live Preview surface & cached rounded clip geometry
    Microsoft::WRL::ComPtr<ID3D11Texture2D> previewTex_;
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> previewBitmap_;
    Microsoft::WRL::ComPtr<ID2D1RoundedRectangleGeometry> previewClipGeom_;
    D2D1_RECT_F previewClipRect_{};
    float previewClipRad_ = 0.0f;
    Microsoft::WRL::ComPtr<ID2D1RoundedRectangleGeometry> thumbClipGeom_;
    float thumbClipW_ = 0.0f;
    float thumbClipH_ = 0.0f;
    float thumbClipRad_ = 0.0f;
    uint32_t previewTexW_ = 0;
    uint32_t previewTexH_ = 0;
    uint32_t previewCropW_ = 0;
    uint32_t previewCropH_ = 0;

    // Cross-GPU Live Preview transfer resources (shared handle + staging fallback)
    ID3D11Device* crossSrcDevice_ = nullptr;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> crossSrcSharedTex_;
    Microsoft::WRL::ComPtr<IDXGIKeyedMutex> crossSrcMutex_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> crossDstSharedTex_;
    Microsoft::WRL::ComPtr<IDXGIKeyedMutex> crossDstMutex_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> crossSrcStaging_;
    bool crossSharedReady_ = false;
    bool EnsurePreviewTarget(uint32_t w, uint32_t h);
    void ResetCrossGpuPreview() noexcept;
};

}  // namespace fr
