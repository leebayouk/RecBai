#include "ui/info_dialogs.h"
#include "app/version.h"
#include "ui/d2d_renderer.h"
#include "ui/ui_utils.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace fr {
namespace {

inline bool PtInRc(float x, float y, const D2D1_RECT_F& r) noexcept {
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

}  // namespace

InfoDialog::~InfoDialog() {
    Close();
}

void InfoDialog::Close() {
    if (hwnd_ && IsWindow(hwnd_)) {
        HWND h = hwnd_;
        hwnd_ = nullptr;
        DestroyWindow(h);
    }
    logoBmp_.Reset();
    brush_.Reset();
    rt_.Reset();
    fmtTitle_.Reset();
    fmtSection_.Reset();
    fmtBody_.Reset();
    fmtSmall_.Reset();
    fmtBtnBold_.Reset();
}

void InfoDialog::EnsureResources() {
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
            rt_->CreateSolidColorBrush(theme::kText, &brush_);
        }
    }
    if (rt_ && !logoBmp_ && logoIcon_) {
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
        if (dib && bits) {
            std::memset(bits, 0, kSz * kSz * 4u);
            HGDIOBJ old = SelectObject(memDc, dib);
            DrawIconEx(memDc, 0, 0, logoIcon_, static_cast<int>(kSz), static_cast<int>(kSz), 0, nullptr, DI_NORMAL);
            SelectObject(memDc, old);
            auto* px = static_cast<uint8_t*>(bits);
            for (uint32_t i = 0; i < kSz * kSz; ++i) {
                const uint32_t a = px[i * 4u + 3u];
                if (a < 255u) {
                    px[i * 4u + 0u] = static_cast<uint8_t>((px[i * 4u + 0u] * a) / 255u);
                    px[i * 4u + 1u] = static_cast<uint8_t>((px[i * 4u + 1u] * a) / 255u);
                    px[i * 4u + 2u] = static_cast<uint8_t>((px[i * 4u + 2u] * a) / 255u);
                }
            }
            D2D1_BITMAP_PROPERTIES bp = D2D1::BitmapProperties(
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
            rt_->CreateBitmap(D2D1::SizeU(kSz, kSz), bits, kSz * 4u, bp, &logoBmp_);
        }
        if (dib) DeleteObject(dib);
        if (memDc) DeleteDC(memDc);
    }
    if (!fmtTitle_) {
        auto mk = [&](float sz, DWRITE_FONT_WEIGHT w, Microsoft::WRL::ComPtr<IDWriteTextFormat>& out) {
            dwriteFactory_->CreateTextFormat(L"Segoe UI", nullptr, w, DWRITE_FONT_STYLE_NORMAL,
                                             DWRITE_FONT_STRETCH_NORMAL, sz, L"en-us", &out);
        };
        mk(18.0f, DWRITE_FONT_WEIGHT_BOLD, fmtTitle_);
        mk(10.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, fmtSection_);
        mk(12.5f, DWRITE_FONT_WEIGHT_NORMAL, fmtBody_);
        mk(11.5f, DWRITE_FONT_WEIGHT_NORMAL, fmtSmall_);
        mk(12.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, fmtBtnBold_);
    }
}

