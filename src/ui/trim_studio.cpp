#include "ui/trim_studio.h"
#include "ui/d2d_renderer.h"
#include "ui/ui_utils.h"
#include "util/clock.h"
#include "util/logger.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace fr {
namespace {

constexpr UINT kWmFrameReady = WM_APP + 60;

inline bool PtInRc(float x, float y, const D2D1_RECT_F& r) noexcept {
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

std::wstring ReadClipboardText(HWND hwnd) {
    std::wstring out;
    if (!OpenClipboard(hwnd)) return out;
    if (HANDLE hData = GetClipboardData(CF_UNICODETEXT)) {
        if (const auto* ptr = static_cast<const wchar_t*>(GlobalLock(hData))) {
            out = ptr;
            GlobalUnlock(hData);
        }
    }
    CloseClipboard();
    return out;
}

}  // namespace

TrimStudio::~TrimStudio() {
    Shutdown();
}

void TrimStudio::Shutdown() {
    shuttingDown_.store(true, std::memory_order_release);
    Close();
    JoinTrimThread();
}

void TrimStudio::JoinTrimThread() {
    if (trimThread_.joinable()) {
        trimThread_.join();
    }
}

void TrimStudio::StopPlayback() {
    playing_ = false;
    playGen_.fetch_add(1, std::memory_order_acq_rel);
    playActive_.store(false, std::memory_order_release);
    audioPlayer_.Stop();
    previewCv_.notify_all();
}

void TrimStudio::ToggleMute() {
    const bool next = !audioMuted_.load(std::memory_order_relaxed);
    audioMuted_.store(next, std::memory_order_relaxed);
    audioPlayer_.SetMuted(next);
    if (hwnd_ && IsWindow(hwnd_)) InvalidateRect(hwnd_, nullptr, FALSE);
}

void TrimStudio::TogglePlayback() {
    if (!hwnd_ || durationSec_ <= 0.1) return;
    if (playing_) {
        StopPlayback();
    } else {
        double curPh = playheadSec_.load(std::memory_order_relaxed);
        if (curPh < startSec_ || curPh >= endSec_ - 0.08) {
            curPh = startSec_;
            playheadSec_.store(curPh, std::memory_order_relaxed);
        }
        playing_ = true;
        playGen_.fetch_add(1, std::memory_order_acq_rel);
        {
            std::lock_guard<std::mutex> lock(previewMutex_);
            playRangeStart_ = startSec_;
            playRangeEnd_ = endSec_;
            playAnchorSec_ = curPh;
            playAnchorUs_ = NowMicroseconds();
            playNeedsSeek_ = true;
            previewHasReq_ = false;
        }
        playActive_.store(true, std::memory_order_release);
        audioPlayer_.Start(ui::WideToUtf8(sourcePath_), curPh, endSec_, audioMuted_.load(std::memory_order_relaxed));
        previewCv_.notify_one();
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void TrimStudio::StopPreviewWorker() {
    {
        std::lock_guard<std::mutex> lock(previewMutex_);
        previewStop_.store(true, std::memory_order_release);
        previewHasReq_ = false;
    }
    previewCv_.notify_all();
    if (previewThread_.joinable()) {
        previewThread_.join();
    }
    previewer_.Close();
    {
        std::lock_guard<std::mutex> lock(previewMutex_);
        previewStop_.store(false, std::memory_order_release);
        previewFailed_ = false;
        previewDirty_ = false;
        previewBgra_.clear();
        previewW_ = 0;
        previewH_ = 0;
        waveformPeaks_.clear();
    }
}

void TrimStudio::RequestPreviewFrame(double sec) {
    {
        std::lock_guard<std::mutex> lock(previewMutex_);
        previewReqSec_ = std::clamp(sec, 0.0, std::max(0.0, durationSec_));
        previewHasReq_ = true;
    }
    previewCv_.notify_one();
}

void TrimStudio::StartPreviewWorker(const std::wstring& srcPathW, HWND targetHwnd) {
    StopPreviewWorker();
    const std::string srcUtf8 = ui::WideToUtf8(srcPathW);
    previewThread_ = std::thread([this, srcUtf8, targetHwnd]() {
        // 1. Decode initial frame quickly before extracting audio waveform so preview appears instantly
        if (!previewer_.Open(srcUtf8)) {
            {
                std::lock_guard<std::mutex> lock(previewMutex_);
                previewFailed_ = true;
            }
            if (targetHwnd && IsWindow(targetHwnd) && !shuttingDown_.load(std::memory_order_acquire)) {
                PostMessageW(targetHwnd, kWmFrameReady, 0, 0);
            }
            return;
        }

        std::vector<uint8_t> localBgra;
        bool waveformLoaded = false;

        while (true) {
            bool doPlay = false;
            bool doPlaySeek = false;
            double reqSec = 0.0;
            double rangeStart = 0.0;
            double rangeEnd = 0.0;
            double anchorSec = 0.0;
            int64_t anchorUs = 0;
            int maxW = 528;
            int maxH = 280;
            {
                std::unique_lock<std::mutex> lock(previewMutex_);
                previewCv_.wait(lock, [&]() {
                    return previewStop_.load(std::memory_order_acquire) ||
                           previewHasReq_ ||
                           playActive_.load(std::memory_order_acquire);
                });
                if (previewStop_.load(std::memory_order_acquire)) break;
                maxW = previewMaxW_;
                maxH = previewMaxH_;
                if (playActive_.load(std::memory_order_acquire)) {
                    doPlay = true;
                    doPlaySeek = playNeedsSeek_;
                    playNeedsSeek_ = false;
                    rangeStart = playRangeStart_;
                    rangeEnd = playRangeEnd_;
                    anchorSec = playAnchorSec_;
                    anchorUs = playAnchorUs_;
                } else {
                    reqSec = previewReqSec_;
                    previewHasReq_ = false;
                }
            }

            if (doPlay) {
                const uint64_t gen = playGen_.load(std::memory_order_acquire);
                const double elapsed = static_cast<double>(std::max<int64_t>(0, NowMicroseconds() - anchorUs)) / 1'000'000.0;
                const double audioSec = audioPlayer_.GetPlaybackSec();
                double targetSec = (audioSec >= rangeStart - 0.05) ? audioSec : (anchorSec + elapsed);
                if (targetSec >= rangeEnd - 0.02) {
                    targetSec = rangeStart;
                    doPlaySeek = true;
                    anchorSec = rangeStart;
                    anchorUs = NowMicroseconds();
                    {
                        std::lock_guard<std::mutex> lock(previewMutex_);
                        playAnchorSec_ = anchorSec;
                        playAnchorUs_ = anchorUs;
                    }
                    if (playActive_.load(std::memory_order_acquire) && playGen_.load(std::memory_order_acquire) == gen) {
                        audioPlayer_.Start(srcUtf8, rangeStart, rangeEnd, audioMuted_.load(std::memory_order_relaxed));
                    }
                }

                int fw = 0, fh = 0;
                double decodedSec = targetSec;
                const bool ok = doPlaySeek
                                    ? previewer_.SeekAndDecode(targetSec, maxW, maxH, localBgra, fw, fh, decodedSec)
                                    : previewer_.DecodeNextFrame(targetSec, maxW, maxH, localBgra, fw, fh, decodedSec);
                if (ok) {
                    {
                        std::lock_guard<std::mutex> lock(previewMutex_);
                        if (previewStop_.load(std::memory_order_acquire)) break;
                        previewFailed_ = false;
                        previewBgra_.swap(localBgra);
                        previewW_ = fw;
                        previewH_ = fh;
                        previewDirty_ = true;
                    }
                    if (playActive_.load(std::memory_order_acquire) && playGen_.load(std::memory_order_acquire) == gen) {
                        playheadSec_.store(std::clamp(decodedSec, 0.0, durationSec_), std::memory_order_relaxed);
                    }
                    if (targetHwnd && IsWindow(targetHwnd) && !shuttingDown_.load(std::memory_order_acquire)) {
                        PostMessageW(targetHwnd, kWmFrameReady, 0, 0);
                    }
                    if (!waveformLoaded && !previewStop_.load(std::memory_order_acquire)) {
                        waveformLoaded = true;
                        std::vector<float> peaks;
                        if (ExtractAudioWaveformPeaks(srcUtf8, 96, peaks, &previewStop_)) {
                            std::lock_guard<std::mutex> lock(previewMutex_);
                            if (!previewStop_.load(std::memory_order_acquire)) waveformPeaks_.swap(peaks);
                        }
                    }
                    const double nowElapsed = static_cast<double>(std::max<int64_t>(0, NowMicroseconds() - anchorUs)) / 1'000'000.0;
                    const double curAudioSec = audioPlayer_.GetPlaybackSec();
                    const double clockNowSec = (curAudioSec >= rangeStart - 0.05) ? curAudioSec : (anchorSec + nowElapsed);
                    const double aheadMs = (decodedSec - clockNowSec) * 1000.0;
                    const DWORD sleepMs = static_cast<DWORD>(std::clamp(aheadMs, 8.0, 33.0));
                    Sleep(sleepMs);
                } else {
                    {
                        std::lock_guard<std::mutex> lock(previewMutex_);
                        playAnchorSec_ = rangeStart;
                        playAnchorUs_ = NowMicroseconds();
                        playNeedsSeek_ = true;
                    }
                    if (playActive_.load(std::memory_order_acquire) && playGen_.load(std::memory_order_acquire) == gen) {
                        audioPlayer_.Start(srcUtf8, rangeStart, rangeEnd, audioMuted_.load(std::memory_order_relaxed));
                    }
                    Sleep(16);
                }
                continue;
            }

            int fw = 0, fh = 0;
            if (previewer_.DecodeFrameAt(reqSec, maxW, maxH, localBgra, fw, fh)) {
                {
                    std::lock_guard<std::mutex> lock(previewMutex_);
                    if (previewStop_.load(std::memory_order_acquire)) break;
                    previewFailed_ = false;
                    previewBgra_.swap(localBgra);
                    previewW_ = fw;
                    previewH_ = fh;
                    previewDirty_ = true;
                }
                if (targetHwnd && IsWindow(targetHwnd) && !shuttingDown_.load(std::memory_order_acquire)) {
                    PostMessageW(targetHwnd, kWmFrameReady, 0, 0);
                }
            } else {
                bool needNotify = false;
                {
                    std::lock_guard<std::mutex> lock(previewMutex_);
                    if (previewBgra_.empty() && !previewFailed_) {
                        previewFailed_ = true;
                        needNotify = true;
                    }
                }
                if (needNotify && targetHwnd && IsWindow(targetHwnd) && !shuttingDown_.load(std::memory_order_acquire)) {
                    PostMessageW(targetHwnd, kWmFrameReady, 0, 0);
                }
            }

            if (!waveformLoaded) {
                waveformLoaded = true;
                std::vector<float> peaks;
                if (ExtractAudioWaveformPeaks(srcUtf8, 96, peaks, &previewStop_)) {
                    std::lock_guard<std::mutex> lock(previewMutex_);
                    if (!previewStop_.load(std::memory_order_acquire)) {
                        waveformPeaks_.swap(peaks);
                    }
                    if (targetHwnd && IsWindow(targetHwnd) && !shuttingDown_.load(std::memory_order_acquire)) {
                        PostMessageW(targetHwnd, kWmFrameReady, 0, 0);
                    }
                }
            }
        }
        previewer_.Close();
    });
}

void TrimStudio::Close() {
    StopPlayback();
    StopPreviewWorker();
    if (hwnd_ && IsWindow(hwnd_)) {
        HWND h = hwnd_;
        hwnd_ = nullptr;
        DestroyWindow(h);
    }
    previewBmp_.Reset();
    previewBmpW_ = 0;
    previewBmpH_ = 0;
    brush_.Reset();
    rt_.Reset();
    fmtTitle_.Reset();
    fmtBody_.Reset();
    fmtSmall_.Reset();
    fmtBold_.Reset();
    fmtCaption_.Reset();
    ellipsisSign_.Reset();
}

void TrimStudio::ComputeLayout() {
    closeBtnRc_ = D2D1::RectF(dipW_ - 40.0f, 12.0f, dipW_ - 14.0f, 36.0f);
    previewCardRc_ = D2D1::RectF(18.0f, 54.0f, dipW_ - 18.0f, 324.0f);

    timelineCardRc_ = D2D1::RectF(18.0f, 332.0f, dipW_ - 18.0f, 402.0f);
    playBtnRc_ = D2D1::RectF(28.0f, 344.0f, 60.0f, 390.0f);
    muteBtnRc_ = D2D1::RectF(66.0f, 344.0f, 96.0f, 390.0f);
    timelineTrackRc_ = D2D1::RectF(108.0f, 344.0f, dipW_ - 30.0f, 390.0f);

    fieldsCardRc_ = D2D1::RectF(18.0f, 410.0f, dipW_ - 18.0f, 504.0f);
    nameFieldRc_ = D2D1::RectF(78.0f, 422.0f, dipW_ - 76.0f, 448.0f);
    startFieldRc_ = D2D1::RectF(78.0f, 456.0f, 170.0f, 482.0f);
    endFieldRc_ = D2D1::RectF(230.0f, 456.0f, 322.0f, 482.0f);
    infoRc_ = D2D1::RectF(332.0f, 456.0f, dipW_ - 28.0f, 482.0f);

    delBtnRc_ = D2D1::RectF(18.0f, dipH_ - 42.0f, 96.0f, dipH_ - 12.0f);
    saveCopyBtnRc_ = D2D1::RectF(dipW_ - 294.0f, dipH_ - 42.0f, dipW_ - 204.0f, dipH_ - 12.0f);
    saveBtnRc_ = D2D1::RectF(dipW_ - 196.0f, dipH_ - 42.0f, dipW_ - 102.0f, dipH_ - 12.0f);
    cancelBtnRc_ = D2D1::RectF(dipW_ - 94.0f, dipH_ - 42.0f, dipW_ - 18.0f, dipH_ - 12.0f);
}

double TrimStudio::DipXToSec(float dipX) const noexcept {
    const float w = std::max(1.0f, timelineTrackRc_.right - timelineTrackRc_.left);
    const double t = std::clamp(static_cast<double>((dipX - timelineTrackRc_.left) / w), 0.0, 1.0);
    return t * durationSec_;
}

float TrimStudio::SecToDipX(double sec) const noexcept {
    if (durationSec_ <= 0.0) return timelineTrackRc_.left;
    const float t = static_cast<float>(std::clamp(sec / durationSec_, 0.0, 1.0));
    return timelineTrackRc_.left + (timelineTrackRc_.right - timelineTrackRc_.left) * t;
}

void TrimStudio::SyncTimestampStrings() {
    startText_ = ui::FormatSecondsTenth(startSec_);
    endText_ = ui::FormatSecondsTenth(endSec_);
    const double sel = std::max(0.0, endSec_ - startSec_);
    infoText_ = L"Selection: " + ui::FormatSecondsTenth(sel);
}

void TrimStudio::CommitActiveField() {
    if (activeField_ == 2) {
        double parsed = 0.0;
        if (ui::ParseTimestampSec(startText_, parsed)) {
            startSec_ = std::clamp(parsed, 0.0, std::max(0.0, endSec_ - 0.1));
            playheadSec_.store(startSec_, std::memory_order_relaxed);
            RequestPreviewFrame(startSec_);
        }
        SyncTimestampStrings();
    } else if (activeField_ == 3) {
        double parsed = 0.0;
        if (ui::ParseTimestampSec(endText_, parsed)) {
            endSec_ = std::clamp(parsed, std::min(durationSec_, startSec_ + 0.1), durationSec_);
            playheadSec_.store(endSec_, std::memory_order_relaxed);
            RequestPreviewFrame(endSec_);
        }
        SyncTimestampStrings();
    }
}

void TrimStudio::EnsureResources() {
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
    if (!fmtTitle_) {
        auto mk = [&](float sz, DWRITE_FONT_WEIGHT w, Microsoft::WRL::ComPtr<IDWriteTextFormat>& out) {
            dwriteFactory_->CreateTextFormat(L"Segoe UI", nullptr, w, DWRITE_FONT_STYLE_NORMAL,
                                             DWRITE_FONT_STRETCH_NORMAL, sz, L"en-us", &out);
        };
        mk(17.5f, DWRITE_FONT_WEIGHT_BOLD, fmtTitle_);
        mk(12.5f, DWRITE_FONT_WEIGHT_NORMAL, fmtBody_);
        mk(11.5f, DWRITE_FONT_WEIGHT_NORMAL, fmtSmall_);
        mk(12.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, fmtBold_);
        mk(10.5f, DWRITE_FONT_WEIGHT_NORMAL, fmtCaption_);
        if (fmtSmall_) {
            dwriteFactory_->CreateEllipsisTrimmingSign(fmtSmall_.Get(), &ellipsisSign_);
        }
    }
}

void TrimStudio::DrawLabel(const std::wstring& text,
                           const D2D1_RECT_F& rc,
                           IDWriteTextFormat* fmt,
                           const D2D1_COLOR_F& col,
                           DWRITE_TEXT_ALIGNMENT hAlign,
                           DWRITE_PARAGRAPH_ALIGNMENT vAlign) {
    if (!rt_ || !dwriteFactory_ || !brush_ || !fmt || text.empty()) return;
    Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
    if (FAILED(dwriteFactory_->CreateTextLayout(
            text.c_str(), static_cast<UINT32>(text.size()), fmt,
            std::max(1.0f, rc.right - rc.left), std::max(1.0f, rc.bottom - rc.top), &layout)) || !layout) {
        return;
    }
    layout->SetTextAlignment(hAlign);
    layout->SetParagraphAlignment(vAlign);
    layout->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    DWRITE_TRIMMING trim{};
    trim.granularity = DWRITE_TRIMMING_GRANULARITY_CHARACTER;
    layout->SetTrimming(&trim, ellipsisSign_.Get());
    brush_->SetColor(col);
    rt_->DrawTextLayout(D2D1::Point2F(rc.left, rc.top), layout.Get(), brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

void TrimStudio::Paint() {
    EnsureResources();
    if (!rt_ || !brush_) return;

    // Upload newest decoded frame into Direct2D bitmap if dirty
    {
        std::lock_guard<std::mutex> lock(previewMutex_);
        if (previewDirty_ && !previewBgra_.empty() && previewW_ > 0 && previewH_ > 0) {
            const uint32_t uw = static_cast<uint32_t>(previewW_);
            const uint32_t uh = static_cast<uint32_t>(previewH_);
            if (!previewBmp_ || previewBmpW_ != uw || previewBmpH_ != uh) {
                previewBmp_.Reset();
                D2D1_BITMAP_PROPERTIES bp = D2D1::BitmapProperties(
                    D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
                if (SUCCEEDED(rt_->CreateBitmap(D2D1::SizeU(uw, uh), previewBgra_.data(), uw * 4u, bp, &previewBmp_))) {
                    previewBmpW_ = uw;
                    previewBmpH_ = uh;
                }
            } else {
                const D2D1_RECT_U dstU = D2D1::RectU(0, 0, uw, uh);
                previewBmp_->CopyFromMemory(&dstU, previewBgra_.data(), uw * 4u);
            }
            previewDirty_ = false;
        }
    }

    auto drawCard = [&](const D2D1_RECT_F& r, float rad, const D2D1_COLOR_F& fill, const D2D1_COLOR_F& border) {
        brush_->SetColor(fill);
        rt_->FillRoundedRectangle(D2D1::RoundedRect(r, rad, rad), brush_.Get());
        brush_->SetColor(border);
        const D2D1_RECT_F in{r.left + 0.5f, r.top + 0.5f, r.right - 0.5f, r.bottom - 0.5f};
        rt_->DrawRoundedRectangle(D2D1::RoundedRect(in, rad, rad), brush_.Get(), 1.0f);
    };

    rt_->BeginDraw();
    rt_->Clear(theme::kBg);

    if (!usesDwmCorners_) {
        brush_->SetColor(theme::kCardBorder);
        rt_->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(0.5f, 0.5f, dipW_ - 0.5f, dipH_ - 0.5f), 14.0f, 14.0f), brush_.Get(), 1.0f);
    }

    // Header
    DrawLabel(L"Review & Trim Studio", D2D1::RectF(20.0f, 10.0f, dipW_ - 56.0f, 32.0f), fmtTitle_.Get(), theme::kText);
    const std::wstring subStr = origStem_ + origExt_ + L"  (" + ui::FormatSecondsTenth(durationSec_) + L")  •  Space: Play  •  ←/→: Step  •  I/O: Trim  •  M: Mute";
    DrawLabel(subStr, D2D1::RectF(20.0f, 32.0f, dipW_ - 56.0f, 48.0f), fmtCaption_.Get(), theme::kTextMuted);

    drawCard(closeBtnRc_, 7.0f, (hoveredBtn_ == 5) ? theme::kAccentRed : theme::kCard, theme::kCardBorder);
    DrawLabel(L"\u2715", closeBtnRc_, fmtSmall_.Get(), theme::kText, DWRITE_TEXT_ALIGNMENT_CENTER);

    // 1. Video Preview Canvas
    drawCard(previewCardRc_, 11.0f, theme::kWell, theme::kCardBorder);
    if (previewBmp_ && previewBmpW_ > 0 && previewBmpH_ > 0) {
        const float boxW = (previewCardRc_.right - previewCardRc_.left) - 8.0f;
        const float boxH = (previewCardRc_.bottom - previewCardRc_.top) - 8.0f;
        const float scale = std::min(boxW / static_cast<float>(previewBmpW_), boxH / static_cast<float>(previewBmpH_));
        const float dw = static_cast<float>(previewBmpW_) * scale;
        const float dh = static_cast<float>(previewBmpH_) * scale;
        const float x = previewCardRc_.left + 4.0f + (boxW - dw) * 0.5f;
        const float y = previewCardRc_.top + 4.0f + (boxH - dh) * 0.5f;
        const D2D1_RECT_F dst{x, y, x + dw, y + dh};
        rt_->DrawBitmap(previewBmp_.Get(), &dst, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);

        // Live playhead time pill in bottom-right of video canvas
        const D2D1_RECT_F pill{previewCardRc_.right - 84.0f, previewCardRc_.bottom - 28.0f,
                               previewCardRc_.right - 10.0f, previewCardRc_.bottom - 8.0f};
        brush_->SetColor(theme::Rgba(14, 16, 20, 0.86f));
        rt_->FillRoundedRectangle(D2D1::RoundedRect(pill, 5.0f, 5.0f), brush_.Get());
        DrawLabel(ui::FormatSecondsTenth(playheadSec_.load(std::memory_order_relaxed)), pill, fmtCaption_.Get(), theme::kText, DWRITE_TEXT_ALIGNMENT_CENTER);
    } else {
        bool failed = false;
        {
            std::lock_guard<std::mutex> lock(previewMutex_);
            failed = previewFailed_;
        }
        DrawLabel(failed ? L"Preview unavailable" : L"Loading video preview...",
                  previewCardRc_, fmtSmall_.Get(), theme::kTextMuted, DWRITE_TEXT_ALIGNMENT_CENTER);
    }

    // 2. Dual-Thumb Range Timeline + Audio Waveform (Preview 3 Minimal Studio Style)
    drawCard(timelineCardRc_, 11.0f, theme::kCard, theme::kCardBorder);
    drawCard(playBtnRc_, 8.0f, playing_ ? theme::Rgba(245, 166, 35, 0.20f) : ((hoveredBtn_ == 1) ? theme::kSurfaceHover : theme::kSurface),
             playing_ ? theme::kAccentAmber : theme::kCardBorder);
    DrawLabel(playing_ ? L"\u275A\u275A" : L"\u25B6", playBtnRc_, fmtBold_.Get(),
              playing_ ? theme::kAccentAmberHi : theme::kText, DWRITE_TEXT_ALIGNMENT_CENTER);
    const bool muted = audioMuted_.load(std::memory_order_relaxed);
    drawCard(muteBtnRc_, 8.0f, muted ? theme::Rgba(80, 28, 36) : ((hoveredBtn_ == 6) ? theme::kSurfaceHover : theme::kSurface),
             muted ? theme::kAccentRed : theme::kCardBorder);
    DrawLabel(muted ? L"M" : L"\u266A", muteBtnRc_, fmtBold_.Get(), muted ? theme::kAccentRedHi : theme::kText, DWRITE_TEXT_ALIGNMENT_CENTER);

    drawCard(timelineTrackRc_, 8.0f, theme::kWell, theme::kCardBorder);
    const float sx = SecToDipX(startSec_);
    const float ex = SecToDipX(endSec_);
    const float px = SecToDipX(playheadSec_.load(std::memory_order_relaxed));

    // Subtle timeline tick marks along top edge
    {
        brush_->SetColor(theme::Rgba(112, 118, 130, 0.28f));
        const float trackW = timelineTrackRc_.right - timelineTrackRc_.left - 8.0f;
        for (int t = 1; t < 16; ++t) {
            const float tx = timelineTrackRc_.left + 4.0f + trackW * (static_cast<float>(t) / 16.0f);
            const float th = ((t % 4) == 0) ? 5.0f : 3.0f;
            rt_->DrawLine(D2D1::Point2F(tx, timelineTrackRc_.top + 1.0f), D2D1::Point2F(tx, timelineTrackRc_.top + 1.0f + th), brush_.Get(), 1.0f);
        }
    }

    // Draw audio amplitude waveform bars
    {
        std::lock_guard<std::mutex> lock(previewMutex_);
        if (!waveformPeaks_.empty()) {
            const float trackW = timelineTrackRc_.right - timelineTrackRc_.left - 8.0f;
            const float midY = (timelineTrackRc_.top + timelineTrackRc_.bottom) * 0.5f;
            const float maxBarH = (timelineTrackRc_.bottom - timelineTrackRc_.top) * 0.38f;
            const size_t n = waveformPeaks_.size();
            const float step = trackW / static_cast<float>(n);
            const float barW = std::max(1.5f, step - 1.5f);
            brush_->SetColor(theme::Rgba(112, 118, 130, 0.22f));
            rt_->DrawLine(D2D1::Point2F(timelineTrackRc_.left + 4.0f, midY), D2D1::Point2F(timelineTrackRc_.right - 4.0f, midY), brush_.Get(), 1.0f);
            for (size_t i = 0; i < n; ++i) {
                const float bx = timelineTrackRc_.left + 4.0f + static_cast<float>(i) * step;
                const float bh = std::max(1.8f, waveformPeaks_[i] * maxBarH);
                const bool inSel = (bx >= sx && bx <= ex);
                brush_->SetColor(inSel ? theme::Rgba(245, 166, 35, 0.78f) : theme::Rgba(112, 118, 130, 0.32f));
                rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(bx, midY - bh, bx + barW, midY + bh), 1.0f, 1.0f), brush_.Get());
            }
        }
    }

    // Dim trimmed-out regions
    brush_->SetColor(theme::Rgba(10, 12, 16, 0.58f));
    if (sx > timelineTrackRc_.left + 1.0f) {
        rt_->FillRectangle(D2D1::RectF(timelineTrackRc_.left + 1.0f, timelineTrackRc_.top + 1.0f, sx, timelineTrackRc_.bottom - 1.0f), brush_.Get());
    }
    if (ex < timelineTrackRc_.right - 1.0f) {
        rt_->FillRectangle(D2D1::RectF(ex, timelineTrackRc_.top + 1.0f, timelineTrackRc_.right - 1.0f, timelineTrackRc_.bottom - 1.0f), brush_.Get());
    }

    // Warm Amber selection bracket & subtle amber tint
    const D2D1_RECT_F selRc{sx, timelineTrackRc_.top + 1.0f, std::max(sx + 2.0f, ex), timelineTrackRc_.bottom - 1.0f};
    brush_->SetColor(theme::Rgba(245, 166, 35, 0.08f));
    rt_->FillRectangle(selRc, brush_.Get());
    brush_->SetColor(theme::kAccentAmber);
    rt_->DrawRoundedRectangle(D2D1::RoundedRect(selRc, 4.0f, 4.0f), brush_.Get(), 1.5f);

    // Playhead needle (white) with top circular cap
    brush_->SetColor(theme::kText);
    rt_->DrawLine(D2D1::Point2F(px, timelineTrackRc_.top), D2D1::Point2F(px, timelineTrackRc_.bottom), brush_.Get(), 1.6f);
    rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(px, timelineTrackRc_.top), 3.2f, 3.2f), brush_.Get());

