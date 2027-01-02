#pragma once

#include <Windows.h>
#include <d2d1_1.h>
#include <dwrite.h>
#include <wrl/client.h>

#include <string>

namespace fr {

// Click-through Direct2D in-game status pill using WDA_EXCLUDEFROMCAPTURE.
// Supports 4 monitor corners: 0 = Top-Left, 1 = Top-Right, 2 = Bottom-Left, 3 = Bottom-Right.
class StatusOverlay {
public:
    ~StatusOverlay();

    void ShowOrUpdate(bool enabled,
                      const RECT& monitorRect,
                      UINT dpi,
                      ID2D1Factory1* d2dFactory,
                      IDWriteFactory* dwriteFactory,
                      int corner,
                      const std::wstring& text,
                      const D2D1_COLOR_F& dotCol,
                      bool pulseDot,
                      bool micMuted = false);
    void Hide();
    void Destroy();
    HWND Handle() const noexcept { return hwnd_; }

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    void EnsureResources();
    void Paint();
    void EnsureTopmost(bool force);

    HWND hwnd_ = nullptr;
    ID2D1Factory1* d2dFactory_ = nullptr;
    IDWriteFactory* dwriteFactory_ = nullptr;
    UINT dpi_ = 96;
    int corner_ = 1;
    bool usesDwmCorners_ = false;
    bool pulseDot_ = false;
    bool micMuted_ = false;
    float dipW_ = 104.0f;
    int lastX_ = 0;
    int lastY_ = 0;
    int lastW_ = 0;
    int lastH_ = 0;
    ULONGLONG lastTopmostTick_ = 0;
    ULONGLONG lastPulsePaintTick_ = 0;
    std::wstring text_ = L"REC 00:00";
    D2D1_COLOR_F dotCol_{0.97f, 0.44f, 0.44f, 1.0f};

    Microsoft::WRL::ComPtr<ID2D1HwndRenderTarget> rt_;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> textFmt_;
    Microsoft::WRL::ComPtr<IDWriteTextLayout> textLayout_;
    Microsoft::WRL::ComPtr<IDWriteTextLayout> muteLayout_;
    std::wstring cachedLayoutText_;
};

}  // namespace fr
