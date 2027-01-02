#include "ui/d2d_dropdown.h"
#include "ui/ui_utils.h"
#include "ui/d2d_renderer.h"

#include <dwmapi.h>

#include <algorithm>
#include <cmath>

namespace fr {
namespace {

constexpr float kItemHeightDip = 28.0f;
constexpr float kPadDip = 5.0f;
constexpr int kMaxVisibleRows = 9;

inline int DipToPx(float dip, UINT dpi) noexcept {
    return static_cast<int>(std::lround(dip * static_cast<float>(dpi > 0 ? dpi : 96u) / 96.0f));
}

inline float PxToDip(int px, UINT dpi) noexcept {
    return static_cast<float>(px) * 96.0f / static_cast<float>(dpi > 0 ? dpi : 96u);
}

}  // namespace

D2dDropdown::~D2dDropdown() {
    Close();
}

void D2dDropdown::Close() {
    if (hwnd_ && IsWindow(hwnd_)) {
        HWND h = hwnd_;
        hwnd_ = nullptr;
        DestroyWindow(h);
    }
    trackingLeave_ = false;
    pressedIndex_ = -1;
    hoveredIndex_ = -1;
    rt_.Reset();
    brush_.Reset();
    textFmt_.Reset();
    ellipsisSign_.Reset();
    itemLayouts_.clear();
    cachedLayoutMaxW_ = 0.0f;
    items_.clear();
    onSelect_ = nullptr;
    onClose_ = nullptr;
}

void D2dDropdown::ClampScroll() noexcept {
    const int maxScroll = std::max(0, static_cast<int>(items_.size()) - visibleRows_);
    scrollOffset_ = std::clamp(scrollOffset_, 0, maxScroll);
}

int D2dDropdown::ItemIndexFromDipY(float dipY) const noexcept {
    const float relY = dipY - kPadDip;
    if (relY < 0.0f) return -1;
    const int row = static_cast<int>(relY / kItemHeightDip);
    if (row < 0 || row >= visibleRows_) return -1;
    const int idx = scrollOffset_ + row;
    return (idx >= 0 && idx < static_cast<int>(items_.size())) ? idx : -1;
}

void D2dDropdown::EnsureRenderTarget() {
    if (rt_ || !hwnd_ || !d2dFactory_ || !dwriteFactory_) return;
    RECT cr{};
    GetClientRect(hwnd_, &cr);
    const UINT w = static_cast<UINT>(std::max<LONG>(1, cr.right - cr.left));
    const UINT h = static_cast<UINT>(std::max<LONG>(1, cr.bottom - cr.top));

    D2D1_RENDER_TARGET_PROPERTIES rtProps = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE),
        static_cast<float>(dpi_), static_cast<float>(dpi_));
    D2D1_HWND_RENDER_TARGET_PROPERTIES hwndProps = D2D1::HwndRenderTargetProperties(
        hwnd_, D2D1::SizeU(w, h), D2D1_PRESENT_OPTIONS_NONE);

    if (SUCCEEDED(d2dFactory_->CreateHwndRenderTarget(rtProps, hwndProps, &rt_)) && rt_) {
        rt_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        rt_->CreateSolidColorBrush(theme::kText, &brush_);
    }
    if (!textFmt_) {
        if (SUCCEEDED(dwriteFactory_->CreateTextFormat(
                L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                DWRITE_FONT_STRETCH_NORMAL, 12.0f, L"en-us", &textFmt_)) &&
            textFmt_) {
            textFmt_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            textFmt_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            textFmt_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
            dwriteFactory_->CreateEllipsisTrimmingSign(textFmt_.Get(), &ellipsisSign_);
            DWRITE_TRIMMING trim{};
            trim.granularity = DWRITE_TRIMMING_GRANULARITY_CHARACTER;
            textFmt_->SetTrimming(&trim, ellipsisSign_.Get());
        }
    }
}

