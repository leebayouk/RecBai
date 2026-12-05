#include "app/win32_ui.h"
#include "app/recorder_engine.h"
#include "app/settings.h"
#include "app/updater.h"
#include "app/version.h"
#include "util/window_finder.h"

#include <commctrl.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <uxtheme.h>

#include <algorithm>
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

constexpr int kClientWidth = 478;
constexpr int kSimpleHeight = 296;
constexpr int kAdvancedHeight = 476;

constexpr COLORREF kColBg = RGB(24, 27, 34);
constexpr COLORREF kColSurface = RGB(36, 41, 51);
constexpr COLORREF kColText = RGB(241, 245, 249);
constexpr COLORREF kColMuted = RGB(148, 163, 184);
constexpr COLORREF kColRecRed = RGB(248, 113, 113);
constexpr COLORREF kColPausedAmber = RGB(251, 191, 36);

enum ControlId : int {
    kIdGpuLabel = 101,
    kIdUpdateBtn = 102,
    kIdTimerLabel = 103,
    kIdModeCombo = 104,
    kIdWindowCombo = 105,
    kIdRefreshBtn = 106,
    kIdVideoQualCombo = 107,
    kIdAudioQualCombo = 108,
    kIdToggleAdvBtn = 109,
    kIdRecordBtn = 110,
    kIdPauseBtn = 111,
    kIdOpenDirBtn = 112,
    kIdStatusLabel = 113,
    // Advanced panel controls
    kIdCodecCombo = 120,
    kIdResCombo = 121,
    kIdFpsCombo = 122,
    kIdRateCtrlCombo = 123,
    kIdRateValEdit = 124,
    kIdRateValLabel = 125,
    kIdCursorCheck = 126,
    kIdCueCheck = 127,
    kIdReplayCheck = 128,
    kIdReplayOnlyCheck = 129,
    kIdReplaySecCombo = 130,
    kIdSaveReplayBtn = 131,
    kIdHkRecCombo = 132,
    kIdHkPauseCombo = 133,
    kIdHkReplayCombo = 134,
    kIdOutputEdit = 135,
    kIdBrowseBtn = 136,
};

struct UiState {
    HWND hwnd = nullptr;
    HFONT font = nullptr;
    HFONT boldFont = nullptr;
    HFONT timerFont = nullptr;
    HBRUSH bgBrush = nullptr;
    HBRUSH surfaceBrush = nullptr;

    // Beginner-friendly primary controls
    HWND gpuLabel = nullptr;
    HWND updateBtn = nullptr;
    HWND timerLabel = nullptr;
    HWND modeCombo = nullptr;
    HWND windowCombo = nullptr;
    HWND refreshBtn = nullptr;
    HWND videoQualCombo = nullptr;
    HWND audioQualCombo = nullptr;
    HWND toggleAdvBtn = nullptr;
    HWND recordBtn = nullptr;
    HWND pauseBtn = nullptr;
    HWND openDirBtn = nullptr;
    HWND statusLabel = nullptr;

