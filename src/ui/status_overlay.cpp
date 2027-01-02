#include "ui/status_overlay.h"
#include "ui/d2d_renderer.h"
#include "ui/ui_utils.h"
#include "util/logger.h"

#include <dwmapi.h>

#include <algorithm>
#include <cmath>

namespace fr {
namespace {

constexpr float kOverlayDipW = 118.0f;
constexpr float kOverlayMutedDipW = 158.0f;
constexpr float kOverlayDipH = 24.0f;

}  // namespace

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
    muteLayout_.Reset();
    textLayout_.Reset();
    cachedLayoutText_.clear();
    textFmt_.Reset();
    brush_.Reset();
    rt_.Reset();
}

void StatusOverlay::EnsureResources() {
    if (!hwnd_ || !d2dFactory_ || !dwriteFactory_) return;
    if (!rt_) {
        RECT cr{};
        GetClientRect(hwnd_, &cr);
        const UINT w = static_cast<UINT>(std::max<LONG>(1, cr.right - cr.left));
        const UINT h = static_cast<UINT>(std::max<LONG>(1, cr.bottom - cr.top));
        D2D1_RENDER_TARGET_PROPERTIES rtProps = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_DEFAULT,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE),
            static_cast<float>(dpi_), static_cast<float>(dpi_));
        D2D1_HWND_RENDER_TARGET_PROPERTIES hwProps = D2D1::HwndRenderTargetProperties(
            hwnd_, D2D1::SizeU(w, h), D2D1_PRESENT_OPTIONS_NONE);
        if (SUCCEEDED(d2dFactory_->CreateHwndRenderTarget(rtProps, hwProps, &rt_)) && rt_) {
            rt_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
            rt_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
            rt_->CreateSolidColorBrush(theme::kText, &brush_);
        }
    }
    if (!textFmt_) {
        if (SUCCEEDED(dwriteFactory_->CreateTextFormat(
                L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                11.0f, L"en-us", &textFmt_)) && textFmt_) {
            textFmt_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
            textFmt_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            textFmt_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        }
    }
}