    // Amber Start & End trim handles with dark grip lines
    auto drawHandle = [&](float hx) {
        const D2D1_RECT_F hRc{hx - 5.0f, timelineTrackRc_.top - 1.0f, hx + 5.0f, timelineTrackRc_.bottom + 1.0f};
        brush_->SetColor(theme::kAccentAmber);
        rt_->FillRoundedRectangle(D2D1::RoundedRect(hRc, 3.0f, 3.0f), brush_.Get());
        brush_->SetColor(theme::kDarkText);
        rt_->DrawLine(D2D1::Point2F(hx - 1.4f, hRc.top + 12.0f), D2D1::Point2F(hx - 1.4f, hRc.bottom - 12.0f), brush_.Get(), 1.1f);
        rt_->DrawLine(D2D1::Point2F(hx + 1.4f, hRc.top + 12.0f), D2D1::Point2F(hx + 1.4f, hRc.bottom - 12.0f), brush_.Get(), 1.1f);
    };
    drawHandle(sx);
    drawHandle(ex);

    // 3. Name & Timestamp Fields Card
    drawCard(fieldsCardRc_, 11.0f, theme::kCard, theme::kCardBorder);
    DrawLabel(L"Name:", D2D1::RectF(28.0f, 422.0f, 74.0f, 448.0f), fmtSmall_.Get(), theme::kTextSec);
    drawCard(nameFieldRc_, 6.0f, theme::kWell, (activeField_ == 1) ? theme::kAccentAmber : theme::kCardBorder);
    const std::wstring nameDisp = (activeField_ == 1) ? (nameText_ + L"|") : nameText_;
    DrawLabel(nameDisp, D2D1::RectF(nameFieldRc_.left + 8.0f, nameFieldRc_.top, nameFieldRc_.right - 8.0f, nameFieldRc_.bottom),
              fmtSmall_.Get(), theme::kText);
    DrawLabel(origExt_, D2D1::RectF(nameFieldRc_.right + 6.0f, 422.0f, dipW_ - 26.0f, 448.0f), fmtCaption_.Get(), theme::kTextMuted);

