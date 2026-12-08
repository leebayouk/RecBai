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

namespace fr {

// Fluent Dark Mica color palette in linear-friendly D2D1::ColorF form.
namespace theme {

inline D2D1_COLOR_F Rgba(uint8_t r, uint8_t g, uint8_t b, float a = 1.0f) noexcept {
    return D2D1::ColorF(r / 255.0f, g / 255.0f, b / 255.0f, a);
}

inline const D2D1_COLOR_F kBg           = Rgba(13, 16, 23);
inline const D2D1_COLOR_F kSidebar      = Rgba(17, 21, 30);
inline const D2D1_COLOR_F kCard         = Rgba(22, 27, 38);
inline const D2D1_COLOR_F kCardHover    = Rgba(28, 34, 48);
inline const D2D1_COLOR_F kCardBorder   = Rgba(42, 50, 68);
inline const D2D1_COLOR_F kSurface      = Rgba(31, 38, 52);
inline const D2D1_COLOR_F kSurfaceHover = Rgba(40, 49, 66);
inline const D2D1_COLOR_F kSurfacePress = Rgba(25, 31, 43);
inline const D2D1_COLOR_F kWell         = Rgba(12, 15, 22);
inline const D2D1_COLOR_F kAccentBlue   = Rgba(59, 130, 246);
inline const D2D1_COLOR_F kAccentBlueHi = Rgba(96, 165, 250);
inline const D2D1_COLOR_F kAccentRed    = Rgba(225, 29, 72);
inline const D2D1_COLOR_F kAccentRedHi  = Rgba(244, 63, 94);
inline const D2D1_COLOR_F kAccentRedDk  = Rgba(159, 18, 57);
inline const D2D1_COLOR_F kAccentGreen  = Rgba(16, 185, 129);
inline const D2D1_COLOR_F kAccentAmber  = Rgba(245, 158, 11);
inline const D2D1_COLOR_F kAccentPurple = Rgba(139, 92, 246);
inline const D2D1_COLOR_F kText         = Rgba(241, 245, 249);
inline const D2D1_COLOR_F kTextSec      = Rgba(160, 174, 196);
inline const D2D1_COLOR_F kTextMuted    = Rgba(110, 125, 148);
inline const D2D1_COLOR_F kDisabledBg   = Rgba(24, 29, 40);
inline const D2D1_COLOR_F kDisabledText = Rgba(84, 96, 116);

}  // namespace theme

enum class TextStyle {
    Brand,
    Title,
    Section,
    Body,
    BodyBold,
    Small,
    SmallBold,
    Caption,
    Timer,
    ButtonBold,
};

enum class VectorIcon {
    Monitor,
    Gamepad,
    Window,
    RecordDot,
    StopSquare,
    Pause,
    Scissors,
    Folder,
    Gear,
    Film,
    Refresh,
    Speaker,
    Mic,
    Eye,
    ChevronDown,
    Minimize,
    Close,
    Trash,
    Play,
    Sparkle,
};

// Direct3D 11 + DXGI Flip-Model SwapChain + Direct2D 1.1 + DirectWrite UI renderer.
// Also bridges zero-copy D3D11 capture textures directly into Direct2D for Live Confidence Preview.
class D2dRenderer {
public:
    ~D2dRenderer();

    bool Initialize(HWND hwnd, uint32_t physWidth, uint32_t physHeight, UINT dpi);
    void Shutdown();

    bool Resize(uint32_t physWidth, uint32_t physHeight, UINT dpi);
    bool BeginDraw();
    // Returns false if the device was lost and needs recreation on the next frame.
    bool EndDraw();

    bool IsReady() const noexcept { return d2dCtx_ != nullptr && targetBitmap_ != nullptr; }
    ID2D1DeviceContext* Ctx() const noexcept { return d2dCtx_.Get(); }
    ID2D1Factory1* Factory() const noexcept { return d2dFactory_.Get(); }
    IDWriteFactory* DWrite() const noexcept { return dwriteFactory_.Get(); }
    D3DContext& Gpu() noexcept { return uiGpu_; }
    const D3DContext& Gpu() const noexcept { return uiGpu_; }

