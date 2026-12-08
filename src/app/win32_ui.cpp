#include "app/win32_ui.h"
#include "app/recorder_engine.h"
#include "app/settings.h"
#include "app/updater.h"
#include "app/version.h"
#include "audio/wasapi_capture.h"
#include "capture/dxgi_capture.h"
#include "capture/wgc_capture.h"
#include "mux/quick_trim.h"
#include "ui/d2d_dropdown.h"
#include "ui/d2d_renderer.h"
#include "util/logger.h"
#include "util/window_finder.h"

#include <commctrl.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <mmsystem.h>
#include <shellapi.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <cwchar>
#include <memory>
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
constexpr UINT_PTR kPreviewTimerId = 2;

constexpr int kHotkeyIdRecord = 1001;
constexpr int kHotkeyIdPause = 1002;

constexpr float kMinDipWidth = 840.0f;
constexpr float kMinDipHeight = 584.0f;
constexpr int kResizeBorderDip = 6;
constexpr int kWindowRadiusDip = 14;

// Matching GDI palette for secondary Win32 dialogs (Review & Trim, About, What's New, Overlay)
constexpr COLORREF kColBg = RGB(13, 16, 23);
constexpr COLORREF kColCard = RGB(22, 27, 38);
constexpr COLORREF kColCardBorder = RGB(42, 50, 68);
constexpr COLORREF kColSurface = RGB(31, 38, 52);
constexpr COLORREF kColBtnBg = RGB(36, 44, 60);
constexpr COLORREF kColBtnBorder = RGB(58, 68, 90);
constexpr COLORREF kColAccentRed = RGB(225, 29, 72);
constexpr COLORREF kColAccentRedDark = RGB(159, 18, 57);
constexpr COLORREF kColAccentBlue = RGB(59, 130, 246);
constexpr COLORREF kColAccentGreen = RGB(16, 185, 129);
constexpr COLORREF kColAccentPurple = RGB(139, 92, 246);
constexpr COLORREF kColText = RGB(241, 245, 249);
constexpr COLORREF kColMuted = RGB(148, 163, 184);
constexpr COLORREF kColPausedAmber = RGB(251, 191, 36);
constexpr COLORREF kColMeterBg = RGB(12, 15, 22);

inline int S(int px, UINT dpi) noexcept {
    return MulDiv(px, static_cast<int>(dpi > 0 ? dpi : 96u), 96);
}

inline int DipToPx(float dip, UINT dpi) noexcept {
    return static_cast<int>(std::lround(dip * static_cast<float>(dpi > 0 ? dpi : 96u) / 96.0f));
}

inline float PxToDip(int px, UINT dpi) noexcept {
    return static_cast<float>(px) * 96.0f / static_cast<float>(dpi > 0 ? dpi : 96u);
}