void D2dDropdown::Paint() {
    EnsureRenderTarget();
    if (!rt_ || !brush_) return;

    rt_->BeginDraw();
    rt_->Clear(theme::kCard);

    const D2D1_RECT_F fullRc{0.5f, 0.5f, dipW_ - 0.5f, dipH_ - 0.5f};
    if (!usesDwmCorners_) {
        brush_->SetColor(theme::kCardBorder);
        rt_->DrawRoundedRectangle(D2D1::RoundedRect(fullRc, 8.0f, 8.0f), brush_.Get(), 1.0f);
    }

    const bool hasScroll = static_cast<int>(items_.size()) > visibleRows_;
    const float rightInset = hasScroll ? 12.0f : kPadDip;

    for (int row = 0; row < visibleRows_; ++row) {
        const int idx = scrollOffset_ + row;
        if (idx < 0 || idx >= static_cast<int>(items_.size())) break;

        const float y0 = kPadDip + static_cast<float>(row) * kItemHeightDip;
        const D2D1_RECT_F itemRc{kPadDip, y0 + 1.0f, dipW_ - rightInset, y0 + kItemHeightDip - 1.0f};
        const bool isSel = (idx == selectedIndex_);
        const bool isHov = (idx == hoveredIndex_);

        const auto& itemText = items_[static_cast<size_t>(idx)];
        const bool isDestructive = (itemText.rfind(L"Delete", 0) == 0);
        if (isHov || isSel) {
            brush_->SetColor(isHov ? (isDestructive ? theme::Rgba(120, 30, 38) : theme::kSurfaceHover) : theme::kSurface);
            rt_->FillRoundedRectangle(D2D1::RoundedRect(itemRc, 5.0f, 5.0f), brush_.Get());
        }
        if (isSel) {
            brush_->SetColor(theme::kAccentAmber);
            const D2D1_RECT_F bar{itemRc.left + 3.0f, itemRc.top + 5.0f, itemRc.left + 6.0f, itemRc.bottom - 5.0f};
            rt_->FillRoundedRectangle(D2D1::RoundedRect(bar, 1.5f, 1.5f), brush_.Get());
        }

        if (textFmt_ && dwriteFactory_) {
            brush_->SetColor(isDestructive ? (isHov ? theme::kText : theme::kAccentRedHi) : ((isSel || isHov) ? theme::kText : theme::kTextSec));
            const D2D1_RECT_F txtRc{itemRc.left + 12.0f, itemRc.top, itemRc.right - 8.0f, itemRc.bottom};
            const float txtMaxW = std::max(1.0f, txtRc.right - txtRc.left);
            const float txtMaxH = std::max(1.0f, txtRc.bottom - txtRc.top);
            if (itemLayouts_.size() != items_.size() || std::fabs(cachedLayoutMaxW_ - txtMaxW) > 0.5f) {
                itemLayouts_.assign(items_.size(), nullptr);
                cachedLayoutMaxW_ = txtMaxW;
            }
            auto& cachedLayout = itemLayouts_[static_cast<size_t>(idx)];
            if (!cachedLayout) {
                (void)dwriteFactory_->CreateTextLayout(
                    itemText.c_str(), static_cast<UINT32>(itemText.size()), textFmt_.Get(),
                    txtMaxW, txtMaxH, &cachedLayout);
            }
            if (cachedLayout) {
                rt_->DrawTextLayout(D2D1::Point2F(txtRc.left, txtRc.top), cachedLayout.Get(),
                                    brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
            }
        }
    }

    if (hasScroll && !items_.empty()) {
        const float trackTop = kPadDip + 2.0f;
        const float trackBot = dipH_ - kPadDip - 2.0f;
        const float trackH = std::max(8.0f, trackBot - trackTop);
        const float thumbH = std::max(18.0f, trackH * (static_cast<float>(visibleRows_) / static_cast<float>(items_.size())));
        const int maxScroll = std::max(1, static_cast<int>(items_.size()) - visibleRows_);
        const float thumbY = trackTop + (trackH - thumbH) * (static_cast<float>(scrollOffset_) / static_cast<float>(maxScroll));
        brush_->SetColor(theme::kCardBorder);
        const D2D1_RECT_F thumbRc{dipW_ - 8.0f, thumbY, dipW_ - 4.0f, thumbY + thumbH};
        rt_->FillRoundedRectangle(D2D1::RoundedRect(thumbRc, 2.0f, 2.0f), brush_.Get());
    }

    const HRESULT hr = rt_->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) {
        rt_.Reset();
        brush_.Reset();
        if (hwnd_ && IsWindow(hwnd_)) {
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
    }
}

LRESULT CALLBACK D2dDropdown::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* self = reinterpret_cast<D2dDropdown*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_CREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            self = static_cast<D2dDropdown*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
            if (self) {
                constexpr DWORD kDwmwaCornerPref = 33;
                constexpr DWORD kDwmwaBorderCol = 34;
                constexpr int kRoundSmall = 3;
                if (SUCCEEDED(DwmSetWindowAttribute(hwnd, kDwmwaCornerPref, &kRoundSmall, sizeof(kRoundSmall)))) {
                    SetWindowRgn(hwnd, nullptr, FALSE);
                    const MARGINS margins{1, 1, 1, 1};
                    DwmExtendFrameIntoClientArea(hwnd, &margins);
                    const COLORREF bc = ui::kColCardBorder;
                    DwmSetWindowAttribute(hwnd, kDwmwaBorderCol, &bc, sizeof(bc));
                    self->usesDwmCorners_ = true;
                } else {
                    const int diam = DipToPx(16.0f, self->dpi_);
                    HRGN rgn = CreateRoundRectRgn(0, 0, cs->cx + 1, cs->cy + 1, diam, diam);
                    if (rgn) SetWindowRgn(hwnd, rgn, TRUE);
                }
            }
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            BeginPaint(hwnd, &ps);
            if (self) self->Paint();
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_MOUSEMOVE: {
            if (self) {
                if (!self->trackingLeave_) {
                    TRACKMOUSEEVENT tme{};
                    tme.cbSize = sizeof(tme);
                    tme.dwFlags = TME_LEAVE;
                    tme.hwndTrack = hwnd;
                    if (TrackMouseEvent(&tme)) self->trackingLeave_ = true;
                }
                const float dipY = PxToDip(static_cast<short>(HIWORD(lParam)), self->dpi_);
                const int idx = self->ItemIndexFromDipY(dipY);
                if (idx != self->hoveredIndex_) {
                    self->hoveredIndex_ = idx;
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
            }
            return 0;
        }
        case WM_MOUSELEAVE: {
            if (self) {
                self->trackingLeave_ = false;
                if (self->hoveredIndex_ != -1) {
                    self->hoveredIndex_ = -1;
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
            }
            return 0;
        }
        case WM_MOUSEWHEEL: {
            if (self && static_cast<int>(self->items_.size()) > self->visibleRows_) {
                const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
                self->scrollOffset_ += (delta > 0) ? -2 : 2;
                self->ClampScroll();
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        case WM_LBUTTONDOWN: {
            if (self) {
                const float dipY = PxToDip(static_cast<short>(HIWORD(lParam)), self->dpi_);
                self->pressedIndex_ = self->ItemIndexFromDipY(dipY);
            }
            return 0;
        }
        case WM_LBUTTONUP: {
            if (self) {
                const float dipY = PxToDip(static_cast<short>(HIWORD(lParam)), self->dpi_);
                const int idx = self->ItemIndexFromDipY(dipY);
                const int pressed = self->pressedIndex_;
                auto selectCb = self->onSelect_;
                self->Close();
                if (idx >= 0 && idx == pressed && selectCb) {
                    selectCb(idx);
                }
            }
            return 0;
        }
        case WM_KEYDOWN: {
            if (self) {
                if (wParam == VK_ESCAPE) {
                    self->Close();
                    return 0;
                }
                if (wParam == VK_UP || wParam == VK_DOWN) {
                    if (!self->items_.empty()) {
                        int cur = (self->hoveredIndex_ >= 0) ? self->hoveredIndex_ : std::max(0, self->selectedIndex_);
                        cur += (wParam == VK_DOWN) ? 1 : -1;
                        cur = std::clamp(cur, 0, static_cast<int>(self->items_.size()) - 1);
                        self->hoveredIndex_ = cur;
                        if (cur < self->scrollOffset_) self->scrollOffset_ = cur;
                        if (cur >= self->scrollOffset_ + self->visibleRows_) {
                            self->scrollOffset_ = cur - self->visibleRows_ + 1;
                        }
                        self->ClampScroll();
                        InvalidateRect(hwnd, nullptr, FALSE);
                    }
                    return 0;
                }
                if (wParam == VK_RETURN) {
                    const int idx = (self->hoveredIndex_ >= 0) ? self->hoveredIndex_ : self->selectedIndex_;
                    auto selectCb = self->onSelect_;
                    self->Close();
                    if (idx >= 0 && selectCb) {
                        selectCb(idx);
                    }
                    return 0;
                }
            }
            break;
        }
        case WM_ACTIVATE: {
            if (self && LOWORD(wParam) == WA_INACTIVE) {
                self->Close();
                return 0;
            }
            break;
        }
        case WM_DESTROY: {
            if (self) {
                self->hwnd_ = nullptr;
                auto closeCb = std::move(self->onClose_);
                self->onClose_ = nullptr;
                if (closeCb) closeCb();
            }
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

bool D2dDropdown::Open(HWND ownerHwnd,
                       ID2D1Factory1* d2dFactory,
                       IDWriteFactory* dwriteFactory,
                       UINT dpi,
                       RECT anchorScreenRect,
                       std::vector<std::wstring> items,
                       int selectedIndex,
                       std::function<void(int)> onSelect,
                       std::function<void()> onClose) {
    Close();
    if (!ownerHwnd || !d2dFactory || !dwriteFactory || items.empty()) {
        return false;
    }

    ownerHwnd_ = ownerHwnd;
    d2dFactory_ = d2dFactory;
    dwriteFactory_ = dwriteFactory;
    dpi_ = (dpi > 0) ? dpi : 96u;
    usesDwmCorners_ = false;
    trackingLeave_ = false;
    items_ = std::move(items);
    selectedIndex_ = std::clamp(selectedIndex, -1, static_cast<int>(items_.size()) - 1);
    hoveredIndex_ = selectedIndex_;
    pressedIndex_ = -1;
    onSelect_ = std::move(onSelect);
    onClose_ = std::move(onClose);

    visibleRows_ = std::min<int>(kMaxVisibleRows, static_cast<int>(items_.size()));
    scrollOffset_ = 0;
    if (selectedIndex_ >= visibleRows_) {
        scrollOffset_ = selectedIndex_ - visibleRows_ + 1;
        ClampScroll();
    }

    const float anchorW = PxToDip(anchorScreenRect.right - anchorScreenRect.left, dpi_);
    dipW_ = std::max(204.0f, anchorW);
    dipH_ = kPadDip * 2.0f + static_cast<float>(visibleRows_) * kItemHeightDip;

    const int physW = DipToPx(dipW_, dpi_);
    const int physH = DipToPx(dipH_, dpi_);
    int x = anchorScreenRect.left;
    int y = anchorScreenRect.bottom + DipToPx(4.0f, dpi_);

    HMONITOR hMon = MonitorFromRect(&anchorScreenRect, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (hMon && GetMonitorInfoW(hMon, &mi)) {
        const RECT& work = mi.rcWork;
        if (y + physH > work.bottom && (anchorScreenRect.top - physH - DipToPx(4.0f, dpi_)) >= work.top) {
            y = anchorScreenRect.top - physH - DipToPx(4.0f, dpi_);
        }
        x = std::clamp<int>(x, work.left, std::max<int>(work.left, work.right - physW));
        y = std::clamp<int>(y, work.top, std::max<int>(work.top, work.bottom - physH));
    }

    static bool classRegistered = false;
    constexpr wchar_t kClass[] = L"RecBaiD2dDropdown";
    HINSTANCE hInst = GetModuleHandleW(nullptr);
    if (!classRegistered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = D2dDropdown::WndProc;
        wc.hInstance = hInst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kClass;
        if (RegisterClassExW(&wc) || GetLastError() == ERROR_CLASS_ALREADY_EXISTS) {
            classRegistered = true;
        }
    }

    hwnd_ = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
        kClass, L"",
        WS_POPUP | WS_VISIBLE,
        x, y, physW, physH,
        ownerHwnd_, nullptr, hInst, this);
    if (hwnd_) {
        ui::SyncOwnedPopupCaptureExclusion(hwnd_, ownerHwnd_);
        SetForegroundWindow(hwnd_);
        SetFocus(hwnd_);
        InvalidateRect(hwnd_, nullptr, FALSE);
        return true;
    }
    Close();
    return false;
}

}  // namespace fr