    float DipWidth() const noexcept { return dipW_; }
    float DipHeight() const noexcept { return dipH_; }
    UINT Dpi() const noexcept { return dpi_; }

    void LoadAppLogoIcon(HICON hIcon);
    ID2D1Bitmap1* LogoBitmap() const noexcept { return logoBitmap_.Get(); }

    // Zero-copy VRAM update of the live preview bitmap from a capture texture on uiGpu_.
    bool UpdatePreviewFrame(ID3D11Texture2D* srcBgraTex, uint32_t cropW, uint32_t cropH);
    void ClearPreviewFrame() noexcept;
    bool HasPreviewFrame() const noexcept { return previewBitmap_ != nullptr && previewCropW_ > 0 && previewCropH_ > 0; }
    void DrawPreviewFrame(const D2D1_RECT_F& destRect, float cornerRadius);

    // Core Fluent drawing primitives (all coordinates in DIPs)
    void Clear(const D2D1_COLOR_F& col);
    void FillRoundRect(const D2D1_RECT_F& rc, float radius, const D2D1_COLOR_F& fill);
    void StrokeRoundRect(const D2D1_RECT_F& rc, float radius, const D2D1_COLOR_F& border, float strokeWidth = 1.0f);
    void DrawCard(const D2D1_RECT_F& rc, float radius, const D2D1_COLOR_F& fill, const D2D1_COLOR_F& border);
    void DrawButton(const D2D1_RECT_F& rc,
                    float radius,
                    const std::wstring& label,
                    const D2D1_COLOR_F& fill,
                    const D2D1_COLOR_F& border,
                    const D2D1_COLOR_F& textCol,
                    TextStyle style = TextStyle::Body,
                    bool disabled = false);
    void DrawToggleSwitch(const D2D1_RECT_F& rc, bool checked, bool hovered, bool disabled);
    void DrawSlider(const D2D1_RECT_F& rc, float normValue, const D2D1_COLOR_F& accent, bool hovered, bool disabled);
    void DrawSegmentedVuMeter(const D2D1_RECT_F& rc, float peakLevel, int segments = 24);
    void DrawDropdownField(const D2D1_RECT_F& rc, const std::wstring& text, bool hovered, bool open, bool disabled);
    void DrawLabel(const std::wstring& text,
                   const D2D1_RECT_F& rc,
                   TextStyle style,
                   const D2D1_COLOR_F& color,
                   DWRITE_TEXT_ALIGNMENT hAlign = DWRITE_TEXT_ALIGNMENT_LEADING,
                   DWRITE_PARAGRAPH_ALIGNMENT vAlign = DWRITE_PARAGRAPH_ALIGNMENT_CENTER,
                   bool ellipsis = true,
                   bool wordWrap = false);
    void DrawIcon(VectorIcon icon, const D2D1_RECT_F& rc, const D2D1_COLOR_F& color, float strokeWidth = 1.5f);

    IDWriteTextFormat* GetTextFormat(TextStyle style) const noexcept;

private:
    bool CreateDeviceResources();
    bool CreateSwapChainResources(uint32_t physWidth, uint32_t physHeight);
    bool CreateTextFormats();

    HWND hwnd_ = nullptr;
    UINT dpi_ = 96;
    uint32_t physW_ = 1;
    uint32_t physH_ = 1;
    float dipW_ = 1.0f;
    float dipH_ = 1.0f;

    D3DContext uiGpu_;
    Microsoft::WRL::ComPtr<ID2D1Factory1> d2dFactory_;
    Microsoft::WRL::ComPtr<ID2D1Device> d2dDevice_;
    Microsoft::WRL::ComPtr<ID2D1DeviceContext> d2dCtx_;
    Microsoft::WRL::ComPtr<IDXGISwapChain1> swapChain_;
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> targetBitmap_;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush_;
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> logoBitmap_;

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
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmtButtonBold_;

    // Zero-copy D3D11 -> D2D1 Live Preview surface
    Microsoft::WRL::ComPtr<ID3D11Texture2D> previewTex_;
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> previewBitmap_;
    uint32_t previewTexW_ = 0;
    uint32_t previewTexH_ = 0;
    uint32_t previewCropW_ = 0;
    uint32_t previewCropH_ = 0;
};

}  // namespace fr