    DrawLabel(L"Start:", D2D1::RectF(28.0f, 456.0f, 74.0f, 482.0f), fmtSmall_.Get(), theme::kAccentAmberHi);
    drawCard(startFieldRc_, 6.0f, theme::kWell, (activeField_ == 2) ? theme::kAccentAmber : theme::kCardBorder);
    DrawLabel((activeField_ == 2) ? (startText_ + L"|") : startText_, startFieldRc_, fmtSmall_.Get(), theme::kText, DWRITE_TEXT_ALIGNMENT_CENTER);

    DrawLabel(L"End:", D2D1::RectF(184.0f, 456.0f, 226.0f, 482.0f), fmtSmall_.Get(), theme::kAccentAmberHi);
    drawCard(endFieldRc_, 6.0f, theme::kWell, (activeField_ == 3) ? theme::kAccentAmber : theme::kCardBorder);
    DrawLabel((activeField_ == 3) ? (endText_ + L"|") : endText_, endFieldRc_, fmtSmall_.Get(), theme::kText, DWRITE_TEXT_ALIGNMENT_CENTER);

    DrawLabel(infoText_, infoRc_, fmtCaption_.Get(), theme::kTextSec, DWRITE_TEXT_ALIGNMENT_TRAILING);

    // 4. Bottom Action Bar (Warm Amber Primary CTA matching Preview 3)
    drawCard(delBtnRc_, 8.0f, (hoveredBtn_ == 2) ? theme::kAccentRed : theme::Rgba(52, 24, 30), theme::kAccentRed);
    DrawLabel(L"Delete", delBtnRc_, fmtSmall_.Get(), theme::kText, DWRITE_TEXT_ALIGNMENT_CENTER);

