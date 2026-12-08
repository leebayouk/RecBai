#include "ui/status_overlay.h"
#include "ui/ui_utils.h"
#include "util/logger.h"

#include <dwmapi.h>

namespace fr {

StatusOverlay::~StatusOverlay() {
    Destroy();
}

void StatusOverlay::Hide() {
    if (hwnd_ && IsWindow(hwnd_)) {
        ShowWindow(hwnd_, SW_HIDE);
    }
}

void StatusOverlay::Destroy() {
    if (hwnd_ && IsWindow(hwnd_)) {
        HWND h = hwnd_;
        hwnd_ = nullptr;
        DestroyWindow(h);
    }
}

LRESULT CALLBACK StatusOverlay::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* self = reinterpret_cast<StatusOverlay*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_CREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            self = static_cast<StatusOverlay*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
            SetLayeredWindowAttributes(hwnd, 0, 228, LWA_ALPHA);
            const UINT dpi = self ? self->dpi_ : 96u;
            constexpr DWORD kDwmwaCorner = 33;
            constexpr DWORD kDwmwaBorder = 34;
            constexpr int kRoundSmall = 3;
            bool dwmOk = false;
            if (SUCCEEDED(DwmSetWindowAttribute(hwnd, kDwmwaCorner, &kRoundSmall, sizeof(kRoundSmall)))) {
                const COLORREF bc = ui::kColCardBorder;
                DwmSetWindowAttribute(hwnd, kDwmwaBorder, &bc, sizeof(bc));
                dwmOk = true;
            } else {
                const int rad = ui::S(10, dpi);
                HRGN rgn = CreateRoundRectRgn(0, 0, cs->cx + 1, cs->cy + 1, rad, rad);
                if (rgn) SetWindowRgn(hwnd, rgn, TRUE);
            }
            if (self) self->usesDwmCorners_ = dwmOk;
            return 0;
        }
        case WM_NCHITTEST:
            return HTTRANSPARENT;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            if (!self) break;
            PAINTSTRUCT ps{};
            HDC hdcScreen = BeginPaint(hwnd, &ps);
            RECT cr{};
            GetClientRect(hwnd, &cr);
            const int cw = cr.right - cr.left;
            const int ch = cr.bottom - cr.top;
            const UINT dpi = self->dpi_;
            auto d = [dpi](int v) noexcept { return ui::S(v, dpi); };

            HDC hdc = CreateCompatibleDC(hdcScreen);
            HBITMAP bmp = CreateCompatibleBitmap(hdcScreen, cw, ch);
            HGDIOBJ oldBmp = SelectObject(hdc, bmp);

            HBRUSH ovBg = CreateSolidBrush(RGB(13, 16, 23));
            FillRect(hdc, &cr, ovBg);
            DeleteObject(ovBg);
            if (!self->usesDwmCorners_) {
                HPEN pen = CreatePen(PS_SOLID, 1, ui::kColCardBorder);
                HGDIOBJ oldBr = SelectObject(hdc, GetStockObject(NULL_BRUSH));
                HGDIOBJ oldPn = SelectObject(hdc, pen);
                RoundRect(hdc, 0, 0, cw, ch, d(10), d(10));
                SelectObject(hdc, oldBr);
                SelectObject(hdc, oldPn);
                DeleteObject(pen);
            }

            const int dotSz = d(7);
            const int dotX = d(8);
            const int dotY = (ch - dotSz) / 2;
            HBRUSH dotBr = CreateSolidBrush(self->dotCol_);
            HPEN dotPen = CreatePen(PS_SOLID, 1, self->dotCol_);
            HGDIOBJ oldBr = SelectObject(hdc, dotBr);
            HGDIOBJ oldPn = SelectObject(hdc, dotPen);
            Ellipse(hdc, dotX, dotY, dotX + dotSz, dotY + dotSz);
            SelectObject(hdc, oldBr);
            SelectObject(hdc, oldPn);
            DeleteObject(dotBr);
            DeleteObject(dotPen);

            SetBkMode(hdc, TRANSPARENT);
            SetTextColor(hdc, ui::kColText);
            HGDIOBJ oldF = self->font_ ? SelectObject(hdc, self->font_) : nullptr;
            RECT txtRc{d(20), 0, cw - d(6), ch};
            DrawTextW(hdc, self->text_.c_str(), -1, &txtRc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            if (oldF) SelectObject(hdc, oldF);

            BitBlt(hdcScreen, 0, 0, cw, ch, hdc, 0, 0, SRCCOPY);
            SelectObject(hdc, oldBmp);
            DeleteObject(bmp);
            DeleteDC(hdc);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_DESTROY: {
            if (self && self->hwnd_ == hwnd) self->hwnd_ = nullptr;
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void StatusOverlay::ShowOrUpdate(bool enabled,
                                 const RECT& monitorRect,
                                 UINT dpi,
                                 HFONT font,
                                 const std::wstring& text,
                                 COLORREF dotCol) {
    if (!enabled) {
        Hide();
        return;
    }
    dpi_ = (dpi > 0) ? dpi : 96u;
    font_ = font;
    text_ = text;
    dotCol_ = dotCol;

    static bool classRegistered = false;
    constexpr wchar_t kClass[] = L"RecBaiStatusOverlay";
    HINSTANCE hInst = GetModuleHandleW(nullptr);
    if (!classRegistered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = StatusOverlay::WndProc;
        wc.hInstance = hInst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kClass;
        if (RegisterClassExW(&wc)) classRegistered = true;
    }

    const int ow = ui::S(98, dpi_);
    const int oh = ui::S(22, dpi_);
    const int margin = ui::S(12, dpi_);
    const int x = monitorRect.right - ow - margin;
    const int y = monitorRect.top + margin;

    if (!hwnd_ || !IsWindow(hwnd_)) {
        hwnd_ = CreateWindowExW(
            WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE,
            kClass, L"RecBai Status",
            WS_POPUP,
            x, y, ow, oh,
            nullptr, nullptr, hInst, this);
    } else {
        SetWindowPos(hwnd_, HWND_TOPMOST, x, y, ow, oh, SWP_NOACTIVATE);
    }

    if (hwnd_) {
        constexpr DWORD kWdaExcludeFromCapture = 0x00000011u;
        DWORD curAffinity = 0;
        const bool alreadyExcluded =
            GetWindowDisplayAffinity(hwnd_, &curAffinity) && (curAffinity == kWdaExcludeFromCapture);
        if (!alreadyExcluded) {
            if (!SetWindowDisplayAffinity(hwnd_, kWdaExcludeFromCapture)) {
                LogLine("WARN", "StatusOverlay: SetWindowDisplayAffinity failed (err=%lu).",
                        static_cast<unsigned long>(GetLastError()));
            }
        }
        if (!IsWindowVisible(hwnd_)) {
            ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
            SetWindowDisplayAffinity(hwnd_, kWdaExcludeFromCapture);
        }
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

}  // namespace fr
