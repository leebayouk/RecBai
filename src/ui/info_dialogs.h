#pragma once

#include <Windows.h>
#include <d2d1_1.h>
#include <dwrite.h>
#include <wrl/client.h>

#include <functional>
#include <string>

namespace fr {

// Native Direct2D borderless Fluent info dialogs (About RecBai & scrollable What's New).
class InfoDialog {
public:
    ~InfoDialog();

    void ShowAbout(HWND ownerHwnd,
                   ID2D1Factory1* d2dFactory,
                   IDWriteFactory* dwriteFactory,
                   UINT dpi,
                   HICON logoIconLarge,
                   std::function<void()> onOpenWhatsNew);

    void ShowWhatsNew(HWND ownerHwnd,
                      ID2D1Factory1* d2dFactory,
                      IDWriteFactory* dwriteFactory,
                      UINT dpi,
                      HICON logoIconLarge);

    void Close();
    bool IsOpen() const noexcept { return hwnd_ != nullptr && IsWindow(hwnd_); }
    HWND Hwnd() const noexcept { return hwnd_; }

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static bool EnsureWindowClassRegistered(HINSTANCE hInst) noexcept;

    void EnsureResources();
    void EnsureBodyLayout(float availWidth);
    void ResetDeviceResources() noexcept;
    void UpdateScrollGeometry() noexcept;
    void ScrollBy(float deltaDip, bool smooth) noexcept;
    void ScrollTo(float yDip, bool smooth) noexcept;
    void StartScrollTimer() noexcept;
    void StopScrollTimer() noexcept;
    void Paint();
    void DrawLabel(const std::wstring& text,
                   const D2D1_RECT_F& rc,
                   IDWriteTextFormat* fmt,
                   const D2D1_COLOR_F& col,
                   DWRITE_TEXT_ALIGNMENT hAlign = DWRITE_TEXT_ALIGNMENT_LEADING,
                   DWRITE_PARAGRAPH_ALIGNMENT vAlign = DWRITE_PARAGRAPH_ALIGNMENT_CENTER,
                   bool wrap = false);

    HWND hwnd_ = nullptr;
    ID2D1Factory1* d2dFactory_ = nullptr;
    IDWriteFactory* dwriteFactory_ = nullptr;
    UINT dpi_ = 96;
    HICON logoIcon_ = nullptr;
    bool isAbout_ = true;
    bool usesDwmCorners_ = false;
    bool trackingLeave_ = false;
    float dipW_ = 524.0f;
    float dipH_ = 496.0f;
    int hoveredBtn_ = 0;  // 0=none, 1=primary close, 2=secondary whatsnew, 3=scrollbar thumb
    int pressedBtn_ = 0;
    D2D1_RECT_F primaryBtnRc_{};
    D2D1_RECT_F secondaryBtnRc_{};
    std::function<void()> onOpenWhatsNew_;

    // Scrollable body state (cached DirectWrite layout + idle-zero smooth scroll)
    D2D1_RECT_F scrollViewRc_{};
    D2D1_RECT_F scrollTrackRc_{};
    D2D1_RECT_F scrollThumbRc_{};
    float bodyLayoutWidth_ = 0.0f;
    float bodyContentH_ = 0.0f;
    float scrollY_ = 0.0f;
    float targetScrollY_ = 0.0f;
    float maxScrollY_ = 0.0f;
    bool scrollTimerActive_ = false;
    bool draggingScrollbar_ = false;
    float dragGrabOffsetY_ = 0.0f;

    Microsoft::WRL::ComPtr<ID2D1HwndRenderTarget> rt_;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush_;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> amberBrush_;
    Microsoft::WRL::ComPtr<ID2D1LinearGradientBrush> fadeTopBrush_;
    Microsoft::WRL::ComPtr<ID2D1LinearGradientBrush> fadeBotBrush_;
    Microsoft::WRL::ComPtr<ID2D1Bitmap> logoBmp_;
    Microsoft::WRL::ComPtr<IDWriteTextLayout> bodyLayout_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmtTitle_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmtSection_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmtBody_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmtSmall_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmtBtnBold_;
};

}  // namespace fr
