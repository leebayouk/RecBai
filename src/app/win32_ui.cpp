#include "app/win32_ui.h"
#include "app/recorder_engine.h"
#include "app/settings.h"
#include "app/updater.h"
#include "app/version.h"
#include "audio/wasapi_capture.h"
#include "mux/quick_trim.h"
#include "util/logger.h"
#include "util/window_finder.h"

#include <commctrl.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <mmsystem.h>
#include <shellapi.h>
#include <shlobj.h>
#include <uxtheme.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <cwchar>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace fr {
namespace {

constexpr UINT kWmTrayIcon = WM_APP + 1;
constexpr UINT kWmUpdateStatus = WM_APP + 2;
constexpr UINT kWmApplyUpdateExit = WM_APP + 3;
constexpr UINT kWmUpdateProgress = WM_APP + 4;
constexpr UINT kWmTrimDone = WM_APP + 5;
constexpr UINT kWmTrimPreviewReady = WM_APP + 6;
constexpr UINT kWmOpenPendingReview = WM_APP + 7;
constexpr UINT_PTR kStatsTimerId = 1;

constexpr int kHotkeyIdRecord = 1001;
constexpr int kHotkeyIdPause = 1002;

constexpr int kMinClientWidth = 520;
constexpr int kSimpleHeight = 412;
constexpr int kAdvancedHeight = 682;
constexpr int kResizeBorder = 6;
constexpr int kWindowRadius = 18;

inline int S(int px, UINT dpi) noexcept {
    return MulDiv(px, static_cast<int>(dpi > 0 ? dpi : 96u), 96);
}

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
    kIdUpdateBtn = 95,
    kIdGpuPillBtn = 96,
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
    kIdCleanMicCheck = 139,
    kIdSysVolSlider = 110,
    kIdSysVolVal = 111,
    kIdMicVolSlider = 112,
    kIdMicVolVal = 113,
    kIdRecordBtn = 114,
    kIdPauseBtn = 115,
    kIdTrimBtn = 149,
    kIdCopyClipBtn = 140,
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
    kIdAutoStopCombo = 130,
    kIdShowOverlayCheck = 148,
    kIdAutoProfilesCheck = 150,
    kIdSaveProfileBtn = 151,
    kIdPostRecPopupCheck = 152,
    kIdSysDevCombo = 143,
    kIdMicDevCombo = 144,
    kIdHkRecBtn = 134,
    kIdHkPauseBtn = 135,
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
    HFONT overlayFont = nullptr;
    HBRUSH bgBrush = nullptr;
    HBRUSH cardBrush = nullptr;
    HBRUSH surfaceBrush = nullptr;
    HDC backDc = nullptr;
    HBITMAP backBmp = nullptr;
    HGDIOBJ backOldBmp = nullptr;
    int backW = 0;
    int backH = 0;

    UINT dpi = 96;
    bool handlingDpiChange = false;
    bool usesDwmCorners = false;
    bool aboutUsesDwmCorners = false;
    bool whatsNewUsesDwmCorners = false;
    bool overlayUsesDwmCorners = false;
    bool trimUsesDwmCorners = false;
    int logicalW = 528;
    int clientW = 528;
    int clientH = kSimpleHeight;

    std::wstring gpuPillText = L"Detecting GPU...";
    std::wstring timerText = L"IDLE  00:00:00";
    std::wstring telemetryText = L"Ready  \u2022  Press F11 to record";
    float sysPeak = 0.0f;
    float micPeak = 0.0f;

    // Detected hardware GPUs (toggleable via header GPU pill on laptops / multi-GPU PCs)
    std::vector<AdapterInfo> gpus;
    size_t selectedGpuListIdx = 0;

    // Frameless header buttons & About dialog
    HWND logoBtn = nullptr;
    HWND gpuPillBtn = nullptr;
    HWND updateBtn = nullptr;
    HWND minBtn = nullptr;
    HWND closeBtn = nullptr;

    // All labels stored so they scale and reposition cleanly on resize & WM_DPICHANGED
    HWND recordLabel = nullptr;
    HWND windowLabel = nullptr;
    HWND qualityLabel = nullptr;
    HWND fileLabel = nullptr;
    HWND soundLabel = nullptr;
    HWND sysVolLabel = nullptr;
    HWND micVolLabel = nullptr;
    HWND encoderLabel = nullptr;
    HWND sizeLabel = nullptr;
    HWND fpsLabel = nullptr;
    HWND advQualityLabel = nullptr;
    HWND autoStopLabel = nullptr;
    HWND outputDevLabel = nullptr;
    HWND micDevLabel = nullptr;
    HWND hkRecLabel = nullptr;
    HWND hkPauseLabel = nullptr;
    HWND saveToLabel = nullptr;
    HICON logoIcon = nullptr;
    HICON logoIconLarge = nullptr;
    HWND aboutHwnd = nullptr;
    HWND whatsNewHwnd = nullptr;
    HWND overlayHwnd = nullptr;
    HWND trimHwnd = nullptr;
    double trimDurationSec = 0.0;
    double trimStartSec = 0.0;
    double trimEndSec = 0.0;
    bool trimUpdating = false;
    std::wstring trimSourcePath;
    VideoFramePreviewer trimPreviewer;
    std::thread trimPreviewThread;
    std::mutex trimPreviewMutex;
    std::condition_variable trimPreviewCv;
    bool trimPreviewStop = false;
    bool trimPreviewHasRequest = false;
    double trimPreviewReqSec = 0.0;
    int trimPreviewMaxW = 456;
    int trimPreviewMaxH = 256;
    std::vector<uint8_t> trimPreviewBgra;
    int trimPreviewW = 0;
    int trimPreviewH = 0;
    std::wstring overlayText = L"REC  00:00";
    COLORREF overlayDotCol = kColAccentRed;
    RECT activeMonitorRect{0, 0, 1920, 1080};

    // Simple Mode controls
    HWND modeCombo = nullptr;
    HWND windowCombo = nullptr;
    HWND refreshBtn = nullptr;
    HWND videoQualCombo = nullptr;
    HWND formatCombo = nullptr;
    HWND audioQualCombo = nullptr;
    HWND micCheck = nullptr;
    HWND cleanMicCheck = nullptr;
    HWND sysVolSlider = nullptr;
    HWND sysVolVal = nullptr;
    HWND micVolSlider = nullptr;
    HWND micVolVal = nullptr;
    HWND recordBtn = nullptr;
    HWND pauseBtn = nullptr;
    HWND trimBtn = nullptr;
    HWND copyClipBtn = nullptr;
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
    HWND autoStopCombo = nullptr;
    HWND showOverlayCheck = nullptr;
    HWND autoProfilesCheck = nullptr;
    HWND saveProfileBtn = nullptr;
    HWND postRecPopupCheck = nullptr;
    HWND sysDevCombo = nullptr;
    HWND micDevCombo = nullptr;
    HWND hkRecBtn = nullptr;
    HWND hkPauseBtn = nullptr;
    int listeningHotkey = 0;  // 0 = none, 1 = capturing Rec Key, 2 = capturing Pause Key
    bool recordHotkeyRegistered = false;
    bool pauseHotkeyRegistered = false;
    HHOOK fallbackKeyHook = nullptr;
    bool recordFallbackDown = false;
    bool pauseFallbackDown = false;
    HWND outputEdit = nullptr;
    HWND browseBtn = nullptr;

    NOTIFYICONDATAW trayIcon{};
    HICON trayIconIdle = nullptr;
    HICON trayIconRec = nullptr;
    HICON trayIconPause = nullptr;
    bool trayAdded = false;
    bool updatingControls = false;
    bool autoMinimizedForRec = false;
    bool pendingPostRecordReview = false;
    std::wstring activeRecordingPath;
    std::wstring lastSavedPath;
    std::wstring lastTargetExe;

    AppSettings settings{};
    std::vector<WindowInfo> windows;
    std::vector<MonitorInfo> monitors;
    std::vector<AudioDeviceInfo> sysDevices;
    std::vector<AudioDeviceInfo> micDevices;
    RecorderEngine engine;
    bool wasRecording = false;

