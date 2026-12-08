#pragma once

#include <Windows.h>
#include <string>

namespace fr {

// Click-through top-right in-game status pill using WDA_EXCLUDEFROMCAPTURE.
class StatusOverlay {
public:
    ~StatusOverlay();

    void ShowOrUpdate(bool enabled,
                      const RECT& monitorRect,
                      UINT dpi,
                      HFONT font,
                      const std::wstring& text,
                      COLORREF dotCol);
    void Hide();
    void Destroy();

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    HWND hwnd_ = nullptr;
    UINT dpi_ = 96;
    HFONT font_ = nullptr;
    bool usesDwmCorners_ = false;
    std::wstring text_ = L"REC 00:00";
    COLORREF dotCol_ = RGB(225, 29, 72);
};

}  // namespace fr