inline bool PtInDipRect(float x, float y, const D2D1_RECT_F& r) noexcept {
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

enum class HitId {
    None = 0,
    Logo, VerBadge, GpuPill, UpdateBtn, MinBtn, CloseBtn,
    NavRecord, NavClips, NavSettings,
    ModeScreen, ModeGame, ModeWindow, TargetDrop, RefreshTargetBtn,
    PreviewToggle, EnablePreviewBtn,
    RecordBtn, PauseBtn, TrimBtn, OpenDirBtn, SavePathPill,
    CodecHevc, CodecH264, CodecAv1,
    SizeDrop, FormatMp4, FormatMkv,
    Fps0, Fps1, Fps2, Fps3, Fps4, Fps5, Fps6, Fps7,
    QualPresetDrop, QualSlider,
    AudioQualDrop, SysDevDrop, SysVolSlider,
    MicToggle, CleanMicToggle, MicDevDrop, MicVolSlider,
    AutoStopDrop, CursorToggle, OverlayToggle, PostPopupToggle,
    // Settings tab
    SetHkRecBtn, SetHkPauseBtn, SetBrowseBtn, SetOpenDirBtn,
    SetCursorToggle, SetBeepToggle, SetHideToggle, SetOverlayToggle, SetPostPopupToggle, SetPreviewToggle,
    SetCheckUpdateBtn, SetWhatsNewBtn, SetAboutBtn,
    // Clips tab
    ClipsRefreshBtn, ClipsOpenDirBtn,
};

struct ClipEntry {
    std::wstring fullPath;
    std::wstring fileName;
    uint64_t sizeBytes = 0;
    FILETIME writeTime{};
    std::wstring dateText;
};

struct ClipRowHit {
    D2D1_RECT_F rowRc{};
    D2D1_RECT_F playRc{};
    D2D1_RECT_F trimRc{};
    D2D1_RECT_F delRc{};
    int clipIndex = -1;
};

struct UiLayout {
    // Header
    D2D1_RECT_F logoRc{}, verRc{}, gpuPillRc{}, progressBarRc{}, updateBtnRc{}, minBtnRc{}, closeBtnRc{};
    // Sidebar
    D2D1_RECT_F sidebarRc{}, navRecordRc{}, navClipsRc{}, navSettingsRc{}, storageRc{};
    // Footer
    D2D1_RECT_F footerRc{}, statusTextRc{}, footerRightRc{};

    // Record tab: Center column
    D2D1_RECT_F sourceCardRc{}, modeScreenRc{}, modeGameRc{}, modeWindowRc{}, targetDropRc{}, refreshTargetRc{};
    D2D1_RECT_F previewCardRc{}, previewToggleRc{}, previewStageRc{}, enablePreviewBtnRc{};
    D2D1_RECT_F deckCardRc{}, recordBtnRc{}, pauseBtnRc{}, timerRc{}, telemetryRc{};
    D2D1_RECT_F trimBtnRc{}, openDirBtnRc{}, savePathPillRc{};

    // Record tab: Right column
    D2D1_RECT_F videoCardRc{}, codecRc[3]{}, sizeDropRc{}, formatMp4Rc{}, formatMkvRc{};
    D2D1_RECT_F fpsRc[8]{}, qualPresetDropRc{}, qualSliderRc{}, qualReadoutRc{};
    D2D1_RECT_F audioCardRc{}, audioQualDropRc{}, sysDevDropRc{}, sysVolSliderRc{}, sysVolValRc{}, sysVuRc{};
    D2D1_RECT_F micToggleRc{}, cleanMicToggleRc{}, micDevDropRc{}, micVolSliderRc{}, micVolValRc{}, micVuRc{};
    D2D1_RECT_F autoCardRc{}, autoStopDropRc{}, cursorToggleRc{}, overlayToggleRc{}, postPopupToggleRc{};

    // Settings tab
    D2D1_RECT_F setHotkeysCardRc{}, setHkRecRc{}, setHkPauseRc{}, setSavePathRc{}, setBrowseRc{}, setOpenDirRc{};
    D2D1_RECT_F setPrefsCardRc{}, setCursorTogRc{}, setBeepTogRc{}, setHideTogRc{}, setOverlayTogRc{}, setPostPopupTogRc{}, setPreviewTogRc{};
    D2D1_RECT_F setAboutCardRc{}, setCheckUpdRc{}, setWhatsNewRc{}, setAboutRc{};

    // Clips tab
    D2D1_RECT_F clipsCardRc{}, clipsRefreshRc{}, clipsOpenDirRc{}, clipsListRc{};
    int clipsVisibleRows = 1;
    std::vector<ClipRowHit> clipRows;
};

struct UiState {
    HWND hwnd = nullptr;
    D2dRenderer renderer;
    D2dDropdown dropdown;
    HitId openDropdownId = HitId::None;
    HitId lastClosedDropdownId = HitId::None;
    ULONGLONG lastClosedDropdownTick = 0;

    UINT dpi = 96;
    bool handlingDpiChange = false;
    bool wasMinimized = false;
    bool usesDwmCorners = false;
    bool aboutUsesDwmCorners = false;
    bool whatsNewUsesDwmCorners = false;
    bool overlayUsesDwmCorners = false;
    bool trimUsesDwmCorners = false;
    int logicalW = 920;
    int logicalH = 612;

    int activeTab = 0;  // 0 = Record, 1 = Clips, 2 = Settings
    HitId hoveredHit = HitId::None;
    HitId pressedHit = HitId::None;
    HitId draggingSlider = HitId::None;
    int hoveredClipRow = -1;
    int hoveredClipAction = 0;  // 0=none, 1=play, 2=trim, 3=delete
    int pressedClipRow = -1;
    int pressedClipAction = 0;
    int clipsScrollOffset = 0;
    bool trackingMouseLeave = false;

    UiLayout layout{};

    // Shared GDI resources used by secondary Win32 dialogs (About, What's New, Overlay, Review & Trim)
    HFONT font = nullptr;
    HFONT boldFont = nullptr;
    HFONT brandFont = nullptr;
    HFONT smallFont = nullptr;
    HFONT overlayFont = nullptr;
    HBRUSH bgBrush = nullptr;
    HBRUSH cardBrush = nullptr;
    HBRUSH surfaceBrush = nullptr;
    HICON logoIcon = nullptr;
    HICON logoIconLarge = nullptr;

    HWND aboutHwnd = nullptr;
    HWND whatsNewHwnd = nullptr;
    HWND overlayHwnd = nullptr;
    HWND trimHwnd = nullptr;

    // Review & Trim studio state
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
    bool trimPreviewFailed = false;
    double trimPreviewReqSec = 0.0;
    int trimPreviewMaxW = 456;
    int trimPreviewMaxH = 256;
    std::vector<uint8_t> trimPreviewBgra;
    int trimPreviewW = 0;
    int trimPreviewH = 0;

    // Live Confidence Preview capture source (active ONLY while idle on Record tab with livePreview=true)
    std::unique_ptr<ICaptureSource> previewCapture;
    std::wstring previewNotice;

    // Dynamic UI state
    std::wstring gpuPillText = L"Detecting GPU...";
    std::wstring timerText = L"IDLE  00:00:00";
    std::wstring telemetryText = L"Ready  \u2022  Press F11 to record";
    std::wstring statusText = L"Ready \u2014 Videos save automatically to Videos\\RecBai.";
    std::wstring storageText = L"Storage: --";
    std::wstring outputPathText;
    std::wstring overlayText = L"REC 00:00";
    COLORREF overlayDotCol = kColAccentRed;
    RECT activeMonitorRect{0, 0, 1920, 1080};
    float sysPeak = 0.0f;
    float micPeak = 0.0f;

    std::vector<AdapterInfo> gpus;
    size_t selectedGpuListIdx = 0;
    std::vector<WindowInfo> windows;
    int selectedWindowIdx = 0;
    std::vector<MonitorInfo> monitors;
    std::vector<AudioDeviceInfo> sysDevices;
    std::vector<AudioDeviceInfo> micDevices;
    std::vector<ClipEntry> clips;

    int listeningHotkey = 0;  // 0 = none, 1 = Rec Key, 2 = Pause Key
    bool recordHotkeyRegistered = false;
    bool pauseHotkeyRegistered = false;
    HHOOK fallbackKeyHook = nullptr;
    bool recordFallbackDown = false;
    bool pauseFallbackDown = false;

    NOTIFYICONDATAW trayIcon{};
    HICON trayIconIdle = nullptr;
    HICON trayIconRec = nullptr;
    HICON trayIconPause = nullptr;
    bool trayAdded = false;
    bool autoMinimizedForRec = false;
    bool pendingPostRecordReview = false;
    std::wstring activeRecordingPath;
    std::wstring lastSavedPath;

    AppSettings settings{};
    RecorderEngine engine;
    bool wasRecording = false;

    std::atomic<bool> shuttingDown{false};
    std::atomic<bool> updateBusy{false};
    int updateProgress = -1;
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

uint32_t QualityPercentToQp(int pct) noexcept {
    const int p = std::clamp(pct, 10, 100);
    const int qp = 38 - ((p - 10) * 22) / 90;
    return static_cast<uint32_t>(std::clamp(qp, 16, 38));
}

bool ApplyWindowRounding(HWND hwnd, int width, int height, UINT dpi = 96) {
    constexpr DWORD kDwmwaWindowCornerPreference = 33;
    constexpr DWORD kDwmwaBorderColor = 34;
    constexpr int kDwmwcpRound = 2;
    if (SUCCEEDED(DwmSetWindowAttribute(hwnd, kDwmwaWindowCornerPreference, &kDwmwcpRound, sizeof(kDwmwcpRound)))) {
        const COLORREF borderCol = kColCardBorder;
        DwmSetWindowAttribute(hwnd, kDwmwaBorderColor, &borderCol, sizeof(borderCol));
        return true;
    }
    const int rad = S(kWindowRadiusDip, dpi);
    HRGN rgn = CreateRoundRectRgn(0, 0, width + 1, height + 1, rad, rad);
    if (rgn) SetWindowRgn(hwnd, rgn, TRUE);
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
    // Prefer Mica Alt (4 = Tabbed/Mica Alt on Win11 22H2+) with fallback to Mica (2)
    constexpr int kDwmSbtTabbed = 4;
    constexpr int kDwmSbtMainWindowMica = 2;
    if (FAILED(DwmSetWindowAttribute(hwnd, kDwmwaSystemBackdropType, &kDwmSbtTabbed, sizeof(kDwmSbtTabbed)))) {
        DwmSetWindowAttribute(hwnd, kDwmwaSystemBackdropType, &kDwmSbtMainWindowMica, sizeof(kDwmSbtMainWindowMica));
    }
}

void DrawRoundedRectGdi(HDC hdc, const RECT& rc, int radius, COLORREF fill, COLORREF border) {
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

void ClampPopupToWorkArea(int& x, int& y, int w, int h, HWND refHwnd) noexcept {
    HMONITOR hMon = refHwnd ? MonitorFromWindow(refHwnd, MONITOR_DEFAULTTONEAREST)
                            : MonitorFromPoint(POINT{x + w / 2, y + h / 2}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    RECT work{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    if (hMon && GetMonitorInfoW(hMon, &mi)) {
        work = mi.rcWork;
    }
    const int maxX = std::max<int>(work.left, work.right - w);
    const int maxY = std::max<int>(work.top, work.bottom - h);
    x = std::clamp<int>(x, work.left, maxX);
    y = std::clamp<int>(y, work.top, maxY);
}

void RequestRepaint(UiState& st) {
    if (st.hwnd && IsWindow(st.hwnd)) {
        InvalidateRect(st.hwnd, nullptr, FALSE);
    }
}

void SetUiStatus(UiState& st, const std::wstring& text) {
    st.statusText = text;
    RequestRepaint(st);
}

// Forward declarations
void ShowWhatsNewWindow(UiState& st);
void ShowAboutWindow(UiState& st);
void ShowQuickTrimWindow(UiState& st, bool fromPostRecord = false);
void PlayCueBeepAsync(bool enabled, DWORD freqHz, DWORD durationMs, bool doubleBeep = false, DWORD delayMs = 0);
void RefreshClipsList(UiState& st);
void UpdateStorageFreeText(UiState& st);
void StopLivePreview(UiState& st);
void RestartLivePreviewIfEnabled(UiState& st);
bool RegisterConfiguredHotkeys(UiState& st);
void UpdateTrayTooltip(UiState& st);
void UpdateTrayIconState(UiState& st, bool recording, bool paused);
void StartUpdateCheck(UiState& st, bool manual);
void ApplyPendingUpdateIfAny(UiState& st);
void ToggleRecording(UiState& st);
void HandlePauseToggle(UiState& st);
void BrowseOutputFile(UiState& st);
void PopulateSourcesAndDevices(UiState& st, bool includeAudioDevices);

// ==================== SECONDARY DIALOGS (ABOUT, WHAT'S NEW, OVERLAY, REVIEW & TRIM) ====================

constexpr int kAboutWidth = 516;
constexpr int kAboutHeight = 524;
constexpr int kIdAboutCloseBtn = 201;
constexpr int kIdAboutWhatsNewBtn = 202;

constexpr int kWhatsNewWidth = 520;
constexpr int kWhatsNewHeight = 440;
constexpr int kIdWhatsNewCloseBtn = 203;

LRESULT CALLBACK AboutWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* st = reinterpret_cast<UiState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_CREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            st = static_cast<UiState*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
            const UINT dpi = st ? st->dpi : 96u;
            ApplyDarkTitleBarAndMica(hwnd);
            const bool dwm = ApplyWindowRounding(hwnd, S(kAboutWidth, dpi), S(kAboutHeight, dpi), dpi);
            if (st) st->aboutUsesDwmCorners = dwm;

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
            if (pt.y >= 0 && pt.y < S(56, st ? st->dpi : 96u)) return HTCAPTION;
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
            if ((LOWORD(wParam) == kIdAboutCloseBtn || LOWORD(wParam) == IDCANCEL) && HIWORD(wParam) == BN_CLICKED) {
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
                DrawRoundedRectGdi(hdc, rc, S(8, st->dpi), fill, border);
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

            if (!st->aboutUsesDwmCorners) {
                HPEN bPen = CreatePen(PS_SOLID, 1, kColCardBorder);
                HGDIOBJ oldBr = SelectObject(hdc, GetStockObject(NULL_BRUSH));
                HGDIOBJ oldPn = SelectObject(hdc, bPen);
                RoundRect(hdc, 0, 0, cw, ch, d(kWindowRadiusDip), d(kWindowRadiusDip));
                SelectObject(hdc, oldBr);
                SelectObject(hdc, oldPn);
                DeleteObject(bPen);
            }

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
            DrawTextW(hdc, L"Pure Win32 + Direct2D / D3D11 Screen & Game Recorder", -1, &subRc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

            RECT credCard{d(18), d(64), cw - d(18), d(146)};
            DrawRoundedRectGdi(hdc, credCard, d(12), kColCard, kColCardBorder);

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

            RECT howCard{d(18), d(156), cw - d(18), ch - d(58)};
            DrawRoundedRectGdi(hdc, howCard, d(12), kColCard, kColCardBorder);

            SelectObject(hdc, st->boldFont ? st->boldFont : st->font);
            SetTextColor(hdc, kColAccentBlue);
            RECT hHead{d(32), d(166), cw - d(32), d(186)};
            DrawTextW(hdc, L"HOW RECBAI v2 WORKS", -1, &hHead, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

            SelectObject(hdc, st->smallFont);
            SetTextColor(hdc, kColText);
            RECT hBody{d(32), d(190), cw - d(32), ch - d(66)};
            DrawTextW(
                hdc,
                L"\u2022 Pure Win32 + Direct2D 1.1 / D3D11 \u2014 GPU-rendered Fluent Dark Mica interface with DirectWrite typography, zero Electron/WebView bloat, and Per-Monitor DPI v2.\n"
                L"\u2022 Zero-Copy Direct3D 11 Pipeline \u2014 DXGI Desktop Duplication & WGC with on-demand zero-copy Live Confidence Preview and hardware BGRA\u2192NV12 scaling.\n"
                L"\u2022 Direct GPU Encoding \u2014 Async NVENC ring (Direct + Optimus Shared-Handle), AMD AMF (8-surface pool), and Intel QSV/MFT for HEVC/H.264/AV1 up to 165 FPS.\n"
                L"\u2022 Low-Latency Audio Mixer \u2014 10 ms WASAPI hardware-QPC loopback + Clean Mic DSP with segmented LED VU meters.\n"
                L"\u2022 Clips Library & Review/Trim Studio \u2014 On-demand clip browser, frame-scrubbing Review & Trim, lossless FFmpeg stream-copy trim, active-game naming, and F11/F12 hotkeys.",
                -1, &hBody, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);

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
            if (st && st->aboutHwnd == hwnd) st->aboutHwnd = nullptr;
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
        if (RegisterClassExW(&wc)) classRegistered = true;
    }

    const int aw = S(kAboutWidth, st.dpi);
    const int ah = S(kAboutHeight, st.dpi);
    RECT pr{};
    GetWindowRect(st.hwnd, &pr);
    int x = pr.left + ((pr.right - pr.left) - aw) / 2;
    int y = pr.top + ((pr.bottom - pr.top) - ah) / 2;
    ClampPopupToWorkArea(x, y, aw, ah, st.hwnd);

    st.aboutHwnd = CreateWindowExW(
        WS_EX_TOOLWINDOW, kAboutClass, L"About RecBai",
        WS_POPUP | WS_VISIBLE | WS_CLIPCHILDREN,
        x, y, aw, ah,
        st.hwnd, nullptr, hInst, &st);
    if (st.aboutHwnd) SetForegroundWindow(st.aboutHwnd);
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
            const bool dwm = ApplyWindowRounding(hwnd, curW, curH, dpi);
            if (st) st->whatsNewUsesDwmCorners = dwm;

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
            if (pt.y >= 0 && pt.y < S(56, st ? st->dpi : 96u)) return HTCAPTION;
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
            if ((LOWORD(wParam) == kIdWhatsNewCloseBtn || LOWORD(wParam) == IDCANCEL || LOWORD(wParam) == IDOK) &&
                HIWORD(wParam) == BN_CLICKED) {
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
                DrawRoundedRectGdi(hdc, rc, S(8, st->dpi), pressed ? kColSurface : kColAccentBlue, kColAccentBlue);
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
                RoundRect(hdc, 0, 0, cw, ch, d(kWindowRadiusDip), d(kWindowRadiusDip));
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
            DrawTextW(hdc, L"Latest patches, Direct2D UI upgrades, and fixes", -1, &subRc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

            RECT cardRc{d(18), d(64), cw - d(18), ch - d(58)};
            DrawRoundedRectGdi(hdc, cardRc, d(12), kColCard, kColCardBorder);

            SelectObject(hdc, st->smallFont);
            SetTextColor(hdc, kColText);
            RECT bodyRc{d(32), d(76), cw - d(32), ch - d(68)};
            DrawTextW(hdc, kWhatsNewNotes, -1, &bodyRc, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);

            SelectObject(hdc, st->smallFont);
            SetTextColor(hdc, kColMuted);
            RECT footRc{d(20), ch - d(44), cw - d(116), ch - d(14)};
            DrawTextW(hdc, L"View anytime via the version pill or Settings", -1, &footRc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

            SelectObject(hdc, oldFont);
            BitBlt(hdcScreen, 0, 0, cw, ch, hdc, 0, 0, SRCCOPY);
            SelectObject(hdc, oldBmp);
            DeleteObject(bmp);
            DeleteDC(hdc);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_DESTROY: {
            if (st && st->whatsNewHwnd == hwnd) st->whatsNewHwnd = nullptr;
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
        if (RegisterClassExW(&wc)) classRegistered = true;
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
    int x = pr.left + ((pr.right - pr.left) - ww) / 2;
    int y = pr.top + ((pr.bottom - pr.top) - wh) / 2;
    ClampPopupToWorkArea(x, y, ww, wh, st.hwnd);

    st.whatsNewHwnd = CreateWindowExW(
        WS_EX_TOOLWINDOW, kWhatsNewClass, L"What's New in RecBai",
        WS_POPUP | WS_VISIBLE | WS_CLIPCHILDREN,
        x, y, ww, wh,
        st.hwnd, nullptr, hInst, &st);
    if (st.whatsNewHwnd) SetForegroundWindow(st.whatsNewHwnd);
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

            HBRUSH ovBg = CreateSolidBrush(RGB(13, 16, 23));
            FillRect(hdc, &cr, ovBg);
            DeleteObject(ovBg);
            if (!st->overlayUsesDwmCorners) {
                DrawRoundedRectGdi(hdc, cr, d(10), RGB(13, 16, 23), kColCardBorder);
            }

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
            if (st && st->overlayHwnd == hwnd) st->overlayHwnd = nullptr;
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
        if (RegisterClassExW(&wc)) classRegistered = true;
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

LRESULT HandleTrimSliderCustomDraw(LPNMCUSTOMDRAW cd, HWND slider, COLORREF accent) {
    if (cd->dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
    if (cd->dwDrawStage == CDDS_ITEMPREPAINT) {
        const UINT dpi = GetDpiForWindow(slider);
        if (cd->dwItemSpec == TBCD_CHANNEL) {
            RECT r = cd->rc;
            const int mid = (r.top + r.bottom) / 2;
            const int halfH = std::max(2, S(3, dpi));
            const int rad = std::max(2, S(4, dpi));
            RECT track{r.left, mid - halfH, r.right, mid + halfH};
            DrawRoundedRectGdi(cd->hdc, track, rad, kColMeterBg, kColCardBorder);

            RECT thumbRc{};
            SendMessageW(slider, TBM_GETTHUMBRECT, 0, reinterpret_cast<LPARAM>(&thumbRc));
            const int thumbCenterX = std::clamp(
                static_cast<int>((thumbRc.left + thumbRc.right) / 2),
                static_cast<int>(track.left),
                static_cast<int>(track.right));
            if (thumbCenterX > track.left + 2) {
                RECT filled{track.left, track.top, thumbCenterX, track.bottom};
                DrawRoundedRectGdi(cd->hdc, filled, rad, accent, accent);
            }
            return CDRF_SKIPDEFAULT;
        }
        if (cd->dwItemSpec == TBCD_THUMB) {
            DrawRoundedRectGdi(cd->hdc, cd->rc, std::max(3, S(6, dpi)), kColText, kColCardBorder);
            return CDRF_SKIPDEFAULT;
        }
    }
    return CDRF_DODEFAULT;
}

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
constexpr int kIdTrimDeleteBtn = 310;

std::wstring FormatSecondsTenth(double sec) {
    if (sec < 0.0) sec = 0.0;
    const int totalTenths = static_cast<int>(std::lround(sec * 10.0));
    const int hrs = totalTenths / 36000;
    const int mins = (totalTenths % 36000) / 600;
    const int secs = (totalTenths % 600) / 10;
    const int tenths = totalTenths % 10;
    wchar_t buf[32]{};
    if (hrs > 0) std::swprintf(buf, 32, L"%d:%02d:%02d.%d", hrs, mins, secs, tenths);
    else std::swprintf(buf, 32, L"%02d:%02d.%d", mins, secs, tenths);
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
    if (st.trimThread.joinable()) st.trimThread.join();
}

void StopTrimPreviewWorker(UiState& st) {
    {
        std::lock_guard<std::mutex> lock(st.trimPreviewMutex);
        st.trimPreviewStop = true;
        st.trimPreviewHasRequest = false;
    }
    st.trimPreviewCv.notify_all();
    if (st.trimPreviewThread.joinable()) st.trimPreviewThread.join();
    st.trimPreviewer.Close();
    {
        std::lock_guard<std::mutex> lock(st.trimPreviewMutex);
        st.trimPreviewStop = false;
        st.trimPreviewFailed = false;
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

void StartTrimPreviewWorker(UiState& st, const std::wstring& srcPathW, HWND targetHwnd) {
    StopTrimPreviewWorker(st);
    const std::string srcUtf8 = WideToUtf8(srcPathW);
    st.trimPreviewThread = std::thread([&st, srcUtf8, targetHwnd]() {
        if (!st.trimPreviewer.Open(srcUtf8)) {
            {
                std::lock_guard<std::mutex> lock(st.trimPreviewMutex);
                st.trimPreviewFailed = true;
            }
            if (targetHwnd && IsWindow(targetHwnd) && !st.shuttingDown.load(std::memory_order_acquire)) {
                PostMessageW(targetHwnd, kWmTrimPreviewReady, 0, 0);
            }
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
                    st.trimPreviewFailed = false;
                    st.trimPreviewBgra.swap(localBgra);
                    st.trimPreviewW = fw;
                    st.trimPreviewH = fh;
                }
                if (targetHwnd && IsWindow(targetHwnd) && !st.shuttingDown.load(std::memory_order_acquire)) {
                    PostMessageW(targetHwnd, kWmTrimPreviewReady, 0, 0);
                }
            } else {
                bool needNotify = false;
                {
                    std::lock_guard<std::mutex> lock(st.trimPreviewMutex);
                    if (st.trimPreviewBgra.empty() && !st.trimPreviewFailed) {
                        st.trimPreviewFailed = true;
                        needNotify = true;
                    }
                }
                if (needNotify && targetHwnd && IsWindow(targetHwnd) && !st.shuttingDown.load(std::memory_order_acquire)) {
                    PostMessageW(targetHwnd, kWmTrimPreviewReady, 0, 0);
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
            const bool dwm = ApplyWindowRounding(hwnd, cw, ch, dpi);
            if (st) {
                st->trimUsesDwmCorners = dwm;
                st->trimPreviewMaxW = std::max(160, cw - d(48));
                st->trimPreviewMaxH = d(256);
            }

            HINSTANCE hInst = cs->hInstance;
            auto setF = [&](HWND h, HFONT f) {
                if (h && f) SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(f), TRUE);
            };
            HFONT fNorm = st ? st->font : nullptr;
            HFONT fSmall = st ? st->smallFont : nullptr;

            std::wstring dir, stem, ext;
            if (st) SplitFilePath(st->trimSourcePath, dir, stem, ext);

            HWND lName = CreateWindowExW(0, L"STATIC", L"Name:", WS_CHILD | WS_VISIBLE | SS_LEFT | SS_CENTERIMAGE,
                                         d(28), d(344), d(46), d(24), hwnd, nullptr, hInst, nullptr);
            HWND nameEdit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", stem.c_str(),
                                            WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | WS_TABSTOP,
                                            d(76), d(344), cw - d(144), d(24), hwnd,
                                            reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdTrimNameEdit)), hInst, nullptr);
            HWND extLbl = CreateWindowExW(0, L"STATIC", ext.c_str(), WS_CHILD | WS_VISIBLE | SS_LEFT | SS_CENTERIMAGE,
                                          cw - d(64), d(344), d(38), d(24), hwnd,
                                          reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdTrimExtLbl)), hInst, nullptr);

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

            HWND infoLbl = CreateWindowExW(0, L"STATIC", L"Selection: 00:00.0  \u2022  Lossless trim (replaces original)",
                                           WS_CHILD | WS_VISIBLE | SS_LEFT | SS_CENTERIMAGE,
                                           d(28), d(442), cw - d(56), d(20), hwnd,
                                           reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdTrimInfoLbl)), hInst, nullptr);

            HWND delBtn = CreateWindowExW(0, L"BUTTON", L"Delete",
                                          WS_CHILD | WS_VISIBLE | BS_OWNERDRAW | WS_TABSTOP,
                                          d(18), ch - d(46), d(74), d(30), hwnd,
                                          reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdTrimDeleteBtn)), hInst, nullptr);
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
            setF(delBtn, fNorm); setF(saveBtn, fNorm); setF(cancelBtn, fNorm);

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
                if (movedStart && sPos >= ePos - 5) sPos = std::max(0, ePos - 5);
                else if (!movedStart && ePos <= sPos + 5) ePos = std::min(1000, sPos + 5);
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
                        return HandleTrimSliderCustomDraw(reinterpret_cast<LPNMCUSTOMDRAW>(lParam), hdr->hwndFrom, kColAccentBlue);
                    }
                    if (hdr->idFrom == kIdTrimEndSlider) {
                        return HandleTrimSliderCustomDraw(reinterpret_cast<LPNMCUSTOMDRAW>(lParam), hdr->hwndFrom, kColAccentGreen);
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
            if ((id == kIdTrimCancelBtn || id == IDCANCEL) && code == BN_CLICKED) {
                DestroyWindow(hwnd);
                return 0;
            }
            if (id == IDOK && code == BN_CLICKED) {
                HWND focused = GetFocus();
                if (focused == GetDlgItem(hwnd, kIdTrimStartEdit) || focused == GetDlgItem(hwnd, kIdTrimEndEdit)) {
                    const int editId = GetDlgCtrlID(focused);
                    wchar_t buf[64]{};
                    GetWindowTextW(focused, buf, 64);
                    double parsed = 0.0;
                    if (ParseTimestampSec(buf, parsed)) {
                        if (editId == kIdTrimStartEdit) {
                            st->trimStartSec = std::clamp(parsed, 0.0, std::max(0.0, st->trimEndSec - 0.1));
                            SyncTrimControlsFromTimes(hwnd, *st, true, false);
                            RequestTrimPreviewFrame(*st, st->trimStartSec);
                        } else {
                            st->trimEndSec = std::clamp(parsed, std::min(st->trimDurationSec, st->trimStartSec + 0.1), st->trimDurationSec);
                            SyncTrimControlsFromTimes(hwnd, *st, false, true);
                            RequestTrimPreviewFrame(*st, st->trimEndSec);
                        }
                    } else {
                        SyncTrimControlsFromTimes(hwnd, *st, editId == kIdTrimStartEdit, editId == kIdTrimEndEdit);
                    }
                    return 0;
                }
                SendMessageW(hwnd, WM_COMMAND, MAKEWPARAM(kIdTrimSaveBtn, BN_CLICKED),
                             reinterpret_cast<LPARAM>(GetDlgItem(hwnd, kIdTrimSaveBtn)));
                return 0;
            }
            if (id == kIdTrimDeleteBtn && code == BN_CLICKED) {
                const std::wstring delPath = st->trimSourcePath;
                StopTrimPreviewWorker(*st);
                if (DeleteFileW(delPath.c_str())) {
                    if (st->lastSavedPath == delPath) st->lastSavedPath.clear();
                    if (st->activeTab == 1) RefreshClipsList(*st);
                    UpdateStorageFreeText(*st);
                    SetUiStatus(*st, L"Recording deleted.");
                    DestroyWindow(hwnd);
                } else {
                    SetWindowTextW(GetDlgItem(hwnd, kIdTrimInfoLbl), L"Failed to delete file (it may be open in another app).");
                    StartTrimPreviewWorker(*st, delPath, hwnd);
                    RequestTrimPreviewFrame(*st, st->trimStartSec);
                }
                return 0;
            }
            if (id == kIdTrimSaveBtn && code == BN_CLICKED) {
                if (st->trimBusy.exchange(true, std::memory_order_acq_rel)) return 0;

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
                    SetUiStatus(*st, L"No changes to save.");
                    DestroyWindow(hwnd);
                    return 0;
                }

                StopTrimPreviewWorker(*st);

                if (!trimmed && renamed) {
                    if (MoveFileExW(srcW.c_str(), destW.c_str(), MOVEFILE_REPLACE_EXISTING)) {
                        st->lastSavedPath = destW;
                        if (st->activeTab == 1) RefreshClipsList(*st);
                        SetUiStatus(*st, L"Renamed to " + newStem + ext + L".");
                        PlayCueBeepAsync(st->settings.audioCue, 760, 70, false, 0);
                    } else {
                        SetUiStatus(*st, L"Rename failed (file may be in use).");
                    }
                    st->trimBusy.store(false, std::memory_order_release);
                    DestroyWindow(hwnd);
                    return 0;
                }

                const double startSec = st->trimStartSec;
                const double endSec = st->trimEndSec;
                const std::wstring tmpW = dir.empty() ? (newStem + L".tmp_trim" + ext) : (dir + L"\\" + newStem + L".tmp_trim" + ext);
                const std::string srcUtf8 = WideToUtf8(srcW);
                const std::string tmpUtf8 = WideToUtf8(tmpW);

                SetUiStatus(*st, L"Trimming video (lossless stream copy)...");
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
                            std::swprintf(msgBuf, 256, L"Saved trimmed video! (%.2f MB)",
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
                DrawRoundedRectGdi(hdc, rc, S(8, st->dpi), fill, border);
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
                RoundRect(hdc, 0, 0, cw, ch, d(kWindowRadiusDip), d(kWindowRadiusDip));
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

            RECT prevCard{d(18), d(60), cw - d(18), d(324)};
            DrawRoundedRectGdi(hdc, prevCard, d(12), RGB(10, 12, 16), kColCardBorder);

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
                    bmi.bmiHeader.biHeight = -st->trimPreviewH;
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
                    const wchar_t* msgText = st->trimPreviewFailed ? L"Preview unavailable" : L"Loading video preview...";
                    DrawTextW(hdc, msgText, -1, &prevCard, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
                }
            }

            RECT ctrlCard{d(18), d(332), cw - d(18), ch - d(56)};
            DrawRoundedRectGdi(hdc, ctrlCard, d(12), kColCard, kColCardBorder);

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
                if (st->trimHwnd == hwnd) st->trimHwnd = nullptr;
            }
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void ShowQuickTrimWindow(UiState& st, bool fromPostRecord) {
    if (st.engine.IsRecording() || st.trimBusy.load(std::memory_order_acquire)) return;
    if (st.lastSavedPath.empty() || GetFileAttributesW(st.lastSavedPath.c_str()) == INVALID_FILE_ATTRIBUTES) {
        SetUiStatus(st, L"No saved recording available to review or trim.");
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
        if (attempt + 1 < maxTries) Sleep(40);
    }
    if (!probed) {
        LogLine("WARN", "ReviewTrim: ProbeVideoDurationSec failed or too short (dur=%.3f) for %s",
                durSec, utf8Path.c_str());
        SetUiStatus(st, L"Recording is too short or unreadable to review.");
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
        if (RegisterClassExW(&wc)) classRegistered = true;
    }

    st.pendingPostRecordReview = false;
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
    ClampPopupToWorkArea(x, y, tw, th, IsWindowVisible(st.hwnd) ? st.hwnd : nullptr);

    st.trimHwnd = CreateWindowExW(
        WS_EX_TOOLWINDOW, kTrimClass, L"Review & Trim",
        WS_POPUP | WS_VISIBLE | WS_CLIPCHILDREN,
        x, y, tw, th,
        IsWindowVisible(st.hwnd) ? st.hwnd : nullptr, nullptr, hInst, &st);
    if (st.trimHwnd) {
        SetForegroundWindow(st.trimHwnd);
        StartTrimPreviewWorker(st, st.trimSourcePath, st.trimHwnd);
        RequestTrimPreviewFrame(st, 0.0);
    }
}

void QueueOrShowPostRecordReview(UiState& st) {
    if (!st.settings.postRecordPopup || st.lastSavedPath.empty()) return;
    const bool recBaiFocused =
        IsWindowVisible(st.hwnd) && !IsIconic(st.hwnd) && (GetForegroundWindow() == st.hwnd);
    if (recBaiFocused) {
        st.pendingPostRecordReview = false;
        ShowQuickTrimWindow(st, true);
    } else {
        st.pendingPostRecordReview = true;
    }
}

// ==================== AUDIO CUES, HOTKEYS, FILE & TRAY HELPERS ====================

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
    if (pid == 0 || pid == GetCurrentProcessId()) return L"RecBai";
    wchar_t titleBuf[128]{};
    if (GetWindowTextW(targetHwnd, titleBuf, 128) > 0) {
        const std::wstring clean = SanitizeFilePrefix(titleBuf);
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
    writeU16(20, 1u);
    writeU16(22, 1u);
    writeU32(24, kSampleRate);
    writeU32(28, kSampleRate * 2u);
    writeU16(32, 2u);
    writeU16(34, 16u);
    wav[36] = 'd'; wav[37] = 'a'; wav[38] = 't'; wav[39] = 'a';
    writeU32(40, dataBytes);

    constexpr double kTwoPi = 6.28318530717958647692;
    const uint32_t fadeSamples = std::min<uint32_t>(numSamples / 4u, 220u);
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

void PlayCueBeepSync(bool enabled, DWORD freqHz, DWORD durationMs) {
    if (!enabled) return;
    const auto wav = BuildSineChimeWav(freqHz, durationMs);
    PlaySoundW(reinterpret_cast<LPCWSTR>(wav.data()), nullptr, SND_MEMORY | SND_SYNC | SND_NODEFAULT);
    Sleep(30);
}

void PlayCueBeepAsync(bool enabled, DWORD freqHz, DWORD durationMs, bool doubleBeep, DWORD delayMs) {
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

    if (vk >= VK_F1 && vk <= VK_F24) return out + L"F" + std::to_wstring(vk - VK_F1 + 1);
    if ((vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z')) {
        out.push_back(static_cast<wchar_t>(vk));
        return out;
    }
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) return out + L"Num" + std::to_wstring(vk - VK_NUMPAD0);
    switch (vk) {
        case VK_SPACE:  return out + L"Space";
        case VK_TAB:    return out + L"Tab";
        case VK_INSERT: return out + L"Ins";
        case VK_DELETE: return out + L"Del";
        case VK_HOME:   return out + L"Home";
        case VK_END:    return out + L"End";
        case VK_PRIOR:  return out + L"PgUp";
        case VK_NEXT:   return out + L"PgDn";
        case VK_PAUSE:  return out + L"Pause";
        default: break;
    }
    const UINT sc = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
    wchar_t nameBuf[32]{};
    if (sc != 0 && GetKeyNameTextW(static_cast<LONG>(sc << 16), nameBuf, 32) > 0) {
        return out + nameBuf;
    }
    return out + L"Key " + std::to_wstring(vk);
}

uint32_t AudioPresetToBitrate(int preset) noexcept {
    switch (preset) {
        case 0:  return 96;
        case 1:  return 64;
        case 2:  return 96;
        case 3:  return 192;
        case 4:  return 256;
        default: return 128;
    }
}

uint32_t FpsIndexToValue(int idx) noexcept {
    static constexpr uint32_t kFpsTable[8] = {30u, 48u, 60u, 75u, 90u, 120u, 144u, 165u};
    return kFpsTable[std::clamp(idx, 0, 7)];
}

VideoCodec CodecIndexToEnum(int idx) noexcept {
    if (idx == 1) return VideoCodec::H264;
    if (idx == 2) return VideoCodec::AV1;
    return VideoCodec::HEVC;
}

const wchar_t* CodecShortName(int idx) noexcept {
    if (idx == 1) return L"H.264";
    if (idx == 2) return L"AV1";
    return L"HEVC";
}

const wchar_t* ResolutionLabel(int idx) noexcept {
    static constexpr const wchar_t* kLabels[5] = {
        L"Original", L"1080p HD", L"900p Tiny", L"720p HD", L"480p Small"
    };
    return kLabels[std::clamp(idx, 0, 4)];
}

const wchar_t* QualityPresetLabel(int idx) noexcept {
    static constexpr const wchar_t* kLabels[5] = {
        L"Low (45% \u2022 Tiny)", L"Medium (65%)", L"High (80% \u2022 Default)", L"Ultra (100%)", L"Custom %"
    };
    return kLabels[std::clamp(idx, 0, 4)];
}

const wchar_t* AudioPresetLabel(int idx) noexcept {
    static constexpr const wchar_t* kLabels[5] = {
        L"Off (Mute)", L"Low (64k)", L"Medium (96k)", L"High (192k)", L"Ultra (256k)"
    };
    return kLabels[std::clamp(idx, 0, 4)];
}

const wchar_t* AutoStopLabel(int idx) noexcept {
    static constexpr const wchar_t* kLabels[10] = {
        L"Off", L"30 sec", L"60 sec", L"90 sec", L"120 sec",
        L"20 MB (Discord)", L"25 MB (Discord)", L"50 MB (Discord)", L"100 MB (Discord)", L"1 GB (Discord)"
    };
    return kLabels[std::clamp(idx, 0, 9)];
}

const wchar_t* VendorEncoderTag(GpuVendor vendor) noexcept {
    if (vendor == GpuVendor::Nvidia) return L"NVENC";
    if (vendor == GpuVendor::Amd) return L"AMF";
    return L"QSV / MFT";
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

void UpdateStorageFreeText(UiState& st) {
    std::wstring dir = st.settings.outputDir.empty() ? GetDefaultVideosDir() : st.settings.outputDir;
    ULARGE_INTEGER freeAvail{};
    if (GetDiskFreeSpaceExW(dir.c_str(), &freeAvail, nullptr, nullptr)) {
        const double gb = static_cast<double>(freeAvail.QuadPart) / (1024.0 * 1024.0 * 1024.0);
        wchar_t buf[64]{};
        if (gb >= 100.0) std::swprintf(buf, 64, L"Storage: %.0f GB free", gb);
        else std::swprintf(buf, 64, L"Storage: %.1f GB free", gb);
        st.storageText = buf;
    } else {
        st.storageText = L"Storage: --";
    }
}

void RefreshClipsList(UiState& st) {
    st.clips.clear();
    const std::wstring dir = st.settings.outputDir.empty() ? GetDefaultVideosDir() : st.settings.outputDir;
    if (dir.empty()) return;

    const std::wstring search = (dir.back() == L'\\' || dir.back() == L'/') ? (dir + L"*") : (dir + L"\\*");
    WIN32_FIND_DATAW fd{};
    HANDLE hFind = FindFirstFileW(search.c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) return;

    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) continue;
        std::wstring fn(fd.cFileName);
        if (!EndsWithInsensitiveW(fn, L".mp4") && !EndsWithInsensitiveW(fn, L".mkv")) continue;

        ClipEntry entry{};
        entry.fileName = fn;
        entry.fullPath = (dir.back() == L'\\' || dir.back() == L'/') ? (dir + fn) : (dir + L"\\" + fn);
        entry.sizeBytes = (static_cast<uint64_t>(fd.nFileSizeHigh) << 32) | static_cast<uint64_t>(fd.nFileSizeLow);
        entry.writeTime = fd.ftLastWriteTime;

        FILETIME localFt{};
        SYSTEMTIME sysT{};
        if (FileTimeToLocalFileTime(&fd.ftLastWriteTime, &localFt) && FileTimeToSystemTime(&localFt, &sysT)) {
            wchar_t dt[64]{};
            std::swprintf(dt, 64, L"%04u-%02u-%02u %02u:%02u", sysT.wYear, sysT.wMonth, sysT.wDay, sysT.wHour, sysT.wMinute);
            entry.dateText = dt;
        }
        st.clips.push_back(std::move(entry));
    } while (FindNextFileW(hFind, &fd) && st.clips.size() < 120);
    FindClose(hFind);

    std::sort(st.clips.begin(), st.clips.end(), [](const ClipEntry& a, const ClipEntry& b) {
        return CompareFileTime(&a.writeTime, &b.writeTime) > 0;
    });
    st.clipsScrollOffset = 0;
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
    if (gHotkeyHookState == &st) gHotkeyHookState = nullptr;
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
        if (vk == VK_F12 && mod == 0) return false;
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
    if (baseIcon) DrawIconEx(dc, 0, 0, baseIcon, sz, sz, 0, nullptr, DI_NORMAL);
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
    if (Shell_NotifyIconW(NIM_ADD, &st.trayIcon)) st.trayAdded = true;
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

void RecreateDialogGdiResources(UiState& st, UINT dpi) {
    dpi = (dpi > 0) ? dpi : 96u;
    if (st.font) { DeleteObject(st.font); st.font = nullptr; }
    if (st.boldFont) { DeleteObject(st.boldFont); st.boldFont = nullptr; }
    if (st.brandFont) { DeleteObject(st.brandFont); st.brandFont = nullptr; }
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
    st.brandFont = CreateFontW(-S(19, dpi), 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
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
    if (st.updateThread.joinable()) st.updateThread.join();
}

void StartUpdateCheck(UiState& st, bool manual) {
    if (st.updateBusy.exchange(true, std::memory_order_acq_rel)) {
        if (manual && !st.engine.IsRecording()) SetUiStatus(st, L"Already checking for updates...");
        return;
    }
    if (manual && !st.engine.IsRecording()) SetUiStatus(st, L"Checking for updates...");
    RequestRepaint(st);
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
            if (!info.error.empty()) PostUpdateStatus(st, L"Update check failed: " + Utf8ToWide(info.error));
            else PostUpdateStatus(st, L"You are up to date (v" + Utf8ToWide(kAppVersion) + L").");
            return;
        }
        st.updateBusy.store(false, std::memory_order_release);
        if (!st.shuttingDown.load(std::memory_order_acquire) && st.hwnd) {
            PostMessageW(st.hwnd, kWmUpdateStatus, 1, 0);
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
    if (url.empty() || st.updateBusy.exchange(true, std::memory_order_acq_rel)) return;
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

// ==================== LIVE CONFIDENCE PREVIEW & SOURCES ====================

void StopLivePreview(UiState& st) {
    if (st.hwnd) KillTimer(st.hwnd, kPreviewTimerId);
    if (st.previewCapture) {
        st.previewCapture->ReleaseFrame();
        st.previewCapture.reset();
    }
    st.renderer.ClearPreviewFrame();
}

void StartLivePreview(UiState& st) {
    StopLivePreview(st);
    st.previewNotice.clear();

    if (!st.settings.livePreview || st.activeTab != 0 || st.engine.IsRecording() ||
        !st.hwnd || !IsWindowVisible(st.hwnd) || IsIconic(st.hwnd) || !st.renderer.IsReady()) {
        return;
    }

    D3DContext& gpu = st.renderer.Gpu();
    if (!gpu.Device()) {
        st.previewNotice = L"Preview unavailable (D3D11 not ready)";
        return;
    }

    if (st.settings.captureMode == 2) {
        if (st.windows.empty() || st.selectedWindowIdx < 0 ||
            static_cast<size_t>(st.selectedWindowIdx) >= st.windows.size()) {
            st.previewNotice = L"Select a window to preview";
            return;
        }
        HWND targetHwnd = st.windows[static_cast<size_t>(st.selectedWindowIdx)].hwnd;
        if (!targetHwnd || !IsWindow(targetHwnd) || !IsWindowVisible(targetHwnd) || IsIconic(targetHwnd)) {
            st.previewNotice = L"Selected window is minimized or closed";
            return;
        }
        auto wgc = std::make_unique<WgcCapture>();
        if (!wgc->InitializeForWindow(gpu, targetHwnd, st.settings.captureCursor, 15u)) {
            st.previewNotice = L"Window preview unavailable";
            return;
        }
        st.previewCapture = std::move(wgc);
    } else {
        uint32_t outIdx = 0;
        if (st.settings.captureMode == 0 && !st.monitors.empty()) {
            const size_t mIdx = static_cast<size_t>(
                std::clamp(st.settings.monitorIndex, 0, static_cast<int>(st.monitors.size() - 1)));
            const auto& m = st.monitors[mIdx];
            if (m.adapterIndex != gpu.Info().adapterIndex) {
                st.previewNotice = L"Preview unavailable on secondary GPU display";
                return;
            }
            outIdx = m.outputIndex;
        }
        auto dxgi = std::make_unique<DxgiCapture>();
        if (!dxgi->Initialize(gpu, outIdx, st.settings.captureCursor)) {
            st.previewNotice = L"Desktop preview unavailable";
            return;
        }
        st.previewCapture = std::move(dxgi);
    }

    SetTimer(st.hwnd, kPreviewTimerId, 66, nullptr);
}

void RestartLivePreviewIfEnabled(UiState& st) {
    if (st.settings.livePreview && st.activeTab == 0 && !st.engine.IsRecording() &&
        st.hwnd && IsWindowVisible(st.hwnd) && !IsIconic(st.hwnd)) {
        StartLivePreview(st);
    } else {
        StopLivePreview(st);
    }
    RequestRepaint(st);
}

void TickLivePreview(UiState& st) {
    if (!st.previewCapture || st.engine.IsRecording() || st.activeTab != 0 ||
        !IsWindowVisible(st.hwnd) || IsIconic(st.hwnd)) {
        StopLivePreview(st);
        return;
    }

    CapturedFrame frame{};
    const CaptureResult res = st.previewCapture->AcquireFrame(0, frame);
    if (res == CaptureResult::Frame && frame.texture) {
        if (st.renderer.UpdatePreviewFrame(frame.texture, frame.width, frame.height)) {
            RequestRepaint(st);
        }
        st.previewCapture->ReleaseFrame();
    } else if (res == CaptureResult::AccessLost) {
        if (!st.previewCapture->Recreate()) {
            StopLivePreview(st);
            st.previewNotice = L"Preview paused (display mode changed)";
            RequestRepaint(st);
        }
    } else if (res == CaptureResult::Closed || res == CaptureResult::Error) {
        StopLivePreview(st);
        st.previewNotice = L"Target window closed";
        RequestRepaint(st);
    }
}

void UpdateGpuPillText(UiState& st) {
    if (st.gpus.empty()) {
        st.gpuPillText = L"D3D11 Probe Failed";
        return;
    }
    if (st.selectedGpuListIdx >= st.gpus.size()) st.selectedGpuListIdx = 0;
    const auto& info = st.gpus[st.selectedGpuListIdx];
    const wchar_t* tag = VendorEncoderTag(info.vendor);
    wchar_t buf[256]{};
    if (st.gpus.size() > 1) {
        std::swprintf(buf, 256, L"%ls  \u2022  %ls  \u21C4", info.name.c_str(), tag);
    } else {
        std::swprintf(buf, 256, L"%ls  \u2022  %ls", info.name.c_str(), tag);
    }
    st.gpuPillText = buf;
}

void PopulateSourcesAndDevices(UiState& st, bool includeAudioDevices) {
    st.monitors = D3DContext::ListDisplayMonitors();
    if (!st.monitors.empty()) {
        st.settings.monitorIndex = std::clamp(st.settings.monitorIndex, 0, static_cast<int>(st.monitors.size() - 1));
    } else {
        st.settings.monitorIndex = 0;
    }

    HWND prevWin = nullptr;
    if (st.selectedWindowIdx >= 0 && static_cast<size_t>(st.selectedWindowIdx) < st.windows.size()) {
        prevWin = st.windows[static_cast<size_t>(st.selectedWindowIdx)].hwnd;
    }
    st.windows.clear();
    for (auto& w : ListCapturableWindows()) {
        if (w.hwnd != st.hwnd) st.windows.push_back(std::move(w));
    }
    st.selectedWindowIdx = 0;
    if (prevWin) {
        for (size_t i = 0; i < st.windows.size(); ++i) {
            if (st.windows[i].hwnd == prevWin) {
                st.selectedWindowIdx = static_cast<int>(i);
                break;
            }
        }
    }

    if (includeAudioDevices) {
        st.sysDevices = ListAudioDevices(true);
        st.micDevices = ListAudioDevices(false);
    }
}

std::wstring ActiveTargetLabel(const UiState& st) {
    if (st.settings.captureMode == 0) {
        if (!st.monitors.empty()) {
            const size_t idx = static_cast<size_t>(
                std::clamp(st.settings.monitorIndex, 0, static_cast<int>(st.monitors.size() - 1)));
            return st.monitors[idx].name;
        }
        return L"Primary Display";
    }
    if (st.settings.captureMode == 1) {
        return L"Auto-detecting active game window";
    }
    if (!st.windows.empty() && st.selectedWindowIdx >= 0 &&
        static_cast<size_t>(st.selectedWindowIdx) < st.windows.size()) {
        return st.windows[static_cast<size_t>(st.selectedWindowIdx)].title;
    }
    return L"No windows found (click Refresh)";
}

int SelectedAudioDeviceIndex(const std::vector<AudioDeviceInfo>& list, const std::wstring& savedId) {
    if (savedId.empty()) return 0;
    for (size_t i = 0; i < list.size(); ++i) {
        if (list[i].id == savedId) return static_cast<int>(i + 1);
    }
    return 0;
}

std::wstring SelectedAudioDeviceLabel(const std::vector<AudioDeviceInfo>& list,
                                      const std::wstring& savedId,
                                      const wchar_t* defaultLabel) {
    const int idx = SelectedAudioDeviceIndex(list, savedId);
    if (idx > 0 && static_cast<size_t>(idx - 1) < list.size()) {
        return list[static_cast<size_t>(idx - 1)].name;
    }
    return defaultLabel;
}

void ApplyVideoQualityPreset(UiState& st, int preset) {
    if (preset < 0 || preset > 3) return;
    int pct = 80;
    if (preset == 0) pct = 45;
    else if (preset == 1) pct = 65;
    else if (preset == 2) pct = 80;
    else if (preset == 3) pct = 100;

    st.settings.videoQualityPreset = preset;
    st.settings.qualityPercent = pct;
    st.settings.qp = QualityPercentToQp(pct);
}

void RefreshIdleTelemetry(UiState& st) {
    if (!st.engine.IsRecording()) {
        const std::wstring recKey = FormatHotkey(st.settings.hotkeyRecordMod, st.settings.hotkeyRecord);
        st.telemetryText = L"Ready  \u2022  Press " + recKey + L" to record";
    }
}

void ToggleRecording(UiState& st) {
    st.dropdown.Close();
    if (st.listeningHotkey != 0) {
        st.listeningHotkey = 0;
        RegisterConfiguredHotkeys(st);
    }

    if (st.engine.IsRecording()) {
        KillTimer(st.hwnd, kStatsTimerId);
        HideStatusOverlay(st);
        st.engine.Stop();
        const auto stats = st.engine.GetStats();
        PlayCueBeepAsync(st.settings.audioCue, 520, 90);
        if (!st.activeRecordingPath.empty()) {
            if (stats.bytesWritten > 0) st.lastSavedPath = st.activeRecordingPath;
            st.activeRecordingPath.clear();
        }
        UpdateTrayIconState(st, false, false);
        st.timerText = L"IDLE  00:00:00";
        st.sysPeak = 0.0f;
        st.micPeak = 0.0f;

        wchar_t msg[256]{};
        std::swprintf(msg, 256, L"%ls  \u2022  %.2f MB  \u2022  Drops: %llu",
                      stats.statusText.c_str(),
                      static_cast<double>(stats.bytesWritten) / (1024.0 * 1024.0),
                      static_cast<unsigned long long>(stats.videoDrops));
        st.telemetryText = msg;
        st.statusText = msg;

        st.wasRecording = false;
        st.outputPathText = MakeTimestampedPath(
            st.settings.outputDir, L"RecBai", st.settings.outputFormat, CodecIndexToEnum(st.settings.codec));
        UpdateStorageFreeText(st);
        if (st.activeTab == 1) RefreshClipsList(st);

        if (st.autoMinimizedForRec) {
            st.autoMinimizedForRec = false;
            ShowWindow(st.hwnd, SW_RESTORE);
        }
        RestartLivePreviewIfEnabled(st);
        if (stats.bytesWritten > 0) QueueOrShowPostRecordReview(st);
        ApplyPendingUpdateIfAny(st);
        RequestRepaint(st);
        return;
    }

    SaveAppSettings(st.settings);

    RecorderConfig cfg{};
    if (st.settings.captureMode == 1) {
        cfg.mode = CaptureMode::Game;
    } else if (st.settings.captureMode == 2) {
        cfg.mode = CaptureMode::Window;
        if (st.selectedWindowIdx >= 0 && static_cast<size_t>(st.selectedWindowIdx) < st.windows.size()) {
            HWND itemHwnd = st.windows[static_cast<size_t>(st.selectedWindowIdx)].hwnd;
            if (itemHwnd && IsWindow(itemHwnd) && IsWindowVisible(itemHwnd) && !IsIconic(itemHwnd)) {
                cfg.targetWindow = itemHwnd;
            } else {
                cfg.targetWindow = FindWindowByTitleSubstring(st.windows[static_cast<size_t>(st.selectedWindowIdx)].title);
            }
        }
        if (!cfg.targetWindow) {
            SetUiStatus(st, L"Selected window closed \u2014 click Refresh.");
            return;
        }
    } else {
        cfg.mode = CaptureMode::Fullscreen;
        if (st.monitors.empty()) st.monitors = D3DContext::ListDisplayMonitors();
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
        if (hMon && GetMonitorInfoW(hMon, &mi)) st.activeMonitorRect = mi.rcMonitor;
        else st.activeMonitorRect = RECT{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    }

    cfg.encodeAdapterIndex = st.settings.preferredGpuIndex;
    cfg.codec = CodecIndexToEnum(st.settings.codec);
    if (st.settings.resolution == 1)      { cfg.outWidth = 1920; cfg.outHeight = 1080; }
    else if (st.settings.resolution == 2) { cfg.outWidth = 1600; cfg.outHeight = 900; }
    else if (st.settings.resolution == 3) { cfg.outWidth = 1280; cfg.outHeight = 720; }
    else if (st.settings.resolution == 4) { cfg.outWidth = 854;  cfg.outHeight = 480; }

    cfg.fps = FpsIndexToValue(st.settings.fpsIndex);
    cfg.rateControl = RateControlMode::CQP;
    cfg.qp = QualityPercentToQp(st.settings.qualityPercent);
    cfg.bitrateKbps = 15000;

    std::wstring outW = st.outputPathText;
    std::wstring autoPrefix = L"RecBai";
    if (cfg.mode == CaptureMode::Window && cfg.targetWindow) autoPrefix = ExtractWindowPrefix(cfg.targetWindow);
    else if (cfg.mode == CaptureMode::Game) autoPrefix = ExtractWindowPrefix(GetForegroundWindow());

    const size_t outSlash = outW.find_last_of(L"\\/");
    const std::wstring curFileName = (outSlash != std::wstring::npos) ? outW.substr(outSlash + 1) : outW;
    const bool isAutoDefaultName = outW.empty() || curFileName.rfind(L"RecBai_", 0) == 0;
    if (isAutoDefaultName) {
        const std::wstring dir = st.settings.outputDir.empty() ? GetDefaultVideosDir() : st.settings.outputDir;
        outW = MakeTimestampedPath(dir, autoPrefix.c_str(), st.settings.outputFormat, cfg.codec);
        st.outputPathText = outW;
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
    switch (st.settings.autoStopMode) {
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

    // Stop Live Confidence Preview BEFORE starting capture so DXGI duplication never collides.
    StopLivePreview(st);
    PlayCueBeepSync(st.settings.audioCue, 880, 75);

    if (st.engine.Start(cfg)) {
        st.pendingPostRecordReview = false;
        if (st.trimHwnd && IsWindow(st.trimHwnd)) DestroyWindow(st.trimHwnd);
        st.activeRecordingPath = outW;
        st.wasRecording = true;
        UpdateTrayIconState(st, true, false);
        SetTimer(st.hwnd, kStatsTimerId, 100, nullptr);
        st.timerText = L"\u25CF REC  00:00:00";
        st.telemetryText = L"Starting capture...";
        st.statusText = L"Recording in progress...";
        ShowOrUpdateStatusOverlay(st, L"REC 00:00", kColAccentRed);
        RequestRepaint(st);

        if (st.settings.minimizeOnRecord && IsWindowVisible(st.hwnd)) {
            st.autoMinimizedForRec = true;
            ShowWindow(st.hwnd, SW_HIDE);
        }
    } else {
        RestartLivePreviewIfEnabled(st);
    }
}

void HandlePauseToggle(UiState& st) {
    if (!st.engine.IsRecording()) return;
    if (st.engine.IsPaused()) {
        PlayCueBeepSync(st.settings.audioCue, 780, 60);
        const bool nowPaused = st.engine.TogglePause();
        UpdateTrayIconState(st, true, nowPaused);
    } else {
        const bool nowPaused = st.engine.TogglePause();
        PlayCueBeepAsync(st.settings.audioCue, 620, 60, false, 25);
        UpdateTrayIconState(st, true, nowPaused);
    }
    RequestRepaint(st);
}

void BrowseOutputFile(UiState& st) {
    wchar_t fileBuf[MAX_PATH]{};
    if (!st.outputPathText.empty() && st.outputPathText.size() < MAX_PATH) {
        wcscpy_s(fileBuf, st.outputPathText.c_str());
    }

    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = st.hwnd;
    ofn.lpstrFile = fileBuf;
    ofn.nMaxFile = MAX_PATH;
#ifdef FR_ENABLE_FFMPEG
    ofn.lpstrFilter = L"MP4 Video (*.mp4)\0*.mp4\0Matroska Video (*.mkv)\0*.mkv\0All Files (*.*)\0*.*\0";
    ofn.lpstrDefExt = (st.settings.outputFormat == 0) ? L"mp4" : L"mkv";
#else
    ofn.lpstrFilter = L"HEVC Bitstream (*.hevc)\0*.hevc\0H.264 Bitstream (*.h264)\0*.h264\0All Files (*.*)\0*.*\0";
    ofn.lpstrDefExt = L"hevc";
#endif
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;

    if (GetSaveFileNameW(&ofn)) {
        st.outputPathText = fileBuf;
        st.settings.outputDir = ExtractDirectory(fileBuf);
        if (EndsWithInsensitiveW(fileBuf, L".mkv")) st.settings.outputFormat = 1;
        else if (EndsWithInsensitiveW(fileBuf, L".mp4")) st.settings.outputFormat = 0;
        SaveAppSettings(st.settings);
        UpdateStorageFreeText(st);
        if (st.activeTab == 1) RefreshClipsList(st);
        RequestRepaint(st);
    }
}

void OpenVideosFolder(const UiState& st) {
    std::wstring dir = ExtractDirectory(st.outputPathText);
    if (dir.empty()) dir = st.settings.outputDir.empty() ? GetDefaultVideosDir() : st.settings.outputDir;
    CreateDirectoryW(dir.c_str(), nullptr);
    ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

// ==================== DIRECT2D FLUENT LAYOUT & HIT-TESTING ====================

void ComputeLayout(UiState& st) {
    UiLayout& L = st.layout;
    L = UiLayout{};

    const float W = std::max(kMinDipWidth, st.renderer.DipWidth());
    const float H = std::max(kMinDipHeight, st.renderer.DipHeight());
    const float headerH = 48.0f;
    const float footerH = 26.0f;
    const float sideW = 148.0f;

    // Header
    L.logoRc = D2D1::RectF(14.0f, 10.0f, 124.0f, 38.0f);
    L.verRc = D2D1::RectF(128.0f, 13.0f, 184.0f, 35.0f);
    L.closeBtnRc = D2D1::RectF(W - 42.0f, 11.0f, W - 12.0f, 37.0f);
    L.minBtnRc = D2D1::RectF(W - 76.0f, 11.0f, W - 46.0f, 37.0f);
    L.updateBtnRc = D2D1::RectF(W - 148.0f, 11.0f, W - 82.0f, 37.0f);

    float gpuRight = L.updateBtnRc.left - 8.0f;
    if (st.updateProgress >= 0) {
        L.progressBarRc = D2D1::RectF(L.updateBtnRc.left - 66.0f, 19.0f, L.updateBtnRc.left - 8.0f, 29.0f);
        gpuRight = L.progressBarRc.left - 8.0f;
    }
    const float gpuW = std::clamp(gpuRight - 200.0f, 150.0f, 276.0f);
    L.gpuPillRc = D2D1::RectF(gpuRight - gpuW, 11.0f, gpuRight, 37.0f);

    // Sidebar
    L.sidebarRc = D2D1::RectF(0.0f, headerH, sideW, H - footerH);
    L.navRecordRc = D2D1::RectF(10.0f, headerH + 12.0f, sideW - 10.0f, headerH + 46.0f);
    L.navClipsRc = D2D1::RectF(10.0f, headerH + 52.0f, sideW - 10.0f, headerH + 86.0f);
    L.navSettingsRc = D2D1::RectF(10.0f, headerH + 92.0f, sideW - 10.0f, headerH + 126.0f);
    L.storageRc = D2D1::RectF(12.0f, H - footerH - 50.0f, sideW - 12.0f, H - footerH - 10.0f);

    // Footer ribbon
    L.footerRc = D2D1::RectF(0.0f, H - footerH, W, H);
    L.statusTextRc = D2D1::RectF(14.0f, H - footerH, W - 240.0f, H);
    L.footerRightRc = D2D1::RectF(W - 236.0f, H - footerH, W - 14.0f, H);

    // Main content workspace bounds
    const float pad = 10.0f;
    const float gap = 8.0f;
    const float contentL = sideW + pad;
    const float contentR = W - pad;
    const float contentT = headerH + pad;
    const float contentB = H - footerH - pad;
    const float contentH = std::max(300.0f, contentB - contentT);

    if (st.activeTab == 0) {
        const float rightW = 304.0f;
        const float rightL = contentR - rightW;
        const float centerR = rightL - gap;
        const float centerW = std::max(260.0f, centerR - contentL);

        // Center Column: Source Card (94), Preview Card (flex), Deck Card (110)
        const float srcH = 94.0f;
        const float deckH = 110.0f;
        L.sourceCardRc = D2D1::RectF(contentL, contentT, centerR, contentT + srcH);
        L.deckCardRc = D2D1::RectF(contentL, contentB - deckH, centerR, contentB);
        L.previewCardRc = D2D1::RectF(contentL, L.sourceCardRc.bottom + gap, centerR, L.deckCardRc.top - gap);

        // Source card internals
        const float sInL = L.sourceCardRc.left + 12.0f;
        const float sInR = L.sourceCardRc.right - 12.0f;
        const float modeGap = 6.0f;
        const float modeW = ((sInR - sInL) - modeGap * 2.0f) / 3.0f;
        const float mTop = L.sourceCardRc.top + 26.0f;
        L.modeScreenRc = D2D1::RectF(sInL, mTop, sInL + modeW, mTop + 28.0f);
        L.modeGameRc = D2D1::RectF(L.modeScreenRc.right + modeGap, mTop, L.modeScreenRc.right + modeGap + modeW, mTop + 28.0f);
        L.modeWindowRc = D2D1::RectF(L.modeGameRc.right + modeGap, mTop, sInR, mTop + 28.0f);

        const float tTop = mTop + 34.0f;
        L.refreshTargetRc = D2D1::RectF(sInR - 28.0f, tTop, sInR, tTop + 26.0f);
        L.targetDropRc = D2D1::RectF(sInL, tTop, L.refreshTargetRc.left - 6.0f, tTop + 26.0f);

        // Preview card internals
        L.previewToggleRc = D2D1::RectF(L.previewCardRc.right - 48.0f, L.previewCardRc.top + 10.0f,
                                        L.previewCardRc.right - 12.0f, L.previewCardRc.top + 28.0f);
        L.previewStageRc = D2D1::RectF(L.previewCardRc.left + 12.0f, L.previewCardRc.top + 34.0f,
                                       L.previewCardRc.right - 12.0f, L.previewCardRc.bottom - 12.0f);
        const float pCx = (L.previewStageRc.left + L.previewStageRc.right) * 0.5f;
        const float pCy = (L.previewStageRc.top + L.previewStageRc.bottom) * 0.5f;
        L.enablePreviewBtnRc = D2D1::RectF(pCx - 80.0f, pCy + 22.0f, pCx + 80.0f, pCy + 50.0f);

        // Recording Deck internals
        const float dInL = L.deckCardRc.left + 12.0f;
        const float dInR = L.deckCardRc.right - 12.0f;
        const float dTop = L.deckCardRc.top + 12.0f;
        const float recW = std::clamp(centerW * 0.44f, 160.0f, 224.0f);
        const float pauseW = std::clamp(centerW * 0.21f, 86.0f, 114.0f);
        L.recordBtnRc = D2D1::RectF(dInL, dTop, dInL + recW, dTop + 44.0f);
        L.pauseBtnRc = D2D1::RectF(L.recordBtnRc.right + 8.0f, dTop, L.recordBtnRc.right + 8.0f + pauseW, dTop + 44.0f);
        L.timerRc = D2D1::RectF(L.pauseBtnRc.right + 8.0f, dTop, dInR, dTop + 26.0f);
        L.telemetryRc = D2D1::RectF(L.pauseBtnRc.right + 8.0f, dTop + 26.0f, dInR, dTop + 44.0f);

        const float dRow2 = dTop + 54.0f;
        L.trimBtnRc = D2D1::RectF(dInL, dRow2, dInL + 114.0f, dRow2 + 30.0f);
        L.openDirBtnRc = D2D1::RectF(L.trimBtnRc.right + 8.0f, dRow2, L.trimBtnRc.right + 8.0f + 92.0f, dRow2 + 30.0f);
        L.savePathPillRc = D2D1::RectF(L.openDirBtnRc.right + 8.0f, dRow2, dInR, dRow2 + 30.0f);

        // Right Column: Video (186), Audio (168), Automations (rest)
        const float vidH = 186.0f;
        const float audH = 168.0f;
        L.videoCardRc = D2D1::RectF(rightL, contentT, contentR, contentT + vidH);
        L.audioCardRc = D2D1::RectF(rightL, L.videoCardRc.bottom + gap, contentR, L.videoCardRc.bottom + gap + audH);
        L.autoCardRc = D2D1::RectF(rightL, L.audioCardRc.bottom + gap, contentR, contentB);

        // Video & Encoder internals
        const float vL = L.videoCardRc.left + 12.0f;
        const float vR = L.videoCardRc.right - 12.0f;
        const float vCtrlL = vL + 58.0f;
        float vy = L.videoCardRc.top + 25.0f;
        const float cW = ((vR - vCtrlL) - 8.0f) / 3.0f;
        for (int i = 0; i < 3; ++i) {
            const float x0 = vCtrlL + static_cast<float>(i) * (cW + 4.0f);
            L.codecRc[i] = D2D1::RectF(x0, vy, x0 + cW, vy + 24.0f);
        }
        vy += 30.0f;
        L.formatMkvRc = D2D1::RectF(vR - 46.0f, vy, vR, vy + 24.0f);
        L.formatMp4Rc = D2D1::RectF(L.formatMkvRc.left - 48.0f, vy, L.formatMkvRc.left - 4.0f, vy + 24.0f);
        L.sizeDropRc = D2D1::RectF(vCtrlL, vy, L.formatMp4Rc.left - 6.0f, vy + 24.0f);
        vy += 30.0f;
        const float fW = ((vR - vCtrlL) - 12.0f) / 4.0f;
        for (int i = 0; i < 8; ++i) {
            const int row = i / 4;
            const int col = i % 4;
            const float x0 = vCtrlL + static_cast<float>(col) * (fW + 4.0f);
            const float y0 = vy + static_cast<float>(row) * 25.0f;
            L.fpsRc[i] = D2D1::RectF(x0, y0, x0 + fW, y0 + 22.0f);
        }
        vy += 53.0f;
        L.qualReadoutRc = D2D1::RectF(vR - 74.0f, vy, vR, vy + 22.0f);
        L.qualPresetDropRc = D2D1::RectF(vCtrlL, vy, L.qualReadoutRc.left - 6.0f, vy + 22.0f);
        vy += 24.0f;
        L.qualSliderRc = D2D1::RectF(vCtrlL, vy, vR, vy + 18.0f);

        // Audio Mixer internals
        const float aL = L.audioCardRc.left + 12.0f;
        const float aR = L.audioCardRc.right - 12.0f;
        float ay = L.audioCardRc.top + 25.0f;
        L.audioQualDropRc = D2D1::RectF(aL, ay, aL + 102.0f, ay + 24.0f);
        L.sysDevDropRc = D2D1::RectF(L.audioQualDropRc.right + 6.0f, ay, aR, ay + 24.0f);
        ay += 28.0f;
        L.sysVolValRc = D2D1::RectF(aR - 34.0f, ay, aR, ay + 18.0f);
        L.sysVolSliderRc = D2D1::RectF(aL + 58.0f, ay, L.sysVolValRc.left - 4.0f, ay + 18.0f);
        ay += 19.0f;
        L.sysVuRc = D2D1::RectF(aL, ay, aR, ay + 7.0f);
        ay += 13.0f;
        L.micToggleRc = D2D1::RectF(aL + 72.0f, ay, aL + 106.0f, ay + 18.0f);
        L.cleanMicToggleRc = D2D1::RectF(aR - 34.0f, ay, aR, ay + 18.0f);
        ay += 23.0f;
        L.micDevDropRc = D2D1::RectF(aL, ay, aR, ay + 22.0f);
        ay += 25.0f;
        L.micVolValRc = D2D1::RectF(aR - 34.0f, ay, aR, ay + 18.0f);
        L.micVolSliderRc = D2D1::RectF(aL + 58.0f, ay, L.micVolValRc.left - 4.0f, ay + 18.0f);
        ay += 19.0f;
        L.micVuRc = D2D1::RectF(aL, ay, aR, ay + 7.0f);

        // Automations internals
        const float uL = L.autoCardRc.left + 12.0f;
        const float uR = L.autoCardRc.right - 12.0f;
        float uy = L.autoCardRc.top + 24.0f;
        L.autoStopDropRc = D2D1::RectF(uL + 70.0f, uy, uR, uy + 24.0f);
        uy += 29.0f;
        const float remH = std::max(54.0f, (L.autoCardRc.bottom - 8.0f) - uy);
        const float rowStep = std::min(24.0f, remH / 3.0f);
        L.cursorToggleRc = D2D1::RectF(uR - 34.0f, uy, uR, uy + 18.0f);
        L.overlayToggleRc = D2D1::RectF(uR - 34.0f, uy + rowStep, uR, uy + rowStep + 18.0f);
        L.postPopupToggleRc = D2D1::RectF(uR - 34.0f, uy + rowStep * 2.0f, uR, uy + rowStep * 2.0f + 18.0f);
    } else if (st.activeTab == 1) {
        // Clips Library tab
        L.clipsCardRc = D2D1::RectF(contentL, contentT, contentR, contentB);
        L.clipsOpenDirRc = D2D1::RectF(contentR - 110.0f, contentT + 12.0f, contentR - 14.0f, contentT + 38.0f);
        L.clipsRefreshRc = D2D1::RectF(L.clipsOpenDirRc.left - 86.0f, contentT + 12.0f, L.clipsOpenDirRc.left - 8.0f, contentT + 38.0f);
        L.clipsListRc = D2D1::RectF(contentL + 14.0f, contentT + 48.0f, contentR - 14.0f, contentB - 14.0f);

        const float rowH = 44.0f;
        const float listH = std::max(44.0f, L.clipsListRc.bottom - L.clipsListRc.top);
        const int visible = std::max(1, static_cast<int>(listH / rowH));
        L.clipsVisibleRows = visible;
        const bool hasScroll = static_cast<int>(st.clips.size()) > visible;
        const float rowRight = hasScroll ? (L.clipsListRc.right - 10.0f) : L.clipsListRc.right;
        const int maxScroll = std::max(0, static_cast<int>(st.clips.size()) - visible);
        st.clipsScrollOffset = std::clamp(st.clipsScrollOffset, 0, maxScroll);

        L.clipRows.clear();
        for (int r = 0; r < visible; ++r) {
            const int idx = st.clipsScrollOffset + r;
            if (idx >= static_cast<int>(st.clips.size())) break;
            const float y0 = L.clipsListRc.top + static_cast<float>(r) * rowH;
            ClipRowHit hit{};
            hit.clipIndex = idx;
            hit.rowRc = D2D1::RectF(L.clipsListRc.left, y0 + 2.0f, rowRight, y0 + rowH - 2.0f);
            hit.delRc = D2D1::RectF(hit.rowRc.right - 64.0f, hit.rowRc.top + 7.0f, hit.rowRc.right - 8.0f, hit.rowRc.bottom - 7.0f);
            hit.trimRc = D2D1::RectF(hit.delRc.left - 62.0f, hit.rowRc.top + 7.0f, hit.delRc.left - 6.0f, hit.rowRc.bottom - 7.0f);
            hit.playRc = D2D1::RectF(hit.trimRc.left - 60.0f, hit.rowRc.top + 7.0f, hit.trimRc.left - 6.0f, hit.rowRc.bottom - 7.0f);
            L.clipRows.push_back(hit);
        }
    } else {
        // Settings tab
        const float colGap = 10.0f;
        const float halfW = ((contentR - contentL) - colGap) * 0.5f;
        const float leftR = contentL + halfW;
        const float rightL = leftR + colGap;

        L.setHotkeysCardRc = D2D1::RectF(contentL, contentT, leftR, contentT + 224.0f);
        L.setAboutCardRc = D2D1::RectF(contentL, L.setHotkeysCardRc.bottom + 10.0f, leftR, contentB);
        L.setPrefsCardRc = D2D1::RectF(rightL, contentT, contentR, contentB);

        const float hL = L.setHotkeysCardRc.left + 16.0f;
        const float hR = L.setHotkeysCardRc.right - 16.0f;
        L.setHkRecRc = D2D1::RectF(hR - 128.0f, L.setHotkeysCardRc.top + 38.0f, hR, L.setHotkeysCardRc.top + 66.0f);
        L.setHkPauseRc = D2D1::RectF(hR - 128.0f, L.setHotkeysCardRc.top + 76.0f, hR, L.setHotkeysCardRc.top + 104.0f);
        L.setSavePathRc = D2D1::RectF(hL, L.setHotkeysCardRc.top + 138.0f, hR, L.setHotkeysCardRc.top + 166.0f);
        L.setBrowseRc = D2D1::RectF(hL, L.setHotkeysCardRc.top + 176.0f, hL + 106.0f, L.setHotkeysCardRc.top + 206.0f);
        L.setOpenDirRc = D2D1::RectF(L.setBrowseRc.right + 8.0f, L.setHotkeysCardRc.top + 176.0f, L.setBrowseRc.right + 124.0f, L.setHotkeysCardRc.top + 206.0f);

        const float aL = L.setAboutCardRc.left + 16.0f;
        const float aB = L.setAboutCardRc.bottom - 18.0f;
        L.setCheckUpdRc = D2D1::RectF(aL, aB - 30.0f, aL + 124.0f, aB);
        L.setWhatsNewRc = D2D1::RectF(L.setCheckUpdRc.right + 8.0f, aB - 30.0f, L.setCheckUpdRc.right + 104.0f, aB);
        L.setAboutRc = D2D1::RectF(L.setWhatsNewRc.right + 8.0f, aB - 30.0f, std::min(L.setAboutCardRc.right - 16.0f, L.setWhatsNewRc.right + 86.0f), aB);

        const float pR = L.setPrefsCardRc.right - 16.0f;
        float py = L.setPrefsCardRc.top + 44.0f;
        const float step = std::min(46.0f, (contentH - 64.0f) / 6.0f);
        L.setCursorTogRc = D2D1::RectF(pR - 38.0f, py, pR, py + 20.0f); py += step;
        L.setBeepTogRc = D2D1::RectF(pR - 38.0f, py, pR, py + 20.0f); py += step;
        L.setHideTogRc = D2D1::RectF(pR - 38.0f, py, pR, py + 20.0f); py += step;
        L.setOverlayTogRc = D2D1::RectF(pR - 38.0f, py, pR, py + 20.0f); py += step;
        L.setPostPopupTogRc = D2D1::RectF(pR - 38.0f, py, pR, py + 20.0f); py += step;
        L.setPreviewTogRc = D2D1::RectF(pR - 38.0f, py, pR, py + 20.0f);
    }
}

HitId HitTest(const UiState& st, float x, float y, int& outClipRow, int& outClipAct) {
    outClipRow = -1;
    outClipAct = 0;
    const UiLayout& L = st.layout;

    // Header & Sidebar
    if (PtInDipRect(x, y, L.closeBtnRc)) return HitId::CloseBtn;
    if (PtInDipRect(x, y, L.minBtnRc)) return HitId::MinBtn;
    if (PtInDipRect(x, y, L.updateBtnRc)) return HitId::UpdateBtn;
    if (PtInDipRect(x, y, L.gpuPillRc)) return HitId::GpuPill;
    if (PtInDipRect(x, y, L.verRc)) return HitId::VerBadge;
    if (PtInDipRect(x, y, L.logoRc)) return HitId::Logo;

    if (PtInDipRect(x, y, L.navRecordRc)) return HitId::NavRecord;
    if (PtInDipRect(x, y, L.navClipsRc)) return HitId::NavClips;
    if (PtInDipRect(x, y, L.navSettingsRc)) return HitId::NavSettings;

    if (st.activeTab == 0) {
        if (PtInDipRect(x, y, L.modeScreenRc)) return HitId::ModeScreen;
        if (PtInDipRect(x, y, L.modeGameRc)) return HitId::ModeGame;
        if (PtInDipRect(x, y, L.modeWindowRc)) return HitId::ModeWindow;
        if (PtInDipRect(x, y, L.targetDropRc)) return HitId::TargetDrop;
        if (PtInDipRect(x, y, L.refreshTargetRc)) return HitId::RefreshTargetBtn;
        if (PtInDipRect(x, y, L.previewToggleRc)) return HitId::PreviewToggle;
        if (!st.settings.livePreview && !st.engine.IsRecording() && PtInDipRect(x, y, L.enablePreviewBtnRc)) {
            return HitId::EnablePreviewBtn;
        }
        if (PtInDipRect(x, y, L.recordBtnRc)) return HitId::RecordBtn;
        if (PtInDipRect(x, y, L.pauseBtnRc)) return HitId::PauseBtn;
        if (PtInDipRect(x, y, L.trimBtnRc)) return HitId::TrimBtn;
        if (PtInDipRect(x, y, L.openDirBtnRc)) return HitId::OpenDirBtn;
        if (PtInDipRect(x, y, L.savePathPillRc)) return HitId::SavePathPill;

        if (PtInDipRect(x, y, L.codecRc[0])) return HitId::CodecHevc;
        if (PtInDipRect(x, y, L.codecRc[1])) return HitId::CodecH264;
        if (PtInDipRect(x, y, L.codecRc[2])) return HitId::CodecAv1;
        if (PtInDipRect(x, y, L.sizeDropRc)) return HitId::SizeDrop;
        if (PtInDipRect(x, y, L.formatMp4Rc)) return HitId::FormatMp4;
        if (PtInDipRect(x, y, L.formatMkvRc)) return HitId::FormatMkv;
        for (int i = 0; i < 8; ++i) {
            if (PtInDipRect(x, y, L.fpsRc[i])) {
                return static_cast<HitId>(static_cast<int>(HitId::Fps0) + i);
            }
        }
        if (PtInDipRect(x, y, L.qualPresetDropRc)) return HitId::QualPresetDrop;
        if (PtInDipRect(x, y, L.qualSliderRc)) return HitId::QualSlider;

        if (PtInDipRect(x, y, L.audioQualDropRc)) return HitId::AudioQualDrop;
        if (PtInDipRect(x, y, L.sysDevDropRc)) return HitId::SysDevDrop;
        if (PtInDipRect(x, y, L.sysVolSliderRc)) return HitId::SysVolSlider;
        if (PtInDipRect(x, y, L.micToggleRc)) return HitId::MicToggle;
        if (PtInDipRect(x, y, L.cleanMicToggleRc)) return HitId::CleanMicToggle;
        if (PtInDipRect(x, y, L.micDevDropRc)) return HitId::MicDevDrop;
        if (PtInDipRect(x, y, L.micVolSliderRc)) return HitId::MicVolSlider;

        if (PtInDipRect(x, y, L.autoStopDropRc)) return HitId::AutoStopDrop;
        if (PtInDipRect(x, y, L.cursorToggleRc)) return HitId::CursorToggle;
        if (PtInDipRect(x, y, L.overlayToggleRc)) return HitId::OverlayToggle;
        if (PtInDipRect(x, y, L.postPopupToggleRc)) return HitId::PostPopupToggle;
    } else if (st.activeTab == 1) {
        if (PtInDipRect(x, y, L.clipsRefreshRc)) return HitId::ClipsRefreshBtn;
        if (PtInDipRect(x, y, L.clipsOpenDirRc)) return HitId::ClipsOpenDirBtn;
        for (const auto& row : L.clipRows) {
            if (PtInDipRect(x, y, row.rowRc)) {
                outClipRow = row.clipIndex;
                if (PtInDipRect(x, y, row.playRc)) outClipAct = 1;
                else if (PtInDipRect(x, y, row.trimRc)) outClipAct = 2;
                else if (PtInDipRect(x, y, row.delRc)) outClipAct = 3;
                return HitId::None;
            }
        }
    } else {
        if (PtInDipRect(x, y, L.setHkRecRc)) return HitId::SetHkRecBtn;
        if (PtInDipRect(x, y, L.setHkPauseRc)) return HitId::SetHkPauseBtn;
        if (PtInDipRect(x, y, L.setBrowseRc) || PtInDipRect(x, y, L.setSavePathRc)) return HitId::SetBrowseBtn;
        if (PtInDipRect(x, y, L.setOpenDirRc)) return HitId::SetOpenDirBtn;
        if (PtInDipRect(x, y, L.setCursorTogRc)) return HitId::SetCursorToggle;
        if (PtInDipRect(x, y, L.setBeepTogRc)) return HitId::SetBeepToggle;
        if (PtInDipRect(x, y, L.setHideTogRc)) return HitId::SetHideToggle;
        if (PtInDipRect(x, y, L.setOverlayTogRc)) return HitId::SetOverlayToggle;
        if (PtInDipRect(x, y, L.setPostPopupTogRc)) return HitId::SetPostPopupToggle;
        if (PtInDipRect(x, y, L.setPreviewTogRc)) return HitId::SetPreviewToggle;
        if (PtInDipRect(x, y, L.setCheckUpdRc)) return HitId::SetCheckUpdateBtn;
        if (PtInDipRect(x, y, L.setWhatsNewRc)) return HitId::SetWhatsNewBtn;
        if (PtInDipRect(x, y, L.setAboutRc)) return HitId::SetAboutBtn;
    }
    return HitId::None;
}


bool IsHitInteractive(const UiState& st, HitId id) noexcept {
    if (id == HitId::None) return false;
    const bool rec = st.engine.IsRecording();
    switch (id) {
        case HitId::Logo:
        case HitId::VerBadge:
        case HitId::MinBtn:
        case HitId::CloseBtn:
        case HitId::NavRecord:
        case HitId::NavClips:
        case HitId::NavSettings:
        case HitId::RecordBtn:
        case HitId::OpenDirBtn:
        case HitId::SetOpenDirBtn:
        case HitId::SetWhatsNewBtn:
        case HitId::SetAboutBtn:
        case HitId::ClipsRefreshBtn:
        case HitId::ClipsOpenDirBtn:
            return true;
        case HitId::UpdateBtn:
        case HitId::SetCheckUpdateBtn:
            return !rec && !st.updateBusy.load(std::memory_order_acquire);
        case HitId::PauseBtn:
            return rec;
        case HitId::TrimBtn:
            return !rec && !st.lastSavedPath.empty() && !st.trimBusy.load(std::memory_order_acquire);
        case HitId::TargetDrop:
        case HitId::RefreshTargetBtn:
            return !rec && (st.settings.captureMode == 0 || st.settings.captureMode == 2);
        case HitId::SysDevDrop:
            return !rec && st.settings.audioQualityPreset > 0;
        case HitId::SysVolSlider:
            return st.settings.audioQualityPreset > 0;
        case HitId::CleanMicToggle:
        case HitId::MicDevDrop:
            return !rec && st.settings.enableMic;
        case HitId::MicVolSlider:
            return st.settings.enableMic;
        case HitId::GpuPill:
            return !rec && !st.gpus.empty();
        default:
            return !rec;
    }
}

// ==================== DIRECT2D FLUENT PAINTING ====================

void PaintMainWindowD2d(UiState& st) {
    if (!st.renderer.BeginDraw()) return;

    ComputeLayout(st);
    D2dRenderer& R = st.renderer;
    const UiLayout& L = st.layout;
    const float W = R.DipWidth();
    const float H = R.DipHeight();
    const bool rec = st.engine.IsRecording();
    const bool paused = st.engine.IsPaused();
    const bool sysAudioOn = (st.settings.audioQualityPreset > 0);
    const bool micOn = st.settings.enableMic;

    auto isHov = [&](HitId id) noexcept { return st.hoveredHit == id; };
    auto isPre = [&](HitId id) noexcept { return st.pressedHit == id; };

    R.Clear(theme::kBg);

    // Sidebar background & divider
    R.FillRoundRect(L.sidebarRc, 0.0f, theme::kSidebar);

    // Header divider & Sidebar divider & Footer background
    R.FillRoundRect(D2D1::RectF(0.0f, 47.0f, W, 48.0f), 0.0f, theme::kCardBorder);
    R.FillRoundRect(D2D1::RectF(147.0f, 48.0f, 148.0f, H - 26.0f), 0.0f, theme::kCardBorder);
    R.FillRoundRect(L.footerRc, 0.0f, theme::kSidebar);
    R.FillRoundRect(D2D1::RectF(0.0f, H - 26.0f, W, H - 25.0f), 0.0f, theme::kCardBorder);

    // ===== 1. HEADER BAR =====
    if (isHov(HitId::Logo)) {
        R.FillRoundRect(L.logoRc, 8.0f, theme::kCard);
    }
    R.DrawLogo(D2D1::RectF(L.logoRc.left + 4.0f, L.logoRc.top + 3.0f,
                           L.logoRc.left + 26.0f, L.logoRc.top + 25.0f));
    R.DrawLabel(L"RecBai", D2D1::RectF(L.logoRc.left + 32.0f, L.logoRc.top, L.logoRc.right, L.logoRc.bottom),
               TextStyle::Brand, theme::kText);

    const std::wstring verBadge = L"v" + Utf8ToWide(kAppVersion);
    R.DrawButton(L.verRc, 7.0f, verBadge,
                 isHov(HitId::VerBadge) ? theme::kSurfaceHover : theme::kCard,
                 theme::kCardBorder, theme::kTextSec, TextStyle::Caption, false);

    // GPU Switcher Pill
    const D2D1_COLOR_F gpuFill = rec ? theme::kDisabledBg
                                     : (isPre(HitId::GpuPill) ? theme::kSurfacePress
                                      : isHov(HitId::GpuPill) ? theme::kCardHover : theme::kCard);
    const D2D1_COLOR_F gpuBorder = (!rec && st.gpus.size() > 1)
                                       ? (isHov(HitId::GpuPill) ? theme::kAccentBlueHi : theme::kAccentBlue)
                                       : theme::kCardBorder;
    R.DrawCard(L.gpuPillRc, 12.0f, gpuFill, gpuBorder);
    R.FillRoundRect(D2D1::RectF(L.gpuPillRc.left + 10.0f, L.gpuPillRc.top + 9.0f,
                                L.gpuPillRc.left + 17.0f, L.gpuPillRc.top + 16.0f),
                    3.5f, rec ? theme::kAccentRedHi : theme::kAccentGreen);
    R.DrawLabel(st.gpuPillText,
               D2D1::RectF(L.gpuPillRc.left + 22.0f, L.gpuPillRc.top, L.gpuPillRc.right - 10.0f, L.gpuPillRc.bottom),
               TextStyle::Small, rec ? theme::kDisabledText : theme::kText,
               DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);

    // Update progress bar (when active)
    if (st.updateProgress >= 0) {
        R.DrawCard(L.progressBarRc, 5.0f, theme::kWell, theme::kCardBorder);
        const float pct = static_cast<float>(std::clamp(st.updateProgress, 0, 100)) / 100.0f;
        const float fillW = (L.progressBarRc.right - L.progressBarRc.left - 2.0f) * pct;
        if (fillW > 1.0f) {
            R.FillRoundRect(D2D1::RectF(L.progressBarRc.left + 1.0f, L.progressBarRc.top + 1.0f,
                                        L.progressBarRc.left + 1.0f + fillW, L.progressBarRc.bottom - 1.0f),
                            4.0f, (st.updateProgress >= 100) ? theme::kAccentGreen : theme::kAccentBlue);
        }
    }

    const bool updDisabled = rec || st.updateBusy.load(std::memory_order_acquire);
    R.DrawButton(L.updateBtnRc, 8.0f, L"Update",
                 isHov(HitId::UpdateBtn) ? theme::kSurfaceHover : theme::kCard,
                 theme::kCardBorder, theme::kTextSec, TextStyle::Small, updDisabled);

    R.DrawCard(L.minBtnRc, 8.0f, isHov(HitId::MinBtn) ? theme::kSurfaceHover : theme::kCard, theme::kCardBorder);
    R.DrawIcon(VectorIcon::Minimize, D2D1::RectF(L.minBtnRc.left + 7.0f, L.minBtnRc.top + 6.0f, L.minBtnRc.right - 7.0f, L.minBtnRc.bottom - 6.0f), theme::kTextSec, 1.5f);

    R.DrawCard(L.closeBtnRc, 8.0f, isPre(HitId::CloseBtn) ? theme::kAccentRedDk : (isHov(HitId::CloseBtn) ? theme::kAccentRed : theme::kCard),
               isHov(HitId::CloseBtn) ? theme::kAccentRed : theme::kCardBorder);
    R.DrawIcon(VectorIcon::Close, D2D1::RectF(L.closeBtnRc.left + 8.0f, L.closeBtnRc.top + 6.0f, L.closeBtnRc.right - 8.0f, L.closeBtnRc.bottom - 6.0f), theme::kText, 1.5f);

    // ===== 2. LEFT NAVIGATION SIDEBAR =====
    auto drawNavItem = [&](const D2D1_RECT_F& rc, HitId id, int tabIdx, VectorIcon ico, const wchar_t* label) {
        const bool active = (st.activeTab == tabIdx);
        const bool hov = isHov(id);
        if (active || hov) {
            R.DrawCard(rc, 8.0f, active ? theme::kSurface : theme::kCard,
                       active ? theme::kCardBorder : theme::Rgba(34, 42, 58));
        }
        if (active) {
            R.FillRoundRect(D2D1::RectF(rc.left + 2.0f, rc.top + 8.0f, rc.left + 5.0f, rc.bottom - 8.0f),
                            1.5f, (tabIdx == 0 && rec) ? theme::kAccentRedHi : theme::kAccentBlue);
        }
        const D2D1_COLOR_F icoCol = active ? ((tabIdx == 0 && rec) ? theme::kAccentRedHi : theme::kAccentBlueHi)
                                           : theme::kTextSec;
        R.DrawIcon(ico, D2D1::RectF(rc.left + 12.0f, rc.top + 9.0f, rc.left + 28.0f, rc.bottom - 9.0f), icoCol, 1.5f);
        R.DrawLabel(label, D2D1::RectF(rc.left + 36.0f, rc.top, rc.right - 8.0f, rc.bottom),
                   active ? TextStyle::BodyBold : TextStyle::Body,
                   active ? theme::kText : theme::kTextSec);
    };

    drawNavItem(L.navRecordRc, HitId::NavRecord, 0, VectorIcon::RecordDot, L"Record");
    drawNavItem(L.navClipsRc, HitId::NavClips, 1, VectorIcon::Film, L"Clips");
    drawNavItem(L.navSettingsRc, HitId::NavSettings, 2, VectorIcon::Gear, L"Settings");

    // Bottom storage & engine badge in sidebar
    R.DrawLabel(st.storageText, D2D1::RectF(L.storageRc.left, L.storageRc.top, L.storageRc.right, L.storageRc.top + 18.0f),
               TextStyle::Caption, theme::kTextSec);
    R.DrawLabel(L"Direct2D \u2022 Zero-Copy", D2D1::RectF(L.storageRc.left, L.storageRc.top + 18.0f, L.storageRc.right, L.storageRc.bottom),
               TextStyle::Caption, theme::kTextMuted);

    // ===== 3. ACTIVE TAB CONTENT =====
    if (st.activeTab == 0) {
        // --- CENTER CARD 1: RECORDING SOURCE ---
        R.DrawCard(L.sourceCardRc, 11.0f, theme::kCard, theme::kCardBorder);
        R.DrawLabel(L"RECORDING SOURCE",
                   D2D1::RectF(L.sourceCardRc.left + 12.0f, L.sourceCardRc.top + 8.0f, L.sourceCardRc.right - 12.0f, L.sourceCardRc.top + 22.0f),
                   TextStyle::Section, theme::kTextMuted);

        auto drawModePill = [&](const D2D1_RECT_F& rc, HitId id, int modeIdx, VectorIcon ico, const wchar_t* label) {
            const bool sel = (st.settings.captureMode == modeIdx);
            const D2D1_COLOR_F fill = rec ? theme::kDisabledBg
                                          : (sel ? theme::Rgba(30, 58, 108)
                                           : isHov(id) ? theme::kSurfaceHover : theme::kSurface);
            const D2D1_COLOR_F border = (!rec && sel) ? theme::kAccentBlue : theme::kCardBorder;
            R.DrawCard(rc, 7.0f, fill, border);
            const D2D1_COLOR_F fg = rec ? theme::kDisabledText : (sel ? theme::kText : theme::kTextSec);
            R.DrawIcon(ico, D2D1::RectF(rc.left + 8.0f, rc.top + 6.0f, rc.left + 24.0f, rc.bottom - 6.0f),
                       (!rec && sel) ? theme::kAccentBlueHi : fg, 1.4f);
            R.DrawLabel(label, D2D1::RectF(rc.left + 28.0f, rc.top, rc.right - 6.0f, rc.bottom),
                       sel ? TextStyle::SmallBold : TextStyle::Small, fg);
        };
        drawModePill(L.modeScreenRc, HitId::ModeScreen, 0, VectorIcon::Monitor, L"Entire Screen");
        drawModePill(L.modeGameRc, HitId::ModeGame, 1, VectorIcon::Gamepad, L"Active Game");
        drawModePill(L.modeWindowRc, HitId::ModeWindow, 2, VectorIcon::Window, L"Window");

        const bool targetEnabled = !rec && (st.settings.captureMode == 0 || st.settings.captureMode == 2);
        R.DrawDropdownField(L.targetDropRc, ActiveTargetLabel(st),
                            isHov(HitId::TargetDrop), st.openDropdownId == HitId::TargetDrop, !targetEnabled);
        R.DrawCard(L.refreshTargetRc, 7.0f,
                   !targetEnabled ? theme::kDisabledBg : (isHov(HitId::RefreshTargetBtn) ? theme::kSurfaceHover : theme::kSurface),
                   theme::kCardBorder);
        R.DrawIcon(VectorIcon::Refresh,
                   D2D1::RectF(L.refreshTargetRc.left + 7.0f, L.refreshTargetRc.top + 6.0f,
                               L.refreshTargetRc.right - 7.0f, L.refreshTargetRc.bottom - 6.0f),
                   !targetEnabled ? theme::kDisabledText : theme::kTextSec, 1.4f);

        // --- CENTER CARD 2: LIVE CONFIDENCE PREVIEW ---
        R.DrawCard(L.previewCardRc, 11.0f, theme::kCard, theme::kCardBorder);
        wchar_t specBuf[96]{};
        std::swprintf(specBuf, 96, L"LIVE PREVIEW  \u2022  %ls  \u2022  %u FPS  \u2022  %d%%",
                      CodecShortName(st.settings.codec), FpsIndexToValue(st.settings.fpsIndex), st.settings.qualityPercent);
        R.DrawLabel(specBuf,
                   D2D1::RectF(L.previewCardRc.left + 12.0f, L.previewCardRc.top + 9.0f,
                               L.previewToggleRc.left - 8.0f, L.previewCardRc.top + 27.0f),
                   TextStyle::Section, theme::kTextMuted);
        R.DrawToggleSwitch(L.previewToggleRc, st.settings.livePreview, isHov(HitId::PreviewToggle), rec);

        R.DrawCard(L.previewStageRc, 9.0f, theme::kWell, theme::kCardBorder);
        if (rec) {
            const float cy = (L.previewStageRc.top + L.previewStageRc.bottom) * 0.5f;
            R.DrawLabel(paused ? L"RECORDING PAUSED" : L"\u25CF  CAPTURING LIVE FRAMES",
                       D2D1::RectF(L.previewStageRc.left + 12.0f, cy - 22.0f, L.previewStageRc.right - 12.0f, cy + 4.0f),
                       TextStyle::Title, paused ? theme::kAccentAmber : theme::kAccentRedHi,
                       DWRITE_TEXT_ALIGNMENT_CENTER);
            R.DrawLabel(L"Preview paused during recording for zero GPU contention",
                       D2D1::RectF(L.previewStageRc.left + 12.0f, cy + 6.0f, L.previewStageRc.right - 12.0f, cy + 26.0f),
                       TextStyle::Small, theme::kTextMuted, DWRITE_TEXT_ALIGNMENT_CENTER);
        } else if (st.settings.livePreview && R.HasPreviewFrame()) {
            R.DrawPreviewFrame(D2D1::RectF(L.previewStageRc.left + 2.0f, L.previewStageRc.top + 2.0f,
                                           L.previewStageRc.right - 2.0f, L.previewStageRc.bottom - 2.0f), 8.0f);
            // Subtle LIVE badge in top-left corner of preview
            const D2D1_RECT_F badgeRc{L.previewStageRc.left + 10.0f, L.previewStageRc.top + 10.0f,
                                      L.previewStageRc.left + 106.0f, L.previewStageRc.top + 30.0f};
            R.FillRoundRect(badgeRc, 6.0f, theme::Rgba(10, 14, 22, 0.80f));
            R.FillRoundRect(D2D1::RectF(badgeRc.left + 8.0f, badgeRc.top + 7.0f, badgeRc.left + 14.0f, badgeRc.top + 13.0f),
                            3.0f, theme::kAccentGreen);
            R.DrawLabel(L"LIVE 15 FPS", D2D1::RectF(badgeRc.left + 19.0f, badgeRc.top, badgeRc.right - 6.0f, badgeRc.bottom),
                       TextStyle::Caption, theme::kText);
        } else {
            const float cx = (L.previewStageRc.left + L.previewStageRc.right) * 0.5f;
            const float cy = (L.previewStageRc.top + L.previewStageRc.bottom) * 0.5f;
            const VectorIcon modeIco = (st.settings.captureMode == 0) ? VectorIcon::Monitor
                                     : (st.settings.captureMode == 1) ? VectorIcon::Gamepad
                                                                      : VectorIcon::Window;
            R.DrawIcon(modeIco, D2D1::RectF(cx - 18.0f, cy - 42.0f, cx + 18.0f, cy - 10.0f), theme::kTextMuted, 1.8f);
            const std::wstring msg = st.settings.livePreview
                                         ? (st.previewNotice.empty() ? L"Waiting for frame..." : st.previewNotice)
                                         : ActiveTargetLabel(st);
            R.DrawLabel(msg, D2D1::RectF(L.previewStageRc.left + 16.0f, cy - 4.0f, L.previewStageRc.right - 16.0f, cy + 16.0f),
                       TextStyle::Small, theme::kTextSec, DWRITE_TEXT_ALIGNMENT_CENTER);
            if (!st.settings.livePreview) {
                R.DrawButton(L.enablePreviewBtnRc, 8.0f, L"Enable Live Preview",
                             isHov(HitId::EnablePreviewBtn) ? theme::kSurfaceHover : theme::kSurface,
                             theme::kCardBorder, theme::kText, TextStyle::Small, false);
            }
        }

        // --- CENTER CARD 3: RECORDING DECK ---
        R.DrawCard(L.deckCardRc, 11.0f, theme::kCard, rec ? theme::kAccentRedDk : theme::kCardBorder);

        const std::wstring recKey = FormatHotkey(st.settings.hotkeyRecordMod, st.settings.hotkeyRecord);
        const std::wstring pauseKey = FormatHotkey(st.settings.hotkeyPauseMod, st.settings.hotkeyPause);
        const std::wstring recLbl = (rec ? L"Stop Recording (" : L"Start Recording (") + recKey + L")";
        const D2D1_COLOR_F recFill = rec ? (isHov(HitId::RecordBtn) ? theme::kAccentRed : theme::kAccentRedDk)
                                         : (isPre(HitId::RecordBtn) ? theme::kAccentRedDk
                                          : isHov(HitId::RecordBtn) ? theme::kAccentRedHi : theme::kAccentRed);
        R.DrawCard(L.recordBtnRc, 9.0f, recFill, recFill);
        R.DrawIcon(rec ? VectorIcon::StopSquare : VectorIcon::RecordDot,
                   D2D1::RectF(L.recordBtnRc.left + 14.0f, L.recordBtnRc.top + 14.0f,
                               L.recordBtnRc.left + 30.0f, L.recordBtnRc.bottom - 14.0f),
                   theme::kText);
        R.DrawLabel(recLbl, D2D1::RectF(L.recordBtnRc.left + 34.0f, L.recordBtnRc.top, L.recordBtnRc.right - 10.0f, L.recordBtnRc.bottom),
                   TextStyle::ButtonBold, theme::kText, DWRITE_TEXT_ALIGNMENT_CENTER);

        const std::wstring pauseLbl = (paused ? L"Resume (" : L"Pause (") + pauseKey + L")";
        R.DrawButton(L.pauseBtnRc, 9.0f, pauseLbl,
                     isHov(HitId::PauseBtn) ? theme::kSurfaceHover : theme::kSurface,
                     theme::kCardBorder, theme::kText, TextStyle::SmallBold, !rec);

        const D2D1_COLOR_F timerCol = !rec ? theme::kTextSec : (paused ? theme::kAccentAmber : theme::kAccentRedHi);
        R.DrawLabel(st.timerText, L.timerRc, TextStyle::Timer, timerCol, DWRITE_TEXT_ALIGNMENT_TRAILING);
        R.DrawLabel(st.telemetryText, L.telemetryRc, TextStyle::Caption, theme::kTextMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);

        const bool trimDisabled = rec || st.lastSavedPath.empty() || st.trimBusy.load(std::memory_order_acquire);
        R.DrawCard(L.trimBtnRc, 7.0f, trimDisabled ? theme::kDisabledBg : (isHov(HitId::TrimBtn) ? theme::kSurfaceHover : theme::kSurface), theme::kCardBorder);
        R.DrawIcon(VectorIcon::Scissors, D2D1::RectF(L.trimBtnRc.left + 10.0f, L.trimBtnRc.top + 8.0f, L.trimBtnRc.left + 24.0f, L.trimBtnRc.bottom - 8.0f),
                   trimDisabled ? theme::kDisabledText : theme::kTextSec, 1.4f);
        R.DrawLabel(L"Review & Trim", D2D1::RectF(L.trimBtnRc.left + 28.0f, L.trimBtnRc.top, L.trimBtnRc.right - 6.0f, L.trimBtnRc.bottom),
                   TextStyle::Small, trimDisabled ? theme::kDisabledText : theme::kText);

        R.DrawCard(L.openDirBtnRc, 7.0f, isHov(HitId::OpenDirBtn) ? theme::kSurfaceHover : theme::kSurface, theme::kCardBorder);
        R.DrawIcon(VectorIcon::Folder, D2D1::RectF(L.openDirBtnRc.left + 10.0f, L.openDirBtnRc.top + 8.0f, L.openDirBtnRc.left + 24.0f, L.openDirBtnRc.bottom - 8.0f),
                   theme::kTextSec, 1.4f);
        R.DrawLabel(L"Videos", D2D1::RectF(L.openDirBtnRc.left + 28.0f, L.openDirBtnRc.top, L.openDirBtnRc.right - 6.0f, L.openDirBtnRc.bottom),
                   TextStyle::Small, theme::kText);

        R.DrawCard(L.savePathPillRc, 7.0f, rec ? theme::kDisabledBg : (isHov(HitId::SavePathPill) ? theme::kSurfaceHover : theme::kWell), theme::kCardBorder);
        const std::wstring dirLabel = L"Save: " + (st.settings.outputDir.empty() ? GetDefaultVideosDir() : st.settings.outputDir);
        R.DrawLabel(dirLabel, D2D1::RectF(L.savePathPillRc.left + 10.0f, L.savePathPillRc.top, L.savePathPillRc.right - 10.0f, L.savePathPillRc.bottom),
                   TextStyle::Caption, rec ? theme::kDisabledText : theme::kTextMuted);

        // --- RIGHT CARD 1: VIDEO & ENCODER ---
        R.DrawCard(L.videoCardRc, 11.0f, theme::kCard, theme::kCardBorder);
        const float vL = L.videoCardRc.left + 12.0f;
        R.DrawLabel(L"VIDEO & ENCODER",
                   D2D1::RectF(vL, L.videoCardRc.top + 7.0f, L.videoCardRc.right - 12.0f, L.videoCardRc.top + 21.0f),
                   TextStyle::Section, theme::kTextMuted);

        R.DrawLabel(L"Codec", D2D1::RectF(vL, L.codecRc[0].top, vL + 54.0f, L.codecRc[0].bottom), TextStyle::Small, theme::kTextSec);
        const wchar_t* codecLbls[3] = {L"HEVC", L"H.264", L"AV1"};
        const HitId codecIds[3] = {HitId::CodecHevc, HitId::CodecH264, HitId::CodecAv1};
        for (int i = 0; i < 3; ++i) {
            const bool sel = (st.settings.codec == i);
            R.DrawButton(L.codecRc[i], 6.0f, codecLbls[i],
                         sel ? theme::Rgba(30, 58, 108) : (isHov(codecIds[i]) ? theme::kSurfaceHover : theme::kSurface),
                         sel ? theme::kAccentBlue : theme::kCardBorder,
                         sel ? theme::kText : theme::kTextSec, sel ? TextStyle::SmallBold : TextStyle::Small, rec);
        }

        R.DrawLabel(L"Size", D2D1::RectF(vL, L.sizeDropRc.top, vL + 54.0f, L.sizeDropRc.bottom), TextStyle::Small, theme::kTextSec);
        R.DrawDropdownField(L.sizeDropRc, ResolutionLabel(st.settings.resolution),
                            isHov(HitId::SizeDrop), st.openDropdownId == HitId::SizeDrop, rec);
        const bool isMp4 = (st.settings.outputFormat == 0);
        R.DrawButton(L.formatMp4Rc, 6.0f, L"MP4",
                     isMp4 ? theme::Rgba(30, 58, 108) : (isHov(HitId::FormatMp4) ? theme::kSurfaceHover : theme::kSurface),
                     isMp4 ? theme::kAccentBlue : theme::kCardBorder,
                     isMp4 ? theme::kText : theme::kTextSec, isMp4 ? TextStyle::SmallBold : TextStyle::Caption, rec);
        R.DrawButton(L.formatMkvRc, 6.0f, L"MKV",
                     !isMp4 ? theme::Rgba(30, 58, 108) : (isHov(HitId::FormatMkv) ? theme::kSurfaceHover : theme::kSurface),
                     !isMp4 ? theme::kAccentBlue : theme::kCardBorder,
                     !isMp4 ? theme::kText : theme::kTextSec, !isMp4 ? TextStyle::SmallBold : TextStyle::Caption, rec);

        R.DrawLabel(L"FPS", D2D1::RectF(vL, L.fpsRc[0].top, vL + 54.0f, L.fpsRc[0].bottom), TextStyle::Small, theme::kTextSec);
        const wchar_t* fpsLbls[8] = {L"30", L"48", L"60", L"75", L"90", L"120", L"144", L"165"};
        for (int i = 0; i < 8; ++i) {
            const bool sel = (st.settings.fpsIndex == i);
            const HitId fid = static_cast<HitId>(static_cast<int>(HitId::Fps0) + i);
            R.DrawButton(L.fpsRc[i], 5.0f, fpsLbls[i],
                         sel ? theme::Rgba(30, 58, 108) : (isHov(fid) ? theme::kSurfaceHover : theme::kSurface),
                         sel ? theme::kAccentBlue : theme::kCardBorder,
                         sel ? theme::kText : theme::kTextSec, sel ? TextStyle::SmallBold : TextStyle::Caption, rec);
        }

        R.DrawLabel(L"Quality", D2D1::RectF(vL, L.qualPresetDropRc.top, vL + 54.0f, L.qualPresetDropRc.bottom), TextStyle::Small, theme::kTextSec);
        R.DrawDropdownField(L.qualPresetDropRc, QualityPresetLabel(st.settings.videoQualityPreset),
                            isHov(HitId::QualPresetDrop), st.openDropdownId == HitId::QualPresetDrop, rec);
        wchar_t qBuf[32]{};
        std::swprintf(qBuf, 32, L"%d%% \u2022 QP %u", st.settings.qualityPercent, QualityPercentToQp(st.settings.qualityPercent));
        R.DrawLabel(qBuf, L.qualReadoutRc, TextStyle::Caption, theme::kAccentBlueHi, DWRITE_TEXT_ALIGNMENT_TRAILING);

        const float qNorm = static_cast<float>(std::clamp(st.settings.qualityPercent, 10, 100) - 10) / 90.0f;
        R.DrawSlider(L.qualSliderRc, qNorm, theme::kAccentPurple, isHov(HitId::QualSlider) || st.draggingSlider == HitId::QualSlider, rec);

        // --- RIGHT CARD 2: AUDIO MIXER ---
        R.DrawCard(L.audioCardRc, 11.0f, theme::kCard, theme::kCardBorder);
        const float aL = L.audioCardRc.left + 12.0f;
        R.DrawLabel(L"AUDIO MIXER",
                   D2D1::RectF(aL, L.audioCardRc.top + 7.0f, L.audioCardRc.right - 12.0f, L.audioCardRc.top + 21.0f),
                   TextStyle::Section, theme::kTextMuted);

        R.DrawDropdownField(L.audioQualDropRc, AudioPresetLabel(st.settings.audioQualityPreset),
                            isHov(HitId::AudioQualDrop), st.openDropdownId == HitId::AudioQualDrop, rec);
        R.DrawDropdownField(L.sysDevDropRc, SelectedAudioDeviceLabel(st.sysDevices, st.settings.sysAudioDeviceId, L"Default Output"),
                            isHov(HitId::SysDevDrop), st.openDropdownId == HitId::SysDevDrop, rec || !sysAudioOn);

        R.DrawLabel(L"Game Vol", D2D1::RectF(aL, L.sysVolSliderRc.top, aL + 56.0f, L.sysVolSliderRc.bottom),
                   TextStyle::Caption, sysAudioOn ? theme::kTextSec : theme::kDisabledText);
        R.DrawSlider(L.sysVolSliderRc, static_cast<float>(st.settings.systemVolumePct) / 150.0f,
                     theme::kAccentBlue, isHov(HitId::SysVolSlider) || st.draggingSlider == HitId::SysVolSlider, !sysAudioOn);
        wchar_t volBuf[16]{};
        std::swprintf(volBuf, 16, L"%d%%", st.settings.systemVolumePct);
        R.DrawLabel(volBuf, L.sysVolValRc, TextStyle::Caption, sysAudioOn ? theme::kTextSec : theme::kDisabledText, DWRITE_TEXT_ALIGNMENT_TRAILING);
        R.DrawSegmentedVuMeter(L.sysVuRc, sysAudioOn ? st.sysPeak : 0.0f, 28);

        R.DrawLabel(L"Record Mic", D2D1::RectF(aL, L.micToggleRc.top, L.micToggleRc.left - 4.0f, L.micToggleRc.bottom),
                   TextStyle::Small, theme::kTextSec);
        R.DrawToggleSwitch(L.micToggleRc, micOn, isHov(HitId::MicToggle), rec);
        R.DrawLabel(L"Clean Mic", D2D1::RectF(L.micToggleRc.right + 10.0f, L.cleanMicToggleRc.top, L.cleanMicToggleRc.left - 6.0f, L.cleanMicToggleRc.bottom),
                   TextStyle::Small, micOn ? theme::kTextSec : theme::kDisabledText, DWRITE_TEXT_ALIGNMENT_TRAILING);
        R.DrawToggleSwitch(L.cleanMicToggleRc, st.settings.cleanMic, isHov(HitId::CleanMicToggle), rec || !micOn);

        R.DrawDropdownField(L.micDevDropRc, SelectedAudioDeviceLabel(st.micDevices, st.settings.micAudioDeviceId, L"Default Microphone"),
                            isHov(HitId::MicDevDrop), st.openDropdownId == HitId::MicDevDrop, rec || !micOn);

        R.DrawLabel(L"Mic Vol", D2D1::RectF(aL, L.micVolSliderRc.top, aL + 56.0f, L.micVolSliderRc.bottom),
                   TextStyle::Caption, micOn ? theme::kTextSec : theme::kDisabledText);
        R.DrawSlider(L.micVolSliderRc, static_cast<float>(st.settings.micVolumePct) / 150.0f,
                     theme::kAccentGreen, isHov(HitId::MicVolSlider) || st.draggingSlider == HitId::MicVolSlider, !micOn);
        std::swprintf(volBuf, 16, L"%d%%", st.settings.micVolumePct);
        R.DrawLabel(volBuf, L.micVolValRc, TextStyle::Caption, micOn ? theme::kTextSec : theme::kDisabledText, DWRITE_TEXT_ALIGNMENT_TRAILING);
        R.DrawSegmentedVuMeter(L.micVuRc, micOn ? st.micPeak : 0.0f, 28);

        // --- RIGHT CARD 3: AUTOMATIONS ---
        R.DrawCard(L.autoCardRc, 11.0f, theme::kCard, theme::kCardBorder);
        const float uL = L.autoCardRc.left + 12.0f;
        R.DrawLabel(L"AUTOMATIONS",
                   D2D1::RectF(uL, L.autoCardRc.top + 7.0f, L.autoCardRc.right - 12.0f, L.autoCardRc.top + 20.0f),
                   TextStyle::Section, theme::kTextMuted);

        R.DrawLabel(L"Auto-Stop", D2D1::RectF(uL, L.autoStopDropRc.top, uL + 66.0f, L.autoStopDropRc.bottom), TextStyle::Small, theme::kTextSec);
        R.DrawDropdownField(L.autoStopDropRc, AutoStopLabel(st.settings.autoStopMode),
                            isHov(HitId::AutoStopDrop), st.openDropdownId == HitId::AutoStopDrop, rec);

        R.DrawLabel(L"Capture Cursor", D2D1::RectF(uL, L.cursorToggleRc.top, L.cursorToggleRc.left - 8.0f, L.cursorToggleRc.bottom), TextStyle::Small, theme::kTextSec);
        R.DrawToggleSwitch(L.cursorToggleRc, st.settings.captureCursor, isHov(HitId::CursorToggle), rec);

        R.DrawLabel(L"In-Game Status Overlay", D2D1::RectF(uL, L.overlayToggleRc.top, L.overlayToggleRc.left - 8.0f, L.overlayToggleRc.bottom), TextStyle::Small, theme::kTextSec);
        R.DrawToggleSwitch(L.overlayToggleRc, st.settings.showOverlay, isHov(HitId::OverlayToggle), rec);

        R.DrawLabel(L"Review & Trim Popup", D2D1::RectF(uL, L.postPopupToggleRc.top, L.postPopupToggleRc.left - 8.0f, L.postPopupToggleRc.bottom), TextStyle::Small, theme::kTextSec);
        R.DrawToggleSwitch(L.postPopupToggleRc, st.settings.postRecordPopup, isHov(HitId::PostPopupToggle), rec);
    } else if (st.activeTab == 1) {
        // ===== CLIPS LIBRARY TAB =====
        R.DrawCard(L.clipsCardRc, 11.0f, theme::kCard, theme::kCardBorder);
        wchar_t hdr[96]{};
        std::swprintf(hdr, 96, L"RECORDINGS LIBRARY  (%zu clips)", st.clips.size());
        R.DrawLabel(hdr, D2D1::RectF(L.clipsCardRc.left + 16.0f, L.clipsCardRc.top + 14.0f, L.clipsRefreshRc.left - 10.0f, L.clipsCardRc.top + 36.0f),
                   TextStyle::Title, theme::kText);

        R.DrawButton(L.clipsRefreshRc, 7.0f, L"Refresh",
                     isHov(HitId::ClipsRefreshBtn) ? theme::kSurfaceHover : theme::kSurface,
                     theme::kCardBorder, theme::kText, TextStyle::Small, false);
        R.DrawButton(L.clipsOpenDirRc, 7.0f, L"Open Folder",
                     isHov(HitId::ClipsOpenDirBtn) ? theme::kSurfaceHover : theme::kSurface,
                     theme::kCardBorder, theme::kText, TextStyle::Small, false);

        if (st.clips.empty()) {
            const std::wstring emptyMsg =
                L"No recordings found in your save folder yet.\nPress " +
                FormatHotkey(st.settings.hotkeyRecordMod, st.settings.hotkeyRecord) +
                L" to record your first clip.";
            R.DrawLabel(emptyMsg, L.clipsListRc, TextStyle::Body, theme::kTextMuted,
                        DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, false, true);
        } else {
            for (const auto& row : L.clipRows) {
                const auto& clip = st.clips[static_cast<size_t>(row.clipIndex)];
                const bool rowHov = (st.hoveredClipRow == row.clipIndex);
                R.DrawCard(row.rowRc, 8.0f, rowHov ? theme::kSurfaceHover : theme::kSurface, theme::kCardBorder);
                R.DrawIcon(VectorIcon::Film, D2D1::RectF(row.rowRc.left + 10.0f, row.rowRc.top + 12.0f, row.rowRc.left + 26.0f, row.rowRc.bottom - 12.0f),
                           theme::kAccentBlueHi, 1.4f);

                R.DrawLabel(clip.fileName,
                           D2D1::RectF(row.rowRc.left + 34.0f, row.rowRc.top + 4.0f, row.playRc.left - 10.0f, row.rowRc.top + 22.0f),
                           TextStyle::SmallBold, theme::kText);
                wchar_t meta[96]{};
                std::swprintf(meta, 96, L"%.2f MB  \u2022  %ls",
                              static_cast<double>(clip.sizeBytes) / (1024.0 * 1024.0), clip.dateText.c_str());
                R.DrawLabel(meta,
                           D2D1::RectF(row.rowRc.left + 34.0f, row.rowRc.top + 21.0f, row.playRc.left - 10.0f, row.rowRc.bottom - 3.0f),
                           TextStyle::Caption, theme::kTextMuted);

                R.DrawButton(row.playRc, 6.0f, L"Play",
                             (rowHov && st.hoveredClipAction == 1) ? theme::kAccentBlue : theme::kCard,
                             theme::kCardBorder, theme::kText, TextStyle::Caption, false);
                R.DrawButton(row.trimRc, 6.0f, L"Trim",
                             (rowHov && st.hoveredClipAction == 2) ? theme::kAccentBlue : theme::kCard,
                             theme::kCardBorder, theme::kText, TextStyle::Caption, rec);
                R.DrawButton(row.delRc, 6.0f, L"Delete",
                             (rowHov && st.hoveredClipAction == 3) ? theme::kAccentRed : theme::kCard,
                             theme::kCardBorder, theme::kText, TextStyle::Caption, rec);
            }
            if (static_cast<int>(st.clips.size()) > L.clipsVisibleRows) {
                const float trackTop = L.clipsListRc.top + 2.0f;
                const float trackBot = L.clipsListRc.bottom - 2.0f;
                const float trackH = std::max(12.0f, trackBot - trackTop);
                const float ratio = static_cast<float>(L.clipsVisibleRows) / static_cast<float>(st.clips.size());
                const float thumbH = std::max(24.0f, trackH * ratio);
                const int maxScroll = std::max(1, static_cast<int>(st.clips.size()) - L.clipsVisibleRows);
                const float thumbY = trackTop + (trackH - thumbH) * (static_cast<float>(st.clipsScrollOffset) / static_cast<float>(maxScroll));
                R.FillRoundRect(D2D1::RectF(L.clipsListRc.right - 5.0f, trackTop, L.clipsListRc.right - 1.0f, trackBot), 2.0f, theme::kWell);
                R.FillRoundRect(D2D1::RectF(L.clipsListRc.right - 5.0f, thumbY, L.clipsListRc.right - 1.0f, thumbY + thumbH), 2.0f, theme::kCardBorder);
            }
        }
    } else {
        // ===== SETTINGS TAB =====
        R.DrawCard(L.setHotkeysCardRc, 11.0f, theme::kCard, theme::kCardBorder);
        const float hL = L.setHotkeysCardRc.left + 16.0f;
        R.DrawLabel(L"HOTKEYS & STORAGE",
                   D2D1::RectF(hL, L.setHotkeysCardRc.top + 12.0f, L.setHotkeysCardRc.right - 16.0f, L.setHotkeysCardRc.top + 28.0f),
                   TextStyle::Section, theme::kTextMuted);

        const std::wstring recK = (st.listeningHotkey == 1) ? L"Press key..." : FormatHotkey(st.settings.hotkeyRecordMod, st.settings.hotkeyRecord);
        const std::wstring pauK = (st.listeningHotkey == 2) ? L"Press key..." : FormatHotkey(st.settings.hotkeyPauseMod, st.settings.hotkeyPause);
        R.DrawLabel(L"Start / Stop Hotkey", D2D1::RectF(hL, L.setHkRecRc.top, L.setHkRecRc.left - 8.0f, L.setHkRecRc.bottom), TextStyle::Body, theme::kText);
        R.DrawButton(L.setHkRecRc, 7.0f, recK,
                     (st.listeningHotkey == 1) ? theme::kAccentPurple : (isHov(HitId::SetHkRecBtn) ? theme::kSurfaceHover : theme::kSurface),
                     (st.listeningHotkey == 1) ? theme::kAccentPurple : theme::kCardBorder, theme::kText, TextStyle::SmallBold, rec);

        R.DrawLabel(L"Pause / Resume Hotkey", D2D1::RectF(hL, L.setHkPauseRc.top, L.setHkPauseRc.left - 8.0f, L.setHkPauseRc.bottom), TextStyle::Body, theme::kText);
        R.DrawButton(L.setHkPauseRc, 7.0f, pauK,
                     (st.listeningHotkey == 2) ? theme::kAccentPurple : (isHov(HitId::SetHkPauseBtn) ? theme::kSurfaceHover : theme::kSurface),
                     (st.listeningHotkey == 2) ? theme::kAccentPurple : theme::kCardBorder, theme::kText, TextStyle::SmallBold, rec);

        R.DrawLabel(L"Output Save Folder", D2D1::RectF(hL, L.setSavePathRc.top - 20.0f, L.setHotkeysCardRc.right - 16.0f, L.setSavePathRc.top - 2.0f),
                   TextStyle::Small, theme::kTextSec);
        R.DrawCard(L.setSavePathRc, 7.0f, theme::kWell, theme::kCardBorder);
        R.DrawLabel(st.settings.outputDir.empty() ? GetDefaultVideosDir() : st.settings.outputDir,
                   D2D1::RectF(L.setSavePathRc.left + 10.0f, L.setSavePathRc.top, L.setSavePathRc.right - 10.0f, L.setSavePathRc.bottom),
                   TextStyle::Small, theme::kTextSec);
        R.DrawButton(L.setBrowseRc, 7.0f, L"Browse...",
                     isHov(HitId::SetBrowseBtn) ? theme::kSurfaceHover : theme::kSurface,
                     theme::kCardBorder, theme::kText, TextStyle::Small, rec);
        R.DrawButton(L.setOpenDirRc, 7.0f, L"Open Folder",
                     isHov(HitId::SetOpenDirBtn) ? theme::kSurfaceHover : theme::kSurface,
                     theme::kCardBorder, theme::kText, TextStyle::Small, false);

        // About & Updates card
        R.DrawCard(L.setAboutCardRc, 11.0f, theme::kCard, theme::kCardBorder);
        const float aL = L.setAboutCardRc.left + 16.0f;
        const float aR = L.setAboutCardRc.right - 16.0f;
        R.DrawLabel(L"RECBAI STUDIO", D2D1::RectF(aL, L.setAboutCardRc.top + 12.0f, aR, L.setAboutCardRc.top + 28.0f),
                   TextStyle::Section, theme::kTextMuted);
        R.DrawLabel(L"RecBai v" + Utf8ToWide(kAppVersion) + L"  (Pure Win32 + Direct2D / D3D11)",
                   D2D1::RectF(aL, L.setAboutCardRc.top + 36.0f, aR, L.setAboutCardRc.top + 58.0f),
                   TextStyle::BodyBold, theme::kText);
        R.DrawLabel(L"Zero-copy GPU screen & game recorder.\nBuilt by leebayouk & Gemini.",
                   D2D1::RectF(aL, L.setAboutCardRc.top + 60.0f, aR, L.setCheckUpdRc.top - 10.0f),
                   TextStyle::Small, theme::kTextMuted, DWRITE_TEXT_ALIGNMENT_LEADING,
                   DWRITE_PARAGRAPH_ALIGNMENT_NEAR, false, true);
        R.DrawButton(L.setCheckUpdRc, 7.0f, L"Check Updates",
                     isHov(HitId::SetCheckUpdateBtn) ? theme::kAccentBlue : theme::kSurface,
                     theme::kCardBorder, theme::kText, TextStyle::Small, updDisabled);
        R.DrawButton(L.setWhatsNewRc, 7.0f, L"What's New",
                     isHov(HitId::SetWhatsNewBtn) ? theme::kSurfaceHover : theme::kSurface,
                     theme::kCardBorder, theme::kText, TextStyle::Small, false);
        R.DrawButton(L.setAboutRc, 7.0f, L"About",
                     isHov(HitId::SetAboutBtn) ? theme::kSurfaceHover : theme::kSurface,
                     theme::kCardBorder, theme::kText, TextStyle::Small, false);

        // Recording Preferences card
        R.DrawCard(L.setPrefsCardRc, 11.0f, theme::kCard, theme::kCardBorder);
        const float pL = L.setPrefsCardRc.left + 16.0f;
        R.DrawLabel(L"RECORDING PREFERENCES",
                   D2D1::RectF(pL, L.setPrefsCardRc.top + 12.0f, L.setPrefsCardRc.right - 16.0f, L.setPrefsCardRc.top + 28.0f),
                   TextStyle::Section, theme::kTextMuted);

        auto drawPrefRow = [&](const D2D1_RECT_F& togRc, HitId id, const wchar_t* title, const wchar_t* sub, bool val) {
            R.DrawLabel(title, D2D1::RectF(pL, togRc.top - 5.0f, togRc.left - 12.0f, togRc.top + 13.0f), TextStyle::Body, theme::kText);
            R.DrawLabel(sub, D2D1::RectF(pL, togRc.top + 13.0f, togRc.left - 12.0f, togRc.top + 28.0f), TextStyle::Caption, theme::kTextMuted);
            R.DrawToggleSwitch(togRc, val, isHov(id), rec);
        };
        drawPrefRow(L.setCursorTogRc, HitId::SetCursorToggle, L"Capture Mouse Cursor", L"GPU-composited cursor in recordings", st.settings.captureCursor);
        drawPrefRow(L.setBeepTogRc, HitId::SetBeepToggle, L"Audio Cue Chime", L"Play clean beep on Start, Pause, and Stop", st.settings.audioCue);
        drawPrefRow(L.setHideTogRc, HitId::SetHideToggle, L"Hide Window on Record", L"Minimize RecBai to tray while recording", st.settings.minimizeOnRecord);
        drawPrefRow(L.setOverlayTogRc, HitId::SetOverlayToggle, L"In-Game Status Overlay", L"Capture-excluded top-right REC badge", st.settings.showOverlay);
        drawPrefRow(L.setPostPopupTogRc, HitId::SetPostPopupToggle, L"Review & Trim After Recording", L"Opens automatically when returning to RecBai", st.settings.postRecordPopup);
        drawPrefRow(L.setPreviewTogRc, HitId::SetPreviewToggle, L"Live Confidence Preview", L"Zero-copy 15 FPS preview while idle", st.settings.livePreview);
    }

    // ===== 4. FOOTER STATUS RIBBON =====
    R.DrawLabel(st.statusText, L.statusTextRc, TextStyle::Caption, theme::kTextSec);
    const std::wstring hkBadge = FormatHotkey(st.settings.hotkeyRecordMod, st.settings.hotkeyRecord) +
                                 L" Record  \u2022  " +
                                 FormatHotkey(st.settings.hotkeyPauseMod, st.settings.hotkeyPause) + L" Pause";
    R.DrawLabel(hkBadge, L.footerRightRc, TextStyle::Caption, theme::kTextMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);

    // Outer rounded frame border on Windows 10 GDI region fallback
    if (!st.usesDwmCorners) {
        R.StrokeRoundRect(D2D1::RectF(0.0f, 0.0f, W, H), static_cast<float>(kWindowRadiusDip), theme::kCardBorder, 1.0f);
    }

    if (!R.EndDraw()) {
        RequestRepaint(st);
    }
}

// ==================== INTERACTION & DROPDOWN HANDLERS ====================

RECT DipRectToScreenRect(HWND hwnd, const D2D1_RECT_F& r, UINT dpi) {
    POINT tl{DipToPx(r.left, dpi), DipToPx(r.top, dpi)};
    POINT br{DipToPx(r.right, dpi), DipToPx(r.bottom, dpi)};
    ClientToScreen(hwnd, &tl);
    ClientToScreen(hwnd, &br);
    return RECT{tl.x, tl.y, br.x, br.y};
}

void UpdateSliderFromDipX(UiState& st, HitId sliderId, float dipX) {
    const D2D1_RECT_F rc = (sliderId == HitId::QualSlider)   ? st.layout.qualSliderRc
                         : (sliderId == HitId::SysVolSlider) ? st.layout.sysVolSliderRc
                                                             : st.layout.micVolSliderRc;
    const float trackL = rc.left + 7.0f;
    const float trackR = std::max(trackL + 1.0f, rc.right - 7.0f);
    const float t = std::clamp((dipX - trackL) / (trackR - trackL), 0.0f, 1.0f);

    if (sliderId == HitId::QualSlider && !st.engine.IsRecording()) {
        const int pct = std::clamp(static_cast<int>(std::lround(10.0f + t * 90.0f)), 10, 100);
        if (pct != st.settings.qualityPercent) {
            st.settings.qualityPercent = pct;
            st.settings.qp = QualityPercentToQp(pct);
            st.settings.videoQualityPreset = 4;
            RequestRepaint(st);
        }
    } else if (sliderId == HitId::SysVolSlider && st.settings.audioQualityPreset > 0) {
        const int pct = std::clamp(static_cast<int>(std::lround(t * 150.0f)), 0, 150);
        if (pct != st.settings.systemVolumePct) {
            st.settings.systemVolumePct = pct;
            st.engine.SetSystemVolume(static_cast<float>(pct) / 100.0f);
            RequestRepaint(st);
        }
    } else if (sliderId == HitId::MicVolSlider && st.settings.enableMic) {
        const int pct = std::clamp(static_cast<int>(std::lround(t * 150.0f)), 0, 150);
        if (pct != st.settings.micVolumePct) {
            st.settings.micVolumePct = pct;
            st.engine.SetMicVolume(static_cast<float>(pct) / 100.0f);
            RequestRepaint(st);
        }
    }
}

void OpenControlDropdown(UiState& st, HitId id) {
    if (st.engine.IsRecording()) return;
    if (st.openDropdownId == id && st.dropdown.IsOpen()) {
        st.dropdown.Close();
        return;
    }
    if (id == st.lastClosedDropdownId && (GetTickCount64() - st.lastClosedDropdownTick) < 250ULL) {
        st.lastClosedDropdownId = HitId::None;
        return;
    }

    std::vector<std::wstring> items;
    int sel = 0;
    D2D1_RECT_F anchor{};
    std::function<void(int)> onSel;

    if (id == HitId::TargetDrop) {
        anchor = st.layout.targetDropRc;
        if (st.settings.captureMode == 0) {
            for (const auto& m : st.monitors) items.push_back(m.name);
            sel = st.settings.monitorIndex;
            onSel = [&st](int idx) {
                st.settings.monitorIndex = idx;
                SaveAppSettings(st.settings);
                RestartLivePreviewIfEnabled(st);
            };
        } else if (st.settings.captureMode == 2) {
            for (const auto& w : st.windows) items.push_back(w.title);
            sel = st.selectedWindowIdx;
            onSel = [&st](int idx) {
                st.selectedWindowIdx = idx;
                RestartLivePreviewIfEnabled(st);
            };
        } else {
            return;
        }
    } else if (id == HitId::SizeDrop) {
        anchor = st.layout.sizeDropRc;
        for (int i = 0; i < 5; ++i) items.push_back(ResolutionLabel(i));
        sel = st.settings.resolution;
        onSel = [&st](int idx) {
            st.settings.resolution = idx;
            SaveAppSettings(st.settings);
            RequestRepaint(st);
        };
    } else if (id == HitId::QualPresetDrop) {
        anchor = st.layout.qualPresetDropRc;
        for (int i = 0; i < 5; ++i) items.push_back(QualityPresetLabel(i));
        sel = st.settings.videoQualityPreset;
        onSel = [&st](int idx) {
            if (idx < 4) ApplyVideoQualityPreset(st, idx);
            else st.settings.videoQualityPreset = 4;
            SaveAppSettings(st.settings);
            RequestRepaint(st);
        };
    } else if (id == HitId::AudioQualDrop) {
        anchor = st.layout.audioQualDropRc;
        for (int i = 0; i < 5; ++i) items.push_back(AudioPresetLabel(i));
        sel = st.settings.audioQualityPreset;
        onSel = [&st](int idx) {
            st.settings.audioQualityPreset = idx;
            SaveAppSettings(st.settings);
            RequestRepaint(st);
        };
    } else if (id == HitId::SysDevDrop) {
        if (st.settings.audioQualityPreset == 0) return;
        anchor = st.layout.sysDevDropRc;
        items.push_back(L"Default Output");
        for (const auto& d : st.sysDevices) items.push_back(d.name);
        sel = SelectedAudioDeviceIndex(st.sysDevices, st.settings.sysAudioDeviceId);
        onSel = [&st](int idx) {
            st.settings.sysAudioDeviceId = (idx > 0 && static_cast<size_t>(idx - 1) < st.sysDevices.size())
                                               ? st.sysDevices[static_cast<size_t>(idx - 1)].id : L"";
            SaveAppSettings(st.settings);
            RequestRepaint(st);
        };
    } else if (id == HitId::MicDevDrop) {
        if (!st.settings.enableMic) return;
        anchor = st.layout.micDevDropRc;
        items.push_back(L"Default Microphone");
        for (const auto& d : st.micDevices) items.push_back(d.name);
        sel = SelectedAudioDeviceIndex(st.micDevices, st.settings.micAudioDeviceId);
        onSel = [&st](int idx) {
            st.settings.micAudioDeviceId = (idx > 0 && static_cast<size_t>(idx - 1) < st.micDevices.size())
                                               ? st.micDevices[static_cast<size_t>(idx - 1)].id : L"";
            SaveAppSettings(st.settings);
            RequestRepaint(st);
        };
    } else if (id == HitId::AutoStopDrop) {
        anchor = st.layout.autoStopDropRc;
        for (int i = 0; i < 10; ++i) items.push_back(AutoStopLabel(i));
        sel = st.settings.autoStopMode;
        onSel = [&st](int idx) {
            st.settings.autoStopMode = idx;
            SaveAppSettings(st.settings);
            RequestRepaint(st);
        };
    } else {
        return;
    }

    if (items.empty()) return;
    st.openDropdownId = id;
    RequestRepaint(st);
    const RECT screenAnchor = DipRectToScreenRect(st.hwnd, anchor, st.dpi);
    const bool opened = st.dropdown.Open(
        st.hwnd, st.renderer.Factory(), st.renderer.DWrite(), st.dpi,
        screenAnchor, std::move(items), sel, std::move(onSel),
        [&st, id]() {
            st.lastClosedDropdownId = id;
            st.lastClosedDropdownTick = GetTickCount64();
            st.openDropdownId = HitId::None;
            if (!st.shuttingDown.load(std::memory_order_acquire)) {
                RequestRepaint(st);
            }
        });
    if (!opened) {
        st.openDropdownId = HitId::None;
        RequestRepaint(st);
    }
}

void HandleClick(UiState& st, HitId id, int clipRow, int clipAct) {
    const bool rec = st.engine.IsRecording();

    // Clip library row actions
    if (st.activeTab == 1 && clipRow >= 0 && static_cast<size_t>(clipRow) < st.clips.size()) {
        const std::wstring clipPath = st.clips[static_cast<size_t>(clipRow)].fullPath;
        if (clipAct == 1) {
            ShellExecuteW(nullptr, L"open", clipPath.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        } else if (clipAct == 2 && !rec) {
            st.lastSavedPath = clipPath;
            ShowQuickTrimWindow(st, false);
        } else if (clipAct == 3 && !rec) {
            if (DeleteFileW(clipPath.c_str())) {
                if (st.lastSavedPath == clipPath) st.lastSavedPath.clear();
                RefreshClipsList(st);
                UpdateStorageFreeText(st);
                SetUiStatus(st, L"Clip deleted.");
            } else {
                SetUiStatus(st, L"Could not delete clip (file may be open).");
            }
        }
        return;
    }

    switch (id) {
        case HitId::Logo:
        case HitId::SetAboutBtn:
            ShowAboutWindow(st);
            return;
        case HitId::VerBadge:
        case HitId::SetWhatsNewBtn:
            ShowWhatsNewWindow(st);
            return;
        case HitId::GpuPill:
            if (rec) return;
            if (st.gpus.size() > 1) {
                st.selectedGpuListIdx = (st.selectedGpuListIdx + 1) % st.gpus.size();
                const auto& sel = st.gpus[st.selectedGpuListIdx];
                st.settings.preferredGpuIndex = static_cast<int>(sel.adapterIndex);
                UpdateGpuPillText(st);
                SaveAppSettings(st.settings);
                SetUiStatus(st, L"Encoder GPU switched to " + sel.name + L" (" + VendorEncoderTag(sel.vendor) + L").");
            } else if (st.gpus.size() == 1) {
                SetUiStatus(st, L"Single GPU detected: " + st.gpus[0].name + L".");
            }
            return;
        case HitId::UpdateBtn:
        case HitId::SetCheckUpdateBtn:
            if (!rec) StartUpdateCheck(st, true);
            return;
        case HitId::MinBtn:
            st.wasMinimized = true;
            StopLivePreview(st);
            ShowWindow(st.hwnd, SW_HIDE);
            return;
        case HitId::CloseBtn:
            PostMessageW(st.hwnd, WM_CLOSE, 0, 0);
            return;
        case HitId::NavRecord:
            if (st.activeTab != 0) {
                st.activeTab = 0;
                st.clips.clear();  // Release clip list memory when leaving Clips tab
                RestartLivePreviewIfEnabled(st);
                RequestRepaint(st);
            }
            return;
        case HitId::NavClips:
            if (st.activeTab != 1) {
                st.activeTab = 1;
                StopLivePreview(st);
                RefreshClipsList(st);
                RequestRepaint(st);
            }
            return;
        case HitId::NavSettings:
            if (st.activeTab != 2) {
                st.activeTab = 2;
                StopLivePreview(st);
                st.clips.clear();
                RequestRepaint(st);
            }
            return;
        case HitId::ModeScreen:
        case HitId::ModeGame:
        case HitId::ModeWindow: {
            if (rec) return;
            const int m = (id == HitId::ModeScreen) ? 0 : (id == HitId::ModeGame ? 1 : 2);
            if (st.settings.captureMode != m) {
                st.settings.captureMode = m;
                PopulateSourcesAndDevices(st, false);
                SaveAppSettings(st.settings);
                RestartLivePreviewIfEnabled(st);
            }
            return;
        }
        case HitId::RefreshTargetBtn:
            if (!rec && (st.settings.captureMode == 0 || st.settings.captureMode == 2)) {
                PopulateSourcesAndDevices(st, true);
                RestartLivePreviewIfEnabled(st);
                SetUiStatus(st, L"Refreshed sources and audio devices.");
            }
            return;
        case HitId::TargetDrop:
        case HitId::SizeDrop:
        case HitId::QualPresetDrop:
        case HitId::AudioQualDrop:
        case HitId::SysDevDrop:
        case HitId::MicDevDrop:
        case HitId::AutoStopDrop:
            OpenControlDropdown(st, id);
            return;
        case HitId::PreviewToggle:
        case HitId::EnablePreviewBtn:
        case HitId::SetPreviewToggle:
            if (rec) return;
            st.settings.livePreview = !st.settings.livePreview;
            SaveAppSettings(st.settings);
            RestartLivePreviewIfEnabled(st);
            return;
        case HitId::RecordBtn:
            ToggleRecording(st);
            return;
        case HitId::PauseBtn:
            HandlePauseToggle(st);
            return;
        case HitId::TrimBtn:
            if (!rec) ShowQuickTrimWindow(st, false);
            return;
        case HitId::OpenDirBtn:
        case HitId::SetOpenDirBtn:
        case HitId::ClipsOpenDirBtn:
            OpenVideosFolder(st);
            return;
        case HitId::SavePathPill:
        case HitId::SetBrowseBtn:
            if (!rec) BrowseOutputFile(st);
            return;
        case HitId::CodecHevc:
        case HitId::CodecH264:
        case HitId::CodecAv1:
            if (rec) return;
            st.settings.codec = (id == HitId::CodecHevc) ? 0 : (id == HitId::CodecH264 ? 1 : 2);
            st.outputPathText = MakeTimestampedPath(st.settings.outputDir, L"RecBai", st.settings.outputFormat, CodecIndexToEnum(st.settings.codec));
            SaveAppSettings(st.settings);
            RequestRepaint(st);
            return;
        case HitId::FormatMp4:
        case HitId::FormatMkv:
            if (rec) return;
            st.settings.outputFormat = (id == HitId::FormatMp4) ? 0 : 1;
            st.outputPathText = MakeTimestampedPath(st.settings.outputDir, L"RecBai", st.settings.outputFormat, CodecIndexToEnum(st.settings.codec));
            SaveAppSettings(st.settings);
            RequestRepaint(st);
            return;
        case HitId::Fps0: case HitId::Fps1: case HitId::Fps2: case HitId::Fps3:
        case HitId::Fps4: case HitId::Fps5: case HitId::Fps6: case HitId::Fps7:
            if (rec) return;
            st.settings.fpsIndex = static_cast<int>(id) - static_cast<int>(HitId::Fps0);
            SaveAppSettings(st.settings);
            RequestRepaint(st);
            return;
        case HitId::MicToggle:
            if (rec) return;
            st.settings.enableMic = !st.settings.enableMic;
            SaveAppSettings(st.settings);
            RequestRepaint(st);
            return;
        case HitId::CleanMicToggle:
            if (rec || !st.settings.enableMic) return;
            st.settings.cleanMic = !st.settings.cleanMic;
            SaveAppSettings(st.settings);
            RequestRepaint(st);
            return;
        case HitId::CursorToggle:
        case HitId::SetCursorToggle:
            if (rec) return;
            st.settings.captureCursor = !st.settings.captureCursor;
            SaveAppSettings(st.settings);
            RestartLivePreviewIfEnabled(st);
            return;
        case HitId::SetBeepToggle:
            if (rec) return;
            st.settings.audioCue = !st.settings.audioCue;
            SaveAppSettings(st.settings);
            RequestRepaint(st);
            return;
        case HitId::SetHideToggle:
            if (rec) return;
            st.settings.minimizeOnRecord = !st.settings.minimizeOnRecord;
            SaveAppSettings(st.settings);
            RequestRepaint(st);
            return;
        case HitId::OverlayToggle:
        case HitId::SetOverlayToggle:
            if (rec) return;
            st.settings.showOverlay = !st.settings.showOverlay;
            SaveAppSettings(st.settings);
            RequestRepaint(st);
            return;
        case HitId::PostPopupToggle:
        case HitId::SetPostPopupToggle:
            if (rec) return;
            st.settings.postRecordPopup = !st.settings.postRecordPopup;
            SaveAppSettings(st.settings);
            RequestRepaint(st);
            return;
        case HitId::SetHkRecBtn:
        case HitId::SetHkPauseBtn: {
            if (rec) return;
            const int target = (id == HitId::SetHkRecBtn) ? 1 : 2;
            st.listeningHotkey = (st.listeningHotkey == target) ? 0 : target;
            RegisterConfiguredHotkeys(st);
            SetUiStatus(st, st.listeningHotkey != 0
                                ? L"Press any key (or Ctrl/Alt/Shift + key)... Esc to cancel."
                                : L"Hotkey unchanged.");
            return;
        }
        case HitId::ClipsRefreshBtn:
            RefreshClipsList(st);
            UpdateStorageFreeText(st);
            RequestRepaint(st);
            return;
        default:
            break;
    }
}

void InitializeUiState(UiState& st) {
    st.settings = LoadAppSettings();
    st.dpi = GetDpiForWindow(st.hwnd);
    if (st.dpi == 0) st.dpi = 96u;
    st.logicalW = std::clamp(st.settings.windowWidth, static_cast<int>(kMinDipWidth), 1440);
    st.logicalH = std::clamp(st.settings.windowHeight, static_cast<int>(kMinDipHeight), 960);

    st.bgBrush = CreateSolidBrush(kColBg);
    st.cardBrush = CreateSolidBrush(kColCard);
    st.surfaceBrush = CreateSolidBrush(kColSurface);
    RecreateDialogGdiResources(st, st.dpi);

    const int physW = DipToPx(static_cast<float>(st.logicalW), st.dpi);
    const int physH = DipToPx(static_cast<float>(st.logicalH), st.dpi);
    int initX = (GetSystemMetrics(SM_CXSCREEN) - physW) / 2;
    int initY = (GetSystemMetrics(SM_CYSCREEN) - physH) / 2;
    ClampPopupToWorkArea(initX, initY, physW, physH, nullptr);
    SetWindowPos(st.hwnd, nullptr, initX, initY, physW, physH, SWP_NOZORDER | SWP_NOACTIVATE);
    st.usesDwmCorners = ApplyWindowRounding(st.hwnd, physW, physH, st.dpi);

    st.renderer.Initialize(st.hwnd, static_cast<uint32_t>(physW), static_cast<uint32_t>(physH), st.dpi);
    if (st.logoIconLarge) st.renderer.LoadAppLogoIcon(st.logoIconLarge);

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
            for (size_t i = 0; i < st.gpus.size(); ++i) {
                if (st.gpus[i].vendor == GpuVendor::Nvidia) { st.selectedGpuListIdx = i; break; }
            }
            if (st.gpus[st.selectedGpuListIdx].vendor != GpuVendor::Nvidia) {
                for (size_t i = 0; i < st.gpus.size(); ++i) {
                    if (st.gpus[i].vendor == GpuVendor::Amd) { st.selectedGpuListIdx = i; break; }
                }
            }
            st.settings.preferredGpuIndex = static_cast<int>(st.gpus[st.selectedGpuListIdx].adapterIndex);
        }
    }
    UpdateGpuPillText(st);

    if (st.settings.videoQualityPreset < 4) {
        ApplyVideoQualityPreset(st, st.settings.videoQualityPreset);
    }

    st.outputPathText = MakeTimestampedPath(
        st.settings.outputDir, L"RecBai", st.settings.outputFormat, CodecIndexToEnum(st.settings.codec));

    PopulateSourcesAndDevices(st, true);
    UpdateStorageFreeText(st);
    RefreshIdleTelemetry(st);
    RegisterConfiguredHotkeys(st);
    ComputeLayout(st);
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
            InitializeUiState(*st);
            AddTrayIcon(*st);
            StartUpdateCheck(*st, false);
            return 0;
        }
        case WM_NCCALCSIZE: {
            if (wParam == TRUE) return 0;
            break;
        }
        case WM_NCPAINT: {
            if (st && !st->usesDwmCorners) return 0;
            break;
        }
        case WM_NCACTIVATE: {
            if (st && !st->usesDwmCorners) return TRUE;
            break;
        }
        case WM_DPICHANGED: {
            if (st) {
                const UINT newDpi = HIWORD(wParam);
                const auto* suggested = reinterpret_cast<const RECT*>(lParam);
                if (newDpi > 0 && newDpi != st->dpi) {
                    st->dpi = newDpi;
                    RecreateDialogGdiResources(*st, newDpi);
                }
                const int targetW = DipToPx(static_cast<float>(st->logicalW), st->dpi);
                const int targetH = DipToPx(static_cast<float>(st->logicalH), st->dpi);
                const int x = suggested ? suggested->left : 0;
                const int y = suggested ? suggested->top : 0;
                const UINT flags = (suggested ? 0u : SWP_NOMOVE) | SWP_NOZORDER | SWP_NOACTIVATE;
                st->handlingDpiChange = true;
                SetWindowPos(hwnd, nullptr, x, y, targetW, targetH, flags);
                st->handlingDpiChange = false;
                st->usesDwmCorners = ApplyWindowRounding(hwnd, targetW, targetH, st->dpi);
                st->dropdown.Close();
                st->renderer.Resize(static_cast<uint32_t>(targetW), static_cast<uint32_t>(targetH), st->dpi);
                if (st->logoIconLarge) st->renderer.LoadAppLogoIcon(st->logoIconLarge);
                ComputeLayout(*st);
                RequestRepaint(*st);
            }
            return 0;
        }
        case WM_GETMINMAXINFO: {
            auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
            if (mmi) {
                const UINT dpi = st ? st->dpi : 96u;
                mmi->ptMinTrackSize.x = DipToPx(kMinDipWidth, dpi);
                mmi->ptMinTrackSize.y = DipToPx(kMinDipHeight, dpi);
                mmi->ptMaxTrackSize.x = DipToPx(1440.0f, dpi);
                mmi->ptMaxTrackSize.y = DipToPx(960.0f, dpi);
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
            const int b = S(kResizeBorderDip, dpi);

            const bool onL = pt.x < b;
            const bool onR = pt.x >= cw - b;
            const bool onT = pt.y < b;
            const bool onB = pt.y >= ch - b;
            if (onT && onL) return HTTOPLEFT;
            if (onT && onR) return HTTOPRIGHT;
            if (onB && onL) return HTBOTTOMLEFT;
            if (onB && onR) return HTBOTTOMRIGHT;
            if (onL) return HTLEFT;
            if (onR) return HTRIGHT;
            if (onT) return HTTOP;
            if (onB) return HTBOTTOM;

            if (st) {
                const float dx = PxToDip(pt.x, dpi);
                const float dy = PxToDip(pt.y, dpi);
                if (dy >= 0.0f && dy < 48.0f) {
                    int dummyRow = -1, dummyAct = 0;
                    if (HitTest(*st, dx, dy, dummyRow, dummyAct) == HitId::None) {
                        return HTCAPTION;
                    }
                }
            }
            return HTCLIENT;
        }
        case WM_ENTERSIZEMOVE: {
            if (st) st->dropdown.Close();
            return 0;
        }
        case WM_EXITSIZEMOVE: {
            if (st) {
                RECT cr{};
                GetClientRect(hwnd, &cr);
                st->logicalW = std::clamp(static_cast<int>(std::lround(PxToDip(cr.right - cr.left, st->dpi))),
                                          static_cast<int>(kMinDipWidth), 1440);
                st->logicalH = std::clamp(static_cast<int>(std::lround(PxToDip(cr.bottom - cr.top, st->dpi))),
                                          static_cast<int>(kMinDipHeight), 960);
                st->settings.windowWidth = st->logicalW;
                st->settings.windowHeight = st->logicalH;
                SaveAppSettings(st->settings);
            }
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            BeginPaint(hwnd, &ps);
            if (st) PaintMainWindowD2d(*st);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_SETCURSOR: {
            if (st && LOWORD(lParam) == HTCLIENT) {
                const bool clipInteractive = (st->hoveredClipAction == 1) ||
                                             ((st->hoveredClipAction == 2 || st->hoveredClipAction == 3) && !st->engine.IsRecording());
                const bool interactive = IsHitInteractive(*st, st->hoveredHit) || clipInteractive || (st->draggingSlider != HitId::None);
                SetCursor(LoadCursorW(nullptr, interactive ? IDC_HAND : IDC_ARROW));
                return TRUE;
            }
            break;
        }
        case WM_MOUSEMOVE: {
            if (st) {
                if (!st->trackingMouseLeave) {
                    TRACKMOUSEEVENT tme{};
                    tme.cbSize = sizeof(tme);
                    tme.dwFlags = TME_LEAVE;
                    tme.hwndTrack = hwnd;
                    if (TrackMouseEvent(&tme)) st->trackingMouseLeave = true;
                }
                const float dx = PxToDip(static_cast<short>(LOWORD(lParam)), st->dpi);
                const float dy = PxToDip(static_cast<short>(HIWORD(lParam)), st->dpi);
                if (st->draggingSlider != HitId::None) {
                    UpdateSliderFromDipX(*st, st->draggingSlider, dx);
                    return 0;
                }
                int cRow = -1, cAct = 0;
                const HitId h = HitTest(*st, dx, dy, cRow, cAct);
                if (h != st->hoveredHit || cRow != st->hoveredClipRow || cAct != st->hoveredClipAction) {
                    st->hoveredHit = h;
                    st->hoveredClipRow = cRow;
                    st->hoveredClipAction = cAct;
                    RequestRepaint(*st);
                }
            }
            return 0;
        }
        case WM_MOUSELEAVE: {
            if (st) {
                st->trackingMouseLeave = false;
                if (st->hoveredHit != HitId::None || st->hoveredClipRow != -1) {
                    st->hoveredHit = HitId::None;
                    st->hoveredClipRow = -1;
                    st->hoveredClipAction = 0;
                    RequestRepaint(*st);
                }
            }
            return 0;
        }
        case WM_MOUSEWHEEL: {
            if (st && st->activeTab == 1 && !st->clips.empty()) {
                const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
                st->clipsScrollOffset += (delta > 0) ? -2 : 2;
                RequestRepaint(*st);
            }
            return 0;
        }
        case WM_LBUTTONDOWN: {
            if (st) {
                const float dx = PxToDip(static_cast<short>(LOWORD(lParam)), st->dpi);
                const float dy = PxToDip(static_cast<short>(HIWORD(lParam)), st->dpi);
                int cRow = -1, cAct = 0;
                const HitId h = HitTest(*st, dx, dy, cRow, cAct);
                st->pressedHit = h;
                st->pressedClipRow = cRow;
                st->pressedClipAction = cAct;
                if ((h == HitId::QualSlider || h == HitId::SysVolSlider || h == HitId::MicVolSlider) &&
                    IsHitInteractive(*st, h)) {
                    st->draggingSlider = h;
                    SetCapture(hwnd);
                    UpdateSliderFromDipX(*st, h, dx);
                }
                RequestRepaint(*st);
            }
            return 0;
        }
        case WM_LBUTTONUP: {
            if (st) {
                const float dx = PxToDip(static_cast<short>(LOWORD(lParam)), st->dpi);
                const float dy = PxToDip(static_cast<short>(HIWORD(lParam)), st->dpi);
                if (st->draggingSlider != HitId::None) {
                    UpdateSliderFromDipX(*st, st->draggingSlider, dx);
                    st->draggingSlider = HitId::None;
                    st->pressedHit = HitId::None;
                    ReleaseCapture();
                    SaveAppSettings(st->settings);
                    RequestRepaint(*st);
                    return 0;
                }
                int cRow = -1, cAct = 0;
                const HitId h = HitTest(*st, dx, dy, cRow, cAct);
                const HitId prevPressed = st->pressedHit;
                const int prevClipRow = st->pressedClipRow;
                const int prevClipAct = st->pressedClipAction;
                st->pressedHit = HitId::None;
                st->pressedClipRow = -1;
                st->pressedClipAction = 0;
                if (h != HitId::None && h == prevPressed) {
                    HandleClick(*st, h, -1, 0);
                } else if (st->activeTab == 1 && cRow >= 0 && cAct != 0 &&
                           cRow == prevClipRow && cAct == prevClipAct) {
                    HandleClick(*st, HitId::None, cRow, cAct);
                } else {
                    RequestRepaint(*st);
                }
            }
            return 0;
        }
        case WM_CAPTURECHANGED: {
            if (st && st->draggingSlider != HitId::None) {
                st->draggingSlider = HitId::None;
                st->pressedHit = HitId::None;
                SaveAppSettings(st->settings);
                RequestRepaint(*st);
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
                if (wParam == 0 && !st->engine.IsRecording()) {
                    std::wstring text;
                    {
                        std::lock_guard<std::mutex> lock(st->updateMutex);
                        text = st->updateBanner;
                    }
                    st->statusText = text;
                }
                RequestRepaint(*st);
            }
            return 0;
        }
        case kWmUpdateProgress: {
            if (st) {
                const int rawPct = static_cast<int>(static_cast<intptr_t>(wParam));
                st->updateProgress = (rawPct < 0) ? -1 : std::clamp(rawPct, 0, 100);
                RequestRepaint(*st);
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
                if (st->activeTab == 1) RefreshClipsList(*st);
                UpdateStorageFreeText(*st);
                SetUiStatus(*st, banner);
            }
            return 0;
        }
        case kWmApplyUpdateExit: {
            if (st && !st->engine.IsRecording()) PostMessageW(hwnd, WM_CLOSE, 0, 0);
            return 0;
        }
        case WM_TIMER: {
            if (!st) break;
            if (wParam == kPreviewTimerId) {
                TickLivePreview(*st);
                return 0;
            }
            if (wParam == kStatsTimerId) {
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
                    RequestRepaint(*st);
                } else if (st->wasRecording) {
                    KillTimer(hwnd, kStatsTimerId);
                    HideStatusOverlay(*st);
                    st->wasRecording = false;
                    if (!st->activeRecordingPath.empty()) {
                        if (stats.bytesWritten > 0) st->lastSavedPath = st->activeRecordingPath;
                        st->activeRecordingPath.clear();
                    }
                    UpdateTrayIconState(*st, false, false);
                    if (stats.bytesWritten > 0) PlayCueBeepAsync(st->settings.audioCue, 520, 90);
                    st->sysPeak = 0.0f;
                    st->micPeak = 0.0f;
                    st->timerText = L"IDLE  00:00:00";
                    wchar_t stopMsg[256]{};
                    std::swprintf(stopMsg, 256, L"%ls  \u2022  %.2f MB  \u2022  Drops: %llu",
                                  stats.statusText.c_str(),
                                  static_cast<double>(stats.bytesWritten) / (1024.0 * 1024.0),
                                  static_cast<unsigned long long>(stats.videoDrops));
                    st->telemetryText = stopMsg;
                    st->statusText = stopMsg;
                    st->outputPathText = MakeTimestampedPath(
                        st->settings.outputDir, L"RecBai", st->settings.outputFormat, CodecIndexToEnum(st->settings.codec));
                    UpdateStorageFreeText(*st);
                    if (st->activeTab == 1) RefreshClipsList(*st);
                    if (st->autoMinimizedForRec) {
                        st->autoMinimizedForRec = false;
                        ShowWindow(hwnd, SW_RESTORE);
                    }
                    RestartLivePreviewIfEnabled(*st);
                    if (stats.bytesWritten > 0) QueueOrShowPostRecordReview(*st);
                    ApplyPendingUpdateIfAny(*st);
                    RequestRepaint(*st);
                }
            }
            return 0;
        }
        case WM_SIZE: {
            if (st) {
                st->dropdown.Close();
                if (wParam == SIZE_MINIMIZED) {
                    st->wasMinimized = true;
                    StopLivePreview(*st);
                    ShowWindow(hwnd, SW_HIDE);
                    return 0;
                }
                const int cw = LOWORD(lParam);
                const int ch = HIWORD(lParam);
                if (cw > 0 && ch > 0) {
                    if (!st->handlingDpiChange) {
                        st->logicalW = std::clamp(static_cast<int>(std::lround(PxToDip(cw, st->dpi))),
                                                  static_cast<int>(kMinDipWidth), 1440);
                        st->logicalH = std::clamp(static_cast<int>(std::lround(PxToDip(ch, st->dpi))),
                                                  static_cast<int>(kMinDipHeight), 960);
                    }
                    st->usesDwmCorners = ApplyWindowRounding(hwnd, cw, ch, st->dpi);
                    if (st->renderer.IsReady()) {
                        st->renderer.Resize(static_cast<uint32_t>(cw), static_cast<uint32_t>(ch), st->dpi);
                        ComputeLayout(*st);
                        if (st->wasMinimized && wParam == SIZE_RESTORED) {
                            st->wasMinimized = false;
                            RestartLivePreviewIfEnabled(*st);
                        }
                        RequestRepaint(*st);
                    }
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
                if (st) st->wasMinimized = false;
                ShowWindow(hwnd, SW_RESTORE);
                SetForegroundWindow(hwnd);
                if (st) RestartLivePreviewIfEnabled(*st);
            }
            return 0;
        }
        case WM_CLOSE: {
            if (st) {
                st->shuttingDown.store(true, std::memory_order_release);
                StopLivePreview(*st);
                if (st->engine.IsRecording()) st->engine.Stop();
                SaveAppSettings(st->settings);
            }
            DestroyWindow(hwnd);
            return 0;
        }
        case WM_DESTROY: {
            if (st) {
                st->shuttingDown.store(true, std::memory_order_release);
                KillTimer(hwnd, kStatsTimerId);
                KillTimer(hwnd, kPreviewTimerId);
                StopLivePreview(*st);
                st->dropdown.Close();
                UnregisterHotKey(hwnd, kHotkeyIdRecord);
                UnregisterHotKey(hwnd, kHotkeyIdPause);
                UnhookFallbackHotkeys(*st);
                RemoveTrayIcon(*st);
                st->engine.Stop();
                if (st->aboutHwnd && IsWindow(st->aboutHwnd)) DestroyWindow(st->aboutHwnd);
                if (st->whatsNewHwnd && IsWindow(st->whatsNewHwnd)) DestroyWindow(st->whatsNewHwnd);
                if (st->overlayHwnd && IsWindow(st->overlayHwnd)) DestroyWindow(st->overlayHwnd);
                if (st->trimHwnd && IsWindow(st->trimHwnd)) DestroyWindow(st->trimHwnd);
                st->renderer.Shutdown();
                if (st->font) DeleteObject(st->font);
                if (st->boldFont) DeleteObject(st->boldFont);
                if (st->brandFont) DeleteObject(st->brandFont);
                if (st->smallFont) DeleteObject(st->smallFont);
                if (st->overlayFont) DeleteObject(st->overlayFont);
                if (st->logoIcon) DestroyIcon(st->logoIcon);
                if (st->logoIconLarge) DestroyIcon(st->logoIconLarge);
                if (st->trayIconRec) DestroyIcon(st->trayIconRec);
                if (st->trayIconPause) DestroyIcon(st->trayIconPause);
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

    if (!RegisterClassExW(&wc)) return 1;

    UiState state{};
    constexpr DWORD style = WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
    const std::wstring title = L"RecBai v" + Utf8ToWide(kAppVersion);
    HWND hwnd = CreateWindowExW(
        0, kClassName, title.c_str(),
        style, CW_USEDEFAULT, CW_USEDEFAULT,
        920, 612,
        nullptr, nullptr, hInstance, &state);
    if (!hwnd) return 1;

    if (startMinimized) {
        ShowWindow(hwnd, SW_HIDE);
    } else {
        ShowWindow(hwnd, nCmdShow);
        UpdateWindow(hwnd);
        RestartLivePreviewIfEnabled(state);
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
                SetUiStatus(state, L"Hotkey capture cancelled.");
                continue;
            }
            if (IsModifierVk(vk)) continue;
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
                RefreshIdleTelemetry(state);
                const std::wstring keyName = FormatHotkey(mod, vk);
                if (state.settings.hotkeyRecord == state.settings.hotkeyPause &&
                    state.settings.hotkeyRecordMod == state.settings.hotkeyPauseMod) {
                    SetUiStatus(state, L"Hotkey set to " + keyName + L" (matches other key \u2014 pick a unique key).");
                } else if (!hkOk) {
                    SetUiStatus(state, L"Hotkey " + keyName + L" may be in use by another app.");
                } else {
                    SetUiStatus(state, L"Hotkey set to " + keyName + L".");
                }
                continue;
            }
        }
        HWND dialogTarget = hwnd;
        HWND popups[] = {state.trimHwnd, state.whatsNewHwnd, state.aboutHwnd};
        for (HWND pop : popups) {
            if (pop && IsWindow(pop) && (msg.hwnd == pop || IsChild(pop, msg.hwnd))) {
                dialogTarget = pop;
                break;
            }
        }
        if (dialogTarget != hwnd && IsDialogMessageW(dialogTarget, &msg)) {
            continue;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    state.shuttingDown.store(true, std::memory_order_release);
    StopTrimPreviewWorker(state);
    JoinTrimThread(state);
    JoinUpdateThread(state);
    return static_cast<int>(msg.wParam);
}

}  // namespace fr