void InfoDialog::DrawLabel(const std::wstring& text,
                           const D2D1_RECT_F& rc,
                           IDWriteTextFormat* fmt,
                           const D2D1_COLOR_F& col,
                           DWRITE_TEXT_ALIGNMENT hAlign,
                           DWRITE_PARAGRAPH_ALIGNMENT vAlign,
                           bool wrap) {
    if (!rt_ || !dwriteFactory_ || !brush_ || !fmt || text.empty()) return;
    Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
    if (FAILED(dwriteFactory_->CreateTextLayout(
            text.c_str(), static_cast<UINT32>(text.size()), fmt,
            std::max(1.0f, rc.right - rc.left), std::max(1.0f, rc.bottom - rc.top), &layout)) || !layout) {
        return;
    }
    layout->SetTextAlignment(hAlign);
    layout->SetParagraphAlignment(vAlign);
    layout->SetWordWrapping(wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
    brush_->SetColor(col);
    rt_->DrawTextLayout(D2D1::Point2F(rc.left, rc.top), layout.Get(), brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

void InfoDialog::Paint() {
    EnsureResources();
    if (!rt_ || !brush_) return;

    rt_->BeginDraw();
    rt_->Clear(theme::kBg);

    auto drawCard = [&](const D2D1_RECT_F& r, float rad, const D2D1_COLOR_F& fill, const D2D1_COLOR_F& border) {
        brush_->SetColor(fill);
        rt_->FillRoundedRectangle(D2D1::RoundedRect(r, rad, rad), brush_.Get());
        brush_->SetColor(border);
        const D2D1_RECT_F in{r.left + 0.5f, r.top + 0.5f, r.right - 0.5f, r.bottom - 0.5f};
        rt_->DrawRoundedRectangle(D2D1::RoundedRect(in, rad, rad), brush_.Get(), 1.0f);
    };

    if (!usesDwmCorners_) {
        brush_->SetColor(theme::kCardBorder);
        rt_->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(0.5f, 0.5f, dipW_ - 0.5f, dipH_ - 0.5f), 14.0f, 14.0f), brush_.Get(), 1.0f);
    }

    if (logoBmp_) {
        const D2D1_RECT_F dst{20.0f, 16.0f, 52.0f, 48.0f};
        rt_->DrawBitmap(logoBmp_.Get(), &dst, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    }

    const std::wstring verW = ui::Utf8ToWide(kAppVersion);
    if (isAbout_) {
        DrawLabel(L"RecBai v" + verW, D2D1::RectF(62.0f, 14.0f, dipW_ - 20.0f, 36.0f), fmtTitle_.Get(), theme::kText);
        DrawLabel(L"Zero-Copy Direct2D 1.1 / D3D11 Screen & Game Recorder Studio",
                  D2D1::RectF(62.0f, 36.0f, dipW_ - 20.0f, 52.0f), fmtSmall_.Get(), theme::kTextMuted);

        const D2D1_RECT_F credCard{18.0f, 64.0f, dipW_ - 18.0f, 140.0f};
        drawCard(credCard, 11.0f, theme::kCard, theme::kCardBorder);
        DrawLabel(L"CREATED BY", D2D1::RectF(32.0f, 72.0f, dipW_ - 32.0f, 88.0f), fmtSection_.Get(), theme::kAccentAmberHi);
        DrawLabel(L"leebayouk  -  Creator, Vision & Hardware Testing\nGemini  -  Co-Developer & Systems Architecture",
                  D2D1::RectF(32.0f, 92.0f, dipW_ - 32.0f, 134.0f), fmtBody_.Get(), theme::kText,
                  DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, true);

        const D2D1_RECT_F howCard{18.0f, 150.0f, dipW_ - 18.0f, dipH_ - 56.0f};
        drawCard(howCard, 11.0f, theme::kCard, theme::kCardBorder);
        DrawLabel(L"INSIDE RECBAI v" + verW + L" STUDIO", D2D1::RectF(32.0f, 160.0f, dipW_ - 32.0f, 176.0f), fmtSection_.Get(), theme::kAccentAmberHi);
        DrawLabel(
            L"\u2022 Pure Win32 + Direct2D 1.1 / D3D11: Minimal dark charcoal studio with 1-frame DXGI latency, DirectWrite typography, full keyboard navigation, and Per-Monitor DPI v2.\n"
            L"\u2022 Zero-Copy D3D11 Capture & Cross-GPU Preview: DXGI Desktop Duplication & WGC with multi-monitor Live Confidence Preview.\n"
            L"\u2022 Direct Hardware Encoding: Async NVENC (Direct + Optimus Shared-Handle), AMD AMF, and Intel QSV/MFT for HEVC, H.264, and AV1 up to 165 FPS.\n"
            L"\u2022 Lock-Free Audio & Clean Mic DSP: 10 ms WASAPI loopback, 3-band spectral noise/hum/click removal, +6/+12 dB boost, PTT, and 3-track recording.\n"
            L"\u2022 Clips Library & Direct2D Review/Trim Studio: Thumbnails, search filter, dual-thumb range timeline, audio waveform, and lossless FFmpeg trim.",
            D2D1::RectF(32.0f, 182.0f, dipW_ - 32.0f, dipH_ - 64.0f), fmtSmall_.Get(), theme::kText,
            DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, true);

        DrawLabel(L"Built together by leebayouk & Gemini",
                  D2D1::RectF(20.0f, dipH_ - 44.0f, dipW_ - 220.0f, dipH_ - 14.0f), fmtSmall_.Get(), theme::kTextMuted);

        secondaryBtnRc_ = D2D1::RectF(dipW_ - 208.0f, dipH_ - 44.0f, dipW_ - 112.0f, dipH_ - 14.0f);
        primaryBtnRc_ = D2D1::RectF(dipW_ - 104.0f, dipH_ - 44.0f, dipW_ - 18.0f, dipH_ - 14.0f);
        drawCard(secondaryBtnRc_, 8.0f, (hoveredBtn_ == 2) ? theme::kSurfaceHover : theme::kSurface, theme::kCardBorder);
        DrawLabel(L"What's New", secondaryBtnRc_, fmtSmall_.Get(), theme::kText, DWRITE_TEXT_ALIGNMENT_CENTER);
        drawCard(primaryBtnRc_, 8.0f, (hoveredBtn_ == 1) ? theme::kAccentAmberHi : theme::kAccentAmber, theme::kAccentAmber);
        DrawLabel(L"Close", primaryBtnRc_, fmtBtnBold_.Get(), theme::kDarkText, DWRITE_TEXT_ALIGNMENT_CENTER);
    } else {
        DrawLabel(L"What's New in RecBai v" + verW, D2D1::RectF(62.0f, 14.0f, dipW_ - 20.0f, 36.0f), fmtTitle_.Get(), theme::kText);
        DrawLabel(L"Two-Column Studio Dashboard, Facebook Live RTMPS streaming, VSync UI, and zero-copy GPU capture",
                  D2D1::RectF(62.0f, 36.0f, dipW_ - 20.0f, 52.0f), fmtSmall_.Get(), theme::kTextMuted);

        const D2D1_RECT_F card{18.0f, 64.0f, dipW_ - 18.0f, dipH_ - 56.0f};
        drawCard(card, 11.0f, theme::kCard, theme::kCardBorder);
        DrawLabel(kWhatsNewNotes, D2D1::RectF(32.0f, 76.0f, dipW_ - 32.0f, dipH_ - 64.0f),
                  fmtSmall_.Get(), theme::kText, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, true);

        DrawLabel(L"View anytime via the version pill or Settings",
                  D2D1::RectF(20.0f, dipH_ - 44.0f, dipW_ - 120.0f, dipH_ - 14.0f), fmtSmall_.Get(), theme::kTextMuted);

        secondaryBtnRc_ = {};
        primaryBtnRc_ = D2D1::RectF(dipW_ - 104.0f, dipH_ - 44.0f, dipW_ - 18.0f, dipH_ - 14.0f);
        drawCard(primaryBtnRc_, 8.0f, (hoveredBtn_ == 1) ? theme::kAccentAmberHi : theme::kAccentAmber, theme::kAccentAmber);
        DrawLabel(L"Got It", primaryBtnRc_, fmtBtnBold_.Get(), theme::kDarkText, DWRITE_TEXT_ALIGNMENT_CENTER);
    }

    if (rt_->EndDraw() == D2DERR_RECREATE_TARGET) {
        logoBmp_.Reset();
        brush_.Reset();
        rt_.Reset();
    }
}

LRESULT CALLBACK InfoDialog::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* self = reinterpret_cast<InfoDialog*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_CREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            self = static_cast<InfoDialog*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
            ui::ApplyDarkTitleBarAndMica(hwnd);
            if (self) {
                self->usesDwmCorners_ = ui::ApplyWindowRounding(hwnd, cs->cx, cs->cy, self->dpi_);
            }
            return 0;
        }
        case WM_NCHITTEST: {
            POINT pt{static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam))};
            ScreenToClient(hwnd, &pt);
            if (pt.y >= 0 && pt.y < ui::S(56, self ? self->dpi_ : 96u)) return HTCAPTION;
            return HTCLIENT;
        }
        case WM_KEYDOWN: {
            if (wParam == VK_ESCAPE || wParam == VK_RETURN) {
                DestroyWindow(hwnd);
                return 0;
            }
            break;
        }
        case WM_SETCURSOR: {
            if (self && LOWORD(lParam) == HTCLIENT) {
                SetCursor(LoadCursorW(nullptr, (self->hoveredBtn_ != 0) ? IDC_HAND : IDC_ARROW));
                return TRUE;
            }
            break;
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
                const float dx = ui::PxToDip(static_cast<short>(LOWORD(lParam)), self->dpi_);
                const float dy = ui::PxToDip(static_cast<short>(HIWORD(lParam)), self->dpi_);
                int hov = 0;
                if (PtInRc(dx, dy, self->primaryBtnRc_)) hov = 1;
                else if (self->isAbout_ && PtInRc(dx, dy, self->secondaryBtnRc_)) hov = 2;
                if (hov != self->hoveredBtn_) {
                    self->hoveredBtn_ = hov;
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
            }
            return 0;
        }
        case WM_MOUSELEAVE: {
            if (self) {
                self->trackingLeave_ = false;
                if (self->hoveredBtn_ != 0) {
                    self->hoveredBtn_ = 0;
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
            }
            return 0;
        }
        case WM_LBUTTONDOWN: {
            if (self) {
                const float dx = ui::PxToDip(static_cast<short>(LOWORD(lParam)), self->dpi_);
                const float dy = ui::PxToDip(static_cast<short>(HIWORD(lParam)), self->dpi_);
                self->pressedBtn_ = PtInRc(dx, dy, self->primaryBtnRc_) ? 1
                                  : (self->isAbout_ && PtInRc(dx, dy, self->secondaryBtnRc_)) ? 2 : 0;
            }
            return 0;
        }
        case WM_LBUTTONUP: {
            if (self) {
                const float dx = ui::PxToDip(static_cast<short>(LOWORD(lParam)), self->dpi_);
                const float dy = ui::PxToDip(static_cast<short>(HIWORD(lParam)), self->dpi_);
                const int hit = PtInRc(dx, dy, self->primaryBtnRc_) ? 1
                              : (self->isAbout_ && PtInRc(dx, dy, self->secondaryBtnRc_)) ? 2 : 0;
                const int pre = self->pressedBtn_;
                self->pressedBtn_ = 0;
                if (hit == 1 && pre == 1) {
                    DestroyWindow(hwnd);
                } else if (hit == 2 && pre == 2 && self->onOpenWhatsNew_) {
                    auto cb = self->onOpenWhatsNew_;
                    cb();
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
        case WM_DESTROY: {
            if (self && self->hwnd_ == hwnd) {
                self->hwnd_ = nullptr;
                self->logoBmp_.Reset();
                self->brush_.Reset();
                self->rt_.Reset();
            }
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void InfoDialog::ShowAbout(HWND ownerHwnd,
                           ID2D1Factory1* d2dFactory,
                           IDWriteFactory* dwriteFactory,
                           UINT dpi,
                           HICON logoIconLarge,
                           std::function<void()> onOpenWhatsNew) {
    if (hwnd_ && IsWindow(hwnd_) && isAbout_) {
        SetForegroundWindow(hwnd_);
        return;
    }
    Close();
    isAbout_ = true;
    d2dFactory_ = d2dFactory;
    dwriteFactory_ = dwriteFactory;
    dpi_ = (dpi > 0) ? dpi : 96u;
    logoIcon_ = logoIconLarge;
    onOpenWhatsNew_ = std::move(onOpenWhatsNew);
    dipW_ = 524.0f;
    dipH_ = 496.0f;
    trackingLeave_ = false;
    hoveredBtn_ = 0;
    pressedBtn_ = 0;

    static bool reg = false;
    constexpr wchar_t kClass[] = L"RecBaiD2dInfoDialog";
    HINSTANCE hInst = GetModuleHandleW(nullptr);
    if (!reg) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = InfoDialog::WndProc;
        wc.hInstance = hInst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kClass;
        if (RegisterClassExW(&wc)) reg = true;
    }

    const int pw = ui::DipToPx(dipW_, dpi_);
    const int ph = ui::DipToPx(dipH_, dpi_);
    RECT pr{};
    GetWindowRect(ownerHwnd, &pr);
    int x = pr.left + ((pr.right - pr.left) - pw) / 2;
    int y = pr.top + ((pr.bottom - pr.top) - ph) / 2;
    ui::ClampPopupToWorkArea(x, y, pw, ph, ownerHwnd);

    hwnd_ = CreateWindowExW(WS_EX_TOOLWINDOW, kClass, L"About RecBai",
                            WS_POPUP | WS_VISIBLE, x, y, pw, ph,
                            ownerHwnd, nullptr, hInst, this);
    if (hwnd_) {
        ui::SyncOwnedPopupCaptureExclusion(hwnd_, ownerHwnd);
        SetForegroundWindow(hwnd_);
    }
}

void InfoDialog::ShowWhatsNew(HWND ownerHwnd,
                              ID2D1Factory1* d2dFactory,
                              IDWriteFactory* dwriteFactory,
                              UINT dpi,
                              HICON logoIconLarge) {
    if (hwnd_ && IsWindow(hwnd_) && !isAbout_) {
        SetForegroundWindow(hwnd_);
        return;
    }
    Close();
    isAbout_ = false;
    d2dFactory_ = d2dFactory;
    dwriteFactory_ = dwriteFactory;
    dpi_ = (dpi > 0) ? dpi : 96u;
    logoIcon_ = logoIconLarge;
    onOpenWhatsNew_ = nullptr;
    dipW_ = 532.0f;
    dipH_ = 456.0f;
    trackingLeave_ = false;
    hoveredBtn_ = 0;
    pressedBtn_ = 0;

    static bool reg = false;
    constexpr wchar_t kClass[] = L"RecBaiD2dInfoDialog";
    HINSTANCE hInst = GetModuleHandleW(nullptr);
    if (!reg) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = InfoDialog::WndProc;
        wc.hInstance = hInst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kClass;
        if (RegisterClassExW(&wc)) reg = true;
    }

    const int pw = ui::DipToPx(dipW_, dpi_);
    const int ph = ui::DipToPx(dipH_, dpi_);
    RECT pr{};
    GetWindowRect(ownerHwnd, &pr);
    int x = pr.left + ((pr.right - pr.left) - pw) / 2;
    int y = pr.top + ((pr.bottom - pr.top) - ph) / 2;
    ui::ClampPopupToWorkArea(x, y, pw, ph, ownerHwnd);

    hwnd_ = CreateWindowExW(WS_EX_TOOLWINDOW, kClass, L"What's New in RecBai",
                            WS_POPUP | WS_VISIBLE, x, y, pw, ph,
                            ownerHwnd, nullptr, hInst, this);
    if (hwnd_) {
        ui::SyncOwnedPopupCaptureExclusion(hwnd_, ownerHwnd);
        SetForegroundWindow(hwnd_);
    }
}

}  // namespace fr