    // Advanced panel controls
    std::vector<HWND> advControls;
    HWND codecCombo = nullptr;
    HWND resCombo = nullptr;
    HWND fpsCombo = nullptr;
    HWND rateCtrlCombo = nullptr;
    HWND rateValLabel = nullptr;
    HWND rateValEdit = nullptr;
    HWND cursorCheck = nullptr;
    HWND cueCheck = nullptr;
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
    constexpr DWORD kDwmwaCaptionColor = 35;
    const COLORREF captionCol = kColBg;
    DwmSetWindowAttribute(hwnd, kDwmwaCaptionColor, &captionCol, sizeof(captionCol));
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

void PlayCueBeepAsync(bool enabled, DWORD freqHz, DWORD durationMs, bool doubleBeep = false) {
    if (!enabled) return;
    std::thread([freqHz, durationMs, doubleBeep]() {
        Beep(freqHz, durationMs);
        if (doubleBeep) {
            Sleep(40);
            Beep(freqHz + 240, durationMs);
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
        case 1:  return 64;   // Low (Small file)
        case 2:  return 128;  // Medium (Standard)
        case 4:  return 256;  // Ultra (Studio)
        case 3:
        default: return 192;  // High (Crisp)
    }
}

std::wstring MakeTimestampedPath(const std::wstring& dir, const wchar_t* prefix, VideoCodec codec) {
    std::time_t now = std::time(nullptr);
    std::tm tmBuf{};
    localtime_s(&tmBuf, &now);

    wchar_t name[128]{};
#ifdef FR_ENABLE_FFMPEG
    (void)codec;
    std::swprintf(name, 128, L"%ls_%04d%02d%02d_%02d%02d%02d.mkv",
                  prefix,
                  tmBuf.tm_year + 1900, tmBuf.tm_mon + 1, tmBuf.tm_mday,
                  tmBuf.tm_hour, tmBuf.tm_min, tmBuf.tm_sec);
#else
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
    if (idx == 1) return VideoCodec::HEVC;
    if (idx == 2) return VideoCodec::AV1;
    return VideoCodec::H264;
}

// Applies a beginner Video Quality preset onto the underlying advanced fields.
void ApplyVideoQualityPresetToUi(UiState& st, int preset) {
    if (preset < 0 || preset > 3) return;  // 4 = Custom
    st.updatingControls = true;

    int resIdx = 1;       // 1080p
    int fpsIdx = 1;       // 60
    int rcIdx = 0;        // VBR
    uint32_t kbps = 15000;
    uint32_t qp = 22;

    if (preset == 0) {         // Low (Small file: 720p, 30 FPS, 3.5 Mbps)
        resIdx = 2; fpsIdx = 0; rcIdx = 0; kbps = 3500;
    } else if (preset == 1) {  // Medium (Balanced: 1080p, 60 FPS, 8 Mbps)
        resIdx = 1; fpsIdx = 1; rcIdx = 0; kbps = 8000;
    } else if (preset == 2) {  // High (Crisp: 1080p, 60 FPS, 15 Mbps)
        resIdx = 1; fpsIdx = 1; rcIdx = 0; kbps = 15000;
    } else if (preset == 3) {  // Ultra (Native, 60 FPS, CQP 18)
        resIdx = 0; fpsIdx = 1; rcIdx = 1; qp = 18;
    }

    SendMessageW(st.resCombo, CB_SETCURSEL, resIdx, 0);
    SendMessageW(st.fpsCombo, CB_SETCURSEL, fpsIdx, 0);
    SendMessageW(st.rateCtrlCombo, CB_SETCURSEL, rcIdx, 0);
    SetWindowTextW(st.rateValLabel, rcIdx == 1 ? L"QP:" : L"Kbps:");
    SetWindowTextW(st.rateValEdit, std::to_wstring(rcIdx == 1 ? qp : kbps).c_str());

    st.settings.videoQualityPreset = preset;
    st.settings.resolution = resIdx;
    st.settings.fpsIndex = fpsIdx;
    st.settings.rateControl = rcIdx;
    st.settings.bitrateKbps = kbps;
    st.settings.qp = qp;
    st.updatingControls = false;
}

void ApplyAdvancedPanelVisibility(UiState& st, bool show) {
    st.settings.showAdvanced = show;
    const int cmd = show ? SW_SHOW : SW_HIDE;
    for (HWND h : st.advControls) {
        ShowWindow(h, cmd);
    }
    SetWindowTextW(st.toggleAdvBtn, show ? L"Simple ▴" : L"Advanced ▾");

    constexpr DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT rc{0, 0, kClientWidth, show ? kAdvancedHeight : kSimpleHeight};
    AdjustWindowRect(&rc, style, FALSE);
    SetWindowPos(st.hwnd, nullptr, 0, 0, rc.right - rc.left, rc.bottom - rc.top,
                 SWP_NOMOVE | SWP_NOZORDER);
    InvalidateRect(st.hwnd, nullptr, TRUE);
}

AppSettings ReadSettingsFromUi(const UiState& st) {
    AppSettings s = st.settings;
    s.captureMode = static_cast<int>(SendMessageW(st.modeCombo, CB_GETCURSEL, 0, 0));
    s.videoQualityPreset = static_cast<int>(SendMessageW(st.videoQualCombo, CB_GETCURSEL, 0, 0));
    s.audioQualityPreset = static_cast<int>(SendMessageW(st.audioQualCombo, CB_GETCURSEL, 0, 0));
    s.codec = static_cast<int>(SendMessageW(st.codecCombo, CB_GETCURSEL, 0, 0));
    s.resolution = static_cast<int>(SendMessageW(st.resCombo, CB_GETCURSEL, 0, 0));
    s.fpsIndex = static_cast<int>(SendMessageW(st.fpsCombo, CB_GETCURSEL, 0, 0));
    s.rateControl = static_cast<int>(SendMessageW(st.rateCtrlCombo, CB_GETCURSEL, 0, 0));

    const std::wstring valStr = GetControlText(st.rateValEdit);
    try {
        const uint32_t v = static_cast<uint32_t>(std::stoul(valStr));
        if (s.rateControl == 1) {
            s.qp = std::clamp(v, 14u, 38u);
        } else {
            s.bitrateKbps = std::clamp(v, 500u, 200000u);
        }
    } catch (...) {}

    s.captureCursor = (SendMessageW(st.cursorCheck, BM_GETCHECK, 0, 0) == BST_CHECKED);
    s.audioCue = (SendMessageW(st.cueCheck, BM_GETCHECK, 0, 0) == BST_CHECKED);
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
                  recording ? L"Stop Recording" : L"Start Recording",
                  HotkeyName(st.settings.hotkeyRecord));
    SetWindowTextW(st.recordBtn, buf);

    std::swprintf(buf, 64, L"%ls (%ls)",
                  paused ? L"Resume" : L"Pause",
                  HotkeyName(st.settings.hotkeyPause));
    SetWindowTextW(st.pauseBtn, buf);

    std::swprintf(buf, 64, L"Save Replay (%ls)", HotkeyName(st.settings.hotkeyReplay));
    SetWindowTextW(st.saveReplayBtn, buf);
}

void UpdateControlEnabledState(UiState& st, bool recording) {
    const LRESULT modeIdx = SendMessageW(st.modeCombo, CB_GETCURSEL, 0, 0);
    const bool isWindowMode = (modeIdx == 2);
    const bool replayChecked = (SendMessageW(st.replayCheck, BM_GETCHECK, 0, 0) == BST_CHECKED);

    EnableWindow(st.modeCombo, !recording);
    EnableWindow(st.windowCombo, !recording && isWindowMode);
    EnableWindow(st.refreshBtn, !recording && isWindowMode);
    EnableWindow(st.videoQualCombo, !recording);
    EnableWindow(st.audioQualCombo, !recording);
    EnableWindow(st.codecCombo, !recording);
    EnableWindow(st.resCombo, !recording);
    EnableWindow(st.fpsCombo, !recording);
    EnableWindow(st.rateCtrlCombo, !recording);
    EnableWindow(st.rateValEdit, !recording);
    EnableWindow(st.cursorCheck, !recording);
    EnableWindow(st.cueCheck, !recording);
    EnableWindow(st.replayCheck, !recording);
    EnableWindow(st.replaySecCombo, !recording && replayChecked);
    EnableWindow(st.replayOnlyCheck, !recording && replayChecked);
    EnableWindow(st.hkRecCombo, !recording);
    EnableWindow(st.hkPauseCombo, !recording);
    EnableWindow(st.hkReplayCombo, !recording);
    EnableWindow(st.outputEdit, !recording);
    EnableWindow(st.browseBtn, !recording);
    EnableWindow(st.updateBtn, !recording);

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

void StartAutoUpdateCheck(UiState& st, bool manualTrigger) {
    if (st.updateBusy.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    JoinUpdateThread(st);

    st.updateThread = std::thread([&st, manualTrigger]() {
        if (manualTrigger) {
            PostUpdateStatus(st, L"Checking GitHub for RecBai updates...");
        }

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
            } else {
                PostUpdateStatus(st, L"Update failed: " + Utf8ToWide(err));
            }
        } else if (manualTrigger) {
            if (!info.error.empty()) {
                PostUpdateStatus(st, L"Update check: " + Utf8ToWide(info.error));
            } else {
                PostUpdateStatus(st, L"RecBai v" + Utf8ToWide(kAppVersion) + L" is up to date.");
            }
        }
        st.updateBusy.store(false, std::memory_order_release);
    });
}

void ApplyPendingUpdateIfAny(UiState& st) {
    std::string url;
    std::string ver;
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
        } else {
            PostUpdateStatus(st, L"Update failed: " + Utf8ToWide(err));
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
        st.engine.Stop();
        PlayCueBeepAsync(st.settings.audioCue, 520, 90);
        UpdateControlEnabledState(st, false);
        const auto stats = st.engine.GetStats();
        SetWindowTextW(st.timerLabel, L"IDLE  00:00:00");
        InvalidateRect(st.timerLabel, nullptr, TRUE);

        wchar_t msg[256]{};
        std::swprintf(msg, 256, L"%ls | %.2f MB | Drops: %llu",
                      stats.statusText.c_str(),
                      static_cast<double>(stats.bytesWritten) / (1024.0 * 1024.0),
                      static_cast<unsigned long long>(stats.videoDrops));
        SetWindowTextW(st.statusLabel, msg);
        st.wasRecording = false;
        const std::wstring nextFile = MakeTimestampedPath(st.settings.outputDir, L"RecBai", SelectedCodec(st));
        SetWindowTextW(st.outputEdit, nextFile.c_str());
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
            SetWindowTextW(st.statusLabel, L"Select a valid window first (click Refresh).");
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
    cfg.rateControl = (st.settings.rateControl == 1) ? RateControlMode::CQP : RateControlMode::VBR;
    cfg.bitrateKbps = st.settings.bitrateKbps;
    cfg.qp = st.settings.qp;
    cfg.enableAudio = (st.settings.audioQualityPreset > 0);
    cfg.audioBitrateKbps = AudioPresetToBitrate(st.settings.audioQualityPreset);
    cfg.captureCursor = st.settings.captureCursor;
    cfg.writeRecordingFile = !(st.settings.replayEnabled && st.settings.replayOnlyMode);
    cfg.enableReplayBuffer = st.settings.replayEnabled;
    cfg.replaySeconds = (st.settings.replaySecondsIndex == 0) ? 30u
                      : (st.settings.replaySecondsIndex == 2) ? 120u : 60u;

    std::wstring outW = GetControlText(st.outputEdit);
    if (outW.empty()) {
        outW = MakeTimestampedPath(st.settings.outputDir, L"RecBai", cfg.codec);
        SetWindowTextW(st.outputEdit, outW.c_str());
    }
    const std::wstring outDir = ExtractDirectory(outW);
    if (!outDir.empty()) CreateDirectoryW(outDir.c_str(), nullptr);
    cfg.outputPath = WideToUtf8(outW);

    if (st.engine.Start(cfg)) {
        st.wasRecording = true;
        PlayCueBeepAsync(st.settings.audioCue, 880, 75);
        UpdateControlEnabledState(st, true);
        SetWindowTextW(st.timerLabel, L"● REC  00:00:00");
        InvalidateRect(st.timerLabel, nullptr, TRUE);
        SetWindowTextW(st.statusLabel, L"Recording...");
    }
}

void HandlePauseToggle(UiState& st) {
    if (!st.engine.IsRecording()) return;
    const bool nowPaused = st.engine.TogglePause();
    PlayCueBeepAsync(st.settings.audioCue, nowPaused ? 620 : 780, 60);
    RefreshButtonLabels(st, true, nowPaused);
    InvalidateRect(st.timerLabel, nullptr, TRUE);
}

void HandleSaveReplay(UiState& st) {
    if (!st.engine.IsRecording() || !st.settings.replayEnabled) return;
    const std::wstring clipPath =
        MakeTimestampedPath(st.settings.outputDir, L"RecBai_Replay", SelectedCodec(st));
    if (st.engine.SaveReplay(WideToUtf8(clipPath))) {
        PlayCueBeepAsync(st.settings.audioCue, 980, 55, true);
        SetWindowTextW(st.statusLabel, (L"Saved Replay: " + clipPath).c_str());
    } else {
        SetWindowTextW(st.statusLabel, L"Replay buffer is empty (wait a moment).");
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
    ofn.lpstrFilter = L"Matroska Video (*.mkv)\0*.mkv\0Fragmented MP4 (*.mp4)\0*.mp4\0All Files (*.*)\0*.*\0";
    ofn.lpstrDefExt = L"mkv";
#else
    ofn.lpstrFilter = L"H.264 Bitstream (*.h264)\0*.h264\0HEVC Bitstream (*.hevc)\0*.hevc\0All Files (*.*)\0*.*\0";
    ofn.lpstrDefExt = L"h264";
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
    wcscpy_s(st.trayIcon.szTip, L"RecBai — Zero-Copy GPU Recorder");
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

void CreateChildControls(UiState& st, HINSTANCE hInst) {
    st.settings = LoadAppSettings();
    st.bgBrush = CreateSolidBrush(kColBg);
    st.surfaceBrush = CreateSolidBrush(kColSurface);

    NONCLIENTMETRICSW ncm{};
    ncm.cbSize = sizeof(ncm);
    if (SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0)) {
        st.font = CreateFontIndirectW(&ncm.lfMessageFont);
        ncm.lfMessageFont.lfWeight = FW_SEMIBOLD;
        st.boldFont = CreateFontIndirectW(&ncm.lfMessageFont);
    }
    st.timerFont = CreateFontW(-22, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                               DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                               CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");

    auto setFont = [&](HWND h, HFONT f) {
        if (f) SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(f), TRUE);
    };

    auto makeLabel = [&](const wchar_t* text, int x, int y, int w, int h, int id = 0, HFONT f = nullptr, bool adv = false) {
        HWND lbl = CreateWindowExW(0, L"STATIC", text, WS_CHILD | WS_VISIBLE | SS_LEFT | SS_CENTERIMAGE,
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

    auto makeButton = [&](const wchar_t* text, int x, int y, int w, int h, int id, bool primary = false, bool adv = false) {
        const DWORD style = WS_CHILD | WS_VISIBLE | WS_TABSTOP | (primary ? BS_DEFPUSHBUTTON : BS_PUSHBUTTON);
        HWND btn = CreateWindowExW(0, L"BUTTON", text, style,
                                   x, y, w, h, st.hwnd,
                                   reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), hInst, nullptr);
        setFont(btn, primary ? st.boldFont : st.font);
        SetWindowTheme(btn, L"DarkMode_Explorer", nullptr);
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

    // ===== BEGINNER-FRIENDLY SIMPLE SECTION (Always Visible) =====
    // Row 1: GPU + Check Update
    st.gpuLabel = makeLabel(L"GPU: Probing...", 16, 12, 344, 24, kIdGpuLabel, st.boldFont);
    st.updateBtn = makeButton(L"Check Update", 366, 12, 96, 24, kIdUpdateBtn);

    // Row 2: Live Recording Timer Banner
    st.timerLabel = CreateWindowExW(0, L"STATIC", L"IDLE  00:00:00",
                                    WS_CHILD | WS_VISIBLE | SS_CENTER | SS_CENTERIMAGE,
                                    16, 44, 446, 36, st.hwnd,
                                    reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdTimerLabel)), hInst, nullptr);
    setFont(st.timerLabel, st.timerFont);

    // Row 3: Capture Mode
    makeLabel(L"Capture:", 16, 90, 72, 24);
    st.modeCombo = makeCombo(92, 90, 370, 120, kIdModeCombo);
    SendMessageW(st.modeCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Fullscreen (Entire Monitor)"));
    SendMessageW(st.modeCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Game Capture (Auto Fullscreen / Borderless)"));
    SendMessageW(st.modeCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Specific Window"));
    SendMessageW(st.modeCombo, CB_SETCURSEL, st.settings.captureMode, 0);

    // Row 4: Target Window
    makeLabel(L"Window:", 16, 122, 72, 24);
    st.windowCombo = makeCombo(92, 122, 296, 180, kIdWindowCombo);
    st.refreshBtn = makeButton(L"Refresh", 394, 122, 68, 24, kIdRefreshBtn);

    // Row 5: Simple Video Quality & Audio Quality Presets
    makeLabel(L"Video:", 16, 156, 48, 24);
    st.videoQualCombo = makeCombo(66, 156, 178, 140, kIdVideoQualCombo);
    SendMessageW(st.videoQualCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Low (720p, Small File)"));
    SendMessageW(st.videoQualCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Medium (1080p, Balanced)"));
    SendMessageW(st.videoQualCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"High (1080p, Crisp)"));
    SendMessageW(st.videoQualCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Ultra (Native, Best)"));
    SendMessageW(st.videoQualCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Custom (Advanced)"));
    SendMessageW(st.videoQualCombo, CB_SETCURSEL, st.settings.videoQualityPreset, 0);

    makeLabel(L"Audio:", 254, 156, 44, 24);
    st.audioQualCombo = makeCombo(302, 156, 160, 140, kIdAudioQualCombo);
    SendMessageW(st.audioQualCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Off (No Audio)"));
    SendMessageW(st.audioQualCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Low (64 kbps)"));
    SendMessageW(st.audioQualCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Medium (128 kbps)"));
    SendMessageW(st.audioQualCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"High (192 kbps)"));
    SendMessageW(st.audioQualCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Ultra (256 kbps)"));
    SendMessageW(st.audioQualCombo, CB_SETCURSEL, st.settings.audioQualityPreset, 0);

    // Row 6: Primary One-Click Action Row
    st.recordBtn = makeButton(L"Start Recording (F9)", 16, 194, 176, 38, kIdRecordBtn, true);
    st.pauseBtn = makeButton(L"Pause (F10)", 198, 194, 96, 38, kIdPauseBtn);
    st.openDirBtn = makeButton(L"Folder", 300, 194, 68, 38, kIdOpenDirBtn);
    st.toggleAdvBtn = makeButton(L"Advanced ▾", 374, 194, 88, 38, kIdToggleAdvBtn);

    // Row 7: Live Status Line
    const std::wstring readyMsg = L"RecBai v" + Utf8ToWide(kAppVersion) + L" — Pick quality and click Start Recording.";
    st.statusLabel = makeLabel(readyMsg.c_str(), 16, 244, 446, 22, kIdStatusLabel);

    // ===== ADVANCED SECTION (Hidden in Simple Mode, Shown on "Advanced ▾") =====
    // Row A1: Codec | Resolution | FPS
    makeLabel(L"Codec:", 16, 282, 48, 24, 0, nullptr, true);
    st.codecCombo = makeCombo(66, 282, 82, 100, kIdCodecCombo, true);
    SendMessageW(st.codecCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"H.264"));
    SendMessageW(st.codecCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"HEVC"));
    SendMessageW(st.codecCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"AV1"));
    SendMessageW(st.codecCombo, CB_SETCURSEL, st.settings.codec, 0);

    makeLabel(L"Res:", 160, 282, 34, 24, 0, nullptr, true);
    st.resCombo = makeCombo(196, 282, 134, 120, kIdResCombo, true);
    SendMessageW(st.resCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Native"));
    SendMessageW(st.resCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"1920x1080 (1080p)"));
    SendMessageW(st.resCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"1280x720 (720p)"));
    SendMessageW(st.resCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"854x480 (480p)"));
    SendMessageW(st.resCombo, CB_SETCURSEL, st.settings.resolution, 0);

    makeLabel(L"FPS:", 342, 282, 32, 24, 0, nullptr, true);
    st.fpsCombo = makeCombo(378, 282, 84, 100, kIdFpsCombo, true);
    SendMessageW(st.fpsCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"30"));
    SendMessageW(st.fpsCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"60"));
    SendMessageW(st.fpsCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"120"));
    SendMessageW(st.fpsCombo, CB_SETCURSEL, st.settings.fpsIndex, 0);

    // Row A2: Rate Control | Value | Replay Buffer
    makeLabel(L"Mode:", 16, 316, 48, 24, 0, nullptr, true);
    st.rateCtrlCombo = makeCombo(66, 316, 108, 100, kIdRateCtrlCombo, true);
    SendMessageW(st.rateCtrlCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"VBR (Bitrate)"));
    SendMessageW(st.rateCtrlCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"CQP (Quality)"));
    SendMessageW(st.rateCtrlCombo, CB_SETCURSEL, st.settings.rateControl, 0);

    st.rateValLabel = makeLabel(st.settings.rateControl == 1 ? L"QP:" : L"Kbps:", 184, 316, 40, 24, kIdRateValLabel, nullptr, true);
    const std::wstring initVal = std::to_wstring(st.settings.rateControl == 1 ? st.settings.qp : st.settings.bitrateKbps);
    st.rateValEdit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", initVal.c_str(),
                                     WS_CHILD | WS_VISIBLE | ES_NUMBER | WS_TABSTOP,
                                     226, 316, 68, 24, st.hwnd,
                                     reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdRateValEdit)), hInst, nullptr);
    setFont(st.rateValEdit, st.font);
    st.advControls.push_back(st.rateValEdit);

    st.replayCheck = makeCheck(L"Replay:", 304, 317, 68, 22, kIdReplayCheck, st.settings.replayEnabled, true);
    st.replaySecCombo = makeCombo(378, 316, 84, 100, kIdReplaySecCombo, true);
    SendMessageW(st.replaySecCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"30 sec"));
    SendMessageW(st.replaySecCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"60 sec"));
    SendMessageW(st.replaySecCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"120 sec"));
    SendMessageW(st.replaySecCombo, CB_SETCURSEL, st.settings.replaySecondsIndex, 0);

    // Row A3: Toggles + Save Replay Button
    st.cursorCheck = makeCheck(L"Cursor", 16, 352, 72, 22, kIdCursorCheck, st.settings.captureCursor, true);
    st.cueCheck = makeCheck(L"Beep Cue", 94, 352, 86, 22, kIdCueCheck, st.settings.audioCue, true);
    st.replayOnlyCheck = makeCheck(L"Replay Only", 188, 352, 102, 22, kIdReplayOnlyCheck, st.settings.replayOnlyMode, true);
    st.saveReplayBtn = makeButton(L"Save Replay (F8)", 300, 349, 162, 28, kIdSaveReplayBtn, false, true);

    // Row A4: Custom Hotkeys
    makeLabel(L"Rec Key:", 16, 386, 62, 24, 0, nullptr, true);
    st.hkRecCombo = makeCombo(82, 386, 66, 140, kIdHkRecCombo, true);
    PopulateHotkeyCombo(st.hkRecCombo, st.settings.hotkeyRecord);

    makeLabel(L"Pause Key:", 162, 386, 68, 24, 0, nullptr, true);
    st.hkPauseCombo = makeCombo(234, 386, 66, 140, kIdHkPauseCombo, true);
    PopulateHotkeyCombo(st.hkPauseCombo, st.settings.hotkeyPause);

    makeLabel(L"Replay Key:", 314, 386, 74, 24, 0, nullptr, true);
    st.hkReplayCombo = makeCombo(392, 386, 70, 140, kIdHkReplayCombo, true);
    PopulateHotkeyCombo(st.hkReplayCombo, st.settings.hotkeyReplay);

    // Row A5: Output File + Browse
    makeLabel(L"Output:", 16, 422, 58, 24, 0, nullptr, true);
    const std::wstring defaultOut = MakeTimestampedPath(st.settings.outputDir, L"RecBai", SelectedCodec(st));
    st.outputEdit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", defaultOut.c_str(),
                                    WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | WS_TABSTOP,
                                    78, 422, 310, 24, st.hwnd,
                                    reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdOutputEdit)), hInst, nullptr);
    setFont(st.outputEdit, st.font);
    st.advControls.push_back(st.outputEdit);
    st.browseBtn = makeButton(L"Browse", 394, 422, 68, 24, kIdBrowseBtn, false, true);

    AdapterInfo gpuInfo{};
    if (RecorderEngine::ProbeGpu(0, gpuInfo)) {
        const wchar_t* tag = (gpuInfo.vendor == GpuVendor::Nvidia) ? L"NVIDIA NVENC"
                           : (gpuInfo.vendor == GpuVendor::Amd)    ? L"AMD AMF/VCN"
                                                                   : L"Hardware MFT";
        wchar_t gpuText[256]{};
        std::swprintf(gpuText, 256, L"GPU: %ls (%ls)", gpuInfo.name.c_str(), tag);
        SetWindowTextW(st.gpuLabel, gpuText);
    } else {
        SetWindowTextW(st.gpuLabel, L"GPU: Direct3D 11 probe failed");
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
            SetTimer(hwnd, kStatsTimerId, 250, nullptr);
            AddTrayIcon(*st);
            StartAutoUpdateCheck(*st, false);
            return 0;
        }
        case WM_ERASEBKGND: {
            if (st && st->bgBrush) {
                RECT rc{};
                GetClientRect(hwnd, &rc);
                FillRect(reinterpret_cast<HDC>(wParam), &rc, st->bgBrush);
                return 1;
            }
            break;
        }
        case WM_CTLCOLORSTATIC: {
            if (st && st->bgBrush) {
                HDC hdc = reinterpret_cast<HDC>(wParam);
                HWND ctrl = reinterpret_cast<HWND>(lParam);
                if (ctrl == st->timerLabel) {
                    const bool rec = st->engine.IsRecording();
                    const bool paused = st->engine.IsPaused();
                    SetTextColor(hdc, !rec ? kColMuted : (paused ? kColPausedAmber : kColRecRed));
                    SetBkColor(hdc, kColSurface);
                    return reinterpret_cast<LRESULT>(st->surfaceBrush);
                }
                SetTextColor(hdc, ctrl == st->statusLabel ? kColMuted : kColText);
                SetBkColor(hdc, kColBg);
                return reinterpret_cast<LRESULT>(st->bgBrush);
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
            if (st && st->bgBrush) {
                HDC hdc = reinterpret_cast<HDC>(wParam);
                SetTextColor(hdc, kColText);
                SetBkColor(hdc, kColBg);
                return reinterpret_cast<LRESULT>(st->bgBrush);
            }
            break;
        }
        case WM_COMMAND: {
            if (!st || st->updatingControls) break;
            const int id = LOWORD(wParam);
            const int code = HIWORD(wParam);
            if (id == kIdRecordBtn && code == BN_CLICKED) {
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
            } else if (id == kIdUpdateBtn && code == BN_CLICKED) {
                StartAutoUpdateCheck(*st, true);
            } else if (id == kIdVideoQualCombo && code == CBN_SELCHANGE) {
                const int preset = static_cast<int>(SendMessageW(st->videoQualCombo, CB_GETCURSEL, 0, 0));
                if (preset < 4) {
                    ApplyVideoQualityPresetToUi(*st, preset);
                } else {
                    st->settings.videoQualityPreset = 4;
                    if (!st->settings.showAdvanced) {
                        ApplyAdvancedPanelVisibility(*st, true);
                    }
                }
                SaveAppSettings(st->settings);
            } else if (id == kIdAudioQualCombo && code == CBN_SELCHANGE) {
                st->settings = ReadSettingsFromUi(*st);
                SaveAppSettings(st->settings);
            } else if ((id == kIdResCombo || id == kIdFpsCombo || id == kIdRateCtrlCombo) &&
                       code == CBN_SELCHANGE) {
                if (id == kIdRateCtrlCombo) {
                    const bool isCqp = (SendMessageW(st->rateCtrlCombo, CB_GETCURSEL, 0, 0) == 1);
                    SetWindowTextW(st->rateValLabel, isCqp ? L"QP:" : L"Kbps:");
                    st->updatingControls = true;
                    SetWindowTextW(st->rateValEdit, std::to_wstring(isCqp ? st->settings.qp : st->settings.bitrateKbps).c_str());
                    st->updatingControls = false;
                }
                // Switching any manual video field marks Video Quality as Custom.
                st->updatingControls = true;
                SendMessageW(st->videoQualCombo, CB_SETCURSEL, 4, 0);
                st->updatingControls = false;
                st->settings = ReadSettingsFromUi(*st);
                SaveAppSettings(st->settings);
            } else if (id == kIdRateValEdit && code == EN_CHANGE) {
                st->updatingControls = true;
                SendMessageW(st->videoQualCombo, CB_SETCURSEL, 4, 0);
                st->updatingControls = false;
            } else if ((id == kIdHkRecCombo || id == kIdHkPauseCombo || id == kIdHkReplayCombo) &&
                       code == CBN_SELCHANGE) {
                st->settings = ReadSettingsFromUi(*st);
                RegisterConfiguredHotkeys(*st);
                RefreshButtonLabels(*st, st->engine.IsRecording(), st->engine.IsPaused());
                SaveAppSettings(st->settings);
            } else if ((id == kIdModeCombo || id == kIdReplayCheck) &&
                       (code == CBN_SELCHANGE || code == BN_CLICKED)) {
                UpdateControlEnabledState(*st, st->engine.IsRecording());
            } else if (id == kIdCodecCombo && code == CBN_SELCHANGE && !st->engine.IsRecording()) {
                const std::wstring defName = MakeTimestampedPath(st->settings.outputDir, L"RecBai", SelectedCodec(*st));
                SetWindowTextW(st->outputEdit, defName.c_str());
            }
            return 0;
        }
        case WM_HOTKEY: {
            if (!st) break;
            const int hkId = static_cast<int>(wParam);
            if (hkId == kHotkeyIdRecord) {
                ToggleRecording(*st);
            } else if (hkId == kHotkeyIdPause) {
                HandlePauseToggle(*st);
            } else if (hkId == kHotkeyIdReplay) {
                HandleSaveReplay(*st);
            }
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
                    SetWindowTextW(st->timerLabel, timerBuf);

                    wchar_t line[256]{};
                    if (stats.replayActive) {
                        std::swprintf(line, 256, L"%.1f FPS | File: %.2f MB | Replay RAM: %.1f MB | Drops: %llu",
                                      stats.avgFps,
                                      static_cast<double>(stats.bytesWritten) / (1024.0 * 1024.0),
                                      static_cast<double>(stats.replayBytes) / (1024.0 * 1024.0),
                                      static_cast<unsigned long long>(stats.videoDrops));
                    } else {
                        std::swprintf(line, 256, L"%.1f FPS | Written: %.2f MB | Drops: %llu",
                                      stats.avgFps,
                                      static_cast<double>(stats.bytesWritten) / (1024.0 * 1024.0),
                                      static_cast<unsigned long long>(stats.videoDrops));
                    }
                    SetWindowTextW(st->statusLabel, line);
                } else if (st->wasRecording) {
                    st->wasRecording = false;
                    UpdateControlEnabledState(*st, false);
                    SetWindowTextW(st->timerLabel, L"IDLE  00:00:00");
                    InvalidateRect(st->timerLabel, nullptr, TRUE);
                    SetWindowTextW(st->statusLabel, stats.statusText.c_str());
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
                if (st->timerFont) DeleteObject(st->timerFont);
                if (st->bgBrush) DeleteObject(st->bgBrush);
                if (st->surfaceBrush) DeleteObject(st->surfaceBrush);
            }
            PostQuitMessage(0);
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

}  // namespace

int RunWin32Ui(HINSTANCE hInstance, int nCmdShow) {
    INITCOMMONCONTROLSEX icc{};
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_STANDARD_CLASSES;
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
    constexpr DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT rc{0, 0, kClientWidth, kSimpleHeight};
    AdjustWindowRect(&rc, style, FALSE);

    const std::wstring title = L"RecBai v" + Utf8ToWide(kAppVersion) + L" — Zero-Copy GPU Recorder";
    HWND hwnd = CreateWindowExW(
        0, kClassName, title.c_str(),
        style, CW_USEDEFAULT, CW_USEDEFAULT,
        rc.right - rc.left, rc.bottom - rc.top,
        nullptr, nullptr, hInstance, &state);
    if (!hwnd) {
        return 1;
    }

    ShowWindow(hwnd, nCmdShow);
    UpdateWindow(hwnd);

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