    drawCard(saveCopyBtnRc_, 8.0f, (hoveredBtn_ == 7) ? theme::kSurfaceHover : theme::kSurface, theme::kCardBorder);
    DrawLabel(L"Save Copy", saveCopyBtnRc_, fmtSmall_.Get(), theme::kText, DWRITE_TEXT_ALIGNMENT_CENTER);

    drawCard(saveBtnRc_, 8.0f, (hoveredBtn_ == 3) ? theme::kAccentAmberHi : theme::kAccentAmber, theme::kAccentAmber);
    DrawLabel(L"Save Trim", saveBtnRc_, fmtBold_.Get(), theme::kDarkText, DWRITE_TEXT_ALIGNMENT_CENTER);

    drawCard(cancelBtnRc_, 8.0f, (hoveredBtn_ == 4) ? theme::kSurfaceHover : theme::kSurface, theme::kCardBorder);
    DrawLabel(L"Cancel", cancelBtnRc_, fmtSmall_.Get(), theme::kTextSec, DWRITE_TEXT_ALIGNMENT_CENTER);

    if (rt_->EndDraw() == D2DERR_RECREATE_TARGET) {
        previewBmp_.Reset();
        previewBmpW_ = 0;
        previewBmpH_ = 0;
        brush_.Reset();
        rt_.Reset();
        {
            std::lock_guard<std::mutex> lock(previewMutex_);
            if (!previewBgra_.empty()) previewDirty_ = true;
        }
        if (hwnd_ && IsWindow(hwnd_)) {
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
    }
}

void TrimStudio::TriggerDelete() {
    StopPlayback();
    const std::wstring delPath = sourcePath_;
    StopPreviewWorker();
    if (DeleteFileW(delPath.c_str())) {
        auto cb = callbacks_.onDeleted;
        Close();
        if (cb) cb(delPath);
    } else {
        infoText_ = L"Delete failed (file open in another app)";
        StartPreviewWorker(delPath, hwnd_);
        RequestPreviewFrame(playheadSec_.load(std::memory_order_relaxed));
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void TrimStudio::StepPlayhead(double deltaSec) {
    if (!hwnd_ || durationSec_ <= 0.05) return;
    StopPlayback();
    const double cur = playheadSec_.load(std::memory_order_relaxed);
    const double next = std::clamp(cur + deltaSec, 0.0, durationSec_);
    playheadSec_.store(next, std::memory_order_relaxed);
    RequestPreviewFrame(next);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void TrimStudio::TriggerSave(bool saveAsCopy) {
    CommitActiveField();
    if (trimBusy_.exchange(true, std::memory_order_acq_rel)) return;
    StopPlayback();

    if (endSec_ <= startSec_ + 0.05) {
        trimBusy_.store(false, std::memory_order_release);
        infoText_ = L"End time must be after start time";
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }

    std::wstring newStem = ui::SanitizeRenameStem(nameText_);
    if (newStem.empty()) newStem = origStem_;

    const std::wstring srcW = sourcePath_;
    std::wstring destStem = newStem;
    if (saveAsCopy) {
        std::wstring candidate = origDir_.empty() ? (destStem + origExt_) : (origDir_ + L"\\" + destStem + origExt_);
        if (_wcsicmp(srcW.c_str(), candidate.c_str()) == 0 ||
            GetFileAttributesW(candidate.c_str()) != INVALID_FILE_ATTRIBUTES) {
            for (int n = 1; n <= 99; ++n) {
                const std::wstring tryStem = (n == 1) ? (newStem + L"_trim") : (newStem + L"_trim" + std::to_wstring(n));
                const std::wstring tryPath = origDir_.empty() ? (tryStem + origExt_) : (origDir_ + L"\\" + tryStem + origExt_);
                if (GetFileAttributesW(tryPath.c_str()) == INVALID_FILE_ATTRIBUTES) {
                    destStem = tryStem;
                    break;
                }
            }
        }
    }

    const std::wstring destW = origDir_.empty() ? (destStem + origExt_) : (origDir_ + L"\\" + destStem + origExt_);
    const bool renamed = (_wcsicmp(srcW.c_str(), destW.c_str()) != 0);
    const bool trimmed = (startSec_ > 0.05) || (endSec_ < durationSec_ - 0.05);

    if (!saveAsCopy && !renamed && !trimmed) {
        trimBusy_.store(false, std::memory_order_release);
        if (callbacks_.onStatus) callbacks_.onStatus(L"No changes to save.");
        Close();
        return;
    }

    StopPreviewWorker();

    if (!saveAsCopy && !trimmed && renamed) {
        if (MoveFileExW(srcW.c_str(), destW.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            const std::wstring msg = L"Renamed to " + destStem + origExt_ + L".";
            auto onSaved = callbacks_.onSaved;
            trimBusy_.store(false, std::memory_order_release);
            Close();
            if (onSaved) onSaved(destW, msg, false);
        } else {
            trimBusy_.store(false, std::memory_order_release);
            if (callbacks_.onStatus) callbacks_.onStatus(L"Rename failed (file may be in use).");
            Close();
        }
        return;
    }

    const double sSec = startSec_;
    const double eSec = endSec_;
    const std::wstring tmpW = origDir_.empty() ? (destStem + L".tmp_trim" + origExt_)
                                               : (origDir_ + L"\\" + destStem + L".tmp_trim" + origExt_);
    const std::string srcUtf8 = ui::WideToUtf8(srcW);
    const std::string tmpUtf8 = ui::WideToUtf8(tmpW);
    auto onSaved = callbacks_.onSaved;
    auto onStatus = callbacks_.onStatus;

    if (onStatus) onStatus(saveAsCopy ? L"Saving trimmed copy (lossless)..." : L"Trimming video (lossless stream copy)...");
    Close();

    JoinTrimThread();
    trimThread_ = std::thread([this, srcW, srcUtf8, tmpW, tmpUtf8, destW, renamed, saveAsCopy, sSec, eSec, onSaved, onStatus]() {
        std::string err;
        uint64_t bytes = 0;
        bool ok = LosslessTrimVideo(srcUtf8, tmpUtf8, sSec, eSec, err, bytes);
        if (ok) {
            if (!MoveFileExW(tmpW.c_str(), destW.c_str(), MOVEFILE_REPLACE_EXISTING)) {
                DeleteFileW(tmpW.c_str());
                ok = false;
                err = "Could not write output file (it may be open in another app).";
            } else if (!saveAsCopy && renamed) {
                DeleteFileW(srcW.c_str());
            }
        } else {
            DeleteFileW(tmpW.c_str());
        }
        trimBusy_.store(false, std::memory_order_release);
        if (shuttingDown_.load(std::memory_order_acquire)) return;

        if (ok && onSaved) {
            wchar_t msgBuf[256]{};
            std::swprintf(msgBuf, 256,
                          saveAsCopy ? L"Saved trimmed copy! (%.2f MB)" : L"Saved trimmed video! (%.2f MB)",
                          static_cast<double>(bytes) / (1024.0 * 1024.0));
            onSaved(destW, msgBuf, true);
        } else if (!ok && onStatus) {
            onStatus(L"Trim failed: " + ui::Utf8ToWide(err));
        }
    });
}

LRESULT CALLBACK TrimStudio::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* self = reinterpret_cast<TrimStudio*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_CREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            self = static_cast<TrimStudio*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
            ui::ApplyDarkTitleBarAndMica(hwnd);
            if (self) {
                self->usesDwmCorners_ = ui::ApplyWindowRounding(hwnd, cs->cx, cs->cy, self->dpi_);
                self->ComputeLayout();
            }
            return 0;
        }
        case WM_DPICHANGED: {
            if (self) {
                const UINT newDpi = HIWORD(wParam);
                const auto* suggested = reinterpret_cast<const RECT*>(lParam);
                if (newDpi > 0) self->dpi_ = newDpi;
                {
                    std::lock_guard<std::mutex> lock(self->previewMutex_);
                    self->previewMaxW_ = std::clamp(ui::DipToPx(540.0f, self->dpi_), 540, 1080);
                    self->previewMaxH_ = std::clamp(ui::DipToPx(270.0f, self->dpi_), 270, 560);
                }
                const int pw = ui::DipToPx(self->dipW_, self->dpi_);
                const int ph = ui::DipToPx(self->dipH_, self->dpi_);
                const int x = suggested ? suggested->left : 0;
                const int y = suggested ? suggested->top : 0;
                SetWindowPos(hwnd, nullptr, x, y, pw, ph, (suggested ? 0u : SWP_NOMOVE) | SWP_NOZORDER | SWP_NOACTIVATE);
                self->usesDwmCorners_ = ui::ApplyWindowRounding(hwnd, pw, ph, self->dpi_);
                if (self->rt_) {
                    self->rt_->SetDpi(static_cast<float>(self->dpi_), static_cast<float>(self->dpi_));
                    self->rt_->Resize(D2D1::SizeU(static_cast<UINT32>(std::max(1, pw)), static_cast<UINT32>(std::max(1, ph))));
                }
                self->ComputeLayout();
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        case WM_NCHITTEST: {
            POINT pt{static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam))};
            ScreenToClient(hwnd, &pt);
            if (self) {
                const float dx = ui::PxToDip(pt.x, self->dpi_);
                const float dy = ui::PxToDip(pt.y, self->dpi_);
                if (dy >= 0.0f && dy < 50.0f && !PtInRc(dx, dy, self->closeBtnRc_)) {
                    return HTCAPTION;
                }
            }
            return HTCLIENT;
        }
        case kWmFrameReady: {
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case WM_SETCURSOR: {
            if (self && LOWORD(lParam) == HTCLIENT) {
                POINT pt{};
                GetCursorPos(&pt);
                ScreenToClient(hwnd, &pt);
                const float dx = ui::PxToDip(pt.x, self->dpi_);
                const float dy = ui::PxToDip(pt.y, self->dpi_);
                if (PtInRc(dx, dy, self->nameFieldRc_) || PtInRc(dx, dy, self->startFieldRc_) || PtInRc(dx, dy, self->endFieldRc_)) {
                    SetCursor(LoadCursorW(nullptr, IDC_IBEAM));
                } else if (self->hoveredBtn_ != 0 || PtInRc(dx, dy, self->timelineTrackRc_) || self->dragMode_ != 0) {
                    SetCursor(LoadCursorW(nullptr, IDC_HAND));
                } else {
                    SetCursor(LoadCursorW(nullptr, IDC_ARROW));
                }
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
                if (self->dragMode_ != 0) {
                    const double sec = self->DipXToSec(dx);
                    if (self->dragMode_ == 1) {
                        self->startSec_ = std::clamp(sec, 0.0, std::max(0.0, self->endSec_ - 0.1));
                        self->playheadSec_.store(self->startSec_, std::memory_order_relaxed);
                        self->SyncTimestampStrings();
                    } else if (self->dragMode_ == 2) {
                        self->endSec_ = std::clamp(sec, std::min(self->durationSec_, self->startSec_ + 0.1), self->durationSec_);
                        self->playheadSec_.store(self->endSec_, std::memory_order_relaxed);
                        self->SyncTimestampStrings();
                    } else {
                        self->playheadSec_.store(std::clamp(sec, 0.0, self->durationSec_), std::memory_order_relaxed);
                    }
                    self->RequestPreviewFrame(self->playheadSec_.load(std::memory_order_relaxed));
                    InvalidateRect(hwnd, nullptr, FALSE);
                    return 0;
                }
                int hov = 0;
                if (PtInRc(dx, dy, self->playBtnRc_)) hov = 1;
                else if (PtInRc(dx, dy, self->muteBtnRc_)) hov = 6;
                else if (PtInRc(dx, dy, self->delBtnRc_)) hov = 2;
                else if (PtInRc(dx, dy, self->saveCopyBtnRc_)) hov = 7;
                else if (PtInRc(dx, dy, self->saveBtnRc_)) hov = 3;
                else if (PtInRc(dx, dy, self->cancelBtnRc_)) hov = 4;
                else if (PtInRc(dx, dy, self->closeBtnRc_)) hov = 5;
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

                // Check editable fields
                int nextField = 0;
                if (PtInRc(dx, dy, self->nameFieldRc_)) nextField = 1;
                else if (PtInRc(dx, dy, self->startFieldRc_)) nextField = 2;
                else if (PtInRc(dx, dy, self->endFieldRc_)) nextField = 3;
                if (nextField != self->activeField_) {
                    self->CommitActiveField();
                    self->activeField_ = nextField;
                    InvalidateRect(hwnd, nullptr, FALSE);
                }

                // Check timeline handles & track
                const D2D1_RECT_F hitTrack{self->timelineTrackRc_.left - 8.0f, self->timelineTrackRc_.top - 4.0f,
                                           self->timelineTrackRc_.right + 8.0f, self->timelineTrackRc_.bottom + 4.0f};
                if (PtInRc(dx, dy, hitTrack)) {
                    self->StopPlayback();
                    const float sx = self->SecToDipX(self->startSec_);
                    const float ex = self->SecToDipX(self->endSec_);
                    if (std::fabs(dx - sx) <= 9.0f) self->dragMode_ = 1;
                    else if (std::fabs(dx - ex) <= 9.0f) self->dragMode_ = 2;
                    else {
                        self->dragMode_ = 3;
                        const double ph = self->DipXToSec(dx);
                        self->playheadSec_.store(ph, std::memory_order_relaxed);
                        self->RequestPreviewFrame(ph);
                    }
                    SetCapture(hwnd);
                    InvalidateRect(hwnd, nullptr, FALSE);
                    return 0;
                }

                self->pressedBtn_ = 0;
                if (PtInRc(dx, dy, self->playBtnRc_)) self->pressedBtn_ = 1;
                else if (PtInRc(dx, dy, self->muteBtnRc_)) self->pressedBtn_ = 6;
                else if (PtInRc(dx, dy, self->delBtnRc_)) self->pressedBtn_ = 2;
                else if (PtInRc(dx, dy, self->saveCopyBtnRc_)) self->pressedBtn_ = 7;
                else if (PtInRc(dx, dy, self->saveBtnRc_)) self->pressedBtn_ = 3;
                else if (PtInRc(dx, dy, self->cancelBtnRc_)) self->pressedBtn_ = 4;
                else if (PtInRc(dx, dy, self->closeBtnRc_)) self->pressedBtn_ = 5;
            }
            return 0;
        }
        case WM_LBUTTONUP: {
            if (self) {
                if (self->dragMode_ != 0) {
                    self->dragMode_ = 0;
                    ReleaseCapture();
                    InvalidateRect(hwnd, nullptr, FALSE);
                    return 0;
                }
                const float dx = ui::PxToDip(static_cast<short>(LOWORD(lParam)), self->dpi_);
                const float dy = ui::PxToDip(static_cast<short>(HIWORD(lParam)), self->dpi_);
                int hit = 0;
                if (PtInRc(dx, dy, self->playBtnRc_)) hit = 1;
                else if (PtInRc(dx, dy, self->muteBtnRc_)) hit = 6;
                else if (PtInRc(dx, dy, self->delBtnRc_)) hit = 2;
                else if (PtInRc(dx, dy, self->saveCopyBtnRc_)) hit = 7;
                else if (PtInRc(dx, dy, self->saveBtnRc_)) hit = 3;
                else if (PtInRc(dx, dy, self->cancelBtnRc_)) hit = 4;
                else if (PtInRc(dx, dy, self->closeBtnRc_)) hit = 5;
                const int pre = self->pressedBtn_;
                self->pressedBtn_ = 0;
                if (hit != 0 && hit == pre) {
                    if (hit == 1) self->TogglePlayback();
                    else if (hit == 6) self->ToggleMute();
                    else if (hit == 2) self->TriggerDelete();
                    else if (hit == 7) self->TriggerSave(true);
                    else if (hit == 3) self->TriggerSave(false);
                    else if (hit == 4 || hit == 5) self->Close();
                }
            }
            return 0;
        }
        case WM_CAPTURECHANGED: {
            if (self) self->dragMode_ = 0;
            return 0;
        }
        case WM_KEYDOWN: {
            if (!self) break;
            if (wParam == VK_ESCAPE) {
                self->Close();
                return 0;
            }
            if (wParam == VK_TAB) {
                self->CommitActiveField();
                self->activeField_ = (self->activeField_ % 3) + 1;
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (wParam == VK_RETURN) {
                if (self->activeField_ == 2 || self->activeField_ == 3) {
                    self->CommitActiveField();
                    self->activeField_ = 0;
                    InvalidateRect(hwnd, nullptr, FALSE);
                } else {
                    self->TriggerSave(false);
                }
                return 0;
            }
            if (wParam == VK_SPACE && self->activeField_ == 0) {
                self->TogglePlayback();
                return 0;
            }
            if (wParam == 'M' && self->activeField_ == 0) {
                self->ToggleMute();
                return 0;
            }
            if ((wParam == VK_LEFT || wParam == VK_RIGHT) && self->activeField_ == 0) {
                const bool shiftHeld = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
                const double step = shiftHeld ? 0.1 : 0.033333;
                self->StepPlayhead((wParam == VK_RIGHT) ? step : -step);
                return 0;
            }
            if (wParam == 'I' && self->activeField_ == 0) {
                const double ph = self->playheadSec_.load(std::memory_order_relaxed);
                self->startSec_ = std::clamp(ph, 0.0, std::max(0.0, self->endSec_ - 0.1));
                {
                    std::lock_guard<std::mutex> lock(self->previewMutex_);
                    self->playRangeStart_ = self->startSec_;
                }
                self->SyncTimestampStrings();
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (wParam == 'O' && self->activeField_ == 0) {
                const double ph = self->playheadSec_.load(std::memory_order_relaxed);
                self->endSec_ = std::clamp(ph, std::min(self->durationSec_, self->startSec_ + 0.1), self->durationSec_);
                {
                    std::lock_guard<std::mutex> lock(self->previewMutex_);
                    self->playRangeEnd_ = self->endSec_;
                }
                self->SyncTimestampStrings();
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if ((wParam == VK_HOME || wParam == VK_END) && self->activeField_ == 0) {
                self->StopPlayback();
                const double target = (wParam == VK_HOME) ? self->startSec_ : self->endSec_;
                self->playheadSec_.store(target, std::memory_order_relaxed);
                self->RequestPreviewFrame(target);
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if ((GetKeyState(VK_CONTROL) & 0x8000) && wParam == 'V' && self->activeField_ != 0) {
                const std::wstring clip = ReadClipboardText(hwnd);
                std::wstring& target = (self->activeField_ == 1) ? self->nameText_
                                     : (self->activeField_ == 2) ? self->startText_ : self->endText_;
                for (wchar_t ch : clip) {
                    if (ch >= 32 && target.size() < 120) target.push_back(ch);
                }
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            break;
        }
        case WM_CHAR: {
            if (self && self->activeField_ != 0) {
                const wchar_t ch = static_cast<wchar_t>(wParam);
                std::wstring& target = (self->activeField_ == 1) ? self->nameText_
                                     : (self->activeField_ == 2) ? self->startText_ : self->endText_;
                if (ch == L'\b') {
                    if (!target.empty()) target.pop_back();
                    InvalidateRect(hwnd, nullptr, FALSE);
                } else if (ch >= 32) {
                    if (self->activeField_ == 1) {
                        if (target.size() < 120) target.push_back(ch);
                    } else {
                        if ((ch >= L'0' && ch <= L'9') || ch == L':' || ch == L'.') {
                            if (target.size() < 16) target.push_back(ch);
                        }
                    }
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
                return 0;
            }
            break;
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
            if (self) {
                self->StopPlayback();
                self->StopPreviewWorker();
                if (self->hwnd_ == hwnd) self->hwnd_ = nullptr;
                self->previewBmp_.Reset();
                self->brush_.Reset();
                self->rt_.Reset();
            }
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

bool TrimStudio::Open(HWND ownerHwnd,
                      ID2D1Factory1* d2dFactory,
                      IDWriteFactory* dwriteFactory,
                      UINT dpi,
                      const std::wstring& sourcePath,
                      bool fromPostRecord,
                      TrimStudioCallbacks callbacks) {
    if (trimBusy_.load(std::memory_order_acquire)) return false;
    if (sourcePath.empty() || GetFileAttributesW(sourcePath.c_str()) == INVALID_FILE_ATTRIBUTES) {
        if (callbacks.onStatus) callbacks.onStatus(L"No saved recording available to review or trim.");
        return false;
    }
    if (hwnd_ && IsWindow(hwnd_)) {
        SetForegroundWindow(hwnd_);
        return true;
    }

    double durSec = 0.0;
    const std::string utf8Path = ui::WideToUtf8(sourcePath);
    bool probed = false;
    const int maxTries = fromPostRecord ? 4 : 1;
    for (int attempt = 0; attempt < maxTries; ++attempt) {
        if (ProbeVideoDurationSec(utf8Path, durSec) && durSec >= 0.2) {
            probed = true;
            break;
        }
        if (attempt + 1 < maxTries) Sleep(40);
    }
    if (!probed) {
        LogLine("WARN", "TrimStudio: ProbeVideoDurationSec failed or too short (dur=%.3f) for %s",
                durSec, utf8Path.c_str());
        if (callbacks.onStatus) callbacks.onStatus(L"Recording is too short or unreadable to review.");
        return false;
    }

    shuttingDown_.store(false, std::memory_order_release);
    ownerHwnd_ = ownerHwnd;
    d2dFactory_ = d2dFactory;
    dwriteFactory_ = dwriteFactory;
    dpi_ = (dpi > 0) ? dpi : 96u;
    previewMaxW_ = std::clamp(ui::DipToPx(540.0f, dpi_), 540, 1080);
    previewMaxH_ = std::clamp(ui::DipToPx(270.0f, dpi_), 270, 560);
    trackingLeave_ = false;
    callbacks_ = std::move(callbacks);
    sourcePath_ = sourcePath;
    ui::SplitFilePath(sourcePath_, origDir_, origStem_, origExt_);
    nameText_ = origStem_;
    durationSec_ = durSec;
    startSec_ = 0.0;
    endSec_ = durSec;
    playheadSec_.store(0.0, std::memory_order_relaxed);
    playing_ = false;
    activeField_ = 0;
    dragMode_ = 0;
    hoveredBtn_ = 0;
    pressedBtn_ = 0;
    SyncTimestampStrings();

    static bool reg = false;
    constexpr wchar_t kClass[] = L"RecBaiD2dTrimStudio";
    HINSTANCE hInst = GetModuleHandleW(nullptr);
    if (!reg) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = TrimStudio::WndProc;
        wc.hInstance = hInst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kClass;
        if (RegisterClassExW(&wc) || GetLastError() == ERROR_CLASS_ALREADY_EXISTS) reg = true;
    }

    const int pw = ui::DipToPx(dipW_, dpi_);
    const int ph = ui::DipToPx(dipH_, dpi_);
    int x = (GetSystemMetrics(SM_CXSCREEN) - pw) / 2;
    int y = (GetSystemMetrics(SM_CYSCREEN) - ph) / 2;
    if (ownerHwnd && IsWindowVisible(ownerHwnd) && !IsIconic(ownerHwnd)) {
        RECT pr{};
        GetWindowRect(ownerHwnd, &pr);
        x = pr.left + ((pr.right - pr.left) - pw) / 2;
        y = pr.top + ((pr.bottom - pr.top) - ph) / 2;
    }
    ui::ClampPopupToWorkArea(x, y, pw, ph, (ownerHwnd && IsWindowVisible(ownerHwnd)) ? ownerHwnd : nullptr);

    hwnd_ = CreateWindowExW(
        WS_EX_TOOLWINDOW, kClass, L"Review & Trim Studio",
        WS_POPUP | WS_VISIBLE,
        x, y, pw, ph,
        (ownerHwnd && IsWindowVisible(ownerHwnd)) ? ownerHwnd : nullptr,
        nullptr, hInst, this);
    if (hwnd_) {
        ui::SyncOwnedPopupCaptureExclusion(hwnd_, ownerHwnd_);
        SetForegroundWindow(hwnd_);
        SetFocus(hwnd_);
        StartPreviewWorker(sourcePath_, hwnd_);
        RequestPreviewFrame(0.0);
        return true;
    }
    return false;
}

}  // namespace fr
