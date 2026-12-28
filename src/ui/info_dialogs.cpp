#include "ui/info_dialogs.h"
#include "app/version.h"
#include "ui/d2d_renderer.h"
#include "ui/ui_utils.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cwctype>
#include <vector>

namespace fr {
namespace {

constexpr wchar_t kInfoDialogClass[] = L"RecBaiD2dInfoDialog";
constexpr UINT_PTR kScrollTimerId = 1;
constexpr float kScrollFadeH = 18.0f;

constexpr const wchar_t* kAboutFeatureText =
    L"\u2022 Two-Column Studio Dashboard: Minimal dark charcoal Direct2D 1.1 / D3D11 UI with 1-frame DXGI VSync latency, inline Mic/Game volume sliders, live peak meters, and Winter Snow theme.\n"
    L"\u2022 Zero-Copy GPU Capture & Live Preview: DXGI Desktop Duplication & WGC with Active Game GPU window cropping, anti-cheat safe injection-free capture, and 15 FPS confidence preview.\n"
    L"\u2022 Direct Hardware Encoding: Async NVIDIA NVENC (Direct + Optimus), AMD AMF, and Intel QSV/MFT for HEVC, H.264, and AV1 up to 165 FPS with crash-safe fragmented MP4 & MKV.\n"
    L"\u2022 Facebook Live & Custom RTMPS Streaming: Strict CBR 2s-GOP H.264 + AAC 128k over encrypted RTMPS with Auto-Reconnect, Dynamic Bitrate (Auto-ABR), 936p mode, Custom BRB image, and zero-copy Live+Rec.\n"
    L"\u2022 Instant Replay, Audio DSP & Trim Studio: Zero-copy RAM Replay Buffer (F9), 10 ms WASAPI loopback, Clean Mic DSP + mic ducking, Clips Library, and lossless FFmpeg Trim Studio.";

inline bool PtInRc(float x, float y, const D2D1_RECT_F& r) noexcept {
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

}  // namespace

InfoDialog::~InfoDialog() {
    Close();
}

bool InfoDialog::EnsureWindowClassRegistered(HINSTANCE hInst) noexcept {
    static bool registered = false;
    if (registered) return true;
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = InfoDialog::WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kInfoDialogClass;
    if (RegisterClassExW(&wc) || GetLastError() == ERROR_CLASS_ALREADY_EXISTS) {
        registered = true;
    }
    return registered;
}

void InfoDialog::ResetDeviceResources() noexcept {
    // Release bodyLayout_ alongside D2D brushes so SetDrawingEffect never references a stale brush.
    bodyLayout_.Reset();
    bodyLayoutWidth_ = 0.0f;
    fadeTopBrush_.Reset();
    fadeBotBrush_.Reset();
    amberBrush_.Reset();
    logoBmp_.Reset();
    brush_.Reset();
    rt_.Reset();
}

void InfoDialog::StartScrollTimer() noexcept {
    if (!scrollTimerActive_ && hwnd_ && IsWindow(hwnd_)) {
        if (SetTimer(hwnd_, kScrollTimerId, 16, nullptr) != 0) {
            scrollTimerActive_ = true;
        }
    }
}

void InfoDialog::StopScrollTimer() noexcept {
    if (scrollTimerActive_ && hwnd_ && IsWindow(hwnd_)) {
        KillTimer(hwnd_, kScrollTimerId);
    }
    scrollTimerActive_ = false;
}

void InfoDialog::Close() {
    StopScrollTimer();
    draggingScrollbar_ = false;
    if (hwnd_ && IsWindow(hwnd_)) {
        HWND h = hwnd_;
        hwnd_ = nullptr;
        DestroyWindow(h);
    }
    ResetDeviceResources();
    fmtTitle_.Reset();
    fmtSection_.Reset();
    fmtBody_.Reset();
    fmtSmall_.Reset();
    fmtBtnBold_.Reset();
    scrollY_ = 0.0f;
    targetScrollY_ = 0.0f;
    maxScrollY_ = 0.0f;
    bodyContentH_ = 0.0f;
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
            rt_->CreateSolidColorBrush(theme::kAccentAmberHi, &amberBrush_);

            const D2D1_COLOR_F cardOpaque = theme::kCard;
            D2D1_COLOR_F cardClear = theme::kCard;
            cardClear.a = 0.0f;
            const D2D1_GRADIENT_STOP topStops[2] = {{0.0f, cardOpaque}, {1.0f, cardClear}};
            const D2D1_GRADIENT_STOP botStops[2] = {{0.0f, cardClear}, {1.0f, cardOpaque}};
            Microsoft::WRL::ComPtr<ID2D1GradientStopCollection> topCol, botCol;
            if (SUCCEEDED(rt_->CreateGradientStopCollection(topStops, 2, &topCol)) && topCol) {
                rt_->CreateLinearGradientBrush(
                    D2D1::LinearGradientBrushProperties(D2D1::Point2F(0.0f, 0.0f), D2D1::Point2F(0.0f, kScrollFadeH)),
                    topCol.Get(), &fadeTopBrush_);
            }
            if (SUCCEEDED(rt_->CreateGradientStopCollection(botStops, 2, &botCol)) && botCol) {
                rt_->CreateLinearGradientBrush(
                    D2D1::LinearGradientBrushProperties(D2D1::Point2F(0.0f, 0.0f), D2D1::Point2F(0.0f, kScrollFadeH)),
                    botCol.Get(), &fadeBotBrush_);
            }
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

void InfoDialog::EnsureBodyLayout(float availWidth) {
    const float clampedW = std::max(40.0f, availWidth);
    if (bodyLayout_ && std::fabs(bodyLayoutWidth_ - clampedW) < 0.5f) {
        return;
    }
    bodyLayout_.Reset();
    bodyLayoutWidth_ = clampedW;
    bodyContentH_ = 0.0f;
    if (!dwriteFactory_ || !fmtSmall_) return;

    const std::wstring text = isAbout_ ? std::wstring(kAboutFeatureText) : std::wstring(kWhatsNewNotes);
    if (text.empty()) return;

    if (FAILED(dwriteFactory_->CreateTextLayout(
            text.c_str(), static_cast<UINT32>(text.size()), fmtSmall_.Get(),
            clampedW, 100000.0f, &bodyLayout_)) || !bodyLayout_) {
        return;
    }
    bodyLayout_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    bodyLayout_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    bodyLayout_->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);

    // Apply styled DirectWrite ranges once when building the cached layout.
    size_t pos = 0;
    while (pos < text.size()) {
        size_t nl = text.find(L'\n', pos);
        if (nl == std::wstring::npos) nl = text.size();
        const size_t lineLen = nl - pos;
        if (lineLen >= 2) {
            if (!isAbout_ && text[pos] == L'v' && std::iswdigit(text[pos + 1])) {
                const DWRITE_TEXT_RANGE rng{static_cast<UINT32>(pos), static_cast<UINT32>(lineLen)};
                bodyLayout_->SetFontWeight(DWRITE_FONT_WEIGHT_BOLD, rng);
                bodyLayout_->SetFontSize(13.0f, rng);
                if (amberBrush_ && text.compare(pos, lineLen, L"") != 0 &&
                    text.substr(pos, lineLen).find(L"(Latest)") != std::wstring::npos) {
                    bodyLayout_->SetDrawingEffect(amberBrush_.Get(), rng);
                }
            } else if (text[pos] == L'\u2022') {
                const size_t colon = text.find(L':', pos);
                if (colon != std::wstring::npos && colon < nl) {
                    const DWRITE_TEXT_RANGE rng{static_cast<UINT32>(pos), static_cast<UINT32>(colon - pos + 1)};
                    bodyLayout_->SetFontWeight(DWRITE_FONT_WEIGHT_SEMI_BOLD, rng);
                }
            }
        }
        pos = (nl < text.size()) ? (nl + 1) : text.size();
    }

    DWRITE_TEXT_METRICS metrics{};
    if (SUCCEEDED(bodyLayout_->GetMetrics(&metrics))) {
        bodyContentH_ = std::ceil(metrics.height) + 10.0f;
    }
    UpdateScrollGeometry();
}

void InfoDialog::UpdateScrollGeometry() noexcept {
    const float viewH = std::max(1.0f, scrollViewRc_.bottom - scrollViewRc_.top);
    maxScrollY_ = std::max(0.0f, bodyContentH_ - viewH);
    scrollY_ = std::clamp(scrollY_, 0.0f, maxScrollY_);
    targetScrollY_ = std::clamp(targetScrollY_, 0.0f, maxScrollY_);

    if (maxScrollY_ > 0.5f) {
        const float trackL = dipW_ - 29.0f;
        const float trackR = dipW_ - 23.0f;
        scrollTrackRc_ = D2D1::RectF(trackL, scrollViewRc_.top + 2.0f, trackR, scrollViewRc_.bottom - 2.0f);
        const float trackH = std::max(1.0f, scrollTrackRc_.bottom - scrollTrackRc_.top);
        const float thumbH = std::clamp(trackH * (viewH / std::max(1.0f, bodyContentH_)), 28.0f, trackH);
        const float travel = std::max(0.0f, trackH - thumbH);
        const float ratio = (maxScrollY_ > 0.0f) ? (scrollY_ / maxScrollY_) : 0.0f;
        const float thumbT = scrollTrackRc_.top + travel * ratio;
        scrollThumbRc_ = D2D1::RectF(trackL, thumbT, trackR, thumbT + thumbH);
    } else {
        scrollTrackRc_ = {};
        scrollThumbRc_ = {};
    }
}

void InfoDialog::ScrollTo(float yDip, bool smooth) noexcept {
    if (maxScrollY_ <= 0.5f) return;
    const float clamped = std::clamp(yDip, 0.0f, maxScrollY_);
    targetScrollY_ = clamped;
    if (!smooth) {
        StopScrollTimer();
        if (std::fabs(scrollY_ - clamped) > 0.05f) {
            scrollY_ = clamped;
            UpdateScrollGeometry();
            if (hwnd_ && IsWindow(hwnd_)) InvalidateRect(hwnd_, nullptr, FALSE);
        }
    } else {
        StartScrollTimer();
        if (hwnd_ && IsWindow(hwnd_)) InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void InfoDialog::ScrollBy(float deltaDip, bool smooth) noexcept {
    ScrollTo(targetScrollY_ + deltaDip, smooth);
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

    auto drawScrollableBody = [&]() {
        const float textW = std::max(40.0f, (scrollViewRc_.right - scrollViewRc_.left) - 10.0f);
        EnsureBodyLayout(textW);
        UpdateScrollGeometry();

        if (bodyLayout_) {
            rt_->PushAxisAlignedClip(scrollViewRc_, D2D1_ANTIALIAS_MODE_ALIASED);
            brush_->SetColor(theme::kText);
            rt_->DrawTextLayout(
                D2D1::Point2F(scrollViewRc_.left, scrollViewRc_.top - scrollY_),
                bodyLayout_.Get(), brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);

            // Subtle top/bottom edge fades when more content lies off-screen.
            if (scrollY_ > 1.0f && fadeTopBrush_) {
                const D2D1_RECT_F topFade{scrollViewRc_.left, scrollViewRc_.top,
                                          scrollViewRc_.right, std::min(scrollViewRc_.bottom, scrollViewRc_.top + kScrollFadeH)};
                fadeTopBrush_->SetStartPoint(D2D1::Point2F(0.0f, topFade.top));
                fadeTopBrush_->SetEndPoint(D2D1::Point2F(0.0f, topFade.bottom));
                rt_->FillRectangle(topFade, fadeTopBrush_.Get());
            }
            if (scrollY_ < maxScrollY_ - 1.0f && fadeBotBrush_) {
                const D2D1_RECT_F botFade{scrollViewRc_.left, std::max(scrollViewRc_.top, scrollViewRc_.bottom - kScrollFadeH),
                                          scrollViewRc_.right, scrollViewRc_.bottom};
                fadeBotBrush_->SetStartPoint(D2D1::Point2F(0.0f, botFade.top));
                fadeBotBrush_->SetEndPoint(D2D1::Point2F(0.0f, botFade.bottom));
                rt_->FillRectangle(botFade, fadeBotBrush_.Get());
            }
            rt_->PopAxisAlignedClip();
        }

        if (maxScrollY_ > 0.5f) {
            brush_->SetColor(theme::Rgba(255, 255, 255, 0.06f));
            rt_->FillRoundedRectangle(D2D1::RoundedRect(scrollTrackRc_, 3.0f, 3.0f), brush_.Get());
            const D2D1_COLOR_F thumbCol = draggingScrollbar_
                                              ? theme::kAccentAmberHi
                                              : ((hoveredBtn_ == 3) ? theme::Rgba(203, 213, 225, 0.72f)
                                                                    : theme::Rgba(148, 163, 184, 0.45f));
            brush_->SetColor(thumbCol);
            rt_->FillRoundedRectangle(D2D1::RoundedRect(scrollThumbRc_, 3.0f, 3.0f), brush_.Get());
        }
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
        DrawLabel(L"Zero-Copy Direct2D 1.1 / D3D11 Screen, Game & Live Studio",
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
        scrollViewRc_ = D2D1::RectF(32.0f, 180.0f, dipW_ - 32.0f, dipH_ - 64.0f);
        drawScrollableBody();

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
        DrawLabel(L"Two-Column Studio Dashboard, Facebook Live RTMPS streaming, Instant Replay & zero-copy GPU capture",
                  D2D1::RectF(62.0f, 36.0f, dipW_ - 20.0f, 52.0f), fmtSmall_.Get(), theme::kTextMuted);

        const D2D1_RECT_F card{18.0f, 64.0f, dipW_ - 18.0f, dipH_ - 56.0f};
        drawCard(card, 11.0f, theme::kCard, theme::kCardBorder);
        scrollViewRc_ = D2D1::RectF(32.0f, 74.0f, dipW_ - 32.0f, dipH_ - 64.0f);
        drawScrollableBody();

        DrawLabel((maxScrollY_ > 0.5f) ? L"Scroll with mouse wheel, arrow keys, or drag bar"
                                       : L"View anytime via the version pill or Settings",
                  D2D1::RectF(20.0f, dipH_ - 44.0f, dipW_ - 120.0f, dipH_ - 14.0f), fmtSmall_.Get(), theme::kTextMuted);

        secondaryBtnRc_ = {};
        primaryBtnRc_ = D2D1::RectF(dipW_ - 104.0f, dipH_ - 44.0f, dipW_ - 18.0f, dipH_ - 14.0f);
        drawCard(primaryBtnRc_, 8.0f, (hoveredBtn_ == 1) ? theme::kAccentAmberHi : theme::kAccentAmber, theme::kAccentAmber);
        DrawLabel(L"Got It", primaryBtnRc_, fmtBtnBold_.Get(), theme::kDarkText, DWRITE_TEXT_ALIGNMENT_CENTER);
    }

    if (rt_->EndDraw() == D2DERR_RECREATE_TARGET) {
        ResetDeviceResources();
        if (hwnd_ && IsWindow(hwnd_)) {
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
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
        case WM_MOUSEWHEEL: {
            if (self && self->maxScrollY_ > 0.5f) {
                const float notches = static_cast<float>(GET_WHEEL_DELTA_WPARAM(wParam)) / static_cast<float>(WHEEL_DELTA);
                self->ScrollBy(-notches * 56.0f, true);
                return 0;
            }
            break;
        }
        case WM_TIMER: {
            if (self && wParam == kScrollTimerId) {
                const float diff = self->targetScrollY_ - self->scrollY_;
                if (std::fabs(diff) <= 0.35f) {
                    self->scrollY_ = self->targetScrollY_;
                    self->StopScrollTimer();
                } else {
                    self->scrollY_ += diff * 0.32f;
                }
                self->UpdateScrollGeometry();
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            break;
        }
        case WM_KEYDOWN: {
            if (wParam == VK_ESCAPE || wParam == VK_RETURN) {
                DestroyWindow(hwnd);
                return 0;
            }
            if (self && self->maxScrollY_ > 0.5f) {
                const float viewH = std::max(40.0f, self->scrollViewRc_.bottom - self->scrollViewRc_.top);
                if (wParam == VK_DOWN) { self->ScrollBy(44.0f, true); return 0; }
                if (wParam == VK_UP) { self->ScrollBy(-44.0f, true); return 0; }
                if (wParam == VK_NEXT) { self->ScrollBy(viewH * 0.85f, true); return 0; }
                if (wParam == VK_PRIOR) { self->ScrollBy(-viewH * 0.85f, true); return 0; }
                if (wParam == VK_HOME) { self->ScrollTo(0.0f, true); return 0; }
                if (wParam == VK_END) { self->ScrollTo(self->maxScrollY_, true); return 0; }
            }
            break;
        }
        case WM_SETCURSOR: {
            if (self && LOWORD(lParam) == HTCLIENT) {
                SetCursor(LoadCursorW(nullptr, (self->hoveredBtn_ != 0 || self->draggingScrollbar_) ? IDC_HAND : IDC_ARROW));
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

                if (self->draggingScrollbar_ && self->maxScrollY_ > 0.5f) {
                    const float thumbH = self->scrollThumbRc_.bottom - self->scrollThumbRc_.top;
                    const float travel = std::max(1.0f, (self->scrollTrackRc_.bottom - self->scrollTrackRc_.top) - thumbH);
                    const float newThumbT = std::clamp(dy - self->dragGrabOffsetY_,
                                                       self->scrollTrackRc_.top,
                                                       self->scrollTrackRc_.bottom - thumbH);
                    const float ratio = (newThumbT - self->scrollTrackRc_.top) / travel;
                    self->ScrollTo(ratio * self->maxScrollY_, false);
                    return 0;
                }

                int hov = 0;
                if (PtInRc(dx, dy, self->primaryBtnRc_)) hov = 1;
                else if (self->isAbout_ && PtInRc(dx, dy, self->secondaryBtnRc_)) hov = 2;
                else if (self->maxScrollY_ > 0.5f) {
                    const D2D1_RECT_F hitThumb{self->scrollThumbRc_.left - 4.0f, self->scrollThumbRc_.top,
                                               self->scrollThumbRc_.right + 4.0f, self->scrollThumbRc_.bottom};
                    if (PtInRc(dx, dy, hitThumb)) hov = 3;
                }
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
                if (!self->draggingScrollbar_ && self->hoveredBtn_ != 0) {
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
                if (self->maxScrollY_ > 0.5f) {
                    const D2D1_RECT_F hitTrack{self->scrollTrackRc_.left - 5.0f, self->scrollTrackRc_.top,
                                               self->scrollTrackRc_.right + 5.0f, self->scrollTrackRc_.bottom};
                    if (PtInRc(dx, dy, hitTrack)) {
                        const float thumbH = self->scrollThumbRc_.bottom - self->scrollThumbRc_.top;
                        if (dy >= self->scrollThumbRc_.top && dy <= self->scrollThumbRc_.bottom) {
                            self->draggingScrollbar_ = true;
                            self->dragGrabOffsetY_ = dy - self->scrollThumbRc_.top;
                            SetCapture(hwnd);
                            InvalidateRect(hwnd, nullptr, FALSE);
                        } else {
                            const float travel = std::max(1.0f, (self->scrollTrackRc_.bottom - self->scrollTrackRc_.top) - thumbH);
                            const float targetT = std::clamp(dy - thumbH * 0.5f,
                                                             self->scrollTrackRc_.top,
                                                             self->scrollTrackRc_.bottom - thumbH);
                            self->ScrollTo(((targetT - self->scrollTrackRc_.top) / travel) * self->maxScrollY_, true);
                        }
                        return 0;
                    }
                }
                self->pressedBtn_ = PtInRc(dx, dy, self->primaryBtnRc_) ? 1
                                  : (self->isAbout_ && PtInRc(dx, dy, self->secondaryBtnRc_)) ? 2 : 0;
            }
            return 0;
        }
        case WM_LBUTTONUP: {
            if (self) {
                if (self->draggingScrollbar_) {
                    self->draggingScrollbar_ = false;
                    ReleaseCapture();
                    InvalidateRect(hwnd, nullptr, FALSE);
                    return 0;
                }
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
        case WM_CAPTURECHANGED: {
            if (self && self->draggingScrollbar_) {
                self->draggingScrollbar_ = false;
                InvalidateRect(hwnd, nullptr, FALSE);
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
                self->StopScrollTimer();
                self->draggingScrollbar_ = false;
                self->hwnd_ = nullptr;
                self->ResetDeviceResources();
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
    scrollY_ = 0.0f;
    targetScrollY_ = 0.0f;
    maxScrollY_ = 0.0f;

    HINSTANCE hInst = GetModuleHandleW(nullptr);
    EnsureWindowClassRegistered(hInst);

    const int pw = ui::DipToPx(dipW_, dpi_);
    const int ph = ui::DipToPx(dipH_, dpi_);
    RECT pr{};
    GetWindowRect(ownerHwnd, &pr);
    int x = pr.left + ((pr.right - pr.left) - pw) / 2;
    int y = pr.top + ((pr.bottom - pr.top) - ph) / 2;
    ui::ClampPopupToWorkArea(x, y, pw, ph, ownerHwnd);

    hwnd_ = CreateWindowExW(WS_EX_TOOLWINDOW, kInfoDialogClass, L"About RecBai",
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
    dipW_ = 540.0f;
    dipH_ = 472.0f;
    trackingLeave_ = false;
    hoveredBtn_ = 0;
    pressedBtn_ = 0;
    scrollY_ = 0.0f;
    targetScrollY_ = 0.0f;
    maxScrollY_ = 0.0f;

    HINSTANCE hInst = GetModuleHandleW(nullptr);
    EnsureWindowClassRegistered(hInst);

    const int pw = ui::DipToPx(dipW_, dpi_);
    const int ph = ui::DipToPx(dipH_, dpi_);
    RECT pr{};
    GetWindowRect(ownerHwnd, &pr);
    int x = pr.left + ((pr.right - pr.left) - pw) / 2;
    int y = pr.top + ((pr.bottom - pr.top) - ph) / 2;
    ui::ClampPopupToWorkArea(x, y, pw, ph, ownerHwnd);

    hwnd_ = CreateWindowExW(WS_EX_TOOLWINDOW, kInfoDialogClass, L"What's New in RecBai",
                            WS_POPUP | WS_VISIBLE, x, y, pw, ph,
                            ownerHwnd, nullptr, hInst, this);
    if (hwnd_) {
        ui::SyncOwnedPopupCaptureExclusion(hwnd_, ownerHwnd);
        SetForegroundWindow(hwnd_);
    }
}

}  // namespace fr
