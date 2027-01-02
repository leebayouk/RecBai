#pragma once

#include <Windows.h>
#include <d2d1_1.h>
#include <dwrite.h>
#include <wrl/client.h>

#include <functional>
#include <string>
#include <vector>

namespace fr {

// Lightweight borderless Direct2D Fluent popup dropdown menu.
// Created on demand and completely destroyed on close (zero idle memory).
class D2dDropdown {
public:
    ~D2dDropdown();

    bool Open(HWND ownerHwnd,
              ID2D1Factory1* d2dFactory,
              IDWriteFactory* dwriteFactory,
              UINT dpi,
              RECT anchorScreenRect,
              std::vector<std::wstring> items,
              int selectedIndex,
              std::function<void(int)> onSelect,
              std::function<void()> onClose = nullptr);

    void Close();
    bool IsOpen() const noexcept { return hwnd_ != nullptr && IsWindow(hwnd_); }

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    void Paint();
    void EnsureRenderTarget();
    int ItemIndexFromDipY(float dipY) const noexcept;
    void ClampScroll() noexcept;

    HWND hwnd_ = nullptr;
    HWND ownerHwnd_ = nullptr;
    ID2D1Factory1* d2dFactory_ = nullptr;
    IDWriteFactory* dwriteFactory_ = nullptr;
    UINT dpi_ = 96;
    bool usesDwmCorners_ = false;
    bool trackingLeave_ = false;

    Microsoft::WRL::ComPtr<ID2D1HwndRenderTarget> rt_;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> textFmt_;
    Microsoft::WRL::ComPtr<IDWriteInlineObject> ellipsisSign_;

    std::vector<std::wstring> items_;
    std::vector<Microsoft::WRL::ComPtr<IDWriteTextLayout>> itemLayouts_;
    float cachedLayoutMaxW_ = 0.0f;
    int selectedIndex_ = -1;
    int hoveredIndex_ = -1;
    int pressedIndex_ = -1;
    int scrollOffset_ = 0;
    int visibleRows_ = 0;
    float dipW_ = 200.0f;
    float dipH_ = 100.0f;

    std::function<void(int)> onSelect_;
    std::function<void()> onClose_;
};

}  // namespace fr
