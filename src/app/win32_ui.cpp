#include "app/win32_ui.h"
#include "app/recorder_engine.h"
#include "app/settings.h"
#include "app/updater.h"
#include "app/version.h"
#include "util/window_finder.h"

#include <commctrl.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <mmsystem.h>
#include <shellapi.h>
#include <uxtheme.h>

#include <algorithm>
#include <cmath>
#include <atomic>
#include <cstdio>
#include <ctime>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace fr {
namespace {

constexpr UINT kWmTrayIcon = WM_APP + 1;
constexpr UINT kWmUpdateStatus = WM_APP + 2;
constexpr UINT kWmApplyUpdateExit = WM_APP + 3;
constexpr UINT_PTR kStatsTimerId = 1;

constexpr int kHotkeyIdRecord = 1001;
constexpr int kHotkeyIdPause = 1002;
constexpr int kHotkeyIdReplay = 1003;

constexpr int kClientWidth = 508;
constexpr int kSimpleHeight = 412;
constexpr int kAdvancedHeight = 620;
constexpr int kWindowRadius = 18;

// Modern Dark Mica palette
constexpr COLORREF kColBg = RGB(18, 21, 28);
constexpr COLORREF kColCard = RGB(28, 33, 44);
constexpr COLORREF kColCardBorder = RGB(46, 54, 70);
constexpr COLORREF kColSurface = RGB(38, 44, 58);
constexpr COLORREF kColBtnBg = RGB(42, 49, 64);
constexpr COLORREF kColBtnBorder = RGB(64, 74, 96);
constexpr COLORREF kColBtnDisabled = RGB(30, 35, 46);
constexpr COLORREF kColAccentRed = RGB(225, 29, 72);
constexpr COLORREF kColAccentRedDark = RGB(159, 18, 57);
constexpr COLORREF kColAccentBlue = RGB(59, 130, 246);
constexpr COLORREF kColAccentGreen = RGB(16, 185, 129);
constexpr COLORREF kColAccentPurple = RGB(139, 92, 246);
constexpr COLORREF kColText = RGB(241, 245, 249);
constexpr COLORREF kColMuted = RGB(148, 163, 184);
constexpr COLORREF kColDisabledText = RGB(100, 116, 139);
constexpr COLORREF kColRecRed = RGB(248, 113, 113);
constexpr COLORREF kColPausedAmber = RGB(251, 191, 36);
constexpr COLORREF kColMeterBg = RGB(16, 19, 26);

enum ControlId : int {
    kIdLogoBtn = 97,
    kIdMinBtn = 98,
    kIdCloseBtn = 99,
    kIdModeCombo = 103,
    kIdWindowCombo = 104,
    kIdRefreshBtn = 105,
    kIdVideoQualCombo = 106,
    kIdFormatCombo = 107,
    kIdAudioQualCombo = 108,
    kIdMicCheck = 109,
    kIdSysVolSlider = 110,
    kIdSysVolVal = 111,
    kIdMicVolSlider = 112,
    kIdMicVolVal = 113,
    kIdRecordBtn = 114,
    kIdPauseBtn = 115,
    kIdOpenDirBtn = 116,
    kIdToggleAdvBtn = 117,
    kIdStatusLabel = 118,
    // Advanced panel
    kIdCodecCombo = 120,
    kIdResCombo = 121,
    kIdFpsCombo = 122,
    kIdQualitySlider = 123,
    kIdQualityValLabel = 124,
    kIdCursorCheck = 126,
    kIdCueCheck = 127,
    kIdMinOnRecCheck = 128,
    kIdStartupCheck = 129,
    kIdReplayCheck = 130,
    kIdReplayOnlyCheck = 131,
    kIdReplaySecCombo = 132,
    kIdSaveReplayBtn = 133,
    kIdHkRecCombo = 134,
    kIdHkPauseCombo = 135,
    kIdHkReplayCombo = 136,
    kIdOutputEdit = 137,
    kIdBrowseBtn = 138,
};

struct UiState {
    HWND hwnd = nullptr;
    HFONT font = nullptr;
    HFONT boldFont = nullptr;
    HFONT brandFont = nullptr;
    HFONT timerFont = nullptr;
    HFONT smallFont = nullptr;
    HBRUSH bgBrush = nullptr;
    HBRUSH cardBrush = nullptr;
    HBRUSH surfaceBrush = nullptr;
    HDC backDc = nullptr;
    HBITMAP backBmp = nullptr;
    HGDIOBJ backOldBmp = nullptr;
    int backW = 0;
    int backH = 0;

    std::wstring gpuPillText = L"Detecting GPU...";
    std::wstring timerText = L"IDLE  00:00:00";
    std::wstring telemetryText = L"Ready  •  Press F9 to record";
    float sysPeak = 0.0f;
    float micPeak = 0.0f;

    // Frameless header buttons & About dialog
    HWND logoBtn = nullptr;
    HWND minBtn = nullptr;
    HWND closeBtn = nullptr;
    HICON logoIcon = nullptr;
    HICON logoIconLarge = nullptr;
    HWND aboutHwnd = nullptr;

    // Simple Mode controls
    HWND modeCombo = nullptr;
    HWND windowCombo = nullptr;
    HWND refreshBtn = nullptr;
    HWND videoQualCombo = nullptr;
    HWND formatCombo = nullptr;
    HWND audioQualCombo = nullptr;
    HWND micCheck = nullptr;
    HWND sysVolSlider = nullptr;
    HWND sysVolVal = nullptr;
    HWND micVolSlider = nullptr;
    HWND micVolVal = nullptr;
    HWND recordBtn = nullptr;
    HWND pauseBtn = nullptr;
    HWND openDirBtn = nullptr;
    HWND toggleAdvBtn = nullptr;
    HWND statusLabel = nullptr;

    // Advanced panel controls
    std::vector<HWND> advControls;
    HWND codecCombo = nullptr;
    HWND resCombo = nullptr;
    HWND fpsCombo = nullptr;
    HWND qualitySlider = nullptr;
    HWND qualityValLabel = nullptr;
    HWND cursorCheck = nullptr;
    HWND cueCheck = nullptr;
    HWND minOnRecCheck = nullptr;
    HWND startupCheck = nullptr;
    HWND replayCheck = nullptr;
    HWND replayOnlyCheck = nullptr;
    HWND replaySecCombo = nullptr;
    HWND saveReplayBtn = nullptr;
    HWND hkRecCombo = nullptr;
    HWND hkPauseCombo = nullptr;
    HWND hkReplayCombo = nullptr;
    HWND outputEdit = nullptr;
    HWND browseBtn = nullptr;

    NOTIFYICONDATAW trayIcon{};
    bool trayAdded = false;
    bool updatingControls = false;
    bool autoMinimizedForRec = false;

    AppSettings settings{};
    std::vector<WindowInfo> windows;
    RecorderEngine engine;
    bool wasRecording = false;

    std::atomic<bool> shuttingDown{false};
    std::atomic<bool> updateBusy{false};
    std::thread updateThread;
    std::string pendingUpdateUrl;
    std::string pendingUpdateVersion;
    std::wstring updateBanner;
    std::mutex updateMutex;
};

// Bandicam-style 10%..100% quality curve mapped to hardware CQP (lower QP = sharper, higher = smaller).
// 100% -> QP 16 (Near-Lossless), 80% -> QP 21 (Sharp & Small Default), 65% -> QP 25 (Balanced), 45% -> QP 29, 10% -> QP 38.
uint32_t QualityPercentToQp(int pct) noexcept {
    const int p = std::clamp(pct, 10, 100);
    const int qp = 38 - ((p - 10) * 22) / 90;
    return static_cast<uint32_t>(std::clamp(qp, 16, 38));
}

void ApplyWindowRounding(HWND hwnd, int width, int height) {
    // True rounded corners on BOTH Windows 10 (CreateRoundRectRgn) and Windows 11 (DWM).
    HRGN rgn = CreateRoundRectRgn(0, 0, width + 1, height + 1, kWindowRadius, kWindowRadius);
    if (rgn) {
        SetWindowRgn(hwnd, rgn, TRUE);  // Windows takes ownership of rgn
    }
    constexpr DWORD kDwmwaWindowCornerPreference = 33;
    constexpr int kDwmwcpRound = 2;
    DwmSetWindowAttribute(hwnd, kDwmwaWindowCornerPreference, &kDwmwcpRound, sizeof(kDwmwcpRound));
}

void ApplyDarkTitleBarAndMica(HWND hwnd) {
    constexpr DWORD kDwmwaUseImmersiveDarkMode = 20;
    constexpr DWORD kDwmwaUseImmersiveDarkModeLegacy = 19;
    const BOOL dark = TRUE;
    if (FAILED(DwmSetWindowAttribute(hwnd, kDwmwaUseImmersiveDarkMode, &dark, sizeof(dark)))) {
        DwmSetWindowAttribute(hwnd, kDwmwaUseImmersiveDarkModeLegacy, &dark, sizeof(dark));
    }
    constexpr DWORD kDwmwaSystemBackdropType = 38;
    constexpr int kDwmSbtMainWindowMica = 2;
    DwmSetWindowAttribute(hwnd, kDwmwaSystemBackdropType, &kDwmSbtMainWindowMica, sizeof(kDwmSbtMainWindowMica));
}

void DrawRoundedRect(HDC hdc, const RECT& rc, int radius, COLORREF fill, COLORREF border) {
    HBRUSH br = CreateSolidBrush(fill);
    HPEN pen = CreatePen(PS_SOLID, 1, border);
    HGDIOBJ oldBr = SelectObject(hdc, br);
    HGDIOBJ oldPen = SelectObject(hdc, pen);
    RoundRect(hdc, rc.left, rc.top, rc.right, rc.bottom, radius, radius);
    SelectObject(hdc, oldBr);
    SelectObject(hdc, oldPen);
    DeleteObject(br);
    DeleteObject(pen);
}

void DrawVuMeterBar(HDC hdc, const RECT& rc, float level) {
    DrawRoundedRect(hdc, rc, 4, kColMeterBg, kColCardBorder);
    const float clamped = std::clamp(level, 0.0f, 1.0f);
    const int innerW = (rc.right - rc.left) - 2;
    const int fillW = static_cast<int>(static_cast<float>(innerW) * clamped);
    if (fillW <= 0) return;

    const COLORREF col = (clamped > 0.90f) ? kColRecRed
                       : (clamped > 0.70f) ? kColPausedAmber
                                           : kColAccentGreen;
    RECT fillRc{rc.left + 1, rc.top + 1, rc.left + 1 + fillW, rc.bottom - 1};
    HBRUSH br = CreateSolidBrush(col);
    FillRect(hdc, &fillRc, br);
    DeleteObject(br);
}


std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int needed = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                                           nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                        out.data(), needed, nullptr, nullptr);
    return out;
}

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    const int needed = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), needed);
    return out;
}

constexpr int kAboutWidth = 464;
constexpr int kAboutHeight = 424;
constexpr int kIdAboutCloseBtn = 201;