    std::atomic<bool> shuttingDown{false};
    std::atomic<bool> updateBusy{false};
    int updateProgress = -1;  // -1 = hidden, 0..100 = mini progress bar beside Update button
    std::thread updateThread;
    std::thread trimThread;
    std::atomic<bool> trimBusy{false};
    std::wstring trimResultBanner;
    std::wstring trimResultPath;
    std::mutex trimMutex;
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

bool ApplyWindowRounding(HWND hwnd, int width, int height, UINT dpi = 96) {
    // On Windows 11, let DWM render native hardware anti-aliased rounded corners & crisp 1px dark border.
    // Calling SetWindowRgn on Windows 11 disables DWM composition and causes jagged double-corner artifacts.
    constexpr DWORD kDwmwaWindowCornerPreference = 33;
    constexpr DWORD kDwmwaBorderColor = 34;
    constexpr int kDwmwcpRound = 2;
    if (SUCCEEDED(DwmSetWindowAttribute(hwnd, kDwmwaWindowCornerPreference, &kDwmwcpRound, sizeof(kDwmwcpRound)))) {
        const COLORREF borderCol = kColCardBorder;
        DwmSetWindowAttribute(hwnd, kDwmwaBorderColor, &borderCol, sizeof(borderCol));
        return true;
    }
    // Windows 10 fallback: GDI rounded region matching our painted outer border.
    const int rad = S(kWindowRadius, dpi);
    HRGN rgn = CreateRoundRectRgn(0, 0, width + 1, height + 1, rad, rad);
    if (rgn) {
        SetWindowRgn(hwnd, rgn, TRUE);  // Windows takes ownership of rgn
    }
    return false;
}

void ApplyDarkTitleBarAndMica(HWND hwnd) {
    constexpr DWORD kDwmwaUseImmersiveDarkMode = 20;
    constexpr DWORD kDwmwaUseImmersiveDarkModeLegacy = 19;
    const BOOL dark = TRUE;
    if (FAILED(DwmSetWindowAttribute(hwnd, kDwmwaUseImmersiveDarkMode, &dark, sizeof(dark)))) {
        DwmSetWindowAttribute(hwnd, kDwmwaUseImmersiveDarkModeLegacy, &dark, sizeof(dark));
    }
    constexpr DWORD kDwmwaBorderColor = 34;
    const COLORREF borderCol = kColCardBorder;
    DwmSetWindowAttribute(hwnd, kDwmwaBorderColor, &borderCol, sizeof(borderCol));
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

bool EndsWithInsensitiveW(const std::wstring& s, const wchar_t* suffix) {
    const size_t len = std::wcslen(suffix);
    if (s.size() < len) return false;
    return _wcsicmp(s.c_str() + (s.size() - len), suffix) == 0;
}

constexpr int kAboutWidth = 516;
constexpr int kAboutHeight = 524;
constexpr int kIdAboutCloseBtn = 201;
constexpr int kIdAboutWhatsNewBtn = 202;

constexpr int kWhatsNewWidth = 520;
constexpr int kWhatsNewHeight = 440;
constexpr int kIdWhatsNewCloseBtn = 203;

void ShowWhatsNewWindow(UiState& st);

LRESULT CALLBACK AboutWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* st = reinterpret_cast<UiState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_CREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            st = static_cast<UiState*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
            const UINT dpi = st ? st->dpi : 96u;
            ApplyDarkTitleBarAndMica(hwnd);
            if (st) {
                st->aboutUsesDwmCorners = ApplyWindowRounding(hwnd, S(kAboutWidth, dpi), S(kAboutHeight, dpi), dpi);
            } else {
                ApplyWindowRounding(hwnd, S(kAboutWidth, dpi), S(kAboutHeight, dpi), dpi);
            }

            HWND whatsNewBtn = CreateWindowExW(
                0, L"BUTTON", L"What's New",
                WS_CHILD | WS_VISIBLE | BS_OWNERDRAW | WS_TABSTOP,
                S(kAboutWidth - 208, dpi), S(kAboutHeight - 44, dpi), S(96, dpi), S(30, dpi), hwnd,
                reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdAboutWhatsNewBtn)),
                cs->hInstance, nullptr);
            HWND closeBtn = CreateWindowExW(
                0, L"BUTTON", L"Close",
                WS_CHILD | WS_VISIBLE | BS_OWNERDRAW | WS_TABSTOP,
                S(kAboutWidth - 104, dpi), S(kAboutHeight - 44, dpi), S(86, dpi), S(30, dpi), hwnd,
                reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdAboutCloseBtn)),
                cs->hInstance, nullptr);
            if (st && st->font) {
                SendMessageW(whatsNewBtn, WM_SETFONT, reinterpret_cast<WPARAM>(st->font), TRUE);
                SendMessageW(closeBtn, WM_SETFONT, reinterpret_cast<WPARAM>(st->font), TRUE);
            }
            return 0;
        }
        case WM_NCHITTEST: {
            POINT pt{static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam))};
            ScreenToClient(hwnd, &pt);
            if (pt.y >= 0 && pt.y < S(56, st ? st->dpi : 96u)) {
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
            if (LOWORD(wParam) == kIdAboutWhatsNewBtn && HIWORD(wParam) == BN_CLICKED && st) {
                ShowWhatsNewWindow(*st);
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
                const bool isPrimary = (dis->CtlID == kIdAboutCloseBtn);
                const COLORREF fill = isPrimary
                                          ? (pressed ? kColSurface : kColAccentBlue)
                                          : (pressed ? kColSurface : kColBtnBg);
                const COLORREF border = isPrimary ? kColAccentBlue : kColBtnBorder;
                FillRect(hdc, &rc, st->bgBrush);
                DrawRoundedRect(hdc, rc, S(8, st->dpi), fill, border);
                SetBkMode(hdc, TRANSPARENT);
                SetTextColor(hdc, kColText);
                HGDIOBJ oldF = SelectObject(hdc, isPrimary ? (st->boldFont ? st->boldFont : st->font) : st->font);
                wchar_t btnText[64]{};
                GetWindowTextW(dis->hwndItem, btnText, 64);
                RECT txtRc = rc;
                DrawTextW(hdc, btnText, -1, &txtRc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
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

            const UINT dpi = st->dpi;
            auto d = [dpi](int v) noexcept { return S(v, dpi); };

            // Outer rounded border (only on Windows 10 GDI region fallback; Win11 DWM draws native crisp border)
            if (!st->aboutUsesDwmCorners) {
                HPEN bPen = CreatePen(PS_SOLID, 1, kColCardBorder);
                HGDIOBJ oldBr = SelectObject(hdc, GetStockObject(NULL_BRUSH));
                HGDIOBJ oldPn = SelectObject(hdc, bPen);
                RoundRect(hdc, 0, 0, cw, ch, d(kWindowRadius), d(kWindowRadius));
                SelectObject(hdc, oldBr);
                SelectObject(hdc, oldPn);
                DeleteObject(bPen);
            }

            // Header with large icon + title
            if (st->logoIconLarge) {
                DrawIconEx(hdc, d(20), d(16), st->logoIconLarge, d(32), d(32), 0, nullptr, DI_NORMAL);
            }
            HGDIOBJ oldFont = SelectObject(hdc, st->brandFont);
            SetTextColor(hdc, kColText);
            const std::wstring titleStr = L"RecBai v" + Utf8ToWide(kAppVersion);
            RECT titleRc{d(62), d(14), cw - d(20), d(38)};
            DrawTextW(hdc, titleStr.c_str(), -1, &titleRc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

            SelectObject(hdc, st->smallFont);
            SetTextColor(hdc, kColMuted);
            RECT subRc{d(62), d(36), cw - d(20), d(54)};
            DrawTextW(hdc, L"Zero-Copy GPU Screen & Game Recorder for Windows", -1, &subRc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

            // Card 1: Created By
            RECT credCard{d(18), d(64), cw - d(18), d(146)};
            DrawRoundedRect(hdc, credCard, d(12), kColCard, kColCardBorder);

            SelectObject(hdc, st->boldFont ? st->boldFont : st->font);
            SetTextColor(hdc, kColAccentPurple);
            RECT cHead{d(32), d(72), cw - d(32), d(92)};
            DrawTextW(hdc, L"CREATED BY", -1, &cHead, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

            SelectObject(hdc, st->font);
            SetTextColor(hdc, kColText);
            RECT cBody{d(32), d(96), cw - d(32), d(140)};
            DrawTextW(
                hdc,
                L"leebayouk  \u2014  Creator, Vision & Hardware Testing\n"
                L"Gemini  \u2014  Co-Developer & Systems Architecture",
                -1, &cBody, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);

            // Card 2: How We Made RecBai
            RECT howCard{d(18), d(156), cw - d(18), ch - d(58)};
            DrawRoundedRect(hdc, howCard, d(12), kColCard, kColCardBorder);

            SelectObject(hdc, st->boldFont ? st->boldFont : st->font);
            SetTextColor(hdc, kColAccentBlue);
            RECT hHead{d(32), d(166), cw - d(32), d(186)};
            DrawTextW(hdc, L"HOW RECBAI WORKS", -1, &hHead, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

            SelectObject(hdc, st->smallFont);
            SetTextColor(hdc, kColText);
            RECT hBody{d(32), d(190), cw - d(32), ch - d(66)};
            DrawTextW(
                hdc,
                L"\u2022 Pure C++20 & Native Win32 \u2014 zero Electron/WebView bloat, 0% idle CPU, Per-Monitor DPI v2, and native DWM Dark Mica.\n"
                L"\u2022 Zero-Copy Direct3D 11 Pipeline \u2014 DXGI Desktop Duplication & WGC keep frames in GPU VRAM with hardware BGRA\u2192NV12 scaling.\n"
                L"\u2022 Direct GPU Encoding \u2014 Async NVENC ring (Direct + Optimus Cross-GPU), AMD AMF (8-surface pool), and Intel QSV/MFT for HEVC/H.264/AV1.\n"
                L"\u2022 Multi-Monitor & Overlay \u2014 Display picker, 30\u2013165 FPS pacing, pure-GPU cursor compositing, and compact capture-excluded status badge.\n"
                L"\u2022 Low-Latency Audio Mixer \u2014 10 ms WASAPI hardware-QPC loopback + Clean Mic mixer with noise gate, auto-leveler, and live VU meters.\n"
                L"\u2022 Quick-Trim, Auto-Profiles & Hotkeys \u2014 Per-game auto-profiles, lossless FFmpeg stream-copy trim, active-game filenames, +faststart MP4/MKV, and F11/F12 hotkeys.",
                -1, &hBody, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);

            // Footer note aligned dead-center with the What's New & Close buttons
            SelectObject(hdc, st->smallFont);
            SetTextColor(hdc, kColMuted);
            RECT footRc{d(20), ch - d(44), cw - d(216), ch - d(14)};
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

    const int aw = S(kAboutWidth, st.dpi);
    const int ah = S(kAboutHeight, st.dpi);
    RECT pr{};
    GetWindowRect(st.hwnd, &pr);
    const int x = pr.left + ((pr.right - pr.left) - aw) / 2;
    const int y = pr.top + ((pr.bottom - pr.top) - ah) / 2;

    st.aboutHwnd = CreateWindowExW(
        WS_EX_TOOLWINDOW, kAboutClass, L"About RecBai",
        WS_POPUP | WS_VISIBLE | WS_CLIPCHILDREN,
        x, y, aw, ah,
        st.hwnd, nullptr, hInst, &st);
    if (st.aboutHwnd) {
        SetForegroundWindow(st.aboutHwnd);
    }
}

LRESULT CALLBACK WhatsNewWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* st = reinterpret_cast<UiState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_CREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            st = static_cast<UiState*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
            const UINT dpi = st ? st->dpi : 96u;
            const int curW = (cs && cs->cx > 0) ? cs->cx : S(kWhatsNewWidth, dpi);
            const int curH = (cs && cs->cy > 0) ? cs->cy : S(kWhatsNewHeight, dpi);
            ApplyDarkTitleBarAndMica(hwnd);
            if (st) {
                st->whatsNewUsesDwmCorners = ApplyWindowRounding(hwnd, curW, curH, dpi);
            } else {
                ApplyWindowRounding(hwnd, curW, curH, dpi);
            }

            HWND okBtn = CreateWindowExW(
                0, L"BUTTON", L"Got It",
                WS_CHILD | WS_VISIBLE | BS_OWNERDRAW | WS_TABSTOP,
                curW - S(104, dpi), curH - S(44, dpi), S(86, dpi), S(30, dpi), hwnd,
                reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdWhatsNewCloseBtn)),
                cs->hInstance, nullptr);
            if (st && st->font) {
                SendMessageW(okBtn, WM_SETFONT, reinterpret_cast<WPARAM>(st->font), TRUE);
            }
            return 0;
        }
        case WM_NCHITTEST: {
            POINT pt{static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam))};
            ScreenToClient(hwnd, &pt);
            if (pt.y >= 0 && pt.y < S(56, st ? st->dpi : 96u)) {
                return HTCAPTION;
            }
            return HTCLIENT;
        }
        case WM_KEYDOWN: {
            if (wParam == VK_ESCAPE || wParam == VK_RETURN) {
                DestroyWindow(hwnd);
                return 0;
            }
            break;
        }
        case WM_COMMAND: {
            if (LOWORD(wParam) == kIdWhatsNewCloseBtn && HIWORD(wParam) == BN_CLICKED) {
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
                DrawRoundedRect(hdc, rc, S(8, st->dpi), pressed ? kColSurface : kColAccentBlue, kColAccentBlue);
                SetBkMode(hdc, TRANSPARENT);
                SetTextColor(hdc, kColText);
                HGDIOBJ oldF = SelectObject(hdc, st->boldFont ? st->boldFont : st->font);
                RECT txtRc = rc;
                DrawTextW(hdc, L"Got It", -1, &txtRc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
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

            const UINT dpi = st->dpi;
            auto d = [dpi](int v) noexcept { return S(v, dpi); };

            if (!st->whatsNewUsesDwmCorners) {
                HPEN bPen = CreatePen(PS_SOLID, 1, kColCardBorder);
                HGDIOBJ oldBr = SelectObject(hdc, GetStockObject(NULL_BRUSH));
                HGDIOBJ oldPn = SelectObject(hdc, bPen);
                RoundRect(hdc, 0, 0, cw, ch, d(kWindowRadius), d(kWindowRadius));
                SelectObject(hdc, oldBr);
                SelectObject(hdc, oldPn);
                DeleteObject(bPen);
            }

            if (st->logoIconLarge) {
                DrawIconEx(hdc, d(20), d(16), st->logoIconLarge, d(32), d(32), 0, nullptr, DI_NORMAL);
            }
            HGDIOBJ oldFont = SelectObject(hdc, st->brandFont);
            SetTextColor(hdc, kColText);
            const std::wstring titleStr = L"What's New in RecBai v" + Utf8ToWide(kAppVersion);
            RECT titleRc{d(62), d(14), cw - d(20), d(38)};
            DrawTextW(hdc, titleStr.c_str(), -1, &titleRc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

            SelectObject(hdc, st->smallFont);
            SetTextColor(hdc, kColMuted);
            RECT subRc{d(62), d(36), cw - d(20), d(54)};
            DrawTextW(hdc, L"Latest patches, encoder upgrades, and fixes", -1, &subRc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

            RECT cardRc{d(18), d(64), cw - d(18), ch - d(58)};
            DrawRoundedRect(hdc, cardRc, d(12), kColCard, kColCardBorder);

            SelectObject(hdc, st->smallFont);
            SetTextColor(hdc, kColText);
            RECT bodyRc{d(32), d(76), cw - d(32), ch - d(68)};
            DrawTextW(hdc, kWhatsNewNotes, -1, &bodyRc, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);

            SelectObject(hdc, st->smallFont);
            SetTextColor(hdc, kColMuted);
            RECT footRc{d(20), ch - d(44), cw - d(116), ch - d(14)};
            DrawTextW(hdc, L"View anytime via Logo \u2192 What's New", -1, &footRc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

            SelectObject(hdc, oldFont);
            BitBlt(hdcScreen, 0, 0, cw, ch, hdc, 0, 0, SRCCOPY);
            SelectObject(hdc, oldBmp);
            DeleteObject(bmp);
            DeleteDC(hdc);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_DESTROY: {
            if (st && st->whatsNewHwnd == hwnd) {
                st->whatsNewHwnd = nullptr;
            }
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void ShowWhatsNewWindow(UiState& st) {
    if (st.whatsNewHwnd && IsWindow(st.whatsNewHwnd)) {
        SetForegroundWindow(st.whatsNewHwnd);
        return;
    }

    static bool classRegistered = false;
    constexpr wchar_t kWhatsNewClass[] = L"RecBaiWhatsNewWindow";
    HINSTANCE hInst = GetModuleHandleW(nullptr);
    if (!classRegistered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = WhatsNewWndProc;
        wc.hInstance = hInst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kWhatsNewClass;
        wc.hIcon = st.logoIconLarge;
        wc.hIconSm = st.logoIcon;
        if (RegisterClassExW(&wc)) {
            classRegistered = true;
        }
    }

    const int ww = S(kWhatsNewWidth, st.dpi);
    int wh = S(kWhatsNewHeight, st.dpi);
    if (HDC measureDc = GetDC(st.hwnd)) {
        HGDIOBJ oldF = st.smallFont ? SelectObject(measureDc, st.smallFont) : nullptr;
        RECT calcRc{0, 0, ww - S(64, st.dpi), 0};
        DrawTextW(measureDc, kWhatsNewNotes, -1, &calcRc, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX | DT_CALCRECT);
        if (oldF) SelectObject(measureDc, oldF);
        ReleaseDC(st.hwnd, measureDc);
        const int neededH = S(76, st.dpi) + (calcRc.bottom - calcRc.top) + S(16, st.dpi) + S(58, st.dpi);
        wh = std::clamp(neededH, S(220, st.dpi), S(680, st.dpi));
    }
    RECT pr{};
    GetWindowRect(st.hwnd, &pr);
    const int x = pr.left + ((pr.right - pr.left) - ww) / 2;
    const int y = pr.top + ((pr.bottom - pr.top) - wh) / 2;

    st.whatsNewHwnd = CreateWindowExW(
        WS_EX_TOOLWINDOW, kWhatsNewClass, L"What's New in RecBai",
        WS_POPUP | WS_VISIBLE | WS_CLIPCHILDREN,
        x, y, ww, wh,
        st.hwnd, nullptr, hInst, &st);
    if (st.whatsNewHwnd) {
        SetForegroundWindow(st.whatsNewHwnd);
    }
}

LRESULT CALLBACK OverlayWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* st = reinterpret_cast<UiState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_CREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            st = static_cast<UiState*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
            SetLayeredWindowAttributes(hwnd, 0, 228, LWA_ALPHA);
            const UINT dpi = st ? st->dpi : 96u;
            constexpr DWORD kDwmwaWindowCornerPreference = 33;
            constexpr DWORD kDwmwaBorderColor = 34;
            constexpr int kDwmwcpRoundSmall = 3;
            bool dwmOk = false;
            if (SUCCEEDED(DwmSetWindowAttribute(hwnd, kDwmwaWindowCornerPreference, &kDwmwcpRoundSmall, sizeof(kDwmwcpRoundSmall)))) {
                const COLORREF borderCol = kColCardBorder;
                DwmSetWindowAttribute(hwnd, kDwmwaBorderColor, &borderCol, sizeof(borderCol));
                dwmOk = true;
            } else {
                const int rad = S(10, dpi);
                HRGN rgn = CreateRoundRectRgn(0, 0, cs->cx + 1, cs->cy + 1, rad, rad);
                if (rgn) SetWindowRgn(hwnd, rgn, TRUE);
            }
            if (st) st->overlayUsesDwmCorners = dwmOk;
            return 0;
        }
        case WM_NCHITTEST:
            return HTTRANSPARENT;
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
            const UINT dpi = st->dpi;
            auto d = [dpi](int v) noexcept { return S(v, dpi); };

            HDC hdc = CreateCompatibleDC(hdcScreen);
            HBITMAP bmp = CreateCompatibleBitmap(hdcScreen, cw, ch);
            HGDIOBJ oldBmp = SelectObject(hdc, bmp);

            HBRUSH ovBg = CreateSolidBrush(RGB(16, 19, 26));
            FillRect(hdc, &cr, ovBg);
            DeleteObject(ovBg);
            if (!st->overlayUsesDwmCorners) {
                DrawRoundedRect(hdc, cr, d(10), RGB(16, 19, 26), kColCardBorder);
            }

            // Compact status indicator dot
            const int dotSz = d(7);
            const int dotX = d(8);
            const int dotY = (ch - dotSz) / 2;
            HBRUSH dotBr = CreateSolidBrush(st->overlayDotCol);
            HPEN dotPen = CreatePen(PS_SOLID, 1, st->overlayDotCol);
            HGDIOBJ oldBr = SelectObject(hdc, dotBr);
            HGDIOBJ oldPn = SelectObject(hdc, dotPen);
            Ellipse(hdc, dotX, dotY, dotX + dotSz, dotY + dotSz);
            SelectObject(hdc, oldBr);
            SelectObject(hdc, oldPn);
            DeleteObject(dotBr);
            DeleteObject(dotPen);

            SetBkMode(hdc, TRANSPARENT);
            SetTextColor(hdc, kColText);
            HGDIOBJ oldF = SelectObject(hdc, st->overlayFont ? st->overlayFont : st->smallFont);
            RECT txtRc{d(20), 0, cw - d(6), ch};
            DrawTextW(hdc, st->overlayText.c_str(), -1, &txtRc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            SelectObject(hdc, oldF);

            BitBlt(hdcScreen, 0, 0, cw, ch, hdc, 0, 0, SRCCOPY);
            SelectObject(hdc, oldBmp);
            DeleteObject(bmp);
            DeleteDC(hdc);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_DESTROY: {
            if (st && st->overlayHwnd == hwnd) {
                st->overlayHwnd = nullptr;
            }
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void HideStatusOverlay(UiState& st) {
    if (st.overlayHwnd && IsWindow(st.overlayHwnd)) {
        ShowWindow(st.overlayHwnd, SW_HIDE);
    }
}

void ShowOrUpdateStatusOverlay(UiState& st, const std::wstring& text, COLORREF dotCol) {
    if (!st.settings.showOverlay) {
        HideStatusOverlay(st);
        return;
    }
    st.overlayText = text;
    st.overlayDotCol = dotCol;

    static bool classRegistered = false;
    constexpr wchar_t kOverlayClass[] = L"RecBaiStatusOverlay";
    HINSTANCE hInst = GetModuleHandleW(nullptr);
    if (!classRegistered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = OverlayWndProc;
        wc.hInstance = hInst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kOverlayClass;
        if (RegisterClassExW(&wc)) {
            classRegistered = true;
        }
    }

    const int ow = S(98, st.dpi);
    const int oh = S(22, st.dpi);
    const int margin = S(12, st.dpi);
    const int x = st.activeMonitorRect.right - ow - margin;
    const int y = st.activeMonitorRect.top + margin;

    if (!st.overlayHwnd || !IsWindow(st.overlayHwnd)) {
        st.overlayHwnd = CreateWindowExW(
            WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE,
            kOverlayClass, L"RecBai Status",
            WS_POPUP,
            x, y, ow, oh,
            nullptr, nullptr, hInst, &st);
    } else {
        SetWindowPos(st.overlayHwnd, HWND_TOPMOST, x, y, ow, oh, SWP_NOACTIVATE);
    }
    if (st.overlayHwnd) {
        constexpr DWORD kWdaExcludeFromCapture = 0x00000011u;
        DWORD curAffinity = 0;
        const bool alreadyExcluded =
            GetWindowDisplayAffinity(st.overlayHwnd, &curAffinity) && (curAffinity == kWdaExcludeFromCapture);
        if (!alreadyExcluded) {
            if (!SetWindowDisplayAffinity(st.overlayHwnd, kWdaExcludeFromCapture)) {
                LogLine("WARN", "StatusOverlay: SetWindowDisplayAffinity(WDA_EXCLUDEFROMCAPTURE) failed (err=%lu).",
                        static_cast<unsigned long>(GetLastError()));
            }
        }
        if (!IsWindowVisible(st.overlayHwnd)) {
            ShowWindow(st.overlayHwnd, SW_SHOWNOACTIVATE);
            SetWindowDisplayAffinity(st.overlayHwnd, kWdaExcludeFromCapture);
        }
        InvalidateRect(st.overlayHwnd, nullptr, FALSE);
    }
}

LRESULT HandleSliderCustomDraw(LPNMCUSTOMDRAW cd, HWND slider, COLORREF accent);
bool CopyFileToClipboard(HWND hwnd, const std::wstring& filePath);
void UpdateControlEnabledState(UiState& st, bool recording);
void PlayCueBeepAsync(bool enabled, DWORD freqHz, DWORD durationMs, bool doubleBeep, DWORD delayMs);

constexpr int kTrimWidth = 504;
constexpr int kTrimHeight = 528;
constexpr int kIdTrimNameEdit = 300;
constexpr int kIdTrimExtLbl = 308;
constexpr int kIdTrimStartSlider = 301;
constexpr int kIdTrimEndSlider = 302;
constexpr int kIdTrimStartEdit = 303;
constexpr int kIdTrimEndEdit = 304;
constexpr int kIdTrimInfoLbl = 305;
constexpr int kIdTrimSaveBtn = 306;
constexpr int kIdTrimCancelBtn = 307;
constexpr int kIdTrimCopyBtn = 309;
constexpr int kIdTrimDeleteBtn = 310;

std::wstring FormatSecondsTenth(double sec) {
    if (sec < 0.0) sec = 0.0;
    const int totalTenths = static_cast<int>(std::lround(sec * 10.0));
    const int hrs = totalTenths / 36000;
    const int mins = (totalTenths % 36000) / 600;
    const int secs = (totalTenths % 600) / 10;
    const int tenths = totalTenths % 10;
    wchar_t buf[32]{};
    if (hrs > 0) {
        std::swprintf(buf, 32, L"%d:%02d:%02d.%d", hrs, mins, secs, tenths);
    } else {
        std::swprintf(buf, 32, L"%02d:%02d.%d", mins, secs, tenths);
    }
    return buf;
}

bool ParseTimestampSec(const std::wstring& raw, double& outSec) {
    std::wstring s;
    for (wchar_t ch : raw) {
        if (ch != L' ' && ch != L'\t') s.push_back(ch);
    }
    if (s.empty()) return false;

    std::vector<std::wstring> parts;
    size_t pos = 0;
    while (pos <= s.size()) {
        const size_t colon = s.find(L':', pos);
        if (colon == std::wstring::npos) {
            parts.push_back(s.substr(pos));
            break;
        }
        parts.push_back(s.substr(pos, colon - pos));
        pos = colon + 1;
    }
    if (parts.empty() || parts.size() > 3) return false;

    auto parsePart = [](const std::wstring& tok, double& val) -> bool {
        if (tok.empty()) return false;
        wchar_t* endPtr = nullptr;
        val = std::wcstod(tok.c_str(), &endPtr);
        return endPtr && *endPtr == L'\0' && std::isfinite(val) && val >= 0.0;
    };

    double v0 = 0.0, v1 = 0.0, v2 = 0.0;
    if (parts.size() == 1) {
        if (!parsePart(parts[0], v0)) return false;
        outSec = v0;
        return true;
    }
    if (parts.size() == 2) {
        if (!parsePart(parts[0], v0) || !parsePart(parts[1], v1)) return false;
        outSec = v0 * 60.0 + v1;
        return true;
    }
    if (!parsePart(parts[0], v0) || !parsePart(parts[1], v1) || !parsePart(parts[2], v2)) return false;
    outSec = v0 * 3600.0 + v1 * 60.0 + v2;
    return true;
}

std::wstring SanitizeRenameStem(const std::wstring& raw) {
    std::wstring out;
    out.reserve(raw.size());
    for (wchar_t ch : raw) {
        if (ch < 32 || ch == L'\\' || ch == L'/' || ch == L':' || ch == L'*' ||
            ch == L'?' || ch == L'"' || ch == L'<' || ch == L'>' || ch == L'|') {
            continue;
        }
        out.push_back(ch);
    }
    while (!out.empty() && (out.front() == L' ' || out.front() == L'.')) out.erase(out.begin());
    while (!out.empty() && (out.back() == L' ' || out.back() == L'.')) out.pop_back();
    if (out.size() > 120) out.resize(120);
    return out;
}

void SplitFilePath(const std::wstring& fullPath,
                   std::wstring& outDir,
                   std::wstring& outStem,
                   std::wstring& outExt) {
    const size_t slash = fullPath.find_last_of(L"\\/");
    std::wstring fileName;
    if (slash != std::wstring::npos) {
        outDir = fullPath.substr(0, slash);
        fileName = fullPath.substr(slash + 1);
    } else {
        outDir.clear();
        fileName = fullPath;
    }
    const size_t dot = fileName.find_last_of(L'.');
    if (dot != std::wstring::npos && dot > 0) {
        outStem = fileName.substr(0, dot);
        outExt = fileName.substr(dot);
    } else {
        outStem = fileName;
        outExt = L".mp4";
    }
}

void JoinTrimThread(UiState& st) {
    if (st.trimThread.joinable()) {
        st.trimThread.join();
    }
}

void StopTrimPreviewWorker(UiState& st) {
    {
        std::lock_guard<std::mutex> lock(st.trimPreviewMutex);
        st.trimPreviewStop = true;
        st.trimPreviewHasRequest = false;
    }
    st.trimPreviewCv.notify_all();
    if (st.trimPreviewThread.joinable()) {
        st.trimPreviewThread.join();
    }
    st.trimPreviewer.Close();
    {
        std::lock_guard<std::mutex> lock(st.trimPreviewMutex);
        st.trimPreviewStop = false;
        st.trimPreviewBgra.clear();
        st.trimPreviewW = 0;
        st.trimPreviewH = 0;
    }
}

void RequestTrimPreviewFrame(UiState& st, double sec) {
    {
        std::lock_guard<std::mutex> lock(st.trimPreviewMutex);
        st.trimPreviewReqSec = std::clamp(sec, 0.0, std::max(0.0, st.trimDurationSec));
        st.trimPreviewHasRequest = true;
    }
    st.trimPreviewCv.notify_one();
}

void StartTrimPreviewWorker(UiState& st, const std::wstring& srcPathW) {
    StopTrimPreviewWorker(st);
    const std::string srcUtf8 = WideToUtf8(srcPathW);
    st.trimPreviewThread = std::thread([&st, srcUtf8]() {
        if (!st.trimPreviewer.Open(srcUtf8)) {
            return;
        }
        std::vector<uint8_t> localBgra;
        while (true) {
            double reqSec = 0.0;
            int maxW = 456;
            int maxH = 256;
            {
                std::unique_lock<std::mutex> lock(st.trimPreviewMutex);
                st.trimPreviewCv.wait(lock, [&]() {
                    return st.trimPreviewStop || st.trimPreviewHasRequest;
                });
                if (st.trimPreviewStop) break;
                reqSec = st.trimPreviewReqSec;
                maxW = st.trimPreviewMaxW;
                maxH = st.trimPreviewMaxH;
                st.trimPreviewHasRequest = false;
            }

            int fw = 0, fh = 0;
            if (st.trimPreviewer.DecodeFrameAt(reqSec, maxW, maxH, localBgra, fw, fh)) {
                {
                    std::lock_guard<std::mutex> lock(st.trimPreviewMutex);
                    if (st.trimPreviewStop) break;
                    st.trimPreviewBgra.swap(localBgra);
                    st.trimPreviewW = fw;
                    st.trimPreviewH = fh;
                }
                if (st.trimHwnd && IsWindow(st.trimHwnd) && !st.shuttingDown.load(std::memory_order_acquire)) {
                    PostMessageW(st.trimHwnd, kWmTrimPreviewReady, 0, 0);
                }
            }
        }
        st.trimPreviewer.Close();
    });
}

void SyncTrimControlsFromTimes(HWND dlg, UiState& st, bool updateStartEdit, bool updateEndEdit) {
    HWND sSl = GetDlgItem(dlg, kIdTrimStartSlider);
    HWND eSl = GetDlgItem(dlg, kIdTrimEndSlider);
    if (!sSl || !eSl) return;

    const double dur = std::max(0.1, st.trimDurationSec);
    st.trimStartSec = std::clamp(st.trimStartSec, 0.0, std::max(0.0, dur - 0.1));
    st.trimEndSec = std::clamp(st.trimEndSec, std::min(dur, st.trimStartSec + 0.1), dur);

    const int sPos = std::clamp(static_cast<int>(std::lround((st.trimStartSec / dur) * 1000.0)), 0, 995);
    const int ePos = std::clamp(static_cast<int>(std::lround((st.trimEndSec / dur) * 1000.0)), sPos + 5, 1000);

    st.trimUpdating = true;
    SendMessageW(sSl, TBM_SETPOS, TRUE, sPos);
    SendMessageW(eSl, TBM_SETPOS, TRUE, ePos);
    InvalidateRect(sSl, nullptr, FALSE);
    InvalidateRect(eSl, nullptr, FALSE);

    if (updateStartEdit) {
        SetWindowTextW(GetDlgItem(dlg, kIdTrimStartEdit), FormatSecondsTenth(st.trimStartSec).c_str());
    }
    if (updateEndEdit) {
        SetWindowTextW(GetDlgItem(dlg, kIdTrimEndEdit), FormatSecondsTenth(st.trimEndSec).c_str());
    }
    const double selSec = std::max(0.0, st.trimEndSec - st.trimStartSec);
    const std::wstring info = L"Selection: " + FormatSecondsTenth(selSec) + L"  \u2022  Lossless trim (replaces original)";
    SetWindowTextW(GetDlgItem(dlg, kIdTrimInfoLbl), info.c_str());
    st.trimUpdating = false;
}

LRESULT CALLBACK QuickTrimWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* st = reinterpret_cast<UiState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_CREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            st = static_cast<UiState*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
            const UINT dpi = st ? st->dpi : 96u;
            auto d = [dpi](int v) noexcept { return S(v, dpi); };
            const int cw = cs->cx;
            const int ch = cs->cy;
            ApplyDarkTitleBarAndMica(hwnd);
            if (st) {
                st->trimUsesDwmCorners = ApplyWindowRounding(hwnd, cw, ch, dpi);
                st->trimPreviewMaxW = std::max(160, cw - d(48));
                st->trimPreviewMaxH = d(256);
            } else {
                ApplyWindowRounding(hwnd, cw, ch, dpi);
            }

            HINSTANCE hInst = cs->hInstance;
            auto setF = [&](HWND h, HFONT f) {
                if (h && f) SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(f), TRUE);
            };
            HFONT fNorm = st ? st->font : nullptr;
            HFONT fSmall = st ? st->smallFont : nullptr;

            std::wstring dir, stem, ext;
            if (st) SplitFilePath(st->trimSourcePath, dir, stem, ext);

            // Row 1 inside Controls Card (y = 342): Name
            HWND lName = CreateWindowExW(0, L"STATIC", L"Name:", WS_CHILD | WS_VISIBLE | SS_LEFT | SS_CENTERIMAGE,
                                         d(28), d(344), d(46), d(24), hwnd, nullptr, hInst, nullptr);
            HWND nameEdit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", stem.c_str(),
                                            WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | WS_TABSTOP,
                                            d(76), d(344), cw - d(144), d(24), hwnd,
                                            reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdTrimNameEdit)), hInst, nullptr);
            HWND extLbl = CreateWindowExW(0, L"STATIC", ext.c_str(), WS_CHILD | WS_VISIBLE | SS_LEFT | SS_CENTERIMAGE,
                                          cw - d(64), d(344), d(38), d(24), hwnd,
                                          reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdTrimExtLbl)), hInst, nullptr);

            // Row 2 (y = 378): Start Slider + Custom Timestamp Edit
            HWND lStart = CreateWindowExW(0, L"STATIC", L"Start:", WS_CHILD | WS_VISIBLE | SS_LEFT | SS_CENTERIMAGE,
                                          d(28), d(378), d(46), d(24), hwnd, nullptr, hInst, nullptr);
            HWND sSl = CreateWindowExW(0, TRACKBAR_CLASSW, nullptr,
                                       WS_CHILD | WS_VISIBLE | TBS_HORZ | TBS_NOTICKS | WS_TABSTOP,
                                       d(76), d(378), cw - d(182), d(24), hwnd,
                                       reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdTrimStartSlider)), hInst, nullptr);
            HWND sEdit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"00:00.0",
                                         WS_CHILD | WS_VISIBLE | ES_CENTER | ES_AUTOHSCROLL | WS_TABSTOP,
                                         cw - d(100), d(378), d(72), d(24), hwnd,
                                         reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdTrimStartEdit)), hInst, nullptr);

            // Row 3 (y = 412): End Slider + Custom Timestamp Edit
            HWND lEnd = CreateWindowExW(0, L"STATIC", L"End:", WS_CHILD | WS_VISIBLE | SS_LEFT | SS_CENTERIMAGE,
                                        d(28), d(412), d(46), d(24), hwnd, nullptr, hInst, nullptr);
            HWND eSl = CreateWindowExW(0, TRACKBAR_CLASSW, nullptr,
                                       WS_CHILD | WS_VISIBLE | TBS_HORZ | TBS_NOTICKS | WS_TABSTOP,
                                       d(76), d(412), cw - d(182), d(24), hwnd,
                                       reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdTrimEndSlider)), hInst, nullptr);
            HWND eEdit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"00:00.0",
                                         WS_CHILD | WS_VISIBLE | ES_CENTER | ES_AUTOHSCROLL | WS_TABSTOP,
                                         cw - d(100), d(412), d(72), d(24), hwnd,
                                         reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdTrimEndEdit)), hInst, nullptr);

            // Row 4 (y = 442): Info label
            HWND infoLbl = CreateWindowExW(0, L"STATIC", L"Selection: 00:00.0  \u2022  Lossless trim (replaces original)",
                                           WS_CHILD | WS_VISIBLE | SS_LEFT | SS_CENTERIMAGE,
                                           d(28), d(442), cw - d(56), d(20), hwnd,
                                           reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdTrimInfoLbl)), hInst, nullptr);

            // Bottom Action Bar
            HWND delBtn = CreateWindowExW(0, L"BUTTON", L"Delete",
                                          WS_CHILD | WS_VISIBLE | BS_OWNERDRAW | WS_TABSTOP,
                                          d(18), ch - d(46), d(74), d(30), hwnd,
                                          reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdTrimDeleteBtn)), hInst, nullptr);
            HWND copyBtn = CreateWindowExW(0, L"BUTTON", L"Copy",
                                           WS_CHILD | WS_VISIBLE | BS_OWNERDRAW | WS_TABSTOP,
                                           d(98), ch - d(46), d(70), d(30), hwnd,
                                           reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdTrimCopyBtn)), hInst, nullptr);
            HWND saveBtn = CreateWindowExW(0, L"BUTTON", L"Save",
                                           WS_CHILD | WS_VISIBLE | BS_OWNERDRAW | WS_TABSTOP,
                                           cw - d(194), ch - d(46), d(92), d(30), hwnd,
                                           reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdTrimSaveBtn)), hInst, nullptr);
            HWND cancelBtn = CreateWindowExW(0, L"BUTTON", L"Cancel",
                                             WS_CHILD | WS_VISIBLE | BS_OWNERDRAW | WS_TABSTOP,
                                             cw - d(96), ch - d(46), d(78), d(30), hwnd,
                                             reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdTrimCancelBtn)), hInst, nullptr);

            SendMessageW(sSl, TBM_SETRANGE, TRUE, MAKELPARAM(0, 1000));
            SendMessageW(eSl, TBM_SETRANGE, TRUE, MAKELPARAM(0, 1000));

            setF(lName, fNorm); setF(nameEdit, fNorm); setF(extLbl, fSmall);
            setF(lStart, fNorm); setF(sEdit, fNorm);
            setF(lEnd, fNorm); setF(eEdit, fNorm);
            setF(infoLbl, fSmall);
            setF(delBtn, fNorm); setF(copyBtn, fNorm);
            setF(saveBtn, fNorm); setF(cancelBtn, fNorm);

            if (st) {
                st->trimStartSec = 0.0;
                st->trimEndSec = st->trimDurationSec;
                SyncTrimControlsFromTimes(hwnd, *st, true, true);
            }
            return 0;
        }
        case WM_NCHITTEST: {
            POINT pt{static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam))};
            ScreenToClient(hwnd, &pt);
            if (pt.y >= 0 && pt.y < S(52, st ? st->dpi : 96u)) return HTCAPTION;
            return HTCLIENT;
        }
        case WM_KEYDOWN: {
            if (wParam == VK_ESCAPE) {
                DestroyWindow(hwnd);
                return 0;
            }
            break;
        }
        case kWmTrimPreviewReady: {
            if (st) {
                RECT cr{};
                GetClientRect(hwnd, &cr);
                const UINT dpi = st->dpi;
                RECT prevRc{S(18, dpi), S(60, dpi), (cr.right - cr.left) - S(18, dpi), S(324, dpi)};
                InvalidateRect(hwnd, &prevRc, FALSE);
            }
            return 0;
        }
        case WM_HSCROLL: {
            if (st && !st->trimUpdating) {
                HWND sSl = GetDlgItem(hwnd, kIdTrimStartSlider);
                HWND eSl = GetDlgItem(hwnd, kIdTrimEndSlider);
                int sPos = static_cast<int>(SendMessageW(sSl, TBM_GETPOS, 0, 0));
                int ePos = static_cast<int>(SendMessageW(eSl, TBM_GETPOS, 0, 0));
                const bool movedStart = (reinterpret_cast<HWND>(lParam) == sSl);
                if (movedStart && sPos >= ePos - 5) {
                    sPos = std::max(0, ePos - 5);
                } else if (!movedStart && ePos <= sPos + 5) {
                    ePos = std::min(1000, sPos + 5);
                }
                st->trimStartSec = (static_cast<double>(sPos) / 1000.0) * st->trimDurationSec;
                st->trimEndSec = (static_cast<double>(ePos) / 1000.0) * st->trimDurationSec;
                SyncTrimControlsFromTimes(hwnd, *st, true, true);
                RequestTrimPreviewFrame(*st, movedStart ? st->trimStartSec : st->trimEndSec);
            }
            return 0;
        }
        case WM_NOTIFY: {
            if (st) {
                auto* hdr = reinterpret_cast<NMHDR*>(lParam);
                if (hdr && hdr->code == NM_CUSTOMDRAW) {
                    if (hdr->idFrom == kIdTrimStartSlider) {
                        return HandleSliderCustomDraw(reinterpret_cast<LPNMCUSTOMDRAW>(lParam), hdr->hwndFrom, kColAccentBlue);
                    }
                    if (hdr->idFrom == kIdTrimEndSlider) {
                        return HandleSliderCustomDraw(reinterpret_cast<LPNMCUSTOMDRAW>(lParam), hdr->hwndFrom, kColAccentGreen);
                    }
                }
            }
            break;
        }
        case WM_CTLCOLORSTATIC: {
            if (st && st->cardBrush) {
                HDC hdc = reinterpret_cast<HDC>(wParam);
                HWND ctrl = reinterpret_cast<HWND>(lParam);
                const bool muted = (ctrl == GetDlgItem(hwnd, kIdTrimInfoLbl) || ctrl == GetDlgItem(hwnd, kIdTrimExtLbl));
                SetTextColor(hdc, muted ? kColMuted : kColText);
                SetBkColor(hdc, kColCard);
                return reinterpret_cast<LRESULT>(st->cardBrush);
            }
            break;
        }
        case WM_CTLCOLOREDIT: {
            if (st && st->surfaceBrush) {
                HDC hdc = reinterpret_cast<HDC>(wParam);
                SetTextColor(hdc, kColText);
                SetBkColor(hdc, kColSurface);
                return reinterpret_cast<LRESULT>(st->surfaceBrush);
            }
            break;
        }
        case WM_COMMAND: {
            if (!st) break;
            const int id = LOWORD(wParam);
            const int code = HIWORD(wParam);
            if ((id == kIdTrimStartEdit || id == kIdTrimEndEdit) && code == EN_KILLFOCUS && !st->trimUpdating) {
                wchar_t buf[64]{};
                GetWindowTextW(GetDlgItem(hwnd, id), buf, 64);
                double parsed = 0.0;
                if (ParseTimestampSec(buf, parsed)) {
                    if (id == kIdTrimStartEdit) {
                        st->trimStartSec = std::clamp(parsed, 0.0, std::max(0.0, st->trimEndSec - 0.1));
                        SyncTrimControlsFromTimes(hwnd, *st, true, false);
                        RequestTrimPreviewFrame(*st, st->trimStartSec);
                    } else {
                        st->trimEndSec = std::clamp(parsed, std::min(st->trimDurationSec, st->trimStartSec + 0.1), st->trimDurationSec);
                        SyncTrimControlsFromTimes(hwnd, *st, false, true);
                        RequestTrimPreviewFrame(*st, st->trimEndSec);
                    }
                } else {
                    SyncTrimControlsFromTimes(hwnd, *st, id == kIdTrimStartEdit, id == kIdTrimEndEdit);
                }
                return 0;
            }
            if (id == kIdTrimCancelBtn && code == BN_CLICKED) {
                DestroyWindow(hwnd);
                return 0;
            }
            if (id == kIdTrimCopyBtn && code == BN_CLICKED) {
                if (CopyFileToClipboard(hwnd, st->trimSourcePath)) {
                    SetWindowTextW(GetDlgItem(hwnd, kIdTrimInfoLbl), L"Copied video to clipboard! Press Ctrl+V to paste.");
                } else {
                    SetWindowTextW(GetDlgItem(hwnd, kIdTrimInfoLbl), L"Could not copy video file.");
                }
                return 0;
            }
            if (id == kIdTrimDeleteBtn && code == BN_CLICKED) {
                const std::wstring delPath = st->trimSourcePath;
                StopTrimPreviewWorker(*st);
                if (DeleteFileW(delPath.c_str())) {
                    if (st->lastSavedPath == delPath) {
                        st->lastSavedPath.clear();
                    }
                    SetWindowTextW(st->statusLabel, L"Recording deleted.");
                    UpdateControlEnabledState(*st, st->engine.IsRecording());
                    DestroyWindow(hwnd);
                } else {
                    SetWindowTextW(GetDlgItem(hwnd, kIdTrimInfoLbl), L"Failed to delete file (it may be open in another app).");
                    StartTrimPreviewWorker(*st, delPath);
                    RequestTrimPreviewFrame(*st, st->trimStartSec);
                }
                return 0;
            }
            if (id == kIdTrimSaveBtn && code == BN_CLICKED) {
                if (st->trimBusy.exchange(true, std::memory_order_acq_rel)) return 0;

                // Commit any pending typed Start/End timestamps before saving
                wchar_t sBuf[64]{}, eBuf[64]{};
                GetWindowTextW(GetDlgItem(hwnd, kIdTrimStartEdit), sBuf, 64);
                GetWindowTextW(GetDlgItem(hwnd, kIdTrimEndEdit), eBuf, 64);
                double pStart = st->trimStartSec;
                double pEnd = st->trimEndSec;
                if (ParseTimestampSec(sBuf, pStart)) st->trimStartSec = std::clamp(pStart, 0.0, st->trimDurationSec);
                if (ParseTimestampSec(eBuf, pEnd)) st->trimEndSec = std::clamp(pEnd, 0.0, st->trimDurationSec);
                if (st->trimEndSec <= st->trimStartSec + 0.05) {
                    st->trimBusy.store(false, std::memory_order_release);
                    SetWindowTextW(GetDlgItem(hwnd, kIdTrimInfoLbl), L"End time must be after start time.");
                    return 0;
                }

                std::wstring dir, oldStem, ext;
                SplitFilePath(st->trimSourcePath, dir, oldStem, ext);
                wchar_t nameBuf[256]{};
                GetWindowTextW(GetDlgItem(hwnd, kIdTrimNameEdit), nameBuf, 256);
                std::wstring newStem = SanitizeRenameStem(nameBuf);
                if (newStem.empty()) newStem = oldStem;

                const std::wstring srcW = st->trimSourcePath;
                const std::wstring destW = dir.empty() ? (newStem + ext) : (dir + L"\\" + newStem + ext);
                const bool renamed = (_wcsicmp(srcW.c_str(), destW.c_str()) != 0);
                const bool trimmed = (st->trimStartSec > 0.05) || (st->trimEndSec < st->trimDurationSec - 0.05);

                if (!renamed && !trimmed) {
                    st->trimBusy.store(false, std::memory_order_release);
                    SetWindowTextW(st->statusLabel, L"No changes to save.");
                    DestroyWindow(hwnd);
                    return 0;
                }

                // Release preview decoder handle before renaming or replacing the source file
                StopTrimPreviewWorker(*st);

                if (!trimmed && renamed) {
                    if (MoveFileExW(srcW.c_str(), destW.c_str(), MOVEFILE_REPLACE_EXISTING)) {
                        st->lastSavedPath = destW;
                        const std::wstring msgText = L"Renamed to " + newStem + ext + L".";
                        SetWindowTextW(st->statusLabel, msgText.c_str());
                        PlayCueBeepAsync(st->settings.audioCue, 760, 70, false, 0);
                    } else {
                        SetWindowTextW(st->statusLabel, L"Rename failed (file may be in use).");
                    }
                    st->trimBusy.store(false, std::memory_order_release);
                    UpdateControlEnabledState(*st, st->engine.IsRecording());
                    DestroyWindow(hwnd);
                    return 0;
                }

                const double startSec = st->trimStartSec;
                const double endSec = st->trimEndSec;
                const std::wstring tmpW = dir.empty() ? (newStem + L".tmp_trim" + ext) : (dir + L"\\" + newStem + L".tmp_trim" + ext);
                const std::string srcUtf8 = WideToUtf8(srcW);
                const std::string tmpUtf8 = WideToUtf8(tmpW);

                if (st->trimBtn) EnableWindow(st->trimBtn, FALSE);
                SetWindowTextW(st->statusLabel, L"Trimming video (lossless stream copy)...");
                DestroyWindow(hwnd);

                JoinTrimThread(*st);
                st->trimThread = std::thread([st, srcW, srcUtf8, tmpW, tmpUtf8, destW, renamed, startSec, endSec]() {
                    std::string err;
                    uint64_t bytes = 0;
                    bool ok = LosslessTrimVideo(srcUtf8, tmpUtf8, startSec, endSec, err, bytes);
                    if (ok) {
                        if (!MoveFileExW(tmpW.c_str(), destW.c_str(), MOVEFILE_REPLACE_EXISTING)) {
                            DeleteFileW(tmpW.c_str());
                            ok = false;
                            err = "Could not replace original file (it may be open in another app).";
                        } else if (renamed) {
                            DeleteFileW(srcW.c_str());
                        }
                    } else {
                        DeleteFileW(tmpW.c_str());
                    }
                    {
                        std::lock_guard<std::mutex> lock(st->trimMutex);
                        if (ok) {
                            wchar_t msgBuf[256]{};
                            std::swprintf(msgBuf, 256, L"Saved trimmed video! (%.2f MB) \u2014 Click Copy to paste.",
                                          static_cast<double>(bytes) / (1024.0 * 1024.0));
                            st->trimResultBanner = msgBuf;
                            st->trimResultPath = destW;
                        } else {
                            st->trimResultBanner = L"Trim failed: " + Utf8ToWide(err);
                            st->trimResultPath.clear();
                        }
                    }
                    st->trimBusy.store(false, std::memory_order_release);
                    if (!st->shuttingDown.load(std::memory_order_acquire) && st->hwnd) {
                        PostMessageW(st->hwnd, kWmTrimDone, ok ? 1 : 0, 0);
                    }
                });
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
                const bool isPrimary = (dis->CtlID == kIdTrimSaveBtn);
                const bool isDelete = (dis->CtlID == kIdTrimDeleteBtn);
                COLORREF fill = pressed ? kColSurface : kColBtnBg;
                COLORREF border = kColBtnBorder;
                if (isPrimary) {
                    fill = pressed ? kColSurface : kColAccentBlue;
                    border = kColAccentBlue;
                } else if (isDelete) {
                    fill = pressed ? kColAccentRedDark : kColAccentRed;
                    border = fill;
                }
                FillRect(hdc, &rc, st->bgBrush);
                DrawRoundedRect(hdc, rc, S(8, st->dpi), fill, border);
                SetBkMode(hdc, TRANSPARENT);
                SetTextColor(hdc, kColText);
                HGDIOBJ oldF = SelectObject(hdc, (isPrimary || isDelete) ? (st->boldFont ? st->boldFont : st->font) : st->font);
                wchar_t btnText[64]{};
                GetWindowTextW(dis->hwndItem, btnText, 64);
                RECT txtRc = rc;
                DrawTextW(hdc, btnText, -1, &txtRc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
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
            const UINT dpi = st->dpi;
            auto d = [dpi](int v) noexcept { return S(v, dpi); };

            HDC hdc = CreateCompatibleDC(hdcScreen);
            HBITMAP bmp = CreateCompatibleBitmap(hdcScreen, cw, ch);
            HGDIOBJ oldBmp = SelectObject(hdc, bmp);

            FillRect(hdc, &cr, st->bgBrush);
            SetBkMode(hdc, TRANSPARENT);

            if (!st->trimUsesDwmCorners) {
                HPEN bPen = CreatePen(PS_SOLID, 1, kColCardBorder);
                HGDIOBJ oldBr = SelectObject(hdc, GetStockObject(NULL_BRUSH));
                HGDIOBJ oldPn = SelectObject(hdc, bPen);
                RoundRect(hdc, 0, 0, cw, ch, d(kWindowRadius), d(kWindowRadius));
                SelectObject(hdc, oldBr);
                SelectObject(hdc, oldPn);
                DeleteObject(bPen);
            }

            HGDIOBJ oldFont = SelectObject(hdc, st->brandFont);
            SetTextColor(hdc, kColText);
            RECT titleRc{d(20), d(10), cw - d(20), d(34)};
            DrawTextW(hdc, L"Review & Trim", -1, &titleRc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

            SelectObject(hdc, st->smallFont);
            SetTextColor(hdc, kColMuted);
            const size_t slash = st->trimSourcePath.find_last_of(L"\\/");
            const std::wstring fileName = (slash != std::wstring::npos) ? st->trimSourcePath.substr(slash + 1) : st->trimSourcePath;
            const std::wstring subStr = fileName + L"  (" + FormatSecondsTenth(st->trimDurationSec) + L")";
            RECT subRc{d(20), d(34), cw - d(20), d(52)};
            DrawTextW(hdc, subStr.c_str(), -1, &subRc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

            // Preview Card (y = 60 .. 324)
            RECT prevCard{d(18), d(60), cw - d(18), d(324)};
            DrawRoundedRect(hdc, prevCard, d(12), RGB(10, 12, 16), kColCardBorder);

            {
                std::lock_guard<std::mutex> lock(st->trimPreviewMutex);
                if (!st->trimPreviewBgra.empty() && st->trimPreviewW > 0 && st->trimPreviewH > 0) {
                    const int boxW = (prevCard.right - prevCard.left) - d(8);
                    const int boxH = (prevCard.bottom - prevCard.top) - d(8);
                    const double scaleW = static_cast<double>(boxW) / static_cast<double>(st->trimPreviewW);
                    const double scaleH = static_cast<double>(boxH) / static_cast<double>(st->trimPreviewH);
                    const double scale = std::min(1.0, std::min(scaleW, scaleH));
                    const int drawW = std::max(1, static_cast<int>(std::lround(st->trimPreviewW * scale)));
                    const int drawH = std::max(1, static_cast<int>(std::lround(st->trimPreviewH * scale)));
                    const int drawX = prevCard.left + d(4) + (boxW - drawW) / 2;
                    const int drawY = prevCard.top + d(4) + (boxH - drawH) / 2;

                    BITMAPINFO bmi{};
                    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
                    bmi.bmiHeader.biWidth = st->trimPreviewW;
                    bmi.bmiHeader.biHeight = -st->trimPreviewH;  // top-down
                    bmi.bmiHeader.biPlanes = 1;
                    bmi.bmiHeader.biBitCount = 32;
                    bmi.bmiHeader.biCompression = BI_RGB;
                    SetStretchBltMode(hdc, HALFTONE);
                    StretchDIBits(hdc, drawX, drawY, drawW, drawH,
                                  0, 0, st->trimPreviewW, st->trimPreviewH,
                                  st->trimPreviewBgra.data(), &bmi, DIB_RGB_COLORS, SRCCOPY);
                } else {
                    SelectObject(hdc, st->smallFont);
                    SetTextColor(hdc, kColMuted);
                    DrawTextW(hdc, L"Loading video preview...", -1, &prevCard, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
                }
            }

            // Controls Card (y = 332 .. ch - 56)
            RECT ctrlCard{d(18), d(332), cw - d(18), ch - d(56)};
            DrawRoundedRect(hdc, ctrlCard, d(12), kColCard, kColCardBorder);

            SelectObject(hdc, oldFont);
            BitBlt(hdcScreen, 0, 0, cw, ch, hdc, 0, 0, SRCCOPY);
            SelectObject(hdc, oldBmp);
            DeleteObject(bmp);
            DeleteDC(hdc);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_DESTROY: {
            if (st) {
                StopTrimPreviewWorker(*st);
                if (st->trimHwnd == hwnd) {
                    st->trimHwnd = nullptr;
                }
            }
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void ShowQuickTrimWindow(UiState& st, bool fromPostRecord = false) {
    if (st.engine.IsRecording() || st.trimBusy.load(std::memory_order_acquire)) return;
    if (st.lastSavedPath.empty() || GetFileAttributesW(st.lastSavedPath.c_str()) == INVALID_FILE_ATTRIBUTES) {
        SetWindowTextW(st.statusLabel, L"No saved recording available to review or trim.");
        return;
    }
    if (st.trimHwnd && IsWindow(st.trimHwnd)) {
        SetForegroundWindow(st.trimHwnd);
        return;
    }

    double durSec = 0.0;
    const std::string utf8Path = WideToUtf8(st.lastSavedPath);
    bool probed = false;
    const int maxTries = fromPostRecord ? 4 : 1;
    for (int attempt = 0; attempt < maxTries; ++attempt) {
        if (ProbeVideoDurationSec(utf8Path, durSec) && durSec >= 0.2) {
            probed = true;
            break;
        }
        if (attempt + 1 < maxTries) {
            Sleep(40);
        }
    }
    if (!probed) {
        LogLine("WARN", "ReviewTrim: ProbeVideoDurationSec failed or too short (dur=%.3f) for %s",
                durSec, utf8Path.c_str());
        SetWindowTextW(st.statusLabel, L"Recording is too short or unreadable to review.");
        return;
    }
    st.trimSourcePath = st.lastSavedPath;
    st.trimDurationSec = durSec;

    static bool classRegistered = false;
    constexpr wchar_t kTrimClass[] = L"RecBaiQuickTrimWindow";
    HINSTANCE hInst = GetModuleHandleW(nullptr);
    if (!classRegistered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = QuickTrimWndProc;
        wc.hInstance = hInst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kTrimClass;
        wc.hIcon = st.logoIconLarge;
        wc.hIconSm = st.logoIcon;
        if (RegisterClassExW(&wc)) {
            classRegistered = true;
        }
    }

    const int tw = S(kTrimWidth, st.dpi);
    const int th = S(kTrimHeight, st.dpi);
    int x = (GetSystemMetrics(SM_CXSCREEN) - tw) / 2;
    int y = (GetSystemMetrics(SM_CYSCREEN) - th) / 2;
    if (IsWindowVisible(st.hwnd) && !IsIconic(st.hwnd)) {
        RECT pr{};
        GetWindowRect(st.hwnd, &pr);
        x = pr.left + ((pr.right - pr.left) - tw) / 2;
        y = pr.top + ((pr.bottom - pr.top) - th) / 2;
    }

    st.trimHwnd = CreateWindowExW(
        WS_EX_TOOLWINDOW, kTrimClass, L"Review & Trim",
        WS_POPUP | WS_VISIBLE | WS_CLIPCHILDREN,
        x, y, tw, th,
        IsWindowVisible(st.hwnd) ? st.hwnd : nullptr, nullptr, hInst, &st);
    if (st.trimHwnd) {
        SetForegroundWindow(st.trimHwnd);
        StartTrimPreviewWorker(st, st.trimSourcePath);
        RequestTrimPreviewFrame(st, 0.0);
    }
}

void QueueOrShowPostRecordReview(UiState& st) {
    if (!st.settings.postRecordPopup || st.lastSavedPath.empty()) {
        return;
    }
    const bool recBaiFocused =
        IsWindowVisible(st.hwnd) && !IsIconic(st.hwnd) && (GetForegroundWindow() == st.hwnd);
    if (recBaiFocused) {
        st.pendingPostRecordReview = false;
        ShowQuickTrimWindow(st, true);
    } else {
        st.pendingPostRecordReview = true;
    }
}

std::wstring SanitizeFilePrefix(const std::wstring& raw) {
    std::wstring out;
    out.reserve(32);
    bool lastSep = false;
    for (wchar_t ch : raw) {
        if (ch < 32 || ch == L'\\' || ch == L'/' || ch == L':' || ch == L'*' ||
            ch == L'?' || ch == L'"' || ch == L'<' || ch == L'>' || ch == L'|') {
            continue;
        }
        if (ch == L' ' || ch == L'\t' || ch == L'_') {
            if (!out.empty() && !lastSep) {
                out.push_back(L'_');
                lastSep = true;
            }
            continue;
        }
        out.push_back(ch);
        lastSep = false;
        if (out.size() >= 32) break;
    }
    while (!out.empty() && (out.back() == L'_' || out.back() == L'.' || out.back() == L'-')) {
        out.pop_back();
    }
    return out.empty() ? L"RecBai" : out;
}

std::wstring ExtractWindowPrefix(HWND targetHwnd) {
    if (!targetHwnd || !IsWindow(targetHwnd) ||
        targetHwnd == GetDesktopWindow() || targetHwnd == GetShellWindow()) {
        return L"RecBai";
    }
    DWORD pid = 0;
    GetWindowThreadProcessId(targetHwnd, &pid);
    if (pid == 0 || pid == GetCurrentProcessId()) {
        return L"RecBai";
    }
    wchar_t titleBuf[128]{};
    if (GetWindowTextW(targetHwnd, titleBuf, 128) > 0) {
        std::wstring title(titleBuf);
        // Strip common trailing app/browser suffixes like " - Google Chrome" if very long, or keep clean game title.
        const std::wstring clean = SanitizeFilePrefix(title);
        if (clean != L"RecBai") return clean;
    }
    HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (hProc) {
        wchar_t exeBuf[MAX_PATH]{};
        DWORD sz = MAX_PATH;
        if (QueryFullProcessImageNameW(hProc, 0, exeBuf, &sz)) {
            CloseHandle(hProc);
            std::wstring p(exeBuf);
            const size_t slash = p.find_last_of(L"\\/");
            std::wstring name = (slash != std::wstring::npos) ? p.substr(slash + 1) : p;
            const size_t dot = name.find_last_of(L'.');
            if (dot != std::wstring::npos) name.resize(dot);
            return SanitizeFilePrefix(name);
        }
        CloseHandle(hProc);
    }
    return L"RecBai";
}

std::wstring ExtractWindowExeName(HWND targetHwnd) {
    if (!targetHwnd || !IsWindow(targetHwnd) ||
        targetHwnd == GetDesktopWindow() || targetHwnd == GetShellWindow()) {
        return {};
    }
    DWORD pid = 0;
    GetWindowThreadProcessId(targetHwnd, &pid);
    if (pid == 0 || pid == GetCurrentProcessId()) {
        return {};
    }
    HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!hProc) return {};
    wchar_t exeBuf[MAX_PATH]{};
    DWORD sz = MAX_PATH;
    std::wstring result;
    if (QueryFullProcessImageNameW(hProc, 0, exeBuf, &sz)) {
        std::wstring p(exeBuf);
        const size_t slash = p.find_last_of(L"\\/");
        result = (slash != std::wstring::npos) ? p.substr(slash + 1) : p;
    }
    CloseHandle(hProc);
    return result;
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

// Plays chime synchronously BEFORE recording/resuming starts so WASAPI loopback never records the beep.
void PlayCueBeepSync(bool enabled, DWORD freqHz, DWORD durationMs) {
    if (!enabled) return;
    const auto wav = BuildSineChimeWav(freqHz, durationMs);
    PlaySoundW(reinterpret_cast<LPCWSTR>(wav.data()), nullptr, SND_MEMORY | SND_SYNC | SND_NODEFAULT);
    Sleep(30);  // Let audio output buffer finish draining before WASAPI loopback opens
}

void PlayCueBeepAsync(bool enabled, DWORD freqHz, DWORD durationMs, bool doubleBeep = false, DWORD delayMs = 0) {
    if (!enabled) return;
    std::thread([freqHz, durationMs, doubleBeep, delayMs]() {
        if (delayMs > 0) Sleep(delayMs);
        const auto wav1 = BuildSineChimeWav(freqHz, durationMs);
        PlaySoundW(reinterpret_cast<LPCWSTR>(wav1.data()), nullptr, SND_MEMORY | SND_SYNC | SND_NODEFAULT);
        if (doubleBeep) {
            Sleep(35);
            const auto wav2 = BuildSineChimeWav(freqHz + 240, durationMs);
            PlaySoundW(reinterpret_cast<LPCWSTR>(wav2.data()), nullptr, SND_MEMORY | SND_SYNC | SND_NODEFAULT);
        }
    }).detach();
}

bool IsModifierVk(UINT vk) noexcept {
    return vk == VK_SHIFT || vk == VK_LSHIFT || vk == VK_RSHIFT ||
           vk == VK_CONTROL || vk == VK_LCONTROL || vk == VK_RCONTROL ||
           vk == VK_MENU || vk == VK_LMENU || vk == VK_RMENU ||
           vk == VK_LWIN || vk == VK_RWIN;
}

std::wstring FormatHotkey(UINT mod, UINT vk) {
    std::wstring out;
    if (mod & MOD_CONTROL) out += L"Ctrl+";
    if (mod & MOD_ALT) out += L"Alt+";
    if (mod & MOD_SHIFT) out += L"Shift+";

    if (vk >= VK_F1 && vk <= VK_F24) {
        out += L"F" + std::to_wstring(vk - VK_F1 + 1);
        return out;
    }
    if ((vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z')) {
        out.push_back(static_cast<wchar_t>(vk));
        return out;
    }
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) {
        out += L"Num" + std::to_wstring(vk - VK_NUMPAD0);
        return out;
    }
    switch (vk) {
        case VK_SPACE:  out += L"Space"; return out;
        case VK_TAB:    out += L"Tab"; return out;
        case VK_INSERT: out += L"Ins"; return out;
        case VK_DELETE: out += L"Del"; return out;
        case VK_HOME:   out += L"Home"; return out;
        case VK_END:    out += L"End"; return out;
        case VK_PRIOR:  out += L"PgUp"; return out;
        case VK_NEXT:   out += L"PgDn"; return out;
        case VK_PAUSE:  out += L"Pause"; return out;
        default: break;
    }
    const UINT sc = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
    wchar_t nameBuf[32]{};
    if (sc != 0 && GetKeyNameTextW(static_cast<LONG>(sc << 16), nameBuf, 32) > 0) {
        out += nameBuf;
        return out;
    }
    out += L"Key " + std::to_wstring(vk);
    return out;
}

uint32_t AudioPresetToBitrate(int preset) noexcept {
    switch (preset) {
        case 0:  return 96;   // Mic-only compact voice bitrate when Game Audio is Off
        case 1:  return 64;   // Low (64k • Small)
        case 2:  return 96;   // Medium (96k • Compact Default)
        case 3:  return 192;  // High (192k • Crisp)
        case 4:  return 256;  // Ultra (256k • Studio)
        default: return 128;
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
    RECT cr{};
    GetClientRect(hwnd, &cr);
    const UINT dpi = GetDpiForWindow(hwnd);
    const int cw = std::max(S(kMinClientWidth, dpi), static_cast<int>(cr.right - cr.left));
    RECT timerRc{S(16, dpi), S(46, dpi), cw - S(16, dpi), S(102, dpi)};
    RECT meterRc{S(16, dpi), S(300, dpi), cw - S(16, dpi), S(316, dpi)};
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

    // Presets adjust ONLY Quality % (never overwrite the user's chosen Size or FPS!).
    int pct = 80;
    if (preset == 0) pct = 45;
    else if (preset == 1) pct = 65;
    else if (preset == 2) pct = 80;
    else if (preset == 3) pct = 100;

    SendMessageW(st.qualitySlider, TBM_SETPOS, TRUE, pct);
    InvalidateRect(st.qualitySlider, nullptr, FALSE);
    UpdateQualityLabel(st);

    st.settings.videoQualityPreset = preset;
    st.settings.qualityPercent = pct;
    st.settings.qp = QualityPercentToQp(pct);
    st.updatingControls = false;
}

bool RegisterConfiguredHotkeys(UiState& st);
void RefreshButtonLabels(UiState& st, bool recording, bool paused);

const wchar_t* VendorEncoderTag(GpuVendor vendor) noexcept {
    if (vendor == GpuVendor::Nvidia) return L"NVENC";
    if (vendor == GpuVendor::Amd) return L"AMF";
    return L"QSV / MFT";
}

void UpdateGpuPillDisplay(UiState& st) {
    if (st.gpus.empty()) {
        st.gpuPillText = L"D3D11 Probe Failed";
    } else {
        if (st.selectedGpuListIdx >= st.gpus.size()) {
            st.selectedGpuListIdx = 0;
        }
        const auto& info = st.gpus[st.selectedGpuListIdx];
        const wchar_t* tag = VendorEncoderTag(info.vendor);
        wchar_t gpuText[256]{};
        if (st.gpus.size() > 1) {
            std::swprintf(gpuText, 256, L"%ls  \u2022  %ls  \u21C4", info.name.c_str(), tag);
        } else {
            std::swprintf(gpuText, 256, L"%ls  \u2022  %ls", info.name.c_str(), tag);
        }
        st.gpuPillText = gpuText;
    }
    if (st.gpuPillBtn) {
        SetWindowTextW(st.gpuPillBtn, st.gpuPillText.c_str());
        InvalidateRect(st.gpuPillBtn, nullptr, TRUE);
    }
}

void RecreateFontsForDpi(UiState& st, UINT dpi) {
    dpi = (dpi > 0) ? dpi : 96u;
    if (st.font) { DeleteObject(st.font); st.font = nullptr; }
    if (st.boldFont) { DeleteObject(st.boldFont); st.boldFont = nullptr; }
    if (st.brandFont) { DeleteObject(st.brandFont); st.brandFont = nullptr; }
    if (st.timerFont) { DeleteObject(st.timerFont); st.timerFont = nullptr; }
    if (st.smallFont) { DeleteObject(st.smallFont); st.smallFont = nullptr; }
    if (st.overlayFont) { DeleteObject(st.overlayFont); st.overlayFont = nullptr; }

    NONCLIENTMETRICSW ncm{};
    ncm.cbSize = sizeof(ncm);
    if (SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0, dpi)) {
        st.font = CreateFontIndirectW(&ncm.lfMessageFont);
        ncm.lfMessageFont.lfWeight = FW_SEMIBOLD;
        st.boldFont = CreateFontIndirectW(&ncm.lfMessageFont);
    } else {
        st.font = CreateFontW(-S(12, dpi), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                              DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                              CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
        st.boldFont = CreateFontW(-S(12, dpi), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                  DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                  CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    }
    st.brandFont = CreateFontW(-S(20, dpi), 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                               DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                               CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    st.timerFont = CreateFontW(-S(22, dpi), 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                               DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                               CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    st.smallFont = CreateFontW(-S(13, dpi), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                               DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                               CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    st.overlayFont = CreateFontW(-S(11, dpi), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                 DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                 CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");

    HINSTANCE hInst = GetModuleHandleW(nullptr);
    if (st.logoIcon) { DestroyIcon(st.logoIcon); st.logoIcon = nullptr; }
    if (st.logoIconLarge) { DestroyIcon(st.logoIconLarge); st.logoIconLarge = nullptr; }
    st.logoIcon = static_cast<HICON>(LoadImageW(hInst, MAKEINTRESOURCEW(101), IMAGE_ICON,
                                                S(20, dpi), S(20, dpi), LR_DEFAULTCOLOR));
    st.logoIconLarge = static_cast<HICON>(LoadImageW(hInst, MAKEINTRESOURCEW(101), IMAGE_ICON,
                                                     S(32, dpi), S(32, dpi), LR_DEFAULTCOLOR));

    // Re-apply scaled fonts to all existing child controls (critical on WM_DPICHANGED)
    if (st.hwnd) {
        EnumChildWindows(st.hwnd, [](HWND child, LPARAM lp) -> BOOL {
            const auto* s = reinterpret_cast<const UiState*>(lp);
            HFONT f = s->font;
            if (child == s->statusLabel) f = s->smallFont;
            else if (child == s->qualityValLabel) f = s->boldFont;
            if (f) SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(f), FALSE);
            return TRUE;
        }, reinterpret_cast<LPARAM>(&st));
    }

    const int cbSelH = S(18, dpi);
    HWND combos[] = {
        st.modeCombo, st.windowCombo, st.videoQualCombo, st.formatCombo,
        st.audioQualCombo, st.codecCombo, st.resCombo, st.fpsCombo,
        st.autoStopCombo, st.sysDevCombo, st.micDevCombo
    };
    for (HWND cb : combos) {
        if (cb) {
            SendMessageW(cb, CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), cbSelH);
        }
    }
}

void LayoutControls(UiState& st, int cw, int ch) {
    if (!st.hwnd || !st.modeCombo) return;
    const UINT dpi = st.dpi;
    auto d = [dpi](int v) noexcept { return S(v, dpi); };

    cw = std::max(d(kMinClientWidth), cw);
    st.clientW = cw;
    st.clientH = ch;

    HDWP hdwp = BeginDeferWindowPos(60);
    auto move = [&](HWND h, int x, int y, int w, int hgt) {
        if (!h) return;
        const int cwSafe = std::max(1, w);
        const int chSafe = std::max(1, hgt);
        if (hdwp) {
            hdwp = DeferWindowPos(hdwp, h, nullptr, x, y, cwSafe, chSafe, SWP_NOZORDER | SWP_NOACTIVATE);
        } else {
            SetWindowPos(h, nullptr, x, y, cwSafe, chSafe, SWP_NOZORDER | SWP_NOACTIVATE);
        }
    };

    // Header
    move(st.logoBtn, d(16), d(10), d(28), d(28));
    move(st.updateBtn, cw - d(136), d(11), d(56), d(26));
    move(st.minBtn, cw - d(74), d(11), d(28), d(26));
    move(st.closeBtn, cw - d(42), d(11), d(28), d(26));
    const int pillX = d(178);
    const int pillRight = (st.updateProgress >= 0) ? (cw - d(208)) : (cw - d(144));
    const int pillW = std::max(d(96), pillRight - pillX);
    move(st.gpuPillBtn, pillX, d(11), pillW, d(26));

    const int innerRight = cw - d(30);
    const int midX = cw / 2;

    // Card 2: Capture & Video Quality
    move(st.recordLabel, d(28), d(122), d(64), d(24));
    move(st.modeCombo, d(96), d(122), innerRight - d(96), d(140));

    move(st.windowLabel, d(28), d(154), d(64), d(24));
    move(st.refreshBtn, innerRight - d(68), d(154), d(68), d(24));
    move(st.windowCombo, d(96), d(154), (innerRight - d(74)) - d(96), d(200));

    const int fileComboW = d(114);
    const int fileLblW = d(36);
    const int fileComboX = innerRight - fileComboW;
    const int fileLblX = fileComboX - fileLblW - d(4);
    move(st.qualityLabel, d(28), d(188), d(64), d(24));
    move(st.formatCombo, fileComboX, d(188), fileComboW, d(120));
    move(st.fileLabel, fileLblX, d(188), fileLblW, d(24));
    move(st.videoQualCombo, d(96), d(188), std::max(d(120), fileLblX - d(10) - d(96)), d(160));

    // Card 3: Audio Mixer & VU Meters
    const int cleanW = d(94);
    const int micChkW = d(98);
    const int cleanX = innerRight - cleanW;
    const int micChkX = cleanX - micChkW - d(6);
    move(st.soundLabel, d(28), d(246), d(64), d(24));
    move(st.cleanMicCheck, cleanX, d(247), cleanW, d(22));
    move(st.micCheck, micChkX, d(247), micChkW, d(22));
    move(st.audioQualCombo, d(96), d(246), std::max(d(120), micChkX - d(8) - d(96)), d(160));

    const int valW = d(38);
    const int sysValX = midX - valW - d(8);
    move(st.sysVolLabel, d(28), d(278), d(64), d(22));
    move(st.sysVolSlider, d(94), d(277), std::max(d(60), sysValX - d(4) - d(94)), d(24));
    move(st.sysVolVal, sysValX, d(278), valW, d(22));

    const int micLblX = midX + d(6);
    const int micSliderX = micLblX + d(56);
    const int micValX = innerRight - valW;
    move(st.micVolLabel, micLblX, d(278), d(54), d(22));
    move(st.micVolSlider, micSliderX, d(277), std::max(d(60), micValX - d(4) - micSliderX), d(24));
    move(st.micVolVal, micValX, d(278), valW, d(22));

    // Primary Action Bar
    const int advBtnW = d(66);
    const int dirBtnW = d(58);
    const int copyBtnW = d(52);
    const int trimBtnW = d(50);
    const int pauseBtnW = d(88);
    const int gap = d(6);
    int rx = cw - d(16) - advBtnW;
    move(st.toggleAdvBtn, rx, d(334), advBtnW, d(38));
    rx -= (dirBtnW + gap);
    move(st.openDirBtn, rx, d(334), dirBtnW, d(38));
    rx -= (copyBtnW + gap);
    move(st.copyClipBtn, rx, d(334), copyBtnW, d(38));
    rx -= (trimBtnW + gap);
    move(st.trimBtn, rx, d(334), trimBtnW, d(38));
    rx -= (pauseBtnW + gap);
    move(st.pauseBtn, rx, d(334), pauseBtnW, d(38));
    const int recBtnW = std::max(d(140), rx - gap - d(16));
    move(st.recordBtn, d(16), d(334), recBtnW, d(38));

    move(st.statusLabel, d(18), d(378), cw - d(36), d(20));

    // Card 4: Advanced Panel
    const int fpsW = d(72);
    const int fpsLblW = d(30);
    const int resW = d(114);
    const int resLblW = d(34);
    const int fpsX = innerRight - fpsW;
    const int fpsLblX = fpsX - fpsLblW - d(4);
    const int resX = fpsLblX - resW - d(10);
    const int resLblX = resX - resLblW - d(4);
    move(st.encoderLabel, d(28), d(410), d(56), d(24));
    move(st.fpsCombo, fpsX, d(410), fpsW, d(220));
    move(st.fpsLabel, fpsLblX, d(410), fpsLblW, d(24));
    move(st.resCombo, resX, d(410), resW, d(140));
    move(st.sizeLabel, resLblX, d(410), resLblW, d(24));
    move(st.codecCombo, d(88), d(410), std::max(d(100), resLblX - d(10) - d(88)), d(120));

    const int autoStopW = d(136);
    const int autoStopLblW = d(68);
    const int qValW = d(38);
    const int autoStopX = innerRight - autoStopW;
    const int autoStopLblX = autoStopX - autoStopLblW - d(4);
    const int qValX = autoStopLblX - qValW - d(10);
    move(st.advQualityLabel, d(28), d(444), d(56), d(24));
    move(st.autoStopCombo, autoStopX, d(444), autoStopW, d(260));
    move(st.autoStopLabel, autoStopLblX, d(444), autoStopLblW, d(24));
    move(st.qualityValLabel, qValX, d(444), qValW, d(24));
    move(st.qualitySlider, d(88), d(443), std::max(d(70), qValX - d(4) - d(88)), d(24));

    // Row 3: Checkboxes row 1
    const int chkSpan = innerRight - d(28);
    const int c1W = d(68), c2W = d(58), c3W = d(122), c4W = d(172);
    const int extraGap = std::max(d(6), (chkSpan - (c1W + c2W + c3W + c4W)) / 3);
    int cx = d(28);
    move(st.cursorCheck, cx, d(478), c1W, d(22)); cx += c1W + extraGap;
    move(st.cueCheck, cx, d(478), c2W, d(22)); cx += c2W + extraGap;
    move(st.minOnRecCheck, cx, d(478), c3W, d(22)); cx += c3W + extraGap;
    move(st.showOverlayCheck, cx, d(478), std::max(c4W, innerRight - cx), d(22));

    // Row 4: Per-Game Auto-Profiles
    const int saveProfW = d(140);
    move(st.autoProfilesCheck, d(28), d(508), std::max(d(180), innerRight - saveProfW - d(10) - d(28)), d(22));
    move(st.saveProfileBtn, innerRight - saveProfW, d(506), saveProfW, d(26));

    // Row 5: Post-Recording Review & Trim Popup Toggle
    move(st.postRecPopupCheck, d(28), d(538), innerRight - d(28), d(22));

    // Row 6: Audio devices
    move(st.outputDevLabel, d(28), d(568), d(50), d(24));
    move(st.sysDevCombo, d(82), d(568), std::max(d(100), midX - d(10) - d(82)), d(200));
    move(st.micDevLabel, midX + d(6), d(568), d(34), d(24));
    move(st.micDevCombo, midX + d(44), d(568), std::max(d(100), innerRight - (midX + d(44))), d(200));

    // Row 7: Hotkeys
    move(st.hkRecLabel, d(28), d(602), d(60), d(24));
    move(st.hkRecBtn, d(92), d(601), std::max(d(100), midX - d(14) - d(92)), d(26));
    move(st.hkPauseLabel, midX + d(6), d(602), d(72), d(24));
    move(st.hkPauseBtn, midX + d(82), d(601), std::max(d(100), innerRight - (midX + d(82))), d(26));

    // Row 8: Save To
    move(st.saveToLabel, d(28), d(636), d(56), d(24));
    move(st.browseBtn, innerRight - d(68), d(636), d(68), d(24));
    move(st.outputEdit, d(88), d(636), std::max(d(140), (innerRight - d(74)) - d(88)), d(24));

    if (hdwp) {
        EndDeferWindowPos(hdwp);
    }
}

void ApplyAdvancedPanelVisibility(UiState& st, bool show) {
    if (!show && st.listeningHotkey != 0) {
        st.listeningHotkey = 0;
        RegisterConfiguredHotkeys(st);
        RefreshButtonLabels(st, st.engine.IsRecording(), st.engine.IsPaused());
    }
    st.settings.showAdvanced = show;
    const int cmd = show ? SW_SHOW : SW_HIDE;
    for (HWND h : st.advControls) {
        ShowWindow(h, cmd);
    }
    SetWindowTextW(st.toggleAdvBtn, show ? L"Simple \u25B4" : L"More \u25BE");

    const int curW = S(std::max(kMinClientWidth, st.logicalW), st.dpi);
    const int targetH = S(show ? kAdvancedHeight : kSimpleHeight, st.dpi);
    st.clientW = curW;
    st.clientH = targetH;
    SetWindowPos(st.hwnd, nullptr, 0, 0, curW, targetH, SWP_NOMOVE | SWP_NOZORDER);
    st.usesDwmCorners = ApplyWindowRounding(st.hwnd, curW, targetH, st.dpi);
    LayoutControls(st, curW, targetH);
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
    s.cleanMic = (SendMessageW(st.cleanMicCheck, BM_GETCHECK, 0, 0) == BST_CHECKED);
    s.systemVolumePct = static_cast<int>(SendMessageW(st.sysVolSlider, TBM_GETPOS, 0, 0));
    s.micVolumePct = static_cast<int>(SendMessageW(st.micVolSlider, TBM_GETPOS, 0, 0));

    const LRESULT sysIdx = SendMessageW(st.sysDevCombo, CB_GETCURSEL, 0, 0);
    s.sysAudioDeviceId = (sysIdx > 0 && static_cast<size_t>(sysIdx - 1) < st.sysDevices.size())
                             ? st.sysDevices[static_cast<size_t>(sysIdx - 1)].id : L"";
    const LRESULT micIdx = SendMessageW(st.micDevCombo, CB_GETCURSEL, 0, 0);
    s.micAudioDeviceId = (micIdx > 0 && static_cast<size_t>(micIdx - 1) < st.micDevices.size())
                             ? st.micDevices[static_cast<size_t>(micIdx - 1)].id : L"";

    if (s.captureMode == 0) {
        const LRESULT monSel = SendMessageW(st.windowCombo, CB_GETCURSEL, 0, 0);
        if (monSel >= 0) s.monitorIndex = static_cast<int>(monSel);
    }
    s.showOverlay = (SendMessageW(st.showOverlayCheck, BM_GETCHECK, 0, 0) == BST_CHECKED);
    s.captureCursor = (SendMessageW(st.cursorCheck, BM_GETCHECK, 0, 0) == BST_CHECKED);
    s.audioCue = (SendMessageW(st.cueCheck, BM_GETCHECK, 0, 0) == BST_CHECKED);
    s.minimizeOnRecord = (SendMessageW(st.minOnRecCheck, BM_GETCHECK, 0, 0) == BST_CHECKED);
    s.autoProfiles = (SendMessageW(st.autoProfilesCheck, BM_GETCHECK, 0, 0) == BST_CHECKED);
    s.postRecordPopup = (SendMessageW(st.postRecPopupCheck, BM_GETCHECK, 0, 0) == BST_CHECKED);
    s.autoStopMode = static_cast<int>(SendMessageW(st.autoStopCombo, CB_GETCURSEL, 0, 0));

    s.outputDir = ExtractDirectory(GetControlText(st.outputEdit));
    return s;
}

UiState* gHotkeyHookState = nullptr;

LRESULT CALLBACK FallbackHotkeyProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode == HC_ACTION && gHotkeyHookState && gHotkeyHookState->listeningHotkey == 0) {
        const auto* kb = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lParam);
        if (kb) {
            const bool isDown = (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN);
            const bool isUp = (wParam == WM_KEYUP || wParam == WM_SYSKEYUP);
            if (isDown || isUp) {
                auto checkBinding = [&](bool registered, UINT targetMod, UINT targetVk,
                                        bool& keyDownFlag, int hotkeyId) {
                    if (registered || kb->vkCode != targetVk) return;
                    if (isUp) {
                        keyDownFlag = false;
                        return;
                    }
                    UINT curMod = 0;
                    if (GetAsyncKeyState(VK_CONTROL) & 0x8000) curMod |= MOD_CONTROL;
                    if (GetAsyncKeyState(VK_MENU) & 0x8000) curMod |= MOD_ALT;
                    if (GetAsyncKeyState(VK_SHIFT) & 0x8000) curMod |= MOD_SHIFT;
                    if (curMod == (targetMod & (MOD_CONTROL | MOD_ALT | MOD_SHIFT))) {
                        if (!keyDownFlag) {
                            keyDownFlag = true;
                            PostMessageW(gHotkeyHookState->hwnd, WM_HOTKEY, static_cast<WPARAM>(hotkeyId), 0);
                        }
                    }
                };

                UiState& st = *gHotkeyHookState;
                checkBinding(st.recordHotkeyRegistered, st.settings.hotkeyRecordMod, st.settings.hotkeyRecord,
                             st.recordFallbackDown, kHotkeyIdRecord);
                if (st.settings.hotkeyPause != st.settings.hotkeyRecord ||
                    st.settings.hotkeyPauseMod != st.settings.hotkeyRecordMod) {
                    checkBinding(st.pauseHotkeyRegistered, st.settings.hotkeyPauseMod, st.settings.hotkeyPause,
                                 st.pauseFallbackDown, kHotkeyIdPause);
                }

            }
        }
    }
    return CallNextHookEx(nullptr, nCode, wParam, lParam);
}

void UnhookFallbackHotkeys(UiState& st) {
    if (st.fallbackKeyHook) {
        UnhookWindowsHookEx(st.fallbackKeyHook);
        st.fallbackKeyHook = nullptr;
    }
    if (gHotkeyHookState == &st) {
        gHotkeyHookState = nullptr;
    }
    st.recordFallbackDown = false;
    st.pauseFallbackDown = false;
}

bool RegisterConfiguredHotkeys(UiState& st) {
    UnregisterHotKey(st.hwnd, kHotkeyIdRecord);
    UnregisterHotKey(st.hwnd, kHotkeyIdPause);
    UnhookFallbackHotkeys(st);
    st.recordHotkeyRegistered = false;
    st.pauseHotkeyRegistered = false;
    if (st.listeningHotkey != 0) return true;

    auto tryRegister = [&](int id, UINT mod, UINT vk) -> bool {
        // Windows reserves unmodified F12 for the system debugger, so RegisterHotKey is unreliable for it.
        if (vk == VK_F12 && mod == 0) {
            return false;
        }
        return RegisterHotKey(st.hwnd, id, mod | MOD_NOREPEAT, vk) != 0;
    };

    st.recordHotkeyRegistered = tryRegister(kHotkeyIdRecord, st.settings.hotkeyRecordMod, st.settings.hotkeyRecord);
    const bool hasDistinctPause = (st.settings.hotkeyPause != st.settings.hotkeyRecord ||
                                   st.settings.hotkeyPauseMod != st.settings.hotkeyRecordMod);
    if (hasDistinctPause) {
        st.pauseHotkeyRegistered = tryRegister(kHotkeyIdPause, st.settings.hotkeyPauseMod, st.settings.hotkeyPause);
    } else {
        st.pauseHotkeyRegistered = true;
    }

    if (!st.recordHotkeyRegistered || !st.pauseHotkeyRegistered) {
        gHotkeyHookState = &st;
        st.fallbackKeyHook = SetWindowsHookExW(WH_KEYBOARD_LL, FallbackHotkeyProc, GetModuleHandleW(nullptr), 0);
        if (!st.fallbackKeyHook) {
            gHotkeyHookState = nullptr;
            return false;
        }
    }
    return true;
}

void RefreshButtonLabels(UiState& st, bool recording, bool paused) {
    const std::wstring recKey = FormatHotkey(st.settings.hotkeyRecordMod, st.settings.hotkeyRecord);
    const std::wstring pauseKey = FormatHotkey(st.settings.hotkeyPauseMod, st.settings.hotkeyPause);

    wchar_t buf[80]{};
    std::swprintf(buf, 80, L"%ls (%ls)",
                  recording ? L"\u25A0 Stop Recording" : L"\u25CF Start Recording",
                  recKey.c_str());
    SetWindowTextW(st.recordBtn, buf);
    InvalidateRect(st.recordBtn, nullptr, TRUE);

    std::swprintf(buf, 80, L"%ls (%ls)",
                  paused ? L"Resume" : L"Pause",
                  pauseKey.c_str());
    SetWindowTextW(st.pauseBtn, buf);
    InvalidateRect(st.pauseBtn, nullptr, TRUE);

    if (st.hkRecBtn) {
        SetWindowTextW(st.hkRecBtn, (st.listeningHotkey == 1) ? L"Press key..." : recKey.c_str());
        InvalidateRect(st.hkRecBtn, nullptr, TRUE);
    }
    if (st.hkPauseBtn) {
        SetWindowTextW(st.hkPauseBtn, (st.listeningHotkey == 2) ? L"Press key..." : pauseKey.c_str());
        InvalidateRect(st.hkPauseBtn, nullptr, TRUE);
    }
    if (!recording) {
        st.telemetryText = L"Ready  \u2022  Press " + recKey + L" to record";
        InvalidateLiveRegions(st.hwnd);
    }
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
    const bool isFullscreenMode = (modeIdx == 0);
    const bool isWindowMode = (modeIdx == 2);
    const bool sysAudioOn = (SendMessageW(st.audioQualCombo, CB_GETCURSEL, 0, 0) > 0);
    const bool micOn = (SendMessageW(st.micCheck, BM_GETCHECK, 0, 0) == BST_CHECKED);

    if (st.gpuPillBtn) EnableWindow(st.gpuPillBtn, !recording);
    if (st.updateBtn) EnableWindow(st.updateBtn, !recording && !st.updateBusy.load(std::memory_order_acquire));
    EnableWindow(st.modeCombo, !recording);
    EnableWindow(st.windowCombo, !recording && (isFullscreenMode || isWindowMode));
    EnableWindow(st.refreshBtn, !recording && (isFullscreenMode || isWindowMode));
    EnableWindow(st.videoQualCombo, !recording);
    EnableWindow(st.formatCombo, !recording);
    EnableWindow(st.audioQualCombo, !recording);
    EnableWindow(st.micCheck, !recording);
    EnableWindow(st.cleanMicCheck, !recording && micOn);
    EnableWindow(st.sysVolSlider, sysAudioOn);
    EnableWindow(st.micVolSlider, micOn);

    EnableWindow(st.codecCombo, !recording);
    EnableWindow(st.resCombo, !recording);
    EnableWindow(st.fpsCombo, !recording);
    EnableWindow(st.qualitySlider, !recording);
    EnableWindow(st.autoStopCombo, !recording);
    EnableWindow(st.showOverlayCheck, !recording);
    EnableWindow(st.cursorCheck, !recording);
    EnableWindow(st.cueCheck, !recording);
    EnableWindow(st.minOnRecCheck, !recording);
    EnableWindow(st.autoProfilesCheck, !recording);
    EnableWindow(st.saveProfileBtn, !recording);
    EnableWindow(st.postRecPopupCheck, !recording);
    EnableWindow(st.sysDevCombo, !recording && sysAudioOn);
    EnableWindow(st.micDevCombo, !recording && micOn);
    EnableWindow(st.hkRecBtn, !recording);
    EnableWindow(st.hkPauseBtn, !recording);
    EnableWindow(st.outputEdit, !recording);
    EnableWindow(st.browseBtn, !recording);

    EnableWindow(st.pauseBtn, recording);
    EnableWindow(st.trimBtn, !recording && !st.lastSavedPath.empty() && !st.trimBusy.load(std::memory_order_acquire));
    EnableWindow(st.copyClipBtn, !recording && !st.lastSavedPath.empty());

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


void StartUpdateCheck(UiState& st, bool manual) {
    if (st.updateBusy.exchange(true, std::memory_order_acq_rel)) {
        if (manual && st.statusLabel && !st.engine.IsRecording()) {
            SetWindowTextW(st.statusLabel, L"Already checking for updates...");
        }
        return;
    }
    if (st.updateBtn) {
        EnableWindow(st.updateBtn, FALSE);
    }
    if (manual && st.statusLabel && !st.engine.IsRecording()) {
        SetWindowTextW(st.statusLabel, L"Checking for updates...");
    }
    JoinUpdateThread(st);

    st.updateThread = std::thread([&st, manual]() {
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
                st.updateBusy.store(false, std::memory_order_release);
                PostUpdateStatus(st, L"Update v" + verW + L" ready \u2014 installs after recording stops.");
                return;
            }
            PostUpdateStatus(st, L"Downloading RecBai v" + verW + L"...");
            if (!st.shuttingDown.load(std::memory_order_acquire) && st.hwnd) {
                PostMessageW(st.hwnd, kWmUpdateProgress, 0, 0);
            }
            std::string err;
            auto shouldAbort = [&st]() {
                return st.shuttingDown.load(std::memory_order_acquire) || st.engine.IsRecording();
            };
            auto onProgress = [&st](int pct) {
                if (!st.shuttingDown.load(std::memory_order_acquire) && st.hwnd) {
                    PostMessageW(st.hwnd, kWmUpdateProgress, static_cast<WPARAM>(pct), 0);
                }
            };
            if (DownloadAndInstallUpdate(info.downloadUrl, err, shouldAbort, onProgress)) {
                st.updateBusy.store(false, std::memory_order_release);
                PostUpdateStatus(st, L"Installing RecBai v" + verW + L" and restarting...");
                if (!st.shuttingDown.load(std::memory_order_acquire)) {
                    PostMessageW(st.hwnd, kWmApplyUpdateExit, 0, 0);
                }
                return;
            } else if (st.engine.IsRecording() && !st.shuttingDown.load(std::memory_order_acquire)) {
                if (st.hwnd) PostMessageW(st.hwnd, kWmUpdateProgress, static_cast<WPARAM>(-1), 0);
                {
                    std::lock_guard<std::mutex> lock(st.updateMutex);
                    st.pendingUpdateUrl = info.downloadUrl;
                    st.pendingUpdateVersion = info.latestVersion;
                }
                st.updateBusy.store(false, std::memory_order_release);
                PostUpdateStatus(st, L"Update v" + verW + L" ready \u2014 installs after recording stops.");
                return;
            } else {
                if (!st.shuttingDown.load(std::memory_order_acquire) && st.hwnd) {
                    PostMessageW(st.hwnd, kWmUpdateProgress, static_cast<WPARAM>(-1), 0);
                }
                if (manual) {
                    st.updateBusy.store(false, std::memory_order_release);
                    PostUpdateStatus(st, L"Update download failed: " + Utf8ToWide(err));
                    return;
                }
            }
        } else if (manual) {
            st.updateBusy.store(false, std::memory_order_release);
            if (!info.error.empty()) {
                PostUpdateStatus(st, L"Update check failed: " + Utf8ToWide(info.error));
            } else {
                PostUpdateStatus(st, L"You are up to date (v" + Utf8ToWide(kAppVersion) + L").");
            }
            return;
        }
        st.updateBusy.store(false, std::memory_order_release);
        if (!st.shuttingDown.load(std::memory_order_acquire) && st.hwnd) {
            PostMessageW(st.hwnd, kWmUpdateStatus, 1, 0);  // Re-enable Update button silently
        }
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
        PostUpdateStatus(st, L"Downloading RecBai v" + Utf8ToWide(ver) + L"...");
        if (!st.shuttingDown.load(std::memory_order_acquire) && st.hwnd) {
            PostMessageW(st.hwnd, kWmUpdateProgress, 0, 0);
        }
        std::string err;
        auto shouldAbort = [&st]() {
            return st.shuttingDown.load(std::memory_order_acquire) || st.engine.IsRecording();
        };
        auto onProgress = [&st](int pct) {
            if (!st.shuttingDown.load(std::memory_order_acquire) && st.hwnd) {
                PostMessageW(st.hwnd, kWmUpdateProgress, static_cast<WPARAM>(pct), 0);
            }
        };
        if (DownloadAndInstallUpdate(url, err, shouldAbort, onProgress)) {
            PostUpdateStatus(st, L"Installing RecBai v" + Utf8ToWide(ver) + L" and restarting...");
            if (!st.shuttingDown.load(std::memory_order_acquire)) {
                PostMessageW(st.hwnd, kWmApplyUpdateExit, 0, 0);
            }
        } else if (!st.shuttingDown.load(std::memory_order_acquire) && st.hwnd) {
            PostMessageW(st.hwnd, kWmUpdateProgress, static_cast<WPARAM>(-1), 0);
        }
        st.updateBusy.store(false, std::memory_order_release);
    });
}

void PopulateWindowList(UiState& st) {
    const LRESULT modeIdx = SendMessageW(st.modeCombo, CB_GETCURSEL, 0, 0);
    SendMessageW(st.windowCombo, CB_RESETCONTENT, 0, 0);

    if (modeIdx == 0) {
        if (st.windowLabel) SetWindowTextW(st.windowLabel, L"Display:");
        st.monitors = D3DContext::ListDisplayMonitors();
        for (size_t i = 0; i < st.monitors.size(); ++i) {
            const LRESULT idx = SendMessageW(st.windowCombo, CB_ADDSTRING, 0,
                                             reinterpret_cast<LPARAM>(st.monitors[i].name.c_str()));
            if (idx >= 0) {
                SendMessageW(st.windowCombo, CB_SETITEMDATA, static_cast<WPARAM>(idx), static_cast<LPARAM>(i));
            }
        }
        if (!st.monitors.empty()) {
            const int sel = std::clamp(st.settings.monitorIndex, 0, static_cast<int>(st.monitors.size() - 1));
            SendMessageW(st.windowCombo, CB_SETCURSEL, sel, 0);
        }
        return;
    }

    if (st.windowLabel) SetWindowTextW(st.windowLabel, L"Window:");
    st.windows = ListCapturableWindows();
    for (const auto& w : st.windows) {
        if (w.hwnd == st.hwnd) continue;
        const LRESULT idx = SendMessageW(st.windowCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(w.title.c_str()));
        if (idx >= 0) {
            SendMessageW(st.windowCombo, CB_SETITEMDATA, static_cast<WPARAM>(idx), reinterpret_cast<LPARAM>(w.hwnd));
        }
    }
    if (SendMessageW(st.windowCombo, CB_GETCOUNT, 0, 0) > 0) {
        SendMessageW(st.windowCombo, CB_SETCURSEL, 0, 0);
    }
}

void UpdateTrayIconState(UiState& st, bool recording, bool paused);

bool CopyFileToClipboard(HWND hwnd, const std::wstring& filePath) {
    if (filePath.empty()) return false;
    if (GetFileAttributesW(filePath.c_str()) == INVALID_FILE_ATTRIBUTES) return false;
    const size_t bytes = sizeof(DROPFILES) + (filePath.size() + 2) * sizeof(wchar_t);
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes);
    if (!hMem) return false;
    auto* df = static_cast<DROPFILES*>(GlobalLock(hMem));
    if (!df) {
        GlobalFree(hMem);
        return false;
    }
    df->pFiles = sizeof(DROPFILES);
    df->fWide = TRUE;
    auto* dst = reinterpret_cast<wchar_t*>(reinterpret_cast<uint8_t*>(df) + sizeof(DROPFILES));
    std::memcpy(dst, filePath.c_str(), filePath.size() * sizeof(wchar_t));
    dst[filePath.size()] = L'\0';
    dst[filePath.size() + 1] = L'\0';
    GlobalUnlock(hMem);

    if (!OpenClipboard(hwnd)) {
        GlobalFree(hMem);
        return false;
    }
    EmptyClipboard();
    if (!SetClipboardData(CF_HDROP, hMem)) {
        GlobalFree(hMem);
        CloseClipboard();
        return false;
    }
    CloseClipboard();
    return true;
}

void ToggleRecording(UiState& st) {
    if (st.listeningHotkey != 0) {
        st.listeningHotkey = 0;
        RegisterConfiguredHotkeys(st);
        RefreshButtonLabels(st, st.engine.IsRecording(), st.engine.IsPaused());
    }
    if (st.engine.IsRecording()) {
        KillTimer(st.hwnd, kStatsTimerId);
        HideStatusOverlay(st);
        st.engine.Stop();
        const auto stats = st.engine.GetStats();
        PlayCueBeepAsync(st.settings.audioCue, 520, 90);
        if (!st.activeRecordingPath.empty()) {
            if (stats.bytesWritten > 0) {
                st.lastSavedPath = st.activeRecordingPath;
            }
            st.activeRecordingPath.clear();
        }
        UpdateTrayIconState(st, false, false);
        UpdateControlEnabledState(st, false);
        st.timerText = L"IDLE  00:00:00";
        st.sysPeak = 0.0f;
        st.micPeak = 0.0f;

        wchar_t msg[256]{};
        std::swprintf(msg, 256, L"%ls  \u2022  %.2f MB  \u2022  Drops: %llu",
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
        if (stats.bytesWritten > 0) {
            QueueOrShowPostRecordReview(st);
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
        const LRESULT sel = SendMessageW(st.windowCombo, CB_GETCURSEL, 0, 0);
        if (sel >= 0) {
            HWND itemHwnd = reinterpret_cast<HWND>(
                SendMessageW(st.windowCombo, CB_GETITEMDATA, static_cast<WPARAM>(sel), 0));
            if (itemHwnd && IsWindow(itemHwnd) && IsWindowVisible(itemHwnd) && !IsIconic(itemHwnd)) {
                cfg.targetWindow = itemHwnd;
            } else {
                cfg.targetWindow = FindWindowByTitleSubstring(GetControlText(st.windowCombo));
            }
        }
        if (!cfg.targetWindow) {
            SetWindowTextW(st.statusLabel, L"Selected window closed \u2014 click Refresh.");
            return;
        }
    } else {
        cfg.mode = CaptureMode::Fullscreen;
        if (st.monitors.empty()) {
            st.monitors = D3DContext::ListDisplayMonitors();
        }
        const int monIdx = std::clamp(st.settings.monitorIndex, 0,
                                      st.monitors.empty() ? 0 : static_cast<int>(st.monitors.size() - 1));
        if (!st.monitors.empty()) {
            const auto& m = st.monitors[static_cast<size_t>(monIdx)];
            cfg.displayAdapterIndex = static_cast<int>(m.adapterIndex);
            cfg.monitorIndex = m.outputIndex;
            st.activeMonitorRect = m.desktopRect;
        }
    }
    if (cfg.mode != CaptureMode::Fullscreen) {
        HWND monRef = (cfg.mode == CaptureMode::Window && cfg.targetWindow && IsWindow(cfg.targetWindow))
                          ? cfg.targetWindow
                          : GetForegroundWindow();
        if (monRef == st.hwnd) monRef = nullptr;
        HMONITOR hMon = monRef ? MonitorFromWindow(monRef, MONITOR_DEFAULTTONEAREST)
                               : MonitorFromWindow(st.hwnd, MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (hMon && GetMonitorInfoW(hMon, &mi)) {
            st.activeMonitorRect = mi.rcMonitor;
        } else {
            st.activeMonitorRect = RECT{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
        }
    }

    HWND profileHwnd = (cfg.mode == CaptureMode::Window && cfg.targetWindow)
                           ? cfg.targetWindow
                           : ((cfg.mode == CaptureMode::Game) ? GetForegroundWindow() : nullptr);
    const std::wstring targetExe = ExtractWindowExeName(profileHwnd);
    if (!targetExe.empty()) {
        st.lastTargetExe = targetExe;
    }

    int effCodec = st.settings.codec;
    int effRes = st.settings.resolution;
    int effFpsIdx = st.settings.fpsIndex;
    int effQualPct = st.settings.qualityPercent;
    int effAutoStop = st.settings.autoStopMode;
    std::wstring appliedProfileExe;
    if (st.settings.autoProfiles && !targetExe.empty()) {
        GameProfile gp{};
        if (LoadGameProfile(targetExe, gp)) {
            effCodec = gp.codec;
            effRes = gp.resolution;
            effFpsIdx = gp.fpsIndex;
            effQualPct = gp.qualityPercent;
            effAutoStop = gp.autoStopMode;
            appliedProfileExe = targetExe;
            LogLine("INFO", "Auto-Profile applied for %ls (codec=%d, res=%d, fpsIdx=%d, qual=%d%%, autoStop=%d).",
                    targetExe.c_str(), effCodec, effRes, effFpsIdx, effQualPct, effAutoStop);
        }
    }

    cfg.encodeAdapterIndex = st.settings.preferredGpuIndex;
    cfg.codec = (effCodec == 1) ? VideoCodec::H264
              : (effCodec == 2) ? VideoCodec::AV1
                                : VideoCodec::HEVC;
    if (effRes == 1) {
        cfg.outWidth = 1920; cfg.outHeight = 1080;
    } else if (effRes == 2) {
        cfg.outWidth = 1600; cfg.outHeight = 900;
    } else if (effRes == 3) {
        cfg.outWidth = 1280; cfg.outHeight = 720;
    } else if (effRes == 4) {
        cfg.outWidth = 854;  cfg.outHeight = 480;
    }

    cfg.fps = (effFpsIdx == 0) ? 30u
            : (effFpsIdx == 1) ? 48u
            : (effFpsIdx == 3) ? 75u
            : (effFpsIdx == 4) ? 90u
            : (effFpsIdx == 5) ? 120u
            : (effFpsIdx == 6) ? 144u
            : (effFpsIdx == 7) ? 165u : 60u;
    cfg.rateControl = RateControlMode::CQP;
    cfg.qp = QualityPercentToQp(effQualPct);
    cfg.bitrateKbps = 15000;

    std::wstring outW = GetControlText(st.outputEdit);
    std::wstring autoPrefix = L"RecBai";
    if (cfg.mode == CaptureMode::Window && cfg.targetWindow) {
        autoPrefix = ExtractWindowPrefix(cfg.targetWindow);
    } else if (cfg.mode == CaptureMode::Game) {
        autoPrefix = ExtractWindowPrefix(GetForegroundWindow());
    }
    const size_t outSlash = outW.find_last_of(L"\\/");
    const std::wstring curFileName = (outSlash != std::wstring::npos) ? outW.substr(outSlash + 1) : outW;
    const bool isAutoDefaultName = outW.empty() || curFileName.rfind(L"RecBai_", 0) == 0;
    if (isAutoDefaultName) {
        const std::wstring dir = st.settings.outputDir.empty() ? GetDefaultVideosDir() : st.settings.outputDir;
        outW = MakeTimestampedPath(dir, autoPrefix.c_str(), st.settings.outputFormat, cfg.codec);
        SetWindowTextW(st.outputEdit, outW.c_str());
    }
    cfg.enableSystemAudio = (st.settings.audioQualityPreset > 0);
    cfg.enableMic = st.settings.enableMic;
    cfg.cleanMic = st.settings.cleanMic;
    cfg.sysAudioDeviceId = st.settings.sysAudioDeviceId;
    cfg.micAudioDeviceId = st.settings.micAudioDeviceId;
    cfg.audioBitrateKbps = AudioPresetToBitrate(st.settings.audioQualityPreset);
    cfg.systemVolume = static_cast<float>(st.settings.systemVolumePct) / 100.0f;
    cfg.micVolume = static_cast<float>(st.settings.micVolumePct) / 100.0f;

    cfg.captureCursor = st.settings.captureCursor;
    cfg.autoStopSeconds = 0;
    cfg.autoStopBytes = 0;
    switch (effAutoStop) {
        case 1: cfg.autoStopSeconds = 30u; break;
        case 2: cfg.autoStopSeconds = 60u; break;
        case 3: cfg.autoStopSeconds = 90u; break;
        case 4: cfg.autoStopSeconds = 120u; break;
        case 5: cfg.autoStopBytes = 20ULL * 1024ULL * 1024ULL; break;
        case 6: cfg.autoStopBytes = 25ULL * 1024ULL * 1024ULL; break;
        case 7: cfg.autoStopBytes = 50ULL * 1024ULL * 1024ULL; break;
        case 8: cfg.autoStopBytes = 100ULL * 1024ULL * 1024ULL; break;
        case 9: cfg.autoStopBytes = 1024ULL * 1024ULL * 1024ULL; break;
        default: break;
    }

    const std::wstring outDir = ExtractDirectory(outW);
    if (!outDir.empty()) CreateDirectoryW(outDir.c_str(), nullptr);
    cfg.outputPath = WideToUtf8(outW);

    // Play start chime BEFORE opening WASAPI loopback so the beep is never recorded into the video.
    PlayCueBeepSync(st.settings.audioCue, 880, 75);

    if (st.engine.Start(cfg)) {
        st.pendingPostRecordReview = false;
        if (st.trimHwnd && IsWindow(st.trimHwnd)) {
            DestroyWindow(st.trimHwnd);
        }
        st.activeRecordingPath = outW;
        st.wasRecording = true;
        UpdateTrayIconState(st, true, false);
        SetTimer(st.hwnd, kStatsTimerId, 100, nullptr);
        UpdateControlEnabledState(st, true);
        st.timerText = L"\u25CF REC  00:00:00";
        st.telemetryText = L"Starting capture...";
        if (!appliedProfileExe.empty()) {
            const std::wstring pMsg = L"Recording (Auto-Profile: " + appliedProfileExe + L")...";
            SetWindowTextW(st.statusLabel, pMsg.c_str());
        } else {
            SetWindowTextW(st.statusLabel, L"Recording in progress...");
        }
        ShowOrUpdateStatusOverlay(st, L"REC 00:00", kColAccentRed);
        InvalidateLiveRegions(st.hwnd);

        if (st.settings.minimizeOnRecord && IsWindowVisible(st.hwnd)) {
            st.autoMinimizedForRec = true;
            ShowWindow(st.hwnd, SW_HIDE);
        }
    }
}

void HandlePauseToggle(UiState& st) {
    if (!st.engine.IsRecording()) return;
    if (st.engine.IsPaused()) {
        // Resuming: play chime BEFORE unpausing audio so the beep is never recorded.
        PlayCueBeepSync(st.settings.audioCue, 780, 60);
        const bool nowPaused = st.engine.TogglePause();
        UpdateTrayIconState(st, true, nowPaused);
        RefreshButtonLabels(st, true, nowPaused);
    } else {
        // Pausing: pause audio FIRST, then play chime.
        const bool nowPaused = st.engine.TogglePause();
        PlayCueBeepAsync(st.settings.audioCue, 620, 60, false, 25);
        UpdateTrayIconState(st, true, nowPaused);
        RefreshButtonLabels(st, true, nowPaused);
    }
    InvalidateLiveRegions(st.hwnd);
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
        if (EndsWithInsensitiveW(fileBuf, L".mkv")) {
            SendMessageW(st.formatCombo, CB_SETCURSEL, 1, 0);
            st.settings.outputFormat = 1;
            UpdateControlEnabledState(st, st.engine.IsRecording());
        } else if (EndsWithInsensitiveW(fileBuf, L".mp4")) {
            SendMessageW(st.formatCombo, CB_SETCURSEL, 0, 0);
            st.settings.outputFormat = 0;
            UpdateControlEnabledState(st, st.engine.IsRecording());
        }
        SaveAppSettings(st.settings);
    }
}

HICON CreateStatusBadgeIcon(HICON baseIcon, COLORREF dotColor) {
    constexpr int sz = 16;
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = sz;
    bmi.bmiHeader.biHeight = -sz;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HDC dc = CreateCompatibleDC(nullptr);
    HBITMAP colorBmp = CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HBITMAP maskBmp = CreateBitmap(sz, sz, 1, 1, nullptr);
    if (!colorBmp || !maskBmp || !bits) {
        if (colorBmp) DeleteObject(colorBmp);
        if (maskBmp) DeleteObject(maskBmp);
        if (dc) DeleteDC(dc);
        return nullptr;
    }

    std::memset(bits, 0, sz * sz * 4);
    HGDIOBJ oldBmp = SelectObject(dc, colorBmp);
    if (baseIcon) {
        DrawIconEx(dc, 0, 0, baseIcon, sz, sz, 0, nullptr, DI_NORMAL);
    }
    SelectObject(dc, oldBmp);
    DeleteDC(dc);

    auto* px = static_cast<uint8_t*>(bits);
    const float cx = 12.0f, cy = 12.0f;
    for (int y = 7; y < sz; ++y) {
        for (int x = 7; x < sz; ++x) {
            const float dx = static_cast<float>(x) - cx;
            const float dy = static_cast<float>(y) - cy;
            const float d2 = dx * dx + dy * dy;
            if (d2 <= 16.0f) {
                const size_t idx = (static_cast<size_t>(y) * sz + static_cast<size_t>(x)) * 4;
                if (d2 <= 9.5f) {
                    px[idx + 0] = GetBValue(dotColor);
                    px[idx + 1] = GetGValue(dotColor);
                    px[idx + 2] = GetRValue(dotColor);
                    px[idx + 3] = 255;
                } else {
                    px[idx + 0] = 20;
                    px[idx + 1] = 20;
                    px[idx + 2] = 24;
                    px[idx + 3] = 255;
                }
            }
        }
    }

    ICONINFO ii{};
    ii.fIcon = TRUE;
    ii.hbmMask = maskBmp;
    ii.hbmColor = colorBmp;
    HICON out = CreateIconIndirect(&ii);
    DeleteObject(colorBmp);
    DeleteObject(maskBmp);
    return out;
}

void AddTrayIcon(UiState& st) {
    if (st.trayAdded) return;
    st.trayIconIdle = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(101));
    if (!st.trayIconIdle) st.trayIconIdle = LoadIconW(nullptr, IDI_APPLICATION);
    st.trayIconRec = CreateStatusBadgeIcon(st.trayIconIdle, RGB(239, 68, 68));
    st.trayIconPause = CreateStatusBadgeIcon(st.trayIconIdle, RGB(245, 158, 11));

    st.trayIcon.cbSize = sizeof(st.trayIcon);
    st.trayIcon.hWnd = st.hwnd;
    st.trayIcon.uID = 1;
    st.trayIcon.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    st.trayIcon.uCallbackMessage = kWmTrayIcon;
    st.trayIcon.hIcon = st.trayIconIdle;
    const std::wstring tip = L"RecBai \u2014 GPU Recorder (" +
        FormatHotkey(st.settings.hotkeyRecordMod, st.settings.hotkeyRecord) + L")";
    wcsncpy_s(st.trayIcon.szTip, tip.c_str(), _TRUNCATE);
    if (Shell_NotifyIconW(NIM_ADD, &st.trayIcon)) {
        st.trayAdded = true;
    }
}

void UpdateTrayIconState(UiState& st, bool recording, bool paused) {
    if (!st.trayAdded) return;
    const std::wstring key = FormatHotkey(st.settings.hotkeyRecordMod, st.settings.hotkeyRecord);
    std::wstring tip;
    if (!recording) {
        st.trayIcon.hIcon = st.trayIconIdle;
        tip = L"RecBai \u2014 GPU Recorder (" + key + L")";
    } else if (paused) {
        st.trayIcon.hIcon = st.trayIconPause ? st.trayIconPause : st.trayIconIdle;
        tip = L"RecBai \u2014 PAUSED";
    } else {
        st.trayIcon.hIcon = st.trayIconRec ? st.trayIconRec : st.trayIconIdle;
        tip = L"RecBai \u2014 RECORDING (" + key + L" to stop)";
    }
    wcsncpy_s(st.trayIcon.szTip, tip.c_str(), _TRUNCATE);
    st.trayIcon.uFlags = NIF_ICON | NIF_TIP;
    Shell_NotifyIconW(NIM_MODIFY, &st.trayIcon);
}

void UpdateTrayTooltip(UiState& st) {
    UpdateTrayIconState(st, st.engine.IsRecording(), st.engine.IsPaused());
}

void RemoveTrayIcon(UiState& st) {
    if (st.trayAdded) {
        Shell_NotifyIconW(NIM_DELETE, &st.trayIcon);
        st.trayAdded = false;
    }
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

    const UINT dpi = st.dpi;
    auto d = [dpi](int v) noexcept { return S(v, dpi); };

    // Rounded outer frame border (only on Windows 10 GDI region fallback; Win11 DWM renders native anti-aliased border)
    if (!st.usesDwmCorners) {
        HPEN borderPen = CreatePen(PS_SOLID, 1, kColCardBorder);
        HGDIOBJ oldNullBr = SelectObject(hdc, GetStockObject(NULL_BRUSH));
        HGDIOBJ oldBPen = SelectObject(hdc, borderPen);
        RoundRect(hdc, 0, 0, cw, ch, d(kWindowRadius), d(kWindowRadius));
        SelectObject(hdc, oldNullBr);
        SelectObject(hdc, oldBPen);
        DeleteObject(borderPen);
    }

    const int midX = cw / 2;
    const int cardRad = d(12);

    // 1. Brand Header (Clickable Logo + "RecBai vX.Y.Z"; GPU Pill is an interactive button)
    HGDIOBJ oldFont = SelectObject(hdc, st.brandFont);
    SetTextColor(hdc, kColText);
    RECT brandRc{d(50), d(10), d(126), d(38)};
    DrawTextW(hdc, L"RecBai", -1, &brandRc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    SelectObject(hdc, st.smallFont);
    SetTextColor(hdc, kColMuted);
    const std::wstring verStr = L"v" + Utf8ToWide(kAppVersion);
    RECT verRc{d(118), d(14), d(174), d(38)};
    DrawTextW(hdc, verStr.c_str(), -1, &verRc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    // Mini update progress bar beside the Update button when actively downloading/installing
    if (st.updateProgress >= 0) {
        RECT barRc{cw - d(200), d(19), cw - d(142), d(29)};
        DrawRoundedRect(hdc, barRc, d(5), kColMeterBg, kColCardBorder);
        const int innerW = (barRc.right - barRc.left) - 2;
        const int pct = std::clamp(st.updateProgress, 0, 100);
        const int fillW = (innerW * pct) / 100;
        if (fillW > 0) {
            const COLORREF barCol = (pct >= 100) ? kColAccentGreen : kColAccentBlue;
            RECT fillRc{barRc.left + 1, barRc.top + 1, barRc.left + 1 + fillW, barRc.bottom - 1};
            DrawRoundedRect(hdc, fillRc, d(4), barCol, barCol);
        }
    }

    // 2. Unified Timer + Telemetry Card
    RECT timerCard{d(16), d(46), cw - d(16), d(100)};
    DrawRoundedRect(hdc, timerCard, cardRad, kColCard, kColCardBorder);

    SelectObject(hdc, st.timerFont);
    const bool rec = st.engine.IsRecording();
    const bool paused = st.engine.IsPaused();
    SetTextColor(hdc, !rec ? kColMuted : (paused ? kColPausedAmber : kColRecRed));
    RECT tLeft{d(30), d(52), d(244), d(94)};
    DrawTextW(hdc, st.timerText.c_str(), -1, &tLeft, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    SelectObject(hdc, st.smallFont);
    SetTextColor(hdc, kColMuted);
    RECT tRight{d(244), d(52), cw - d(30), d(94)};
    DrawTextW(hdc, st.telemetryText.c_str(), -1, &tRight, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

    // 3. Capture & Video Quality Card
    RECT capCard{d(16), d(110), cw - d(16), d(224)};
    DrawRoundedRect(hdc, capCard, cardRad, kColCard, kColCardBorder);

    // 4. Audio Mixer & VU Meters Card
    RECT audCard{d(16), d(234), cw - d(16), d(322)};
    DrawRoundedRect(hdc, audCard, cardRad, kColCard, kColCardBorder);

    DrawVuMeterBar(hdc, RECT{d(96), d(304), midX - d(10), d(312)}, st.sysPeak);
    DrawVuMeterBar(hdc, RECT{midX + d(64), d(304), cw - d(30), d(312)}, st.micPeak);

    // 5. Advanced Card
    if (st.settings.showAdvanced) {
        RECT advCard{d(16), d(398), cw - d(16), std::max(d(kAdvancedHeight - 14), ch - d(14))};
        DrawRoundedRect(hdc, advCard, cardRad, kColCard, kColCardBorder);
    }

    // Subtle bottom-right resize grip indicator
    HPEN gripPen = CreatePen(PS_SOLID, 1, kColBtnBorder);
    HGDIOBJ oldGripPen = SelectObject(hdc, gripPen);
    MoveToEx(hdc, cw - d(13), ch - d(5), nullptr); LineTo(hdc, cw - d(5), ch - d(13));
    MoveToEx(hdc, cw - d(9), ch - d(5), nullptr);  LineTo(hdc, cw - d(5), ch - d(9));
    SelectObject(hdc, oldGripPen);
    DeleteObject(gripPen);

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
    } else if (dis->CtlID == kIdGpuPillBtn) {
        fill = pressed ? kColSurface : kColCard;
        border = (!disabled && st.gpus.size() > 1) ? kColAccentBlue : kColCardBorder;
    } else if (dis->CtlID == kIdMinBtn || dis->CtlID == kIdLogoBtn || dis->CtlID == kIdUpdateBtn) {
        fill = pressed ? kColSurface : kColCard;
        border = kColCardBorder;
    } else if ((dis->CtlID == kIdHkRecBtn && st.listeningHotkey == 1) ||
               (dis->CtlID == kIdHkPauseBtn && st.listeningHotkey == 2)) {
        fill = kColAccentPurple;
        border = kColAccentPurple;
    } else if (pressed) {
        fill = kColSurface;
    }

    const bool insideCard = (dis->CtlID == kIdRefreshBtn || dis->CtlID == kIdBrowseBtn ||
                             dis->CtlID == kIdHkRecBtn || dis->CtlID == kIdHkPauseBtn ||
                             dis->CtlID == kIdSaveProfileBtn);
    FillRect(hdc, &rc, insideCard ? st.cardBrush : st.bgBrush);
    const int radius = S((dis->CtlID == kIdGpuPillBtn) ? 12 : 8, st.dpi);
    DrawRoundedRect(hdc, rc, radius, fill, border);

    if (dis->CtlID == kIdLogoBtn && st.logoIcon) {
        const int icoSz = S(20, st.dpi);
        const int ix = rc.left + ((rc.right - rc.left) - icoSz) / 2;
        const int iy = rc.top + ((rc.bottom - rc.top) - icoSz) / 2;
        DrawIconEx(hdc, ix, iy, st.logoIcon, icoSz, icoSz, 0, nullptr, DI_NORMAL);
        return;
    }

    wchar_t text[160]{};
    GetWindowTextW(dis->hwndItem, text, 160);
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, txt);
    HFONT useFont = isPrimary ? st.boldFont : ((dis->CtlID == kIdGpuPillBtn || dis->CtlID == kIdUpdateBtn) ? st.smallFont : st.font);
    HGDIOBJ oldFont = SelectObject(hdc, useFont);
    RECT txtRc = rc;
    if (dis->CtlID == kIdGpuPillBtn) {
        const int pad = S(10, st.dpi);
        txtRc.left += pad;
        txtRc.right -= pad;
        DrawTextW(hdc, text, -1, &txtRc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    } else {
        DrawTextW(hdc, text, -1, &txtRc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }
    SelectObject(hdc, oldFont);
}

LRESULT HandleSliderCustomDraw(LPNMCUSTOMDRAW cd, HWND slider, COLORREF accent) {
    if (cd->dwDrawStage == CDDS_PREPAINT) {
        return CDRF_NOTIFYITEMDRAW;
    }
    if (cd->dwDrawStage == CDDS_ITEMPREPAINT) {
        const UINT dpi = GetDpiForWindow(slider);
        if (cd->dwItemSpec == TBCD_CHANNEL) {
            RECT r = cd->rc;
            const int mid = (r.top + r.bottom) / 2;
            const int halfH = std::max(2, S(3, dpi));
            const int rad = std::max(2, S(4, dpi));
            RECT track{r.left, mid - halfH, r.right, mid + halfH};
            DrawRoundedRect(cd->hdc, track, rad, kColMeterBg, kColCardBorder);

            RECT thumbRc{};
            SendMessageW(slider, TBM_GETTHUMBRECT, 0, reinterpret_cast<LPARAM>(&thumbRc));
            const int thumbCenterX = std::clamp(
                static_cast<int>((thumbRc.left + thumbRc.right) / 2),
                static_cast<int>(track.left),
                static_cast<int>(track.right));
            if (thumbCenterX > track.left + 2) {
                RECT filled{track.left, track.top, thumbCenterX, track.bottom};
                DrawRoundedRect(cd->hdc, filled, rad, accent, accent);
            }
            return CDRF_SKIPDEFAULT;
        }
        if (cd->dwItemSpec == TBCD_THUMB) {
            RECT r = cd->rc;
            DrawRoundedRect(cd->hdc, r, std::max(3, S(6, dpi)), kColText, kColCardBorder);
            return CDRF_SKIPDEFAULT;
        }
    }
    return CDRF_DODEFAULT;
}

void CreateChildControls(UiState& st, HINSTANCE hInst) {
    st.settings = LoadAppSettings();
    st.dpi = GetDpiForWindow(st.hwnd);
    if (st.dpi == 0) st.dpi = 96u;
    st.logicalW = std::clamp(st.settings.windowWidth, kMinClientWidth, 1200);
    st.clientW = S(st.logicalW, st.dpi);
    st.bgBrush = CreateSolidBrush(kColBg);
    st.cardBrush = CreateSolidBrush(kColCard);
    st.surfaceBrush = CreateSolidBrush(kColSurface);

    RecreateFontsForDpi(st, st.dpi);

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



    st.logoBtn = makeOwnerButton(L"", 16, 10, 28, 28, kIdLogoBtn);
    st.gpuPillBtn = makeOwnerButton(L"Detecting GPU...", 178, 11, st.clientW - 322, 26, kIdGpuPillBtn);
    st.updateBtn = makeOwnerButton(L"Update", st.clientW - 136, 11, 56, 26, kIdUpdateBtn);
    st.minBtn = makeOwnerButton(L"\u2014", st.clientW - 74, 11, 28, 26, kIdMinBtn);
    st.closeBtn = makeOwnerButton(L"\u2715", st.clientW - 42, 11, 28, 26, kIdCloseBtn);

    // ===== CARD 2: RECORDING SOURCE & VIDEO QUALITY =====
    st.recordLabel = makeLabel(L"Record:", 28, 122, 64, 24);
    st.modeCombo = makeCombo(96, 122, 382, 120, kIdModeCombo);
    SendMessageW(st.modeCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Entire Screen"));
    SendMessageW(st.modeCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Active Game (Auto)"));
    SendMessageW(st.modeCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Specific Window"));
    SendMessageW(st.modeCombo, CB_SETCURSEL, st.settings.captureMode, 0);

    st.windowLabel = makeLabel(L"Window:", 28, 154, 64, 24);
    st.windowCombo = makeCombo(96, 154, 308, 180, kIdWindowCombo);
    st.refreshBtn = makeOwnerButton(L"Refresh", 410, 154, 68, 24, kIdRefreshBtn);

    st.qualityLabel = makeLabel(L"Quality:", 28, 188, 64, 24);
    st.videoQualCombo = makeCombo(96, 188, 214, 140, kIdVideoQualCombo);
    SendMessageW(st.videoQualCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Low (45% \u2022 Tiny File)"));
    SendMessageW(st.videoQualCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Medium (65% \u2022 Balanced)"));
    SendMessageW(st.videoQualCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"High (80% \u2022 Sharp & Small)"));
    SendMessageW(st.videoQualCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Ultra (100% \u2022 Best)"));
    SendMessageW(st.videoQualCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Custom % (More)"));
    SendMessageW(st.videoQualCombo, CB_SETCURSEL, st.settings.videoQualityPreset, 0);

    st.fileLabel = makeLabel(L"File:", 324, 188, 36, 24);
    st.formatCombo = makeCombo(370, 188, 108, 100, kIdFormatCombo);
    SendMessageW(st.formatCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"MP4 (Default)"));
    SendMessageW(st.formatCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"MKV (Safe)"));
    SendMessageW(st.formatCombo, CB_SETCURSEL, st.settings.outputFormat, 0);

    // ===== CARD 3: AUDIO MIXER & VU METERS =====
    st.soundLabel = makeLabel(L"Sound:", 28, 246, 64, 24);
    st.audioQualCombo = makeCombo(96, 246, 178, 140, kIdAudioQualCombo);
    SendMessageW(st.audioQualCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Off (Mute Game)"));
    SendMessageW(st.audioQualCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Low (64k \u2022 Small)"));
    SendMessageW(st.audioQualCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Medium (96k)"));
    SendMessageW(st.audioQualCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"High (192k \u2022 Crisp)"));
    SendMessageW(st.audioQualCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Ultra (256k)"));
    SendMessageW(st.audioQualCombo, CB_SETCURSEL, st.settings.audioQualityPreset, 0);

    st.micCheck = makeCheck(L"Record Mic", 282, 247, 98, 22, kIdMicCheck, st.settings.enableMic);
    st.cleanMicCheck = makeCheck(L"Clean Mic", 386, 247, 94, 22, kIdCleanMicCheck, st.settings.cleanMic);

    st.sysVolLabel = makeLabel(L"Game Vol:", 28, 278, 64, 22);
    st.sysVolSlider = makeSlider(94, 277, 114, 24, kIdSysVolSlider, 0, 150, st.settings.systemVolumePct);
    st.sysVolVal = makeLabel(L"100%", 210, 278, 36, 22, kIdSysVolVal);

    st.micVolLabel = makeLabel(L"Mic Vol:", 262, 278, 54, 22);
    st.micVolSlider = makeSlider(318, 277, 118, 24, kIdMicVolSlider, 0, 150, st.settings.micVolumePct);
    st.micVolVal = makeLabel(L"100%", 440, 278, 38, 22, kIdMicVolVal);
    UpdateVolumeLabels(st);

    // ===== PRIMARY ACTION BAR =====
    st.recordBtn = makeOwnerButton(L"\u25CF Start Recording (F11)", 16, 334, 164, 38, kIdRecordBtn);
    st.pauseBtn = makeOwnerButton(L"Pause (F12)", 186, 334, 92, 38, kIdPauseBtn);
    st.trimBtn = makeOwnerButton(L"Trim", 260, 334, 50, 38, kIdTrimBtn);
    st.copyClipBtn = makeOwnerButton(L"Copy", 316, 334, 52, 38, kIdCopyClipBtn);
    st.openDirBtn = makeOwnerButton(L"Videos", 374, 334, 58, 38, kIdOpenDirBtn);
    st.toggleAdvBtn = makeOwnerButton(L"More \u25BE", 438, 334, 66, 38, kIdToggleAdvBtn);

    st.statusLabel = makeLabel(L"Ready \u2014 Videos save automatically to Videos\\RecBai.", 18, 378, 474, 20, kIdStatusLabel, st.smallFont);

    // ===== CARD 4: MORE / ADVANCED PANEL =====
    st.encoderLabel = makeLabel(L"Encoder:", 28, 410, 56, 24, 0, nullptr, true);
    st.codecCombo = makeCombo(86, 410, 116, 100, kIdCodecCombo, true);
    SendMessageW(st.codecCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"HEVC (Sharp)"));
    SendMessageW(st.codecCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"H.264 (Classic)"));
    SendMessageW(st.codecCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"AV1 (Newest)"));
    SendMessageW(st.codecCombo, CB_SETCURSEL, st.settings.codec, 0);

    st.sizeLabel = makeLabel(L"Size:", 212, 410, 34, 24, 0, nullptr, true);
    st.resCombo = makeCombo(248, 410, 114, 120, kIdResCombo, true);
    SendMessageW(st.resCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Original"));
    SendMessageW(st.resCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"1080p HD"));
    SendMessageW(st.resCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"900p Tiny"));
    SendMessageW(st.resCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"720p HD"));
    SendMessageW(st.resCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"480p Small"));
    SendMessageW(st.resCombo, CB_SETCURSEL, st.settings.resolution, 0);

    st.fpsLabel = makeLabel(L"FPS:", 372, 410, 30, 24, 0, nullptr, true);
    st.fpsCombo = makeCombo(406, 410, 72, 220, kIdFpsCombo, true);
    SendMessageW(st.fpsCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"30"));
    SendMessageW(st.fpsCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"48"));
    SendMessageW(st.fpsCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"60"));
    SendMessageW(st.fpsCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"75"));
    SendMessageW(st.fpsCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"90"));
    SendMessageW(st.fpsCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"120"));
    SendMessageW(st.fpsCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"144"));
    SendMessageW(st.fpsCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"165"));
    SendMessageW(st.fpsCombo, CB_SETCURSEL, st.settings.fpsIndex, 0);

    st.advQualityLabel = makeLabel(L"Quality:", 28, 444, 56, 24, 0, nullptr, true);
    st.qualitySlider = makeSlider(86, 443, 134, 24, kIdQualitySlider, 10, 100, st.settings.qualityPercent, true);
    st.qualityValLabel = makeLabel(L"80%", 224, 444, 38, 24, kIdQualityValLabel, st.boldFont, true);
    UpdateQualityLabel(st);

    st.autoStopLabel = makeLabel(L"Auto-Stop:", 274, 444, 68, 24, 0, nullptr, true);
    st.autoStopCombo = makeCombo(346, 444, 132, 240, kIdAutoStopCombo, true);
    SendMessageW(st.autoStopCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Off"));
    SendMessageW(st.autoStopCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"30 sec"));
    SendMessageW(st.autoStopCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"60 sec"));
    SendMessageW(st.autoStopCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"90 sec"));
    SendMessageW(st.autoStopCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"120 sec"));
    SendMessageW(st.autoStopCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"20 MB (Discord)"));
    SendMessageW(st.autoStopCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"25 MB (Discord)"));
    SendMessageW(st.autoStopCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"50 MB (Discord)"));
    SendMessageW(st.autoStopCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"100 MB (Discord)"));
    SendMessageW(st.autoStopCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"1 GB (Discord)"));
    SendMessageW(st.autoStopCombo, CB_SETCURSEL, st.settings.autoStopMode, 0);

    st.cursorCheck = makeCheck(L"Cursor", 28, 478, 68, 22, kIdCursorCheck, st.settings.captureCursor, true);
    st.cueCheck = makeCheck(L"Beep", 102, 478, 58, 22, kIdCueCheck, st.settings.audioCue, true);
    st.minOnRecCheck = makeCheck(L"Hide on Record", 168, 478, 122, 22, kIdMinOnRecCheck, st.settings.minimizeOnRecord, true);
    st.showOverlayCheck = makeCheck(L"In-Game Status Overlay", 298, 478, 172, 22, kIdShowOverlayCheck, st.settings.showOverlay, true);

    st.autoProfilesCheck = makeCheck(L"Per-Game Auto-Profiles", 28, 508, 200, 22, kIdAutoProfilesCheck, st.settings.autoProfiles, true);
    st.saveProfileBtn = makeOwnerButton(L"Save Game Profile", 338, 506, 140, 26, kIdSaveProfileBtn, true);

    st.postRecPopupCheck = makeCheck(L"Review & Trim Popup After Recording", 28, 538, 280, 22, kIdPostRecPopupCheck, st.settings.postRecordPopup, true);

    st.outputDevLabel = makeLabel(L"Output:", 28, 538, 50, 24, 0, nullptr, true);
    st.sysDevCombo = makeCombo(80, 538, 156, 180, kIdSysDevCombo, true);
    st.sysDevices = ListAudioDevices(true);
    SendMessageW(st.sysDevCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Default Output"));
    int sysSel = 0;
    for (size_t i = 0; i < st.sysDevices.size(); ++i) {
        SendMessageW(st.sysDevCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(st.sysDevices[i].name.c_str()));
        if (!st.settings.sysAudioDeviceId.empty() && st.sysDevices[i].id == st.settings.sysAudioDeviceId) {
            sysSel = static_cast<int>(i + 1);
        }
    }
    SendMessageW(st.sysDevCombo, CB_SETCURSEL, sysSel, 0);

    st.micDevLabel = makeLabel(L"Mic:", 244, 538, 34, 24, 0, nullptr, true);
    st.micDevCombo = makeCombo(280, 538, 198, 180, kIdMicDevCombo, true);
    st.micDevices = ListAudioDevices(false);
    SendMessageW(st.micDevCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Default Mic"));
    int micSel = 0;
    for (size_t i = 0; i < st.micDevices.size(); ++i) {
        SendMessageW(st.micDevCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(st.micDevices[i].name.c_str()));
        if (!st.settings.micAudioDeviceId.empty() && st.micDevices[i].id == st.settings.micAudioDeviceId) {
            micSel = static_cast<int>(i + 1);
        }
    }
    SendMessageW(st.micDevCombo, CB_SETCURSEL, micSel, 0);

    st.hkRecLabel = makeLabel(L"Rec Key:", 28, 572, 60, 24, 0, nullptr, true);
    st.hkRecBtn = makeOwnerButton(L"F11", 92, 571, 114, 26, kIdHkRecBtn, true);

    st.hkPauseLabel = makeLabel(L"Pause Key:", 226, 572, 72, 24, 0, nullptr, true);
    st.hkPauseBtn = makeOwnerButton(L"F12", 302, 571, 114, 26, kIdHkPauseBtn, true);

    st.saveToLabel = makeLabel(L"Save To:", 28, 606, 56, 24, 0, nullptr, true);
    const std::wstring defaultOut = MakeTimestampedPath(
        st.settings.outputDir, L"RecBai", st.settings.outputFormat, SelectedCodec(st));
    st.outputEdit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", defaultOut.c_str(),
                                    WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | WS_TABSTOP,
                                    88, 606, 316, 24, st.hwnd,
                                    reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdOutputEdit)), hInst, nullptr);
    setFont(st.outputEdit, st.font);
    st.advControls.push_back(st.outputEdit);
    st.browseBtn = makeOwnerButton(L"Browse", 410, 606, 68, 24, kIdBrowseBtn, true);

    st.gpus = D3DContext::ListHardwareAdapters();
    st.selectedGpuListIdx = 0;
    if (!st.gpus.empty()) {
        bool foundSaved = false;
        if (st.settings.preferredGpuIndex >= 0) {
            for (size_t i = 0; i < st.gpus.size(); ++i) {
                if (static_cast<int>(st.gpus[i].adapterIndex) == st.settings.preferredGpuIndex) {
                    st.selectedGpuListIdx = i;
                    foundSaved = true;
                    break;
                }
            }
        }
        if (!foundSaved) {
            // Default to dedicated NVIDIA/AMD GPU on Optimus / hybrid laptops.
            for (size_t i = 0; i < st.gpus.size(); ++i) {
                if (st.gpus[i].vendor == GpuVendor::Nvidia) {
                    st.selectedGpuListIdx = i;
                    break;
                }
            }
            if (st.gpus[st.selectedGpuListIdx].vendor != GpuVendor::Nvidia) {
                for (size_t i = 0; i < st.gpus.size(); ++i) {
                    if (st.gpus[i].vendor == GpuVendor::Amd) {
                        st.selectedGpuListIdx = i;
                        break;
                    }
                }
            }
            st.settings.preferredGpuIndex = static_cast<int>(st.gpus[st.selectedGpuListIdx].adapterIndex);
        }
    }
    UpdateGpuPillDisplay(st);

    if (st.settings.videoQualityPreset < 4) {
        ApplyVideoQualityPresetToUi(st, st.settings.videoQualityPreset);
    }

    const int cbSelH = S(18, st.dpi);
    HWND initCombos[] = {
        st.modeCombo, st.windowCombo, st.videoQualCombo, st.formatCombo,
        st.audioQualCombo, st.codecCombo, st.resCombo, st.fpsCombo,
        st.autoStopCombo, st.sysDevCombo, st.micDevCombo
    };
    for (HWND cb : initCombos) {
        if (cb) SendMessageW(cb, CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), cbSelH);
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
            StartUpdateCheck(*st, false);
            return 0;
        }
        case WM_NCCALCSIZE: {
            if (wParam == TRUE) {
                return 0;  // Remove standard non-client border while preserving WS_THICKFRAME resizing
            }
            break;
        }
        case WM_NCPAINT: {
            if (st && !st->usesDwmCorners) {
                return 0;  // Prevent Windows 10 from painting a gray legacy border over our rounded region
            }
            break;
        }
        case WM_NCACTIVATE: {
            if (st && !st->usesDwmCorners) {
                return TRUE;
            }
            break;
        }
        case WM_DPICHANGED: {
            if (st) {
                const UINT newDpi = HIWORD(wParam);
                const auto* suggested = reinterpret_cast<const RECT*>(lParam);
                if (newDpi > 0 && newDpi != st->dpi) {
                    st->dpi = newDpi;
                    RecreateFontsForDpi(*st, newDpi);
                }
                const int targetW = S(std::max(kMinClientWidth, st->logicalW), st->dpi);
                const int targetH = S(st->settings.showAdvanced ? kAdvancedHeight : kSimpleHeight, st->dpi);
                const int x = suggested ? suggested->left : 0;
                const int y = suggested ? suggested->top : 0;
                const UINT flags = (suggested ? 0u : SWP_NOMOVE) | SWP_NOZORDER | SWP_NOACTIVATE;
                st->handlingDpiChange = true;
                SetWindowPos(hwnd, nullptr, x, y, targetW, targetH, flags);
                st->handlingDpiChange = false;
                st->usesDwmCorners = ApplyWindowRounding(hwnd, targetW, targetH, st->dpi);
                LayoutControls(*st, targetW, targetH);
                RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
            }
            return 0;
        }
        case WM_GETMINMAXINFO: {
            auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
            if (mmi) {
                const UINT dpi = st ? st->dpi : 96u;
                const int fixedH = S((st && st->settings.showAdvanced) ? kAdvancedHeight : kSimpleHeight, dpi);
                mmi->ptMinTrackSize.x = S(kMinClientWidth, dpi);
                mmi->ptMinTrackSize.y = fixedH;
                mmi->ptMaxTrackSize.x = S(1200, dpi);
                mmi->ptMaxTrackSize.y = fixedH;
            }
            return 0;
        }
        case WM_NCHITTEST: {
            POINT pt{static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam))};
            ScreenToClient(hwnd, &pt);
            RECT cr{};
            GetClientRect(hwnd, &cr);
            const int cw = cr.right - cr.left;
            const int ch = cr.bottom - cr.top;
            const UINT dpi = st ? st->dpi : 96u;
            const int border = S(kResizeBorder, dpi);

            if (pt.x < border) return HTLEFT;
            if (pt.x >= cw - border) return HTRIGHT;
            if (pt.x >= cw - S(16, dpi) && pt.y >= ch - S(16, dpi)) return HTRIGHT;

            // Titlebar drag region (only outside logoBtn, gpuPillBtn, minBtn, closeBtn)
            if (pt.y >= 0 && pt.y < S(44, dpi) && pt.x > S(46, dpi) && pt.x < S(176, dpi)) {
                return HTCAPTION;
            }
            return HTCLIENT;
        }
        case WM_EXITSIZEMOVE: {
            if (st) {
                RECT cr{};
                GetClientRect(hwnd, &cr);
                const int logical = MulDiv(cr.right - cr.left, 96, static_cast<int>(st->dpi > 0 ? st->dpi : 96u));
                st->logicalW = std::clamp(logical, kMinClientWidth, 1200);
                st->settings.windowWidth = st->logicalW;
                SaveAppSettings(st->settings);
            }
            return 0;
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
            } else if (id == kIdGpuPillBtn && code == BN_CLICKED) {
                if (st->engine.IsRecording()) return 0;
                if (st->gpus.size() > 1) {
                    st->selectedGpuListIdx = (st->selectedGpuListIdx + 1) % st->gpus.size();
                    const auto& sel = st->gpus[st->selectedGpuListIdx];
                    st->settings.preferredGpuIndex = static_cast<int>(sel.adapterIndex);
                    UpdateGpuPillDisplay(*st);
                    SaveAppSettings(st->settings);
                    const std::wstring gpuMsg = L"Encoder GPU switched to " + sel.name + L" (" +
                                                VendorEncoderTag(sel.vendor) + L").";
                    SetWindowTextW(st->statusLabel, gpuMsg.c_str());
                } else if (st->gpus.size() == 1) {
                    const std::wstring gpuMsg = L"Single GPU detected: " + st->gpus[0].name + L".";
                    SetWindowTextW(st->statusLabel, gpuMsg.c_str());
                }
                return 0;
            } else if (id == kIdUpdateBtn && code == BN_CLICKED) {
                if (!st->engine.IsRecording()) {
                    StartUpdateCheck(*st, true);
                }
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
            } else if (id == kIdRefreshBtn && code == BN_CLICKED) {
                PopulateWindowList(*st);
            } else if (id == kIdBrowseBtn && code == BN_CLICKED) {
                BrowseOutputFile(*st);
            } else if (id == kIdToggleAdvBtn && code == BN_CLICKED) {
                ApplyAdvancedPanelVisibility(*st, !st->settings.showAdvanced);
                SaveAppSettings(st->settings);
            } else if (id == kIdTrimBtn && code == BN_CLICKED) {
                ShowQuickTrimWindow(*st);
            } else if (id == kIdCopyClipBtn && code == BN_CLICKED) {
                if (CopyFileToClipboard(hwnd, st->lastSavedPath)) {
                    SetWindowTextW(st->statusLabel, L"Video copied! Press Ctrl+V in Discord or Explorer to paste.");
                } else {
                    SetWindowTextW(st->statusLabel, L"No saved video available to copy.");
                }
            } else if (id == kIdOpenDirBtn && code == BN_CLICKED) {
                std::wstring dir = ExtractDirectory(GetControlText(st->outputEdit));
                if (dir.empty()) dir = GetDefaultVideosDir();
                CreateDirectoryW(dir.c_str(), nullptr);
                ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            } else if (id == kIdSaveProfileBtn && code == BN_CLICKED) {
                st->settings = ReadSettingsFromUi(*st);
                std::wstring targetExe;
                if (st->settings.captureMode == 2) {
                    const LRESULT sel = SendMessageW(st->windowCombo, CB_GETCURSEL, 0, 0);
                    if (sel >= 0) {
                        HWND wHwnd = reinterpret_cast<HWND>(
                            SendMessageW(st->windowCombo, CB_GETITEMDATA, static_cast<WPARAM>(sel), 0));
                        targetExe = ExtractWindowExeName(wHwnd);
                    }
                }
                if (targetExe.empty()) {
                    targetExe = st->lastTargetExe;
                }
                if (targetExe.empty()) {
                    SetWindowTextW(st->statusLabel, L"Select a game in Specific Window or record a game once to save its profile.");
                } else {
                    GameProfile gp{};
                    gp.codec = st->settings.codec;
                    gp.resolution = st->settings.resolution;
                    gp.fpsIndex = st->settings.fpsIndex;
                    gp.qualityPercent = st->settings.qualityPercent;
                    gp.autoStopMode = st->settings.autoStopMode;
                    SaveGameProfile(targetExe, gp);
                    const std::wstring profMsg = L"Saved Auto-Profile for " + targetExe + L" in recbai.ini.";
                    SetWindowTextW(st->statusLabel, profMsg.c_str());
                }
            } else if (id == kIdVideoQualCombo && code == CBN_SELCHANGE) {
                const int preset = static_cast<int>(SendMessageW(st->videoQualCombo, CB_GETCURSEL, 0, 0));
                if (preset < 4) {
                    ApplyVideoQualityPresetToUi(*st, preset);
                } else {
                    st->settings.videoQualityPreset = 4;
                    if (!st->settings.showAdvanced) ApplyAdvancedPanelVisibility(*st, true);
                }
                SaveAppSettings(st->settings);
            } else if ((id == kIdAudioQualCombo || id == kIdMicCheck || id == kIdCleanMicCheck) &&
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
                UpdateControlEnabledState(*st, st->engine.IsRecording());
                SaveAppSettings(st->settings);
            } else if ((id == kIdResCombo || id == kIdFpsCombo) && code == CBN_SELCHANGE) {
                st->settings = ReadSettingsFromUi(*st);
                SaveAppSettings(st->settings);
            } else if ((id == kIdHkRecBtn || id == kIdHkPauseBtn) && code == BN_CLICKED) {
                const int target = (id == kIdHkRecBtn) ? 1 : 2;
                st->listeningHotkey = (st->listeningHotkey == target) ? 0 : target;
                RegisterConfiguredHotkeys(*st);
                RefreshButtonLabels(*st, st->engine.IsRecording(), st->engine.IsPaused());
                if (st->listeningHotkey != 0) {
                    SetWindowTextW(st->statusLabel, L"Press any key (or Ctrl/Alt/Shift + key)... Esc to cancel.");
                    SetFocus(hwnd);
                } else {
                    SetWindowTextW(st->statusLabel, L"Hotkey unchanged.");
                }
            } else if (id == kIdModeCombo && code == CBN_SELCHANGE) {
                st->settings = ReadSettingsFromUi(*st);
                PopulateWindowList(*st);
                UpdateControlEnabledState(*st, st->engine.IsRecording());
                SaveAppSettings(st->settings);
            } else if (id == kIdWindowCombo && code == CBN_SELCHANGE) {
                st->settings = ReadSettingsFromUi(*st);
                SaveAppSettings(st->settings);
            } else if (id == kIdAutoStopCombo && code == CBN_SELCHANGE) {
                st->settings = ReadSettingsFromUi(*st);
                UpdateControlEnabledState(*st, st->engine.IsRecording());
                SaveAppSettings(st->settings);
            } else if ((id == kIdSysDevCombo || id == kIdMicDevCombo) && code == CBN_SELCHANGE) {
                st->settings = ReadSettingsFromUi(*st);
                SaveAppSettings(st->settings);
            } else if ((id == kIdCursorCheck || id == kIdCueCheck ||
                        id == kIdMinOnRecCheck || id == kIdShowOverlayCheck ||
                        id == kIdAutoProfilesCheck || id == kIdPostRecPopupCheck) &&
                       code == BN_CLICKED) {
                st->settings = ReadSettingsFromUi(*st);
                SaveAppSettings(st->settings);
            }
            return 0;
        }
        case WM_HOTKEY: {
            if (!st || st->listeningHotkey != 0) break;
            const int hkId = static_cast<int>(wParam);
            if (hkId == kHotkeyIdRecord) ToggleRecording(*st);
            else if (hkId == kHotkeyIdPause) HandlePauseToggle(*st);
            return 0;
        }
        case kWmUpdateStatus: {
            if (st) {
                if (st->updateBtn) {
                    EnableWindow(st->updateBtn, !st->engine.IsRecording() && !st->updateBusy.load(std::memory_order_acquire));
                }
                if (wParam == 0 && !st->engine.IsRecording()) {
                    std::wstring text;
                    {
                        std::lock_guard<std::mutex> lock(st->updateMutex);
                        text = st->updateBanner;
                    }
                    SetWindowTextW(st->statusLabel, text.c_str());
                }
            }
            return 0;
        }
        case kWmUpdateProgress: {
            if (st) {
                const int rawPct = static_cast<int>(static_cast<intptr_t>(wParam));
                const int nextPct = (rawPct < 0) ? -1 : std::clamp(rawPct, 0, 100);
                const bool visChanged = (st->updateProgress < 0) != (nextPct < 0);
                st->updateProgress = nextPct;
                if (visChanged) {
                    LayoutControls(*st, st->clientW, st->clientH);
                }
                RECT hdrRc{0, 0, st->clientW, S(44, st->dpi)};
                InvalidateRect(hwnd, &hdrRc, FALSE);
            }
            return 0;
        }
        case kWmTrimDone: {
            if (st) {
                std::wstring banner, trimmedPath;
                {
                    std::lock_guard<std::mutex> lock(st->trimMutex);
                    banner = st->trimResultBanner;
                    trimmedPath = st->trimResultPath;
                }
                if (wParam != 0 && !trimmedPath.empty()) {
                    st->lastSavedPath = trimmedPath;
                    PlayCueBeepAsync(st->settings.audioCue, 760, 70, true);
                }
                SetWindowTextW(st->statusLabel, banner.c_str());
                UpdateControlEnabledState(*st, st->engine.IsRecording());
            }
            return 0;
        }
        case kWmApplyUpdateExit: {
            if (st && !st->engine.IsRecording()) {
                PostMessageW(hwnd, WM_CLOSE, 0, 0);
            }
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
                                  stats.paused ? L"PAUSED" : L"\u25CF REC",
                                  hrs, mins, secs);
                    st->timerText = timerBuf;

                    wchar_t telBuf[128]{};
                    std::swprintf(telBuf, 128, L"%.1f FPS  \u2022  %.2f MB  \u2022  Drops %llu",
                                  stats.avgFps,
                                  static_cast<double>(stats.bytesWritten) / (1024.0 * 1024.0),
                                  static_cast<unsigned long long>(stats.videoDrops));
                    st->telemetryText = telBuf;

                    wchar_t ovBuf[32]{};
                    if (stats.paused) {
                        ShowOrUpdateStatusOverlay(*st, L"PAUSED", kColPausedAmber);
                    } else {
                        if (hrs > 0) std::swprintf(ovBuf, 32, L"REC %d:%02d:%02d", hrs, mins, secs);
                        else std::swprintf(ovBuf, 32, L"REC %02d:%02d", mins, secs);
                        ShowOrUpdateStatusOverlay(*st, ovBuf, kColAccentRed);
                    }

                    st->sysPeak = std::max(stats.sysAudioLevel, st->sysPeak * 0.72f);
                    st->micPeak = std::max(stats.micAudioLevel, st->micPeak * 0.72f);
                    InvalidateLiveRegions(hwnd);
                } else if (st->wasRecording) {
                    KillTimer(hwnd, kStatsTimerId);
                    HideStatusOverlay(*st);
                    st->wasRecording = false;
                    if (!st->activeRecordingPath.empty()) {
                        if (stats.bytesWritten > 0) {
                            st->lastSavedPath = st->activeRecordingPath;
                        }
                        st->activeRecordingPath.clear();
                    }
                    UpdateTrayIconState(*st, false, false);
                    if (stats.bytesWritten > 0) {
                        PlayCueBeepAsync(st->settings.audioCue, 520, 90);
                    }
                    st->sysPeak = 0.0f;
                    st->micPeak = 0.0f;
                    st->timerText = L"IDLE  00:00:00";
                    wchar_t stopMsg[256]{};
                    std::swprintf(stopMsg, 256, L"%ls  \u2022  %.2f MB  \u2022  Drops: %llu",
                                  stats.statusText.c_str(),
                                  static_cast<double>(stats.bytesWritten) / (1024.0 * 1024.0),
                                  static_cast<unsigned long long>(stats.videoDrops));
                    UpdateControlEnabledState(*st, false);
                    st->telemetryText = stopMsg;
                    SetWindowTextW(st->statusLabel, stopMsg);
                    const std::wstring nextFile = MakeTimestampedPath(
                        st->settings.outputDir, L"RecBai", SelectedFormat(*st), SelectedCodec(*st));
                    SetWindowTextW(st->outputEdit, nextFile.c_str());
                    InvalidateLiveRegions(hwnd);
                    if (st->autoMinimizedForRec) {
                        st->autoMinimizedForRec = false;
                        ShowWindow(hwnd, SW_RESTORE);
                    }
                    if (stats.bytesWritten > 0) {
                        QueueOrShowPostRecordReview(*st);
                    }
                    ApplyPendingUpdateIfAny(*st);
                }
            }
            return 0;
        }
        case WM_SIZE: {
            if (st) {
                if (wParam == SIZE_MINIMIZED) {
                    ShowWindow(hwnd, SW_HIDE);
                    return 0;
                }
                const int cw = LOWORD(lParam);
                const int ch = HIWORD(lParam);
                if (cw > 0 && ch > 0) {
                    if (!st->handlingDpiChange) {
                        const int logical = MulDiv(cw, 96, static_cast<int>(st->dpi > 0 ? st->dpi : 96u));
                        st->logicalW = std::clamp(logical, kMinClientWidth, 1200);
                    }
                    st->usesDwmCorners = ApplyWindowRounding(hwnd, cw, ch, st->dpi);
                    LayoutControls(*st, cw, ch);
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
            }
            return 0;
        }
        case WM_ACTIVATE: {
            if (st && LOWORD(wParam) != WA_INACTIVE && st->pendingPostRecordReview &&
                !st->engine.IsRecording() && !st->shuttingDown.load(std::memory_order_acquire)) {
                PostMessageW(hwnd, kWmOpenPendingReview, 0, 0);
            }
            return 0;
        }
        case kWmOpenPendingReview: {
            if (st && st->pendingPostRecordReview && !st->engine.IsRecording() &&
                !st->shuttingDown.load(std::memory_order_acquire)) {
                st->pendingPostRecordReview = false;
                ShowQuickTrimWindow(*st, true);
            }
            return 0;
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
                if (st->engine.IsRecording()) {
                    st->engine.Stop();
                }
                st->settings = ReadSettingsFromUi(*st);
                SaveAppSettings(st->settings);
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
                UnhookFallbackHotkeys(*st);
                RemoveTrayIcon(*st);
                st->engine.Stop();
                if (st->aboutHwnd && IsWindow(st->aboutHwnd)) DestroyWindow(st->aboutHwnd);
                if (st->whatsNewHwnd && IsWindow(st->whatsNewHwnd)) DestroyWindow(st->whatsNewHwnd);
                if (st->overlayHwnd && IsWindow(st->overlayHwnd)) DestroyWindow(st->overlayHwnd);
                if (st->trimHwnd && IsWindow(st->trimHwnd)) DestroyWindow(st->trimHwnd);
                if (st->font) DeleteObject(st->font);
                if (st->boldFont) DeleteObject(st->boldFont);
                if (st->brandFont) DeleteObject(st->brandFont);
                if (st->timerFont) DeleteObject(st->timerFont);
                if (st->smallFont) DeleteObject(st->smallFont);
                if (st->overlayFont) DeleteObject(st->overlayFont);
                if (st->logoIcon) DestroyIcon(st->logoIcon);
                if (st->logoIconLarge) DestroyIcon(st->logoIconLarge);
                if (st->trayIconRec) DestroyIcon(st->trayIconRec);
                if (st->trayIconPause) DestroyIcon(st->trayIconPause);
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
    constexpr DWORD style = WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
    const std::wstring title = L"RecBai v" + Utf8ToWide(kAppVersion);
    HWND hwnd = CreateWindowExW(
        0, kClassName, title.c_str(),
        style, CW_USEDEFAULT, CW_USEDEFAULT,
        kMinClientWidth, kSimpleHeight,
        nullptr, nullptr, hInstance, &state);
    if (!hwnd) {
        return 1;
    }

    if (startMinimized) {
        ShowWindow(hwnd, SW_HIDE);
    } else {
        ShowWindow(hwnd, nCmdShow);
        UpdateWindow(hwnd);
        const std::wstring curVer = Utf8ToWide(kAppVersion);
        if (state.settings.lastSeenVersion != curVer) {
            state.settings.lastSeenVersion = curVer;
            SaveAppSettings(state.settings);
            ShowWhatsNewWindow(state);
        }
    }

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (state.listeningHotkey != 0 && (msg.message == WM_KEYDOWN || msg.message == WM_SYSKEYDOWN)) {
            const UINT vk = static_cast<UINT>(msg.wParam);
            if (vk == VK_ESCAPE) {
                state.listeningHotkey = 0;
                RegisterConfiguredHotkeys(state);
                RefreshButtonLabels(state, state.engine.IsRecording(), state.engine.IsPaused());
                SetWindowTextW(state.statusLabel, L"Hotkey capture cancelled.");
                continue;
            }
            if (IsModifierVk(vk)) {
                continue;
            }
            if (vk >= 0x08u && vk <= 0xFEu) {
                UINT mod = 0;
                if (GetKeyState(VK_CONTROL) & 0x8000) mod |= MOD_CONTROL;
                if (GetKeyState(VK_MENU) & 0x8000) mod |= MOD_ALT;
                if (GetKeyState(VK_SHIFT) & 0x8000) mod |= MOD_SHIFT;

                if (state.listeningHotkey == 1) {
                    state.settings.hotkeyRecord = vk;
                    state.settings.hotkeyRecordMod = mod;
                } else {
                    state.settings.hotkeyPause = vk;
                    state.settings.hotkeyPauseMod = mod;
                }
                state.listeningHotkey = 0;
                SaveAppSettings(state.settings);
                const bool hkOk = RegisterConfiguredHotkeys(state);
                UpdateTrayTooltip(state);
                RefreshButtonLabels(state, state.engine.IsRecording(), state.engine.IsPaused());
                const std::wstring keyName = FormatHotkey(mod, vk);
                if (state.settings.hotkeyRecord == state.settings.hotkeyPause &&
                    state.settings.hotkeyRecordMod == state.settings.hotkeyPauseMod) {
                    SetWindowTextW(state.statusLabel, (L"Hotkey set to " + keyName + L" (matches other key \u2014 pick a unique key).").c_str());
                } else if (!hkOk) {
                    SetWindowTextW(state.statusLabel, (L"Hotkey " + keyName + L" may be in use by another app.").c_str());
                } else {
                    SetWindowTextW(state.statusLabel, (L"Hotkey set to " + keyName + L".").c_str());
                }
                continue;
            }
        }
        if (!IsDialogMessageW(hwnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    state.shuttingDown.store(true, std::memory_order_release);
    StopTrimPreviewWorker(state);
    JoinTrimThread(state);
    JoinUpdateThread(state);
    return static_cast<int>(msg.wParam);
}

}  // namespace fr