void StatusOverlay::Paint() {
    EnsureResources();
    if (!rt_ || !brush_ || !textFmt_) return;

    rt_->BeginDraw();
    rt_->Clear(theme::Rgba(14, 15, 18));

    if (!usesDwmCorners_) {
        brush_->SetColor(theme::kCardBorder);
        rt_->DrawRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(0.5f, 0.5f, dipW_ - 0.5f, kOverlayDipH - 0.5f), 8.0f, 8.0f),
            brush_.Get(), 1.0f);
    }

    const float cy = kOverlayDipH * 0.5f;
    const float dotCx = 12.5f;
    if (pulseDot_) {
        const double t = static_cast<double>(GetTickCount64() % 1400ULL) / 1400.0;
        const float wave = 0.5f - 0.5f * static_cast<float>(std::cos(t * 6.2831853));
        D2D1_COLOR_F glow = dotCol_;
        glow.a = 0.16f + 0.24f * wave;
        brush_->SetColor(glow);
        const float glowR = 4.2f + 2.2f * wave;
        rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(dotCx, cy), glowR, glowR), brush_.Get());
    }
    brush_->SetColor(dotCol_);
    rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(dotCx, cy), 3.6f, 3.6f), brush_.Get());

    if (dwriteFactory_ && !text_.empty()) {
        if (!textLayout_ || cachedLayoutText_ != text_) {
            textLayout_.Reset();
            if (SUCCEEDED(dwriteFactory_->CreateTextLayout(
                    text_.c_str(), static_cast<UINT32>(text_.size()), textFmt_.Get(),
                    kOverlayDipW - 26.0f, kOverlayDipH, &textLayout_)) && textLayout_) {
                cachedLayoutText_ = text_;
            }
        }
        if (textLayout_) {
            brush_->SetColor(theme::kText);
            rt_->DrawTextLayout(D2D1::Point2F(22.0f, 0.0f), textLayout_.Get(), brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
    }
    if (micMuted_ && dwriteFactory_) {
        const D2D1_RECT_F mPill{kOverlayDipW - 2.0f, 4.0f, dipW_ - 5.0f, kOverlayDipH - 4.0f};
        brush_->SetColor(theme::Rgba(127, 29, 29, 0.90f));
        rt_->FillRoundedRectangle(D2D1::RoundedRect(mPill, 4.0f, 4.0f), brush_.Get());
        if (!muteLayout_) {
            constexpr wchar_t kMuteTxt[] = L"MUTE";
            if (SUCCEEDED(dwriteFactory_->CreateTextLayout(
                    kMuteTxt, 4, textFmt_.Get(), mPill.right - mPill.left, mPill.bottom - mPill.top, &muteLayout_)) && muteLayout_) {
                muteLayout_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            }
        }
        if (muteLayout_) {
            brush_->SetColor(theme::kAccentRedHi);
            rt_->DrawTextLayout(D2D1::Point2F(mPill.left, mPill.top), muteLayout_.Get(), brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
    }

    const HRESULT endHr = rt_->EndDraw();
    if (endHr == D2DERR_RECREATE_TARGET) {
        brush_.Reset();
        rt_.Reset();
        if (hwnd_ && IsWindow(hwnd_)) {
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
    }
}


void StatusOverlay::EnsureTopmost(bool force) {
    if (!hwnd_ || !IsWindow(hwnd_)) return;
    const ULONGLONG now = GetTickCount64();
    bool needsPromote = force;
    if (!needsPromote) {
        const LONG_PTR ex = GetWindowLongPtrW(hwnd_, GWL_EXSTYLE);
        if ((ex & WS_EX_TOPMOST) == 0) {
            needsPromote = true;
        } else if ((now - lastTopmostTick_) >= 450ULL) {
            // Walk up Z-order: if any visible window sits above our overlay (e.g. borderless game
            // or Steam/Discord overlay that recently gained focus), re-assert HWND_TOPMOST cleanly.
            for (HWND prev = GetWindow(hwnd_, GW_HWNDPREV); prev != nullptr; prev = GetWindow(prev, GW_HWNDPREV)) {
                if (!IsWindowVisible(prev)) continue;
                RECT pr{};
                if (GetWindowRect(prev, &pr) && (pr.right - pr.left) > 0 && (pr.bottom - pr.top) > 0) {
                    needsPromote = true;
                    break;
                }
            }
        }
    }
    if (needsPromote) {
        SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        lastTopmostTick_ = now;
    }
}

LRESULT CALLBACK StatusOverlay::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* self = reinterpret_cast<StatusOverlay*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_CREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            self = static_cast<StatusOverlay*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
            SetLayeredWindowAttributes(hwnd, 0, 232, LWA_ALPHA);
            const UINT dpi = self ? self->dpi_ : 96u;
            constexpr DWORD kDwmwaCorner = 33;
            constexpr DWORD kDwmwaBorder = 34;
            constexpr int kRoundSmall = 3;
            bool dwmOk = false;
            if (SUCCEEDED(DwmSetWindowAttribute(hwnd, kDwmwaCorner, &kRoundSmall, sizeof(kRoundSmall)))) {
                SetWindowRgn(hwnd, nullptr, FALSE);
                const MARGINS margins{1, 1, 1, 1};
                DwmExtendFrameIntoClientArea(hwnd, &margins);
                const COLORREF bc = ui::kColCardBorder;
                DwmSetWindowAttribute(hwnd, kDwmwaBorder, &bc, sizeof(bc));
                dwmOk = true;
            } else {
                const int diam = ui::S(16, dpi);
                HRGN rgn = CreateRoundRectRgn(0, 0, cs->cx + 1, cs->cy + 1, diam, diam);
                if (rgn) SetWindowRgn(hwnd, rgn, TRUE);
            }
            if (self) self->usesDwmCorners_ = dwmOk;
            return 0;
        }
        case WM_NCHITTEST:
            return HTTRANSPARENT;
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
        case WM_DISPLAYCHANGE:
            if (self) {
                self->brush_.Reset();
                self->rt_.Reset();
                self->EnsureTopmost(true);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_SIZE: {
            if (self) {
                const int cw = LOWORD(lParam);
                const int ch = HIWORD(lParam);
                if (cw > 0 && ch > 0) {
                    if (self->rt_) {
                        self->rt_->Resize(D2D1::SizeU(static_cast<UINT32>(cw), static_cast<UINT32>(ch)));
                    }
                    if (!self->usesDwmCorners_) {
                        const int diam = ui::S(16, self->dpi_);
                        HRGN rgn = CreateRoundRectRgn(0, 0, cw + 1, ch + 1, diam, diam);
                        if (rgn) SetWindowRgn(hwnd, rgn, TRUE);
                    }
                }
            }
            return 0;
        }
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            BeginPaint(hwnd, &ps);
            if (self) self->Paint();
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_DESTROY: {
            if (self && self->hwnd_ == hwnd) {
                self->hwnd_ = nullptr;
                self->brush_.Reset();
                self->rt_.Reset();
            }
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void StatusOverlay::ShowOrUpdate(bool enabled,
                                 const RECT& monitorRect,
                                 UINT dpi,
                                 ID2D1Factory1* d2dFactory,
                                 IDWriteFactory* dwriteFactory,
                                 int corner,
                                 const std::wstring& text,
                                 const D2D1_COLOR_F& dotCol,
                                 bool pulseDot,
                                 bool micMuted) {
    if (!enabled) {
        Hide();
        return;
    }
    const UINT nextDpi = (dpi > 0) ? dpi : 96u;
    if (nextDpi != dpi_ && rt_) {
        rt_->SetDpi(static_cast<float>(nextDpi), static_cast<float>(nextDpi));
    }
    const int clampedCorner = std::clamp(corner, 0, 3);
    const bool visualChanged = (nextDpi != dpi_) || (clampedCorner != corner_) ||
                               (text != text_) || (micMuted != micMuted_) ||
                               (pulseDot != pulseDot_) ||
                               (dotCol.r != dotCol_.r || dotCol.g != dotCol_.g || dotCol.b != dotCol_.b);
    dpi_ = nextDpi;
    d2dFactory_ = d2dFactory;
    dwriteFactory_ = dwriteFactory;
    corner_ = clampedCorner;
    text_ = text;
    dotCol_ = dotCol;
    pulseDot_ = pulseDot;
    micMuted_ = micMuted;
    dipW_ = micMuted ? kOverlayMutedDipW : kOverlayDipW;

    static bool classRegistered = false;
    constexpr wchar_t kClass[] = L"RecBaiStatusOverlayD2d";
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

    RECT safeMon = monitorRect;
    if (safeMon.right <= safeMon.left || safeMon.bottom <= safeMon.top) {
        safeMon = RECT{0, 0, std::max(640, GetSystemMetrics(SM_CXSCREEN)), std::max(480, GetSystemMetrics(SM_CYSCREEN))};
    }

    const int ow = ui::DipToPx(dipW_, dpi_);
    const int oh = ui::DipToPx(kOverlayDipH, dpi_);
    const int margin = ui::S(14, dpi_);
    const bool isRight = (corner_ == 1 || corner_ == 3);
    const bool isBottom = (corner_ == 2 || corner_ == 3);
    const int x = isRight ? (safeMon.right - ow - margin) : (safeMon.left + margin);
    const int y = isBottom ? (safeMon.bottom - oh - margin) : (safeMon.top + margin);

    bool created = false;
    bool geomChanged = false;
    if (!hwnd_ || !IsWindow(hwnd_)) {
        hwnd_ = CreateWindowExW(
            WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE,
            kClass, L"RecBai Status",
            WS_POPUP,
            x, y, ow, oh,
            nullptr, nullptr, hInst, this);
        lastX_ = x; lastY_ = y; lastW_ = ow; lastH_ = oh;
        created = true;
    } else if (x != lastX_ || y != lastY_ || ow != lastW_ || oh != lastH_) {
        const bool sizeChanged = (ow != lastW_ || oh != lastH_);
        lastX_ = x; lastY_ = y; lastW_ = ow; lastH_ = oh;
        geomChanged = true;
        SetWindowPos(hwnd_, HWND_TOPMOST, x, y, ow, oh, SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        lastTopmostTick_ = GetTickCount64();
        if (sizeChanged && rt_) {
            rt_->Resize(D2D1::SizeU(static_cast<UINT32>(std::max(1, ow)), static_cast<UINT32>(std::max(1, oh))));
        }
    }

    if (hwnd_) {
        const bool wasHidden = !IsWindowVisible(hwnd_);
        if (created || wasHidden) {
            SetLayeredWindowAttributes(hwnd_, 0, 232, LWA_ALPHA);
            ui::SetWindowCaptureExcluded(hwnd_, true);
            SetWindowPos(hwnd_, HWND_TOPMOST, x, y, ow, oh,
                         SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_NOOWNERZORDER);
            ui::SetWindowCaptureExcluded(hwnd_, true);
            lastTopmostTick_ = GetTickCount64();
        } else {
            EnsureTopmost(false);
        }
        const ULONGLONG nowTick = GetTickCount64();
        const bool pulseDue = pulseDot_ && ((nowTick - lastPulsePaintTick_) >= 200ULL);
        if (created || wasHidden || geomChanged || visualChanged || pulseDue) {
            lastPulsePaintTick_ = nowTick;
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
    }
}

}  // namespace fr