LRESULT CALLBACK AboutWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* st = reinterpret_cast<UiState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_CREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            st = static_cast<UiState*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
            ApplyDarkTitleBarAndMica(hwnd);
            ApplyWindowRounding(hwnd, kAboutWidth, kAboutHeight);

            HWND closeBtn = CreateWindowExW(
                0, L"BUTTON", L"Close",
                WS_CHILD | WS_VISIBLE | BS_OWNERDRAW | WS_TABSTOP,
                kAboutWidth - 104, kAboutHeight - 44, 86, 30, hwnd,
                reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdAboutCloseBtn)),
                cs->hInstance, nullptr);
            if (st && st->font) {
                SendMessageW(closeBtn, WM_SETFONT, reinterpret_cast<WPARAM>(st->font), TRUE);
            }
            return 0;
        }
        case WM_NCHITTEST: {
            POINT pt{static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam))};
            ScreenToClient(hwnd, &pt);
            if (pt.y >= 0 && pt.y < 56) {
                return HTCAPTION;
            }
            return HTCLIENT;
        }
        case WM_KEYDOWN: {
            if (wParam == VK_ESCAPE) {
                DestroyWindow(hwnd);
                return 0;
            }
            break;
        }
        case WM_COMMAND: {
            if (LOWORD(wParam) == kIdAboutCloseBtn && HIWORD(wParam) == BN_CLICKED) {
                DestroyWindow(hwnd);
                return 0;
            }
            break;
        }
        case WM_DRAWITEM: {
            auto* dis = reinterpret_cast<const DRAWITEMSTRUCT*>(lParam);
            if (dis && st) {
                HDC hdc = dis->hDC;
                const RECT& rc = dis->rcItem;
                const bool pressed = (dis->itemState & ODS_SELECTED) != 0;
                FillRect(hdc, &rc, st->bgBrush);
                DrawRoundedRect(hdc, rc, 8, pressed ? kColSurface : kColAccentBlue, kColAccentBlue);
                SetBkMode(hdc, TRANSPARENT);
                SetTextColor(hdc, kColText);
                HGDIOBJ oldF = SelectObject(hdc, st->boldFont ? st->boldFont : st->font);
                RECT txtRc = rc;
                DrawTextW(hdc, L"Close", -1, &txtRc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
                SelectObject(hdc, oldF);
                return TRUE;
            }
            break;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            if (!st) break;
            PAINTSTRUCT ps{};
            HDC hdcScreen = BeginPaint(hwnd, &ps);
            RECT cr{};
            GetClientRect(hwnd, &cr);
            const int cw = cr.right - cr.left;
            const int ch = cr.bottom - cr.top;

            HDC hdc = CreateCompatibleDC(hdcScreen);
            HBITMAP bmp = CreateCompatibleBitmap(hdcScreen, cw, ch);
            HGDIOBJ oldBmp = SelectObject(hdc, bmp);

            FillRect(hdc, &cr, st->bgBrush);
            SetBkMode(hdc, TRANSPARENT);

            // Outer rounded border
            HPEN bPen = CreatePen(PS_SOLID, 1, kColCardBorder);
            HGDIOBJ oldBr = SelectObject(hdc, GetStockObject(NULL_BRUSH));
            HGDIOBJ oldPn = SelectObject(hdc, bPen);
            RoundRect(hdc, 0, 0, cw, ch, kWindowRadius, kWindowRadius);
            SelectObject(hdc, oldBr);
            SelectObject(hdc, oldPn);
            DeleteObject(bPen);

            // Header with large icon + title
            if (st->logoIconLarge) {
                DrawIconEx(hdc, 20, 16, st->logoIconLarge, 32, 32, 0, nullptr, DI_NORMAL);
            }
            HGDIOBJ oldFont = SelectObject(hdc, st->brandFont);
            SetTextColor(hdc, kColText);
            const std::wstring titleStr = L"RecBai v" + Utf8ToWide(kAppVersion);
            RECT titleRc{62, 14, cw - 20, 38};
            DrawTextW(hdc, titleStr.c_str(), -1, &titleRc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

            SelectObject(hdc, st->smallFont);
            SetTextColor(hdc, kColMuted);
            RECT subRc{62, 36, cw - 20, 54};
            DrawTextW(hdc, L"Zero-Copy GPU Screen & Game Recorder for Windows", -1, &subRc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

            // Card 1: Created By
            RECT credCard{18, 64, cw - 18, 146};
            DrawRoundedRect(hdc, credCard, 12, kColCard, kColCardBorder);

            SelectObject(hdc, st->boldFont ? st->boldFont : st->font);
            SetTextColor(hdc, kColAccentPurple);
            RECT cHead{32, 72, cw - 32, 92};
            DrawTextW(hdc, L"CREATED BY", -1, &cHead, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

            SelectObject(hdc, st->font);
            SetTextColor(hdc, kColText);
            RECT cBody{32, 96, cw - 32, 140};
            DrawTextW(
                hdc,
                L"leebayouk  —  Creator, Vision & Hardware Testing\n"
                L"Gemini  —  Co-Developer & Systems Architecture",
                -1, &cBody, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);

            // Card 2: How We Made RecBai (generous padding so all 4 bullets wrap cleanly)
            RECT howCard{18, 156, cw - 18, ch - 58};
            DrawRoundedRect(hdc, howCard, 12, kColCard, kColCardBorder);

            SelectObject(hdc, st->boldFont ? st->boldFont : st->font);
            SetTextColor(hdc, kColAccentBlue);
            RECT hHead{32, 166, cw - 32, 186};
            DrawTextW(hdc, L"HOW WE MADE RECBAI", -1, &hHead, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

            SelectObject(hdc, st->smallFont);
            SetTextColor(hdc, kColText);
            RECT hBody{32, 192, cw - 32, ch - 68};
            DrawTextW(
                hdc,
                L"• Pure C++20 & Native Win32 — zero Electron/Qt bloat for ultra-low RAM & CPU.\n\n"
                L"• Zero-Copy Direct3D 11 — DXGI + WGC capture stays in VRAM end-to-end.\n\n"
                L"• Direct GPU Encoders — AMD AMF, NVIDIA NVENC & HW MFT tuned for crisp 80% HEVC/MP4 quality with tiny file sizes.\n\n"
                L"• Smooth Pacing & Audio — WASAPI loopback + mic VU mixer, Instant Clips RAM buffer, fast-seek MP4/MKV muxing & auto-updates.",
                -1, &hBody, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);

            // Footer note aligned dead-center with the Close button
            SelectObject(hdc, st->smallFont);
            SetTextColor(hdc, kColMuted);
            RECT footRc{20, ch - 44, cw - 116, ch - 14};
            DrawTextW(hdc, L"Built together by leebayouk & Gemini", -1, &footRc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

            SelectObject(hdc, oldFont);
            BitBlt(hdcScreen, 0, 0, cw, ch, hdc, 0, 0, SRCCOPY);
            SelectObject(hdc, oldBmp);
            DeleteObject(bmp);
            DeleteDC(hdc);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_DESTROY: {
            if (st && st->aboutHwnd == hwnd) {
                st->aboutHwnd = nullptr;
            }
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void ShowAboutWindow(UiState& st) {
    if (st.aboutHwnd && IsWindow(st.aboutHwnd)) {
        SetForegroundWindow(st.aboutHwnd);
        return;
    }

    static bool classRegistered = false;
    constexpr wchar_t kAboutClass[] = L"RecBaiAboutWindow";
    HINSTANCE hInst = GetModuleHandleW(nullptr);
    if (!classRegistered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = AboutWndProc;
        wc.hInstance = hInst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kAboutClass;
        wc.hIcon = st.logoIconLarge;
        wc.hIconSm = st.logoIcon;
        if (RegisterClassExW(&wc)) {
            classRegistered = true;
        }
    }

    RECT pr{};
    GetWindowRect(st.hwnd, &pr);
    const int x = pr.left + ((pr.right - pr.left) - kAboutWidth) / 2;
    const int y = pr.top + ((pr.bottom - pr.top) - kAboutHeight) / 2;

    st.aboutHwnd = CreateWindowExW(
        WS_EX_TOOLWINDOW, kAboutClass, L"About RecBai",
        WS_POPUP | WS_VISIBLE | WS_CLIPCHILDREN,
        x, y, kAboutWidth, kAboutHeight,
        st.hwnd, nullptr, hInst, &st);
    if (st.aboutHwnd) {
        SetForegroundWindow(st.aboutHwnd);
    }
}


std::vector<uint8_t> BuildSineChimeWav(DWORD freqHz, DWORD durationMs) {
    constexpr uint32_t kSampleRate = 44100;
    const uint32_t numSamples = std::max<uint32_t>(1, (kSampleRate * durationMs) / 1000u);
    const uint32_t dataBytes = numSamples * sizeof(int16_t);
    const uint32_t riffSize = 36u + dataBytes;

    std::vector<uint8_t> wav(44u + dataBytes, 0);
    auto writeU32 = [&](size_t off, uint32_t v) {
        wav[off] = static_cast<uint8_t>(v & 0xFFu);
        wav[off + 1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
        wav[off + 2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
        wav[off + 3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
    };
    auto writeU16 = [&](size_t off, uint16_t v) {
        wav[off] = static_cast<uint8_t>(v & 0xFFu);
        wav[off + 1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    };

    wav[0] = 'R'; wav[1] = 'I'; wav[2] = 'F'; wav[3] = 'F';
    writeU32(4, riffSize);
    wav[8] = 'W'; wav[9] = 'A'; wav[10] = 'V'; wav[11] = 'E';
    wav[12] = 'f'; wav[13] = 'm'; wav[14] = 't'; wav[15] = ' ';
    writeU32(16, 16u);
    writeU16(20, 1u);           // PCM
    writeU16(22, 1u);           // Mono
    writeU32(24, kSampleRate);
    writeU32(28, kSampleRate * 2u);
    writeU16(32, 2u);           // Block align
    writeU16(34, 16u);          // 16-bit
    wav[36] = 'd'; wav[37] = 'a'; wav[38] = 't'; wav[39] = 'a';
    writeU32(40, dataBytes);

    constexpr double kTwoPi = 6.28318530717958647692;
    const uint32_t fadeSamples = std::min<uint32_t>(numSamples / 4u, 220u);  // 5 ms smooth envelope
    auto* pcm = reinterpret_cast<int16_t*>(wav.data() + 44u);
    for (uint32_t i = 0; i < numSamples; ++i) {
        double env = 1.0;
        if (fadeSamples > 0 && i < fadeSamples) {
            env = static_cast<double>(i) / static_cast<double>(fadeSamples);
        } else if (fadeSamples > 0 && i > numSamples - fadeSamples) {
            env = static_cast<double>(numSamples - i) / static_cast<double>(fadeSamples);
        }
        const double sample = std::sin(kTwoPi * static_cast<double>(freqHz) * static_cast<double>(i) /
                                       static_cast<double>(kSampleRate));
        pcm[i] = static_cast<int16_t>(sample * env * 12000.0);
    }
    return wav;
}

void PlayCueBeepAsync(bool enabled, DWORD freqHz, DWORD durationMs, bool doubleBeep = false) {
    if (!enabled) return;
    std::thread([freqHz, durationMs, doubleBeep]() {
        // Play through default Windows audio device (speakers/headphones/HDMI) instead of legacy Beep().
        const auto wav1 = BuildSineChimeWav(freqHz, durationMs);
        PlaySoundW(reinterpret_cast<LPCWSTR>(wav1.data()), nullptr, SND_MEMORY | SND_SYNC | SND_NODEFAULT);
        if (doubleBeep) {
            Sleep(35);
            const auto wav2 = BuildSineChimeWav(freqHz + 240, durationMs);
            PlaySoundW(reinterpret_cast<LPCWSTR>(wav2.data()), nullptr, SND_MEMORY | SND_SYNC | SND_NODEFAULT);
        }
    }).detach();
}

const wchar_t* HotkeyName(UINT vk) noexcept {
    switch (vk) {
        case VK_F6:  return L"F6";
        case VK_F7:  return L"F7";
        case VK_F8:  return L"F8";
        case VK_F9:  return L"F9";
        case VK_F10: return L"F10";
        case VK_F11: return L"F11";
        case VK_F12: return L"F12";
        default:     return L"F9";
    }
}

UINT IndexToVk(LRESULT idx) noexcept {
    return static_cast<UINT>(VK_F6 + std::clamp(static_cast<int>(idx), 0, 6));
}

int VkToIndex(UINT vk) noexcept {
    return std::clamp(static_cast<int>(vk) - static_cast<int>(VK_F6), 0, 6);
}

uint32_t AudioPresetToBitrate(int preset) noexcept {
    switch (preset) {
        case 1:  return 64;
        case 2:  return 128;
        case 4:  return 256;
        case 3:
        default: return 192;
    }
}

std::wstring MakeTimestampedPath(const std::wstring& dir,
                                 const wchar_t* prefix,
                                 int outputFormat,
                                 VideoCodec codec) {
    std::time_t now = std::time(nullptr);
    std::tm tmBuf{};
    localtime_s(&tmBuf, &now);

    wchar_t name[128]{};
#ifdef FR_ENABLE_FFMPEG
    (void)codec;
    const wchar_t* ext = (outputFormat == 0) ? L"mp4" : L"mkv";
    std::swprintf(name, 128, L"%ls_%04d%02d%02d_%02d%02d%02d.%ls",
                  prefix,
                  tmBuf.tm_year + 1900, tmBuf.tm_mon + 1, tmBuf.tm_mday,
                  tmBuf.tm_hour, tmBuf.tm_min, tmBuf.tm_sec, ext);
#else
    (void)outputFormat;
    const wchar_t* ext = (codec == VideoCodec::HEVC) ? L"hevc"
                       : (codec == VideoCodec::AV1)  ? L"av1"
                                                     : L"h264";
    std::swprintf(name, 128, L"%ls_%04d%02d%02d_%02d%02d%02d.%ls",
                  prefix,
                  tmBuf.tm_year + 1900, tmBuf.tm_mon + 1, tmBuf.tm_mday,
                  tmBuf.tm_hour, tmBuf.tm_min, tmBuf.tm_sec, ext);
#endif
    if (dir.empty()) return name;
    if (dir.back() == L'\\' || dir.back() == L'/') return dir + name;
    return dir + L"\\" + name;
}

std::wstring ExtractDirectory(const std::wstring& fullPath) {
    const size_t slash = fullPath.find_last_of(L"\\/");
    return (slash != std::wstring::npos) ? fullPath.substr(0, slash) : L"";
}

std::wstring GetControlText(HWND ctrl) {
    const int len = GetWindowTextLengthW(ctrl);
    if (len <= 0) return {};
    std::wstring buf(static_cast<size_t>(len), L'\0');
    GetWindowTextW(ctrl, buf.data(), len + 1);
    return buf;
}

VideoCodec SelectedCodec(const UiState& st) {
    const LRESULT idx = SendMessageW(st.codecCombo, CB_GETCURSEL, 0, 0);
    if (idx == 1) return VideoCodec::H264;
    if (idx == 2) return VideoCodec::AV1;
    return VideoCodec::HEVC;  // 0 = HEVC (Default)
}

int SelectedFormat(const UiState& st) {
    return static_cast<int>(SendMessageW(st.formatCombo, CB_GETCURSEL, 0, 0));
}

void InvalidateLiveRegions(HWND hwnd) {
    RECT timerRc{16, 46, kClientWidth - 16, 102};
    RECT meterRc{16, 300, kClientWidth - 16, 316};
    InvalidateRect(hwnd, &timerRc, FALSE);
    InvalidateRect(hwnd, &meterRc, FALSE);
}

void UpdateQualityLabel(UiState& st) {
    const int pct = static_cast<int>(SendMessageW(st.qualitySlider, TBM_GETPOS, 0, 0));
    wchar_t buf[16]{};
    std::swprintf(buf, 16, L"%d%%", pct);
    SetWindowTextW(st.qualityValLabel, buf);
}

void ApplyVideoQualityPresetToUi(UiState& st, int preset) {
    if (preset < 0 || preset > 3) return;
    st.updatingControls = true;

    int resIdx = 0, fpsIdx = 1, pct = 80;
    if (preset == 0) {         // Low (Tiny File: 720p, 30 FPS, 45%)
        resIdx = 2; fpsIdx = 0; pct = 45;
    } else if (preset == 1) {  // Medium (Balanced: 1080p, 60 FPS, 65%)
        resIdx = 1; fpsIdx = 1; pct = 65;
    } else if (preset == 2) {  // High (Sharp & Small: Native, 60 FPS, 80%)
        resIdx = 0; fpsIdx = 1; pct = 80;
    } else if (preset == 3) {  // Ultra (Near-Lossless: Native, 60 FPS, 100%)
        resIdx = 0; fpsIdx = 1; pct = 100;
    }

    SendMessageW(st.resCombo, CB_SETCURSEL, resIdx, 0);
    SendMessageW(st.fpsCombo, CB_SETCURSEL, fpsIdx, 0);
    SendMessageW(st.qualitySlider, TBM_SETPOS, TRUE, pct);
    InvalidateRect(st.qualitySlider, nullptr, FALSE);
    UpdateQualityLabel(st);

    st.settings.videoQualityPreset = preset;
    st.settings.resolution = resIdx;
    st.settings.fpsIndex = fpsIdx;
    st.settings.qualityPercent = pct;
    st.settings.rateControl = 1;  // Always clean CQP driven by Quality %
    st.settings.qp = QualityPercentToQp(pct);
    st.updatingControls = false;
}

void ApplyAdvancedPanelVisibility(UiState& st, bool show) {
    st.settings.showAdvanced = show;
    const int cmd = show ? SW_SHOW : SW_HIDE;
    for (HWND h : st.advControls) {
        ShowWindow(h, cmd);
    }
    SetWindowTextW(st.toggleAdvBtn, show ? L"Simple ▴" : L"More ▾");

    const int targetH = show ? kAdvancedHeight : kSimpleHeight;
    SetWindowPos(st.hwnd, nullptr, 0, 0, kClientWidth, targetH, SWP_NOMOVE | SWP_NOZORDER);
    ApplyWindowRounding(st.hwnd, kClientWidth, targetH);
    InvalidateRect(st.hwnd, nullptr, TRUE);
}

AppSettings ReadSettingsFromUi(const UiState& st) {
    AppSettings s = st.settings;
    s.captureMode = static_cast<int>(SendMessageW(st.modeCombo, CB_GETCURSEL, 0, 0));
    s.outputFormat = static_cast<int>(SendMessageW(st.formatCombo, CB_GETCURSEL, 0, 0));
    s.videoQualityPreset = static_cast<int>(SendMessageW(st.videoQualCombo, CB_GETCURSEL, 0, 0));
    s.audioQualityPreset = static_cast<int>(SendMessageW(st.audioQualCombo, CB_GETCURSEL, 0, 0));
    s.codec = static_cast<int>(SendMessageW(st.codecCombo, CB_GETCURSEL, 0, 0));
    s.resolution = static_cast<int>(SendMessageW(st.resCombo, CB_GETCURSEL, 0, 0));
    s.fpsIndex = static_cast<int>(SendMessageW(st.fpsCombo, CB_GETCURSEL, 0, 0));
    s.qualityPercent = static_cast<int>(SendMessageW(st.qualitySlider, TBM_GETPOS, 0, 0));
    s.rateControl = 1;
    s.qp = QualityPercentToQp(s.qualityPercent);

    s.enableMic = (SendMessageW(st.micCheck, BM_GETCHECK, 0, 0) == BST_CHECKED);
    s.systemVolumePct = static_cast<int>(SendMessageW(st.sysVolSlider, TBM_GETPOS, 0, 0));
    s.micVolumePct = static_cast<int>(SendMessageW(st.micVolSlider, TBM_GETPOS, 0, 0));

    s.captureCursor = (SendMessageW(st.cursorCheck, BM_GETCHECK, 0, 0) == BST_CHECKED);
    s.audioCue = (SendMessageW(st.cueCheck, BM_GETCHECK, 0, 0) == BST_CHECKED);
    s.minimizeOnRecord = (SendMessageW(st.minOnRecCheck, BM_GETCHECK, 0, 0) == BST_CHECKED);
    s.launchWithWindows = (SendMessageW(st.startupCheck, BM_GETCHECK, 0, 0) == BST_CHECKED);
    s.replayEnabled = (SendMessageW(st.replayCheck, BM_GETCHECK, 0, 0) == BST_CHECKED);
    s.replayOnlyMode = (SendMessageW(st.replayOnlyCheck, BM_GETCHECK, 0, 0) == BST_CHECKED);
    s.replaySecondsIndex = static_cast<int>(SendMessageW(st.replaySecCombo, CB_GETCURSEL, 0, 0));

    s.hotkeyRecord = IndexToVk(SendMessageW(st.hkRecCombo, CB_GETCURSEL, 0, 0));
    s.hotkeyPause = IndexToVk(SendMessageW(st.hkPauseCombo, CB_GETCURSEL, 0, 0));
    s.hotkeyReplay = IndexToVk(SendMessageW(st.hkReplayCombo, CB_GETCURSEL, 0, 0));
    s.outputDir = ExtractDirectory(GetControlText(st.outputEdit));
    return s;
}

void RegisterConfiguredHotkeys(UiState& st) {
    UnregisterHotKey(st.hwnd, kHotkeyIdRecord);
    UnregisterHotKey(st.hwnd, kHotkeyIdPause);
    UnregisterHotKey(st.hwnd, kHotkeyIdReplay);

    RegisterHotKey(st.hwnd, kHotkeyIdRecord, 0, st.settings.hotkeyRecord);
    if (st.settings.hotkeyPause != st.settings.hotkeyRecord) {
        RegisterHotKey(st.hwnd, kHotkeyIdPause, 0, st.settings.hotkeyPause);
    }
    if (st.settings.hotkeyReplay != st.settings.hotkeyRecord &&
        st.settings.hotkeyReplay != st.settings.hotkeyPause) {
        RegisterHotKey(st.hwnd, kHotkeyIdReplay, 0, st.settings.hotkeyReplay);
    }
}

void RefreshButtonLabels(UiState& st, bool recording, bool paused) {
    wchar_t buf[64]{};
    std::swprintf(buf, 64, L"%ls (%ls)",
                  recording ? L"■ Stop Recording" : L"● Start Recording",
                  HotkeyName(st.settings.hotkeyRecord));
    SetWindowTextW(st.recordBtn, buf);
    InvalidateRect(st.recordBtn, nullptr, TRUE);

    std::swprintf(buf, 64, L"%ls (%ls)",
                  paused ? L"Resume" : L"Pause",
                  HotkeyName(st.settings.hotkeyPause));
    SetWindowTextW(st.pauseBtn, buf);
    InvalidateRect(st.pauseBtn, nullptr, TRUE);

    std::swprintf(buf, 64, L"Save Clip (%ls)", HotkeyName(st.settings.hotkeyReplay));
    SetWindowTextW(st.saveReplayBtn, buf);
    InvalidateRect(st.saveReplayBtn, nullptr, TRUE);
}

void UpdateVolumeLabels(UiState& st) {
    const int sysV = static_cast<int>(SendMessageW(st.sysVolSlider, TBM_GETPOS, 0, 0));
    const int micV = static_cast<int>(SendMessageW(st.micVolSlider, TBM_GETPOS, 0, 0));
    wchar_t b1[16]{}, b2[16]{};
    std::swprintf(b1, 16, L"%d%%", sysV);
    std::swprintf(b2, 16, L"%d%%", micV);
    SetWindowTextW(st.sysVolVal, b1);
    SetWindowTextW(st.micVolVal, b2);
}

void UpdateControlEnabledState(UiState& st, bool recording) {
    const LRESULT modeIdx = SendMessageW(st.modeCombo, CB_GETCURSEL, 0, 0);
    const bool isWindowMode = (modeIdx == 2);
    const bool replayChecked = (SendMessageW(st.replayCheck, BM_GETCHECK, 0, 0) == BST_CHECKED);
    const bool sysAudioOn = (SendMessageW(st.audioQualCombo, CB_GETCURSEL, 0, 0) > 0);
    const bool micOn = (SendMessageW(st.micCheck, BM_GETCHECK, 0, 0) == BST_CHECKED);

    EnableWindow(st.modeCombo, !recording);
    EnableWindow(st.windowCombo, !recording && isWindowMode);
    EnableWindow(st.refreshBtn, !recording && isWindowMode);
    EnableWindow(st.videoQualCombo, !recording);
    EnableWindow(st.formatCombo, !recording);
    EnableWindow(st.audioQualCombo, !recording);
    EnableWindow(st.micCheck, !recording);
    EnableWindow(st.sysVolSlider, sysAudioOn);
    EnableWindow(st.micVolSlider, micOn);

    EnableWindow(st.codecCombo, !recording);
    EnableWindow(st.resCombo, !recording);
    EnableWindow(st.fpsCombo, !recording);
    EnableWindow(st.qualitySlider, !recording);
    EnableWindow(st.cursorCheck, !recording);
    EnableWindow(st.cueCheck, !recording);
    EnableWindow(st.minOnRecCheck, !recording);
    EnableWindow(st.startupCheck, !recording);
    EnableWindow(st.replayCheck, !recording);
    EnableWindow(st.replaySecCombo, !recording && replayChecked);
    EnableWindow(st.replayOnlyCheck, !recording && replayChecked);
    EnableWindow(st.hkRecCombo, !recording);
    EnableWindow(st.hkPauseCombo, !recording);
    EnableWindow(st.hkReplayCombo, !recording);
    EnableWindow(st.outputEdit, !recording);
    EnableWindow(st.browseBtn, !recording);

    EnableWindow(st.pauseBtn, recording);
    EnableWindow(st.saveReplayBtn, recording && replayChecked);

    RefreshButtonLabels(st, recording, st.engine.IsPaused());
}

void PostUpdateStatus(UiState& st, const std::wstring& msg) {
    if (st.shuttingDown.load(std::memory_order_acquire)) return;
    {
        std::lock_guard<std::mutex> lock(st.updateMutex);
        st.updateBanner = msg;
    }
    if (st.hwnd && !st.shuttingDown.load(std::memory_order_acquire)) {
        PostMessageW(st.hwnd, kWmUpdateStatus, 0, 0);
    }
}

void JoinUpdateThread(UiState& st) {
    if (st.updateThread.joinable()) {
        st.updateThread.join();
    }
}

void StartSilentAutoUpdateCheck(UiState& st) {
    if (st.updateBusy.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    JoinUpdateThread(st);

    st.updateThread = std::thread([&st]() {
        const UpdateInfo info = CheckForGithubUpdate();
        if (st.shuttingDown.load(std::memory_order_acquire)) {
            st.updateBusy.store(false, std::memory_order_release);
            return;
        }
        if (info.available) {
            const std::wstring verW = Utf8ToWide(info.latestVersion);
            if (st.engine.IsRecording()) {
                {
                    std::lock_guard<std::mutex> lock(st.updateMutex);
                    st.pendingUpdateUrl = info.downloadUrl;
                    st.pendingUpdateVersion = info.latestVersion;
                }
                PostUpdateStatus(st, L"Update v" + verW + L" ready — installs after recording stops.");
                st.updateBusy.store(false, std::memory_order_release);
                return;
            }
            PostUpdateStatus(st, L"Downloading RecBai v" + verW + L"...");
            std::string err;
            if (DownloadAndInstallUpdate(info.downloadUrl, err)) {
                PostUpdateStatus(st, L"Installing RecBai v" + verW + L" and restarting...");
                if (!st.shuttingDown.load(std::memory_order_acquire)) {
                    PostMessageW(st.hwnd, kWmApplyUpdateExit, 0, 0);
                }
            }
        }
        st.updateBusy.store(false, std::memory_order_release);
    });
}

void ApplyPendingUpdateIfAny(UiState& st) {
    std::string url, ver;
    {
        std::lock_guard<std::mutex> lock(st.updateMutex);
        url = std::move(st.pendingUpdateUrl);
        ver = std::move(st.pendingUpdateVersion);
    }
    if (url.empty() || st.updateBusy.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    JoinUpdateThread(st);

    st.updateThread = std::thread([&st, url, ver]() {
        PostUpdateStatus(st, L"Installing RecBai v" + Utf8ToWide(ver) + L" and restarting...");
        std::string err;
        if (DownloadAndInstallUpdate(url, err)) {
            if (!st.shuttingDown.load(std::memory_order_acquire)) {
                PostMessageW(st.hwnd, kWmApplyUpdateExit, 0, 0);
            }
        }
        st.updateBusy.store(false, std::memory_order_release);
    });
}

void PopulateWindowList(UiState& st) {
    SendMessageW(st.windowCombo, CB_RESETCONTENT, 0, 0);
    st.windows = ListCapturableWindows();
    for (const auto& w : st.windows) {
        if (w.hwnd == st.hwnd) continue;
        SendMessageW(st.windowCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(w.title.c_str()));
    }
    if (SendMessageW(st.windowCombo, CB_GETCOUNT, 0, 0) > 0) {
        SendMessageW(st.windowCombo, CB_SETCURSEL, 0, 0);
    }
}

void ToggleRecording(UiState& st) {
    if (st.engine.IsRecording()) {
        KillTimer(st.hwnd, kStatsTimerId);
        st.engine.Stop();
        PlayCueBeepAsync(st.settings.audioCue, 520, 90);
        UpdateControlEnabledState(st, false);
        const auto stats = st.engine.GetStats();
        st.timerText = L"IDLE  00:00:00";
        st.sysPeak = 0.0f;
        st.micPeak = 0.0f;

        wchar_t msg[256]{};
        std::swprintf(msg, 256, L"%ls  •  %.2f MB  •  Drops: %llu",
                      stats.statusText.c_str(),
                      static_cast<double>(stats.bytesWritten) / (1024.0 * 1024.0),
                      static_cast<unsigned long long>(stats.videoDrops));
        st.telemetryText = msg;
        SetWindowTextW(st.statusLabel, msg);
        InvalidateLiveRegions(st.hwnd);

        st.wasRecording = false;
        const std::wstring nextFile = MakeTimestampedPath(
            st.settings.outputDir, L"RecBai", SelectedFormat(st), SelectedCodec(st));
        SetWindowTextW(st.outputEdit, nextFile.c_str());

        if (st.autoMinimizedForRec) {
            st.autoMinimizedForRec = false;
            ShowWindow(st.hwnd, SW_RESTORE);
        }
        ApplyPendingUpdateIfAny(st);
        return;
    }

    st.settings = ReadSettingsFromUi(st);
    SaveAppSettings(st.settings);

    RecorderConfig cfg{};
    if (st.settings.captureMode == 1) {
        cfg.mode = CaptureMode::Game;
    } else if (st.settings.captureMode == 2) {
        cfg.mode = CaptureMode::Window;
        if (SendMessageW(st.windowCombo, CB_GETCURSEL, 0, 0) >= 0) {
            cfg.targetWindow = FindWindowByTitleSubstring(GetControlText(st.windowCombo));
        }
        if (!cfg.targetWindow) {
            SetWindowTextW(st.statusLabel, L"Pick a window first (click Refresh).");
            return;
        }
    } else {
        cfg.mode = CaptureMode::Fullscreen;
    }

    cfg.codec = SelectedCodec(st);
    if (st.settings.resolution == 1) {
        cfg.outWidth = 1920; cfg.outHeight = 1080;
    } else if (st.settings.resolution == 2) {
        cfg.outWidth = 1280; cfg.outHeight = 720;
    } else if (st.settings.resolution == 3) {
        cfg.outWidth = 854;  cfg.outHeight = 480;
    }

    cfg.fps = (st.settings.fpsIndex == 0) ? 30u : (st.settings.fpsIndex == 2) ? 120u : 60u;
    cfg.rateControl = RateControlMode::CQP;
    cfg.qp = QualityPercentToQp(st.settings.qualityPercent);
    cfg.bitrateKbps = 15000;

    cfg.enableSystemAudio = (st.settings.audioQualityPreset > 0);
    cfg.enableMic = st.settings.enableMic;
    cfg.audioBitrateKbps = AudioPresetToBitrate(st.settings.audioQualityPreset);
    cfg.systemVolume = static_cast<float>(st.settings.systemVolumePct) / 100.0f;
    cfg.micVolume = static_cast<float>(st.settings.micVolumePct) / 100.0f;

    cfg.captureCursor = st.settings.captureCursor;
    cfg.writeRecordingFile = !(st.settings.replayEnabled && st.settings.replayOnlyMode);
    cfg.enableReplayBuffer = st.settings.replayEnabled;
    cfg.replaySeconds = (st.settings.replaySecondsIndex == 0) ? 30u
                      : (st.settings.replaySecondsIndex == 2) ? 120u : 60u;

    std::wstring outW = GetControlText(st.outputEdit);
    if (outW.empty()) {
        outW = MakeTimestampedPath(st.settings.outputDir, L"RecBai", st.settings.outputFormat, cfg.codec);
        SetWindowTextW(st.outputEdit, outW.c_str());
    }
    const std::wstring outDir = ExtractDirectory(outW);
    if (!outDir.empty()) CreateDirectoryW(outDir.c_str(), nullptr);
    cfg.outputPath = WideToUtf8(outW);

    if (st.engine.Start(cfg)) {
        st.wasRecording = true;
        SetTimer(st.hwnd, kStatsTimerId, 100, nullptr);
        PlayCueBeepAsync(st.settings.audioCue, 880, 75);
        UpdateControlEnabledState(st, true);
        st.timerText = L"● REC  00:00:00";
        st.telemetryText = L"Starting capture...";
        SetWindowTextW(st.statusLabel, L"Recording in progress...");
        InvalidateLiveRegions(st.hwnd);

        if (st.settings.minimizeOnRecord && IsWindowVisible(st.hwnd)) {
            st.autoMinimizedForRec = true;
            ShowWindow(st.hwnd, SW_HIDE);
        }
    }
}

void HandlePauseToggle(UiState& st) {
    if (!st.engine.IsRecording()) return;
    const bool nowPaused = st.engine.TogglePause();
    PlayCueBeepAsync(st.settings.audioCue, nowPaused ? 620 : 780, 60);
    RefreshButtonLabels(st, true, nowPaused);
    InvalidateLiveRegions(st.hwnd);
}

void HandleSaveReplay(UiState& st) {
    if (!st.engine.IsRecording() || !st.settings.replayEnabled) return;
    const std::wstring clipPath = MakeTimestampedPath(
        st.settings.outputDir, L"RecBai_Clip", SelectedFormat(st), SelectedCodec(st));
    if (st.engine.SaveReplay(WideToUtf8(clipPath))) {
        PlayCueBeepAsync(st.settings.audioCue, 980, 55, true);
        SetWindowTextW(st.statusLabel, (L"Saved Clip: " + clipPath).c_str());
    } else {
        SetWindowTextW(st.statusLabel, L"Clip buffer is warming up (wait 2 seconds).");
    }
}

void BrowseOutputFile(UiState& st) {
    wchar_t fileBuf[MAX_PATH]{};
    const std::wstring current = GetControlText(st.outputEdit);
    if (!current.empty() && current.size() < MAX_PATH) {
        wcscpy_s(fileBuf, current.c_str());
    }

    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = st.hwnd;
    ofn.lpstrFile = fileBuf;
    ofn.nMaxFile = MAX_PATH;
#ifdef FR_ENABLE_FFMPEG
    ofn.lpstrFilter = L"MP4 Video (*.mp4)\0*.mp4\0Matroska Video (*.mkv)\0*.mkv\0All Files (*.*)\0*.*\0";
    ofn.lpstrDefExt = (SelectedFormat(st) == 0) ? L"mp4" : L"mkv";
#else
    ofn.lpstrFilter = L"HEVC Bitstream (*.hevc)\0*.hevc\0H.264 Bitstream (*.h264)\0*.h264\0All Files (*.*)\0*.*\0";
    ofn.lpstrDefExt = L"hevc";
#endif
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;

    if (GetSaveFileNameW(&ofn)) {
        SetWindowTextW(st.outputEdit, fileBuf);
        st.settings.outputDir = ExtractDirectory(fileBuf);
        SaveAppSettings(st.settings);
    }
}

void AddTrayIcon(UiState& st) {
    if (st.trayAdded) return;
    st.trayIcon.cbSize = sizeof(st.trayIcon);
    st.trayIcon.hWnd = st.hwnd;
    st.trayIcon.uID = 1;
    st.trayIcon.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    st.trayIcon.uCallbackMessage = kWmTrayIcon;
    st.trayIcon.hIcon = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(101));
    if (!st.trayIcon.hIcon) st.trayIcon.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wcscpy_s(st.trayIcon.szTip, L"RecBai — Zero-Copy GPU Recorder (F9)");
    if (Shell_NotifyIconW(NIM_ADD, &st.trayIcon)) {
        st.trayAdded = true;
    }
}

void RemoveTrayIcon(UiState& st) {
    if (st.trayAdded) {
        Shell_NotifyIconW(NIM_DELETE, &st.trayIcon);
        st.trayAdded = false;
    }
}

void PopulateHotkeyCombo(HWND combo, UINT selectedVk) {
    for (UINT vk = VK_F6; vk <= VK_F12; ++vk) {
        SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(HotkeyName(vk)));
    }
    SendMessageW(combo, CB_SETCURSEL, VkToIndex(selectedVk), 0);
}

void PaintMainWindow(HWND hwnd, UiState& st) {
    PAINTSTRUCT ps{};
    HDC hdcScreen = BeginPaint(hwnd, &ps);

    RECT clientRc{};
    GetClientRect(hwnd, &clientRc);
    const int cw = clientRc.right - clientRc.left;
    const int ch = clientRc.bottom - clientRc.top;

    // Reuse cached GDI double-buffer bitmap (zero per-repaint bitmap allocations during recording).
    if (!st.backDc || !st.backBmp || st.backW != cw || st.backH != ch) {
        if (st.backDc) {
            if (st.backOldBmp) SelectObject(st.backDc, st.backOldBmp);
            if (st.backBmp) DeleteObject(st.backBmp);
            DeleteDC(st.backDc);
        }
        st.backDc = CreateCompatibleDC(hdcScreen);
        st.backBmp = CreateCompatibleBitmap(hdcScreen, cw, ch);
        st.backOldBmp = SelectObject(st.backDc, st.backBmp);
        st.backW = cw;
        st.backH = ch;
    }
    HDC hdc = st.backDc;

    FillRect(hdc, &clientRc, st.bgBrush);
    SetBkMode(hdc, TRANSPARENT);

    // Rounded outer frame border matching SetWindowRgn
    HPEN borderPen = CreatePen(PS_SOLID, 1, kColCardBorder);
    HGDIOBJ oldNullBr = SelectObject(hdc, GetStockObject(NULL_BRUSH));
    HGDIOBJ oldBPen = SelectObject(hdc, borderPen);
    RoundRect(hdc, 0, 0, cw, ch, kWindowRadius, kWindowRadius);
    SelectObject(hdc, oldNullBr);
    SelectObject(hdc, oldBPen);
    DeleteObject(borderPen);

    // 1. Brand Header (Clickable Logo + "RecBai vX.Y.Z" + GPU Pill)
    HGDIOBJ oldFont = SelectObject(hdc, st.brandFont);
    SetTextColor(hdc, kColText);
    RECT brandRc{50, 10, 126, 38};
    DrawTextW(hdc, L"RecBai", -1, &brandRc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    SelectObject(hdc, st.smallFont);
    SetTextColor(hdc, kColMuted);
    const std::wstring verStr = L"v" + Utf8ToWide(kAppVersion);
    RECT verRc{118, 14, 174, 38};
    DrawTextW(hdc, verStr.c_str(), -1, &verRc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    RECT pillRc{178, 12, kClientWidth - 82, 36};
    DrawRoundedRect(hdc, pillRc, 12, kColCard, kColCardBorder);
    SetTextColor(hdc, kColText);
    RECT pillTxt = pillRc;
    pillTxt.left += 10;
    pillTxt.right -= 10;
    DrawTextW(hdc, st.gpuPillText.c_str(), -1, &pillTxt, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

    // 2. Unified Timer + Telemetry Card
    RECT timerCard{16, 46, kClientWidth - 16, 100};
    DrawRoundedRect(hdc, timerCard, 12, kColCard, kColCardBorder);

    SelectObject(hdc, st.timerFont);
    const bool rec = st.engine.IsRecording();
    const bool paused = st.engine.IsPaused();
    SetTextColor(hdc, !rec ? kColMuted : (paused ? kColPausedAmber : kColRecRed));
    RECT tLeft{30, 52, 240, 94};
    DrawTextW(hdc, st.timerText.c_str(), -1, &tLeft, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    SelectObject(hdc, st.smallFont);
    SetTextColor(hdc, kColMuted);
    RECT tRight{240, 52, kClientWidth - 30, 94};
    DrawTextW(hdc, st.telemetryText.c_str(), -1, &tRight, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

    // 3. Capture & Video Quality Card
    RECT capCard{16, 110, kClientWidth - 16, 224};
    DrawRoundedRect(hdc, capCard, 12, kColCard, kColCardBorder);

    // 4. Audio Mixer & VU Meters Card
    RECT audCard{16, 234, kClientWidth - 16, 322};
    DrawRoundedRect(hdc, audCard, 12, kColCard, kColCardBorder);

    DrawVuMeterBar(hdc, RECT{96, 304, 244, 312}, st.sysPeak);
    DrawVuMeterBar(hdc, RECT{322, 304, 476, 312}, st.micPeak);

    // 5. Advanced Card
    if (st.settings.showAdvanced) {
        RECT advCard{16, 398, kClientWidth - 16, 608};
        DrawRoundedRect(hdc, advCard, 12, kColCard, kColCardBorder);
    }

    SelectObject(hdc, oldFont);
    BitBlt(hdcScreen, 0, 0, cw, ch, hdc, 0, 0, SRCCOPY);
    EndPaint(hwnd, &ps);
}

void DrawOwnerButton(const DRAWITEMSTRUCT* dis, const UiState& st) {
    if (!dis) return;
    HDC hdc = dis->hDC;
    const RECT& rc = dis->rcItem;
    const bool disabled = (dis->itemState & ODS_DISABLED) != 0;
    const bool pressed = (dis->itemState & ODS_SELECTED) != 0;
    const bool isPrimary = (dis->CtlID == kIdRecordBtn);

    COLORREF fill = kColBtnBg;
    COLORREF border = kColBtnBorder;
    COLORREF txt = disabled ? kColDisabledText : kColText;

    if (isPrimary) {
        const bool rec = st.engine.IsRecording();
        fill = rec ? kColAccentRedDark : kColAccentRed;
        if (pressed) fill = kColAccentRedDark;
        border = fill;
    } else if (disabled) {
        fill = kColBtnDisabled;
        border = kColCardBorder;
    } else if (dis->CtlID == kIdCloseBtn) {
        fill = pressed ? kColAccentRedDark : kColCard;
        border = kColCardBorder;
    } else if (dis->CtlID == kIdMinBtn || dis->CtlID == kIdLogoBtn) {
        fill = pressed ? kColSurface : kColCard;
        border = kColCardBorder;
    } else if (pressed) {
        fill = kColSurface;
    }

    const bool insideCard = (dis->CtlID == kIdRefreshBtn || dis->CtlID == kIdSaveReplayBtn || dis->CtlID == kIdBrowseBtn);
    FillRect(hdc, &rc, insideCard ? st.cardBrush : st.bgBrush);
    DrawRoundedRect(hdc, rc, 8, fill, border);

    if (dis->CtlID == kIdLogoBtn && st.logoIcon) {
        const int ix = rc.left + ((rc.right - rc.left) - 20) / 2;
        const int iy = rc.top + ((rc.bottom - rc.top) - 20) / 2;
        DrawIconEx(hdc, ix, iy, st.logoIcon, 20, 20, 0, nullptr, DI_NORMAL);
        return;
    }

    wchar_t text[64]{};
    GetWindowTextW(dis->hwndItem, text, 64);
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, txt);
    HGDIOBJ oldFont = SelectObject(hdc, isPrimary ? st.boldFont : st.font);
    RECT txtRc = rc;
    DrawTextW(hdc, text, -1, &txtRc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(hdc, oldFont);
}

LRESULT HandleSliderCustomDraw(LPNMCUSTOMDRAW cd, HWND slider, COLORREF accent) {
    if (cd->dwDrawStage == CDDS_PREPAINT) {
        return CDRF_NOTIFYITEMDRAW;
    }
    if (cd->dwDrawStage == CDDS_ITEMPREPAINT) {
        if (cd->dwItemSpec == TBCD_CHANNEL) {
            RECT r = cd->rc;
            const int mid = (r.top + r.bottom) / 2;
            RECT track{r.left, mid - 3, r.right, mid + 3};
            DrawRoundedRect(cd->hdc, track, 4, kColMeterBg, kColCardBorder);

            // Query exact thumb pixel rect so the colored fill always stops dead-center under the thumb.
            RECT thumbRc{};
            SendMessageW(slider, TBM_GETTHUMBRECT, 0, reinterpret_cast<LPARAM>(&thumbRc));
            const int thumbCenterX = std::clamp(
                static_cast<int>((thumbRc.left + thumbRc.right) / 2),
                static_cast<int>(track.left),
                static_cast<int>(track.right));
            if (thumbCenterX > track.left + 2) {
                RECT filled{track.left, track.top, thumbCenterX, track.bottom};
                DrawRoundedRect(cd->hdc, filled, 4, accent, accent);
            }
            return CDRF_SKIPDEFAULT;
        }
        if (cd->dwItemSpec == TBCD_THUMB) {
            RECT r = cd->rc;
            DrawRoundedRect(cd->hdc, r, 6, kColText, kColCardBorder);
            return CDRF_SKIPDEFAULT;
        }
    }
    return CDRF_DODEFAULT;
}

void CreateChildControls(UiState& st, HINSTANCE hInst) {
    st.settings = LoadAppSettings();
    st.bgBrush = CreateSolidBrush(kColBg);
    st.cardBrush = CreateSolidBrush(kColCard);
    st.surfaceBrush = CreateSolidBrush(kColSurface);

    NONCLIENTMETRICSW ncm{};
    ncm.cbSize = sizeof(ncm);
    if (SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0)) {
        st.font = CreateFontIndirectW(&ncm.lfMessageFont);
        ncm.lfMessageFont.lfWeight = FW_SEMIBOLD;
        st.boldFont = CreateFontIndirectW(&ncm.lfMessageFont);
    }
    st.brandFont = CreateFontW(-20, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                               DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                               CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    st.timerFont = CreateFontW(-22, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                               DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                               CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    st.smallFont = CreateFontW(-13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                               DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                               CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");

    auto setFont = [&](HWND h, HFONT f) {
        if (f) SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(f), TRUE);
    };

    auto makeLabel = [&](const wchar_t* text, int x, int y, int w, int h, int id = 0, HFONT f = nullptr, bool adv = false) {
        HWND lbl = CreateWindowExW(0, L"STATIC", text, WS_CHILD | WS_VISIBLE | SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX,
                                   x, y, w, h, st.hwnd,
                                   reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), hInst, nullptr);
        setFont(lbl, f ? f : st.font);
        if (adv) st.advControls.push_back(lbl);
        return lbl;
    };

    auto makeCombo = [&](int x, int y, int w, int h, int id, bool adv = false) {
        HWND cb = CreateWindowExW(0, L"COMBOBOX", nullptr,
                                  WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP,
                                  x, y, w, h, st.hwnd,
                                  reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), hInst, nullptr);
        setFont(cb, st.font);
        SetWindowTheme(cb, L"DarkMode_CFD", nullptr);
        if (adv) st.advControls.push_back(cb);
        return cb;
    };

    auto makeOwnerButton = [&](const wchar_t* text, int x, int y, int w, int h, int id, bool adv = false) {
        HWND btn = CreateWindowExW(0, L"BUTTON", text,
                                   WS_CHILD | WS_VISIBLE | BS_OWNERDRAW | WS_TABSTOP,
                                   x, y, w, h, st.hwnd,
                                   reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), hInst, nullptr);
        setFont(btn, st.font);
        if (adv) st.advControls.push_back(btn);
        return btn;
    };

    auto makeCheck = [&](const wchar_t* text, int x, int y, int w, int h, int id, bool checked, bool adv = false) {
        HWND chk = CreateWindowExW(0, L"BUTTON", text,
                                   WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX | WS_TABSTOP,
                                   x, y, w, h, st.hwnd,
                                   reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), hInst, nullptr);
        setFont(chk, st.font);
        SetWindowTheme(chk, L"", L"");
        SendMessageW(chk, BM_SETCHECK, checked ? BST_CHECKED : BST_UNCHECKED, 0);
        if (adv) st.advControls.push_back(chk);
        return chk;
    };

    auto makeSlider = [&](int x, int y, int w, int h, int id, int minV, int maxV, int pos, bool adv = false) {
        HWND sl = CreateWindowExW(0, TRACKBAR_CLASSW, nullptr,
                                  WS_CHILD | WS_VISIBLE | TBS_HORZ | TBS_NOTICKS | WS_TABSTOP,
                                  x, y, w, h, st.hwnd,
                                  reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), hInst, nullptr);
        SendMessageW(sl, TBM_SETRANGE, TRUE, MAKELPARAM(minV, maxV));
        SendMessageW(sl, TBM_SETPOS, TRUE, pos);
        if (adv) st.advControls.push_back(sl);
        return sl;
    };

    // Load app icons (20px for header logo button, 32px for About window)
    st.logoIcon = static_cast<HICON>(LoadImageW(hInst, MAKEINTRESOURCEW(101), IMAGE_ICON, 20, 20, LR_DEFAULTCOLOR));
    st.logoIconLarge = static_cast<HICON>(LoadImageW(hInst, MAKEINTRESOURCEW(101), IMAGE_ICON, 32, 32, LR_DEFAULTCOLOR));

    // Custom Borderless Header Clickable Logo + Min/Close Buttons
    st.logoBtn = makeOwnerButton(L"", 16, 10, 28, 28, kIdLogoBtn);
    st.minBtn = makeOwnerButton(L"—", kClientWidth - 74, 11, 28, 26, kIdMinBtn);
    st.closeBtn = makeOwnerButton(L"✕", kClientWidth - 42, 11, 28, 26, kIdCloseBtn);

    // ===== CARD 2: RECORDING SOURCE & VIDEO QUALITY =====
    makeLabel(L"Record:", 28, 122, 64, 24);
    st.modeCombo = makeCombo(96, 122, 382, 120, kIdModeCombo);
    SendMessageW(st.modeCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Entire Screen"));
    SendMessageW(st.modeCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Active Game (Auto)"));
    SendMessageW(st.modeCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Specific Window"));
    SendMessageW(st.modeCombo, CB_SETCURSEL, st.settings.captureMode, 0);

    makeLabel(L"Window:", 28, 154, 64, 24);
    st.windowCombo = makeCombo(96, 154, 308, 180, kIdWindowCombo);
    st.refreshBtn = makeOwnerButton(L"Refresh", 410, 154, 68, 24, kIdRefreshBtn);

    makeLabel(L"Quality:", 28, 188, 64, 24);
    st.videoQualCombo = makeCombo(96, 188, 214, 140, kIdVideoQualCombo);
    SendMessageW(st.videoQualCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Low (45% • Tiny File)"));
    SendMessageW(st.videoQualCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Medium (65% • Balanced)"));
    SendMessageW(st.videoQualCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"High (80% • Sharp & Small)"));
    SendMessageW(st.videoQualCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Ultra (100% • Best)"));
    SendMessageW(st.videoQualCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Custom % (More)"));
    SendMessageW(st.videoQualCombo, CB_SETCURSEL, st.settings.videoQualityPreset, 0);

    makeLabel(L"File:", 324, 188, 42, 24);
    st.formatCombo = makeCombo(370, 188, 108, 100, kIdFormatCombo);
    SendMessageW(st.formatCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"MP4 (Default)"));
    SendMessageW(st.formatCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"MKV (Safe)"));
    SendMessageW(st.formatCombo, CB_SETCURSEL, st.settings.outputFormat, 0);

    // ===== CARD 3: AUDIO MIXER & VU METERS =====
    makeLabel(L"Sound:", 28, 246, 64, 24);
    st.audioQualCombo = makeCombo(96, 246, 214, 140, kIdAudioQualCombo);
    SendMessageW(st.audioQualCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Off (Mute Game)"));
    SendMessageW(st.audioQualCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Low Sound (Small)"));
    SendMessageW(st.audioQualCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Medium Sound"));
    SendMessageW(st.audioQualCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"High Sound (Crisp)"));
    SendMessageW(st.audioQualCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Ultra Sound (Studio)"));
    SendMessageW(st.audioQualCombo, CB_SETCURSEL, st.settings.audioQualityPreset, 0);

    st.micCheck = makeCheck(L"Record Mic", 322, 247, 156, 22, kIdMicCheck, st.settings.enableMic);

    makeLabel(L"Game Vol:", 28, 278, 64, 22);
    st.sysVolSlider = makeSlider(94, 277, 114, 24, kIdSysVolSlider, 0, 150, st.settings.systemVolumePct);
    st.sysVolVal = makeLabel(L"100%", 210, 278, 36, 22, kIdSysVolVal);

    makeLabel(L"Mic Vol:", 262, 278, 54, 22);
    st.micVolSlider = makeSlider(318, 277, 118, 24, kIdMicVolSlider, 0, 150, st.settings.micVolumePct);
    st.micVolVal = makeLabel(L"100%", 440, 278, 38, 22, kIdMicVolVal);
    UpdateVolumeLabels(st);

    // ===== PRIMARY ACTION BAR =====
    st.recordBtn = makeOwnerButton(L"● Start Recording (F9)", 16, 334, 194, 38, kIdRecordBtn);
    st.pauseBtn = makeOwnerButton(L"Pause (F10)", 218, 334, 100, 38, kIdPauseBtn);
    st.openDirBtn = makeOwnerButton(L"Videos", 326, 334, 72, 38, kIdOpenDirBtn);
    st.toggleAdvBtn = makeOwnerButton(L"More ▾", 406, 334, 86, 38, kIdToggleAdvBtn);

    st.statusLabel = makeLabel(L"Ready — Videos save automatically to Videos\\RecBai.", 18, 378, 474, 20, kIdStatusLabel, st.smallFont);

    // ===== CARD 4: MORE / ADVANCED PANEL =====
    makeLabel(L"Encoder:", 28, 410, 56, 24, 0, nullptr, true);
    st.codecCombo = makeCombo(86, 410, 116, 100, kIdCodecCombo, true);
    SendMessageW(st.codecCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"HEVC (Sharp)"));
    SendMessageW(st.codecCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"H.264 (Classic)"));
    SendMessageW(st.codecCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"AV1 (Newest)"));
    // 0 = HEVC (Default), 1 = H.264, 2 = AV1
    SendMessageW(st.codecCombo, CB_SETCURSEL, st.settings.codec, 0);

    makeLabel(L"Size:", 212, 410, 34, 24, 0, nullptr, true);
    st.resCombo = makeCombo(248, 410, 114, 120, kIdResCombo, true);
    SendMessageW(st.resCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Original"));
    SendMessageW(st.resCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"1080p HD"));
    SendMessageW(st.resCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"720p HD"));
    SendMessageW(st.resCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"480p Small"));
    SendMessageW(st.resCombo, CB_SETCURSEL, st.settings.resolution, 0);

    makeLabel(L"FPS:", 372, 410, 30, 24, 0, nullptr, true);
    st.fpsCombo = makeCombo(406, 410, 72, 100, kIdFpsCombo, true);
    SendMessageW(st.fpsCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"30"));
    SendMessageW(st.fpsCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"60"));
    SendMessageW(st.fpsCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"120"));
    SendMessageW(st.fpsCombo, CB_SETCURSEL, st.settings.fpsIndex, 0);

    // Intuitive Video Quality % Slider (10% .. 100%) + Instant Clip toggle
    makeLabel(L"Quality:", 28, 444, 56, 24, 0, nullptr, true);
    st.qualitySlider = makeSlider(86, 443, 152, 24, kIdQualitySlider, 10, 100, st.settings.qualityPercent, true);
    st.qualityValLabel = makeLabel(L"80%", 244, 444, 42, 24, kIdQualityValLabel, st.boldFont, true);
    UpdateQualityLabel(st);

    st.replayCheck = makeCheck(L"Clips:", 300, 445, 62, 22, kIdReplayCheck, st.settings.replayEnabled, true);
    st.replaySecCombo = makeCombo(366, 444, 112, 100, kIdReplaySecCombo, true);
    SendMessageW(st.replaySecCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Last 30 sec"));
    SendMessageW(st.replaySecCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Last 60 sec"));
    SendMessageW(st.replaySecCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Last 120 sec"));
    SendMessageW(st.replaySecCombo, CB_SETCURSEL, st.settings.replaySecondsIndex, 0);

    st.cursorCheck = makeCheck(L"Cursor", 28, 478, 68, 22, kIdCursorCheck, st.settings.captureCursor, true);
    st.cueCheck = makeCheck(L"Beep", 102, 478, 60, 22, kIdCueCheck, st.settings.audioCue, true);
    st.minOnRecCheck = makeCheck(L"Hide on Record", 170, 478, 126, 22, kIdMinOnRecCheck, st.settings.minimizeOnRecord, true);
    st.startupCheck = makeCheck(L"Start with Windows", 304, 478, 174, 22, kIdStartupCheck, st.settings.launchWithWindows, true);

    st.replayOnlyCheck = makeCheck(L"Clips Only (Save Disk Space)", 28, 510, 266, 22, kIdReplayOnlyCheck, st.settings.replayOnlyMode, true);
    st.saveReplayBtn = makeOwnerButton(L"Save Clip (F8)", 318, 507, 160, 28, kIdSaveReplayBtn, true);

    makeLabel(L"Rec Key:", 28, 542, 60, 24, 0, nullptr, true);
    st.hkRecCombo = makeCombo(92, 542, 66, 140, kIdHkRecCombo, true);
    PopulateHotkeyCombo(st.hkRecCombo, st.settings.hotkeyRecord);

    makeLabel(L"Pause:", 174, 542, 48, 24, 0, nullptr, true);
    st.hkPauseCombo = makeCombo(226, 542, 66, 140, kIdHkPauseCombo, true);
    PopulateHotkeyCombo(st.hkPauseCombo, st.settings.hotkeyPause);

    makeLabel(L"Clip Key:", 310, 542, 58, 24, 0, nullptr, true);
    st.hkReplayCombo = makeCombo(372, 542, 66, 140, kIdHkReplayCombo, true);
    PopulateHotkeyCombo(st.hkReplayCombo, st.settings.hotkeyReplay);

    makeLabel(L"Save To:", 28, 576, 56, 24, 0, nullptr, true);
    const std::wstring defaultOut = MakeTimestampedPath(
        st.settings.outputDir, L"RecBai", st.settings.outputFormat, SelectedCodec(st));
    st.outputEdit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", defaultOut.c_str(),
                                    WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | WS_TABSTOP,
                                    88, 576, 316, 24, st.hwnd,
                                    reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdOutputEdit)), hInst, nullptr);
    setFont(st.outputEdit, st.font);
    st.advControls.push_back(st.outputEdit);
    st.browseBtn = makeOwnerButton(L"Browse", 410, 576, 68, 24, kIdBrowseBtn, true);

    AdapterInfo gpuInfo{};
    if (RecorderEngine::ProbeGpu(0, gpuInfo)) {
        const wchar_t* tag = (gpuInfo.vendor == GpuVendor::Nvidia) ? L"NVENC"
                           : (gpuInfo.vendor == GpuVendor::Amd)    ? L"AMF"
                                                                   : L"HW MFT";
        wchar_t gpuText[256]{};
        std::swprintf(gpuText, 256, L"%ls  •  %ls", gpuInfo.name.c_str(), tag);
        st.gpuPillText = gpuText;
    } else {
        st.gpuPillText = L"D3D11 Probe Failed";
    }

    if (st.settings.videoQualityPreset < 4) {
        ApplyVideoQualityPresetToUi(st, st.settings.videoQualityPreset);
    }

    PopulateWindowList(st);
    RegisterConfiguredHotkeys(st);
    UpdateControlEnabledState(st, false);
    ApplyAdvancedPanelVisibility(st, st.settings.showAdvanced);
}

LRESULT CALLBACK MainWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* st = reinterpret_cast<UiState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

    switch (msg) {
        case WM_CREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            st = static_cast<UiState*>(cs->lpCreateParams);
            st->hwnd = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
            ApplyDarkTitleBarAndMica(hwnd);
            CreateChildControls(*st, cs->hInstance);
            AddTrayIcon(*st);
            StartSilentAutoUpdateCheck(*st);
            return 0;
        }
        case WM_NCHITTEST: {
            POINT pt{static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam))};
            ScreenToClient(hwnd, &pt);
            if (pt.y >= 0 && pt.y < 44 && pt.x > 46 && pt.x < (kClientWidth - 78)) {
                return HTCAPTION;
            }
            return HTCLIENT;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            if (st) {
                PaintMainWindow(hwnd, *st);
                return 0;
            }
            break;
        }
        case WM_DRAWITEM: {
            if (st) {
                DrawOwnerButton(reinterpret_cast<const DRAWITEMSTRUCT*>(lParam), *st);
                return TRUE;
            }
            break;
        }
        case WM_NOTIFY: {
            if (st) {
                auto* hdr = reinterpret_cast<NMHDR*>(lParam);
                if (hdr && hdr->code == NM_CUSTOMDRAW) {
                    if (hdr->hwndFrom == st->sysVolSlider) {
                        return HandleSliderCustomDraw(reinterpret_cast<LPNMCUSTOMDRAW>(lParam), hdr->hwndFrom, kColAccentBlue);
                    }
                    if (hdr->hwndFrom == st->micVolSlider) {
                        return HandleSliderCustomDraw(reinterpret_cast<LPNMCUSTOMDRAW>(lParam), hdr->hwndFrom, kColAccentGreen);
                    }
                    if (hdr->hwndFrom == st->qualitySlider) {
                        return HandleSliderCustomDraw(reinterpret_cast<LPNMCUSTOMDRAW>(lParam), hdr->hwndFrom, kColAccentPurple);
                    }
                }
            }
            break;
        }
        case WM_HSCROLL: {
            if (st) {
                HWND src = reinterpret_cast<HWND>(lParam);
                if (src == st->sysVolSlider || src == st->micVolSlider) {
                    InvalidateRect(src, nullptr, FALSE);
                    UpdateVolumeLabels(*st);
                    const int sysV = static_cast<int>(SendMessageW(st->sysVolSlider, TBM_GETPOS, 0, 0));
                    const int micV = static_cast<int>(SendMessageW(st->micVolSlider, TBM_GETPOS, 0, 0));
                    st->settings.systemVolumePct = sysV;
                    st->settings.micVolumePct = micV;
                    st->engine.SetSystemVolume(static_cast<float>(sysV) / 100.0f);
                    st->engine.SetMicVolume(static_cast<float>(micV) / 100.0f);
                } else if (src == st->qualitySlider && !st->updatingControls) {
                    InvalidateRect(src, nullptr, FALSE);
                    UpdateQualityLabel(*st);
                    st->updatingControls = true;
                    SendMessageW(st->videoQualCombo, CB_SETCURSEL, 4, 0);
                    st->updatingControls = false;
                    st->settings = ReadSettingsFromUi(*st);
                    SaveAppSettings(st->settings);
                }
            }
            return 0;
        }
        case WM_CTLCOLORSTATIC: {
            if (st && st->cardBrush) {
                HDC hdc = reinterpret_cast<HDC>(wParam);
                HWND ctrl = reinterpret_cast<HWND>(lParam);
                if (ctrl == st->statusLabel) {
                    SetTextColor(hdc, kColMuted);
                    SetBkColor(hdc, kColBg);
                    return reinterpret_cast<LRESULT>(st->bgBrush);
                }
                SetTextColor(hdc, kColText);
                SetBkColor(hdc, kColCard);
                return reinterpret_cast<LRESULT>(st->cardBrush);
            }
            break;
        }
        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORLISTBOX: {
            if (st && st->surfaceBrush) {
                HDC hdc = reinterpret_cast<HDC>(wParam);
                SetTextColor(hdc, kColText);
                SetBkColor(hdc, kColSurface);
                return reinterpret_cast<LRESULT>(st->surfaceBrush);
            }
            break;
        }
        case WM_CTLCOLORBTN: {
            if (st && st->cardBrush) {
                HDC hdc = reinterpret_cast<HDC>(wParam);
                SetTextColor(hdc, kColText);
                SetBkColor(hdc, kColCard);
                return reinterpret_cast<LRESULT>(st->cardBrush);
            }
            break;
        }
        case WM_COMMAND: {
            if (!st || st->updatingControls) break;
            const int id = LOWORD(wParam);
            const int code = HIWORD(wParam);
            if (id == kIdLogoBtn && code == BN_CLICKED) {
                ShowAboutWindow(*st);
                return 0;
            } else if (id == kIdMinBtn && code == BN_CLICKED) {
                ShowWindow(hwnd, SW_HIDE);
                return 0;
            } else if (id == kIdCloseBtn && code == BN_CLICKED) {
                PostMessageW(hwnd, WM_CLOSE, 0, 0);
                return 0;
            } else if (id == kIdRecordBtn && code == BN_CLICKED) {
                ToggleRecording(*st);
            } else if (id == kIdPauseBtn && code == BN_CLICKED) {
                HandlePauseToggle(*st);
            } else if (id == kIdSaveReplayBtn && code == BN_CLICKED) {
                HandleSaveReplay(*st);
            } else if (id == kIdRefreshBtn && code == BN_CLICKED) {
                PopulateWindowList(*st);
            } else if (id == kIdBrowseBtn && code == BN_CLICKED) {
                BrowseOutputFile(*st);
            } else if (id == kIdToggleAdvBtn && code == BN_CLICKED) {
                ApplyAdvancedPanelVisibility(*st, !st->settings.showAdvanced);
                SaveAppSettings(st->settings);
            } else if (id == kIdOpenDirBtn && code == BN_CLICKED) {
                std::wstring dir = ExtractDirectory(GetControlText(st->outputEdit));
                if (dir.empty()) dir = GetDefaultVideosDir();
                CreateDirectoryW(dir.c_str(), nullptr);
                ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            } else if (id == kIdStartupCheck && code == BN_CLICKED) {
                const bool on = (SendMessageW(st->startupCheck, BM_GETCHECK, 0, 0) == BST_CHECKED);
                st->settings.launchWithWindows = on;
                SetLaunchWithWindows(on);
                SaveAppSettings(st->settings);
            } else if (id == kIdVideoQualCombo && code == CBN_SELCHANGE) {
                const int preset = static_cast<int>(SendMessageW(st->videoQualCombo, CB_GETCURSEL, 0, 0));
                if (preset < 4) {
                    ApplyVideoQualityPresetToUi(*st, preset);
                } else {
                    st->settings.videoQualityPreset = 4;
                    if (!st->settings.showAdvanced) ApplyAdvancedPanelVisibility(*st, true);
                }
                SaveAppSettings(st->settings);
            } else if ((id == kIdAudioQualCombo || id == kIdMicCheck) &&
                       (code == CBN_SELCHANGE || code == BN_CLICKED)) {
                st->settings = ReadSettingsFromUi(*st);
                UpdateControlEnabledState(*st, st->engine.IsRecording());
                SaveAppSettings(st->settings);
            } else if ((id == kIdFormatCombo || id == kIdCodecCombo) &&
                       code == CBN_SELCHANGE && !st->engine.IsRecording()) {
                st->settings = ReadSettingsFromUi(*st);
                const std::wstring defName = MakeTimestampedPath(
                    st->settings.outputDir, L"RecBai", SelectedFormat(*st), SelectedCodec(*st));
                SetWindowTextW(st->outputEdit, defName.c_str());
                SaveAppSettings(st->settings);
            } else if ((id == kIdResCombo || id == kIdFpsCombo) && code == CBN_SELCHANGE) {
                st->updatingControls = true;
                SendMessageW(st->videoQualCombo, CB_SETCURSEL, 4, 0);
                st->updatingControls = false;
                st->settings = ReadSettingsFromUi(*st);
                SaveAppSettings(st->settings);
            } else if ((id == kIdHkRecCombo || id == kIdHkPauseCombo || id == kIdHkReplayCombo) &&
                       code == CBN_SELCHANGE) {
                st->settings = ReadSettingsFromUi(*st);
                RegisterConfiguredHotkeys(*st);
                RefreshButtonLabels(*st, st->engine.IsRecording(), st->engine.IsPaused());
                SaveAppSettings(st->settings);
            } else if ((id == kIdModeCombo || id == kIdReplayCheck || id == kIdReplaySecCombo) &&
                       (code == CBN_SELCHANGE || code == BN_CLICKED)) {
                st->settings = ReadSettingsFromUi(*st);
                UpdateControlEnabledState(*st, st->engine.IsRecording());
                SaveAppSettings(st->settings);
            } else if ((id == kIdCursorCheck || id == kIdCueCheck ||
                        id == kIdMinOnRecCheck || id == kIdReplayOnlyCheck) &&
                       code == BN_CLICKED) {
                st->settings = ReadSettingsFromUi(*st);
                SaveAppSettings(st->settings);
            }
            return 0;
        }
        case WM_HOTKEY: {
            if (!st) break;
            const int hkId = static_cast<int>(wParam);
            if (hkId == kHotkeyIdRecord) ToggleRecording(*st);
            else if (hkId == kHotkeyIdPause) HandlePauseToggle(*st);
            else if (hkId == kHotkeyIdReplay) HandleSaveReplay(*st);
            return 0;
        }
        case kWmUpdateStatus: {
            if (st && !st->engine.IsRecording()) {
                std::wstring text;
                {
                    std::lock_guard<std::mutex> lock(st->updateMutex);
                    text = st->updateBanner;
                }
                SetWindowTextW(st->statusLabel, text.c_str());
            }
            return 0;
        }
        case kWmApplyUpdateExit: {
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
            return 0;
        }
        case WM_TIMER: {
            if (st && wParam == kStatsTimerId) {
                const auto stats = st->engine.GetStats();
                if (stats.recording) {
                    const int totalSec = static_cast<int>(stats.elapsedSec);
                    const int hrs = totalSec / 3600;
                    const int mins = (totalSec % 3600) / 60;
                    const int secs = totalSec % 60;

                    wchar_t timerBuf[64]{};
                    std::swprintf(timerBuf, 64, L"%ls  %02d:%02d:%02d",
                                  stats.paused ? L"PAUSED" : L"● REC", hrs, mins, secs);
                    st->timerText = timerBuf;

                    wchar_t telBuf[128]{};
                    if (stats.replayActive) {
                        std::swprintf(telBuf, 128, L"%.1f FPS  •  %.1f MB  •  RAM %.1f MB",
                                      stats.avgFps,
                                      static_cast<double>(stats.bytesWritten) / (1024.0 * 1024.0),
                                      static_cast<double>(stats.replayBytes) / (1024.0 * 1024.0));
                    } else {
                        std::swprintf(telBuf, 128, L"%.1f FPS  •  %.2f MB  •  Drops %llu",
                                      stats.avgFps,
                                      static_cast<double>(stats.bytesWritten) / (1024.0 * 1024.0),
                                      static_cast<unsigned long long>(stats.videoDrops));
                    }
                    st->telemetryText = telBuf;

                    st->sysPeak = std::max(stats.sysAudioLevel, st->sysPeak * 0.72f);
                    st->micPeak = std::max(stats.micAudioLevel, st->micPeak * 0.72f);
                    InvalidateLiveRegions(hwnd);
                } else if (st->wasRecording) {
                    KillTimer(hwnd, kStatsTimerId);
                    st->wasRecording = false;
                    st->sysPeak = 0.0f;
                    st->micPeak = 0.0f;
                    st->timerText = L"IDLE  00:00:00";
                    st->telemetryText = stats.statusText;
                    UpdateControlEnabledState(*st, false);
                    SetWindowTextW(st->statusLabel, stats.statusText.c_str());
                    InvalidateLiveRegions(hwnd);
                    if (st->autoMinimizedForRec) {
                        st->autoMinimizedForRec = false;
                        ShowWindow(hwnd, SW_RESTORE);
                    }
                    ApplyPendingUpdateIfAny(*st);
                }
            }
            return 0;
        }
        case WM_SIZE: {
            if (st && wParam == SIZE_MINIMIZED) {
                ShowWindow(hwnd, SW_HIDE);
                return 0;
            }
            break;
        }
        case kWmTrayIcon: {
            if (lParam == WM_LBUTTONUP || lParam == WM_LBUTTONDBLCLK) {
                ShowWindow(hwnd, SW_RESTORE);
                SetForegroundWindow(hwnd);
            }
            return 0;
        }
        case WM_CLOSE: {
            if (st) {
                st->shuttingDown.store(true, std::memory_order_release);
                if (!st->engine.IsRecording()) {
                    st->settings = ReadSettingsFromUi(*st);
                    SaveAppSettings(st->settings);
                } else {
                    st->engine.Stop();
                }
            }
            DestroyWindow(hwnd);
            return 0;
        }
        case WM_DESTROY: {
            if (st) {
                st->shuttingDown.store(true, std::memory_order_release);
                KillTimer(hwnd, kStatsTimerId);
                UnregisterHotKey(hwnd, kHotkeyIdRecord);
                UnregisterHotKey(hwnd, kHotkeyIdPause);
                UnregisterHotKey(hwnd, kHotkeyIdReplay);
                RemoveTrayIcon(*st);
                st->engine.Stop();
                if (st->font) DeleteObject(st->font);
                if (st->boldFont) DeleteObject(st->boldFont);
                if (st->brandFont) DeleteObject(st->brandFont);
                if (st->timerFont) DeleteObject(st->timerFont);
                if (st->smallFont) DeleteObject(st->smallFont);
                if (st->aboutHwnd && IsWindow(st->aboutHwnd)) DestroyWindow(st->aboutHwnd);
                if (st->logoIcon) DestroyIcon(st->logoIcon);
                if (st->logoIconLarge) DestroyIcon(st->logoIconLarge);
                if (st->backDc) {
                    if (st->backOldBmp) SelectObject(st->backDc, st->backOldBmp);
                    if (st->backBmp) DeleteObject(st->backBmp);
                    DeleteDC(st->backDc);
                    st->backDc = nullptr;
                    st->backBmp = nullptr;
                    st->backOldBmp = nullptr;
                }
                if (st->bgBrush) DeleteObject(st->bgBrush);
                if (st->cardBrush) DeleteObject(st->cardBrush);
                if (st->surfaceBrush) DeleteObject(st->surfaceBrush);
            }
            PostQuitMessage(0);
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

}  // namespace

int RunWin32Ui(HINSTANCE hInstance, int nCmdShow, bool startMinimized) {
    INITCOMMONCONTROLSEX icc{};
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_STANDARD_CLASSES | ICC_BAR_CLASSES;
    InitCommonControlsEx(&icc);

    constexpr wchar_t kClassName[] = L"RecBaiMainWindow";
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = MainWndProc;
    wc.hInstance = hInstance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = kClassName;
    wc.hIcon = LoadIconW(hInstance, MAKEINTRESOURCEW(101));
    if (!wc.hIcon) wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wc.hIconSm = wc.hIcon;

    if (!RegisterClassExW(&wc)) {
        return 1;
    }

    UiState state{};
    constexpr DWORD style = WS_POPUP | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
    const std::wstring title = L"RecBai v" + Utf8ToWide(kAppVersion);
    HWND hwnd = CreateWindowExW(
        0, kClassName, title.c_str(),
        style, CW_USEDEFAULT, CW_USEDEFAULT,
        kClientWidth, kSimpleHeight,
        nullptr, nullptr, hInstance, &state);
    if (!hwnd) {
        return 1;
    }

    if (startMinimized) {
        ShowWindow(hwnd, SW_HIDE);
    } else {
        ShowWindow(hwnd, nCmdShow);
        UpdateWindow(hwnd);
    }

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(hwnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    state.shuttingDown.store(true, std::memory_order_release);
    JoinUpdateThread(state);
    return static_cast<int>(msg.wParam);
}

}  // namespace fr
