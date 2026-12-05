#include "app/win32_ui.h"
#include "app/recorder_engine.h"
#include "app/settings.h"
#include "app/updater.h"
#include "app/version.h"
#include "util/window_finder.h"

#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>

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

enum ControlId : int {
    kIdGpuLabel = 101,
    kIdUpdateBtn = 102,
    kIdModeCombo = 103,
    kIdWindowCombo = 104,
    kIdRefreshBtn = 105,
    kIdCodecCombo = 106,
    kIdResCombo = 107,
    kIdFpsCombo = 108,
    kIdRateCtrlCombo = 109,
    kIdRateValEdit = 110,
    kIdRateValLabel = 111,
    kIdAudioCheck = 112,
    kIdCursorCheck = 113,
    kIdCueCheck = 114,
    kIdReplayCheck = 115,
    kIdReplaySecCombo = 116,
    kIdHkRecCombo = 117,
    kIdHkPauseCombo = 118,
    kIdHkReplayCombo = 119,
    kIdOutputEdit = 120,
    kIdBrowseBtn = 121,
    kIdRecordBtn = 122,
    kIdPauseBtn = 123,
    kIdSaveReplayBtn = 124,
    kIdStatusLabel = 125,
    kIdOpenDirBtn = 126,
    kIdReplayOnlyCheck = 127,
};

struct UiState {
    HWND hwnd = nullptr;
    HFONT font = nullptr;
    HFONT boldFont = nullptr;

    HWND gpuLabel = nullptr;
    HWND updateBtn = nullptr;
    HWND modeCombo = nullptr;
    HWND windowCombo = nullptr;
    HWND refreshBtn = nullptr;
    HWND codecCombo = nullptr;
    HWND resCombo = nullptr;
    HWND fpsCombo = nullptr;
    HWND rateCtrlCombo = nullptr;
    HWND rateValLabel = nullptr;
    HWND rateValEdit = nullptr;
    HWND audioCheck = nullptr;
    HWND cursorCheck = nullptr;
    HWND cueCheck = nullptr;
    HWND replayCheck = nullptr;
    HWND replaySecCombo = nullptr;
    HWND hkRecCombo = nullptr;
    HWND hkPauseCombo = nullptr;
    HWND hkReplayCombo = nullptr;
    HWND outputEdit = nullptr;
    HWND browseBtn = nullptr;
    HWND openDirBtn = nullptr;
    HWND replayOnlyCheck = nullptr;
    HWND recordBtn = nullptr;
    HWND pauseBtn = nullptr;
    HWND saveReplayBtn = nullptr;
    HWND statusLabel = nullptr;

    NOTIFYICONDATAW trayIcon{};
    bool trayAdded = false;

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
    const int clamped = std::clamp(static_cast<int>(idx), 0, 6);
    return static_cast<UINT>(VK_F6 + clamped);
}

int VkToIndex(UINT vk) noexcept {
    return std::clamp(static_cast<int>(vk) - static_cast<int>(VK_F6), 0, 6);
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

AppSettings ReadSettingsFromUi(const UiState& st) {
    AppSettings s = st.settings;
    s.captureMode = static_cast<int>(SendMessageW(st.modeCombo, CB_GETCURSEL, 0, 0));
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
            s.bitrateKbps = std::clamp(v, 1000u, 200000u);
        }
    } catch (...) {}

    s.enableAudio = (SendMessageW(st.audioCheck, BM_GETCHECK, 0, 0) == BST_CHECKED);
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
    EnableWindow(st.codecCombo, !recording);
    EnableWindow(st.resCombo, !recording);
    EnableWindow(st.fpsCombo, !recording);
    EnableWindow(st.rateCtrlCombo, !recording);
    EnableWindow(st.rateValEdit, !recording);
    EnableWindow(st.audioCheck, !recording);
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
        wchar_t msg[256]{};
        std::swprintf(msg, 256, L"%ls | %.2f MB | Drops: %llu",
                      stats.statusText.c_str(),
                      static_cast<double>(stats.bytesWritten) / (1024.0 * 1024.0),
                      static_cast<unsigned long long>(stats.videoDrops));
        SetWindowTextW(st.statusLabel, msg);
        st.wasRecording = false;
        // Generate a fresh filename for the next recording so users don't accidentally overwrite.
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
        cfg.outWidth = 1920;
        cfg.outHeight = 1080;
    } else if (st.settings.resolution == 2) {
        cfg.outWidth = 1280;
        cfg.outHeight = 720;
    }

    cfg.fps = (st.settings.fpsIndex == 0) ? 30u : (st.settings.fpsIndex == 2) ? 120u : 60u;
    cfg.rateControl = (st.settings.rateControl == 1) ? RateControlMode::CQP : RateControlMode::VBR;
    cfg.bitrateKbps = st.settings.bitrateKbps;
    cfg.qp = st.settings.qp;
    cfg.enableAudio = st.settings.enableAudio;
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
        SetWindowTextW(st.statusLabel, L"Recording...");
    }
}

void HandlePauseToggle(UiState& st) {
    if (!st.engine.IsRecording()) return;
    const bool nowPaused = st.engine.TogglePause();
    PlayCueBeepAsync(st.settings.audioCue, nowPaused ? 620 : 780, 60);
    RefreshButtonLabels(st, true, nowPaused);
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

    NONCLIENTMETRICSW ncm{};
    ncm.cbSize = sizeof(ncm);
    if (SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0)) {
        st.font = CreateFontIndirectW(&ncm.lfMessageFont);
        ncm.lfMessageFont.lfWeight = FW_SEMIBOLD;
        st.boldFont = CreateFontIndirectW(&ncm.lfMessageFont);
    }

    auto setFont = [&](HWND h, bool bold = false) {
        if (HFONT f = bold ? st.boldFont : st.font) {
            SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(f), TRUE);
        }
    };

    auto makeLabel = [&](const wchar_t* text, int x, int y, int w, int h, int id = 0, bool bold = false) {
        HWND lbl = CreateWindowExW(0, L"STATIC", text, WS_CHILD | WS_VISIBLE | SS_LEFT | SS_CENTERIMAGE,
                                   x, y, w, h, st.hwnd,
                                   reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), hInst, nullptr);
        setFont(lbl, bold);
        return lbl;
    };

    auto makeCombo = [&](int x, int y, int w, int h, int id) {
        HWND cb = CreateWindowExW(0, L"COMBOBOX", nullptr,
                                  WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP,
                                  x, y, w, h, st.hwnd,
                                  reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), hInst, nullptr);
        setFont(cb);
        return cb;
    };

    // Row 1: GPU + Check Update
    st.gpuLabel = makeLabel(L"GPU: Probing...", 16, 14, 344, 20, kIdGpuLabel, true);
    st.updateBtn = CreateWindowExW(0, L"BUTTON", L"Check Update",
                                   WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON | WS_TABSTOP,
                                   366, 10, 96, 24, st.hwnd,
                                   reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdUpdateBtn)), hInst, nullptr);
    setFont(st.updateBtn);

    // Row 2: Capture Mode
    makeLabel(L"Capture Mode:", 16, 42, 100, 24);
    st.modeCombo = makeCombo(120, 42, 342, 120, kIdModeCombo);
    SendMessageW(st.modeCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Fullscreen (DXGI Monitor 0)"));
    SendMessageW(st.modeCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Game Capture (Auto WGC + DXGI)"));
    SendMessageW(st.modeCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Window Capture (WGC)"));
    SendMessageW(st.modeCombo, CB_SETCURSEL, st.settings.captureMode, 0);

    // Row 3: Target Window
    makeLabel(L"Target Window:", 16, 76, 100, 24);
    st.windowCombo = makeCombo(120, 76, 268, 180, kIdWindowCombo);
    st.refreshBtn = CreateWindowExW(0, L"BUTTON", L"Refresh",
                                    WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON | WS_TABSTOP,
                                    394, 76, 68, 24, st.hwnd,
                                    reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdRefreshBtn)), hInst, nullptr);
    setFont(st.refreshBtn);

    // Row 4: Codec | Resolution | FPS
    makeLabel(L"Codec:", 16, 110, 48, 24);
    st.codecCombo = makeCombo(66, 110, 82, 100, kIdCodecCombo);
    SendMessageW(st.codecCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"H.264"));
    SendMessageW(st.codecCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"HEVC"));
    SendMessageW(st.codecCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"AV1"));
    SendMessageW(st.codecCombo, CB_SETCURSEL, st.settings.codec, 0);

    makeLabel(L"Res:", 160, 110, 34, 24);
    st.resCombo = makeCombo(196, 110, 134, 100, kIdResCombo);
    SendMessageW(st.resCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Native"));
    SendMessageW(st.resCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"1920x1080 (1080p)"));
    SendMessageW(st.resCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"1280x720 (720p)"));
    SendMessageW(st.resCombo, CB_SETCURSEL, st.settings.resolution, 0);

    makeLabel(L"FPS:", 342, 110, 32, 24);
    st.fpsCombo = makeCombo(378, 110, 84, 100, kIdFpsCombo);
    SendMessageW(st.fpsCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"30"));
    SendMessageW(st.fpsCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"60"));
    SendMessageW(st.fpsCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"120"));
    SendMessageW(st.fpsCombo, CB_SETCURSEL, st.settings.fpsIndex, 0);

    // Row 5: Rate Control (VBR/CQP) | Value | Replay Buffer
    makeLabel(L"Quality:", 16, 144, 52, 24);
    st.rateCtrlCombo = makeCombo(70, 144, 106, 100, kIdRateCtrlCombo);
    SendMessageW(st.rateCtrlCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"VBR (Bitrate)"));
    SendMessageW(st.rateCtrlCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"CQP (Quality)"));
    SendMessageW(st.rateCtrlCombo, CB_SETCURSEL, st.settings.rateControl, 0);

    st.rateValLabel = makeLabel(st.settings.rateControl == 1 ? L"QP:" : L"Kbps:", 186, 144, 40, 24, kIdRateValLabel);
    const std::wstring initVal = std::to_wstring(st.settings.rateControl == 1 ? st.settings.qp : st.settings.bitrateKbps);
    st.rateValEdit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", initVal.c_str(),
                                     WS_CHILD | WS_VISIBLE | ES_NUMBER | WS_TABSTOP,
                                     228, 144, 68, 23, st.hwnd,
                                     reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdRateValEdit)), hInst, nullptr);
    setFont(st.rateValEdit);

    st.replayCheck = CreateWindowExW(0, L"BUTTON", L"Replay:",
                                     WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX | WS_TABSTOP,
                                     306, 146, 68, 22, st.hwnd,
                                     reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdReplayCheck)), hInst, nullptr);
    setFont(st.replayCheck);
    SendMessageW(st.replayCheck, BM_SETCHECK, st.settings.replayEnabled ? BST_CHECKED : BST_UNCHECKED, 0);

    st.replaySecCombo = makeCombo(378, 144, 84, 100, kIdReplaySecCombo);
    SendMessageW(st.replaySecCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"30 sec"));
    SendMessageW(st.replaySecCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"60 sec"));
    SendMessageW(st.replaySecCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"120 sec"));
    SendMessageW(st.replaySecCombo, CB_SETCURSEL, st.settings.replaySecondsIndex, 0);

    // Row 6: Toggles (Audio, Cursor, Audio Cue)
    st.audioCheck = CreateWindowExW(0, L"BUTTON", L"System Audio",
                                    WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX | WS_TABSTOP,
                                    16, 180, 120, 22, st.hwnd,
                                    reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdAudioCheck)), hInst, nullptr);
    setFont(st.audioCheck);
    SendMessageW(st.audioCheck, BM_SETCHECK, st.settings.enableAudio ? BST_CHECKED : BST_UNCHECKED, 0);

    st.cursorCheck = CreateWindowExW(0, L"BUTTON", L"Show Cursor",
                                     WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX | WS_TABSTOP,
                                     152, 180, 120, 22, st.hwnd,
                                     reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdCursorCheck)), hInst, nullptr);
    setFont(st.cursorCheck);
    SendMessageW(st.cursorCheck, BM_SETCHECK, st.settings.captureCursor ? BST_CHECKED : BST_UNCHECKED, 0);

    st.cueCheck = CreateWindowExW(0, L"BUTTON", L"Beep Cue",
                                  WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX | WS_TABSTOP,
                                  266, 180, 84, 22, st.hwnd,
                                  reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdCueCheck)), hInst, nullptr);
    setFont(st.cueCheck);
    SendMessageW(st.cueCheck, BM_SETCHECK, st.settings.audioCue ? BST_CHECKED : BST_UNCHECKED, 0);

    st.replayOnlyCheck = CreateWindowExW(0, L"BUTTON", L"Replay Only",
                                         WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX | WS_TABSTOP,
                                         356, 180, 108, 22, st.hwnd,
                                         reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdReplayOnlyCheck)), hInst, nullptr);
    setFont(st.replayOnlyCheck);
    SendMessageW(st.replayOnlyCheck, BM_SETCHECK, st.settings.replayOnlyMode ? BST_CHECKED : BST_UNCHECKED, 0);

    // Row 7: Custom Hotkeys
    makeLabel(L"Rec Key:", 16, 210, 62, 24);
    st.hkRecCombo = makeCombo(82, 210, 66, 140, kIdHkRecCombo);
    PopulateHotkeyCombo(st.hkRecCombo, st.settings.hotkeyRecord);

    makeLabel(L"Pause Key:", 162, 210, 68, 24);
    st.hkPauseCombo = makeCombo(234, 210, 66, 140, kIdHkPauseCombo);
    PopulateHotkeyCombo(st.hkPauseCombo, st.settings.hotkeyPause);

    makeLabel(L"Replay Key:", 314, 210, 74, 24);
    st.hkReplayCombo = makeCombo(392, 210, 70, 140, kIdHkReplayCombo);
    PopulateHotkeyCombo(st.hkReplayCombo, st.settings.hotkeyReplay);

    // Row 8: Output File
    makeLabel(L"Output File:", 16, 244, 80, 24);
    const std::wstring defaultOut = MakeTimestampedPath(st.settings.outputDir, L"RecBai", SelectedCodec(st));
    st.outputEdit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", defaultOut.c_str(),
                                    WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | WS_TABSTOP,
                                    100, 244, 226, 23, st.hwnd,
                                    reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdOutputEdit)), hInst, nullptr);
    setFont(st.outputEdit);

    st.browseBtn = CreateWindowExW(0, L"BUTTON", L"Browse",
                                   WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON | WS_TABSTOP,
                                   332, 244, 60, 24, st.hwnd,
                                   reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdBrowseBtn)), hInst, nullptr);
    setFont(st.browseBtn);

    st.openDirBtn = CreateWindowExW(0, L"BUTTON", L"Folder",
                                    WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON | WS_TABSTOP,
                                    398, 244, 64, 24, st.hwnd,
                                    reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdOpenDirBtn)), hInst, nullptr);
    setFont(st.openDirBtn);

    // Row 9: Action Buttons (Record | Pause | Save Replay)
    st.recordBtn = CreateWindowExW(0, L"BUTTON", L"Start Recording (F9)",
                                   WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON | WS_TABSTOP,
                                   16, 282, 198, 36, st.hwnd,
                                   reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdRecordBtn)), hInst, nullptr);
    setFont(st.recordBtn, true);

    st.pauseBtn = CreateWindowExW(0, L"BUTTON", L"Pause (F10)",
                                  WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON | WS_TABSTOP,
                                  222, 282, 112, 36, st.hwnd,
                                  reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdPauseBtn)), hInst, nullptr);
    setFont(st.pauseBtn);

    st.saveReplayBtn = CreateWindowExW(0, L"BUTTON", L"Save Replay (F8)",
                                       WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON | WS_TABSTOP,
                                       342, 282, 120, 36, st.hwnd,
                                       reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdSaveReplayBtn)), hInst, nullptr);
    setFont(st.saveReplayBtn);

    // Row 10: Status Line
    const std::wstring readyMsg = L"RecBai v" + Utf8ToWide(kAppVersion) + L" — Ready.";
    st.statusLabel = makeLabel(readyMsg.c_str(), 16, 328, 446, 22, kIdStatusLabel);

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

    PopulateWindowList(st);
    RegisterConfiguredHotkeys(st);
    UpdateControlEnabledState(st, false);
}

LRESULT CALLBACK MainWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* st = reinterpret_cast<UiState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

    switch (msg) {
        case WM_CREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            st = static_cast<UiState*>(cs->lpCreateParams);
            st->hwnd = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
            CreateChildControls(*st, cs->hInstance);
            SetTimer(hwnd, kStatsTimerId, 250, nullptr);
            AddTrayIcon(*st);
            StartAutoUpdateCheck(*st, false);
            return 0;
        }
        case WM_COMMAND: {
            if (!st) break;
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
            } else if (id == kIdOpenDirBtn && code == BN_CLICKED) {
                std::wstring dir = ExtractDirectory(GetControlText(st->outputEdit));
                if (dir.empty()) dir = GetDefaultVideosDir();
                CreateDirectoryW(dir.c_str(), nullptr);
                ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            } else if (id == kIdUpdateBtn && code == BN_CLICKED) {
                StartAutoUpdateCheck(*st, true);
            } else if (id == kIdRateCtrlCombo && code == CBN_SELCHANGE) {
                const bool isCqp = (SendMessageW(st->rateCtrlCombo, CB_GETCURSEL, 0, 0) == 1);
                SetWindowTextW(st->rateValLabel, isCqp ? L"QP:" : L"Kbps:");
                const std::wstring v = std::to_wstring(isCqp ? st->settings.qp : st->settings.bitrateKbps);
                SetWindowTextW(st->rateValEdit, v.c_str());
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
                    const int mins = totalSec / 60;
                    const int secs = totalSec % 60;
                    wchar_t line[256]{};
                    if (stats.replayActive) {
                        std::swprintf(line, 256, L"%ls %02d:%02d | %.1f FPS | %.1f MB | Replay: %.1f MB",
                                      stats.paused ? L"PAUSED" : L"REC",
                                      mins, secs, stats.avgFps,
                                      static_cast<double>(stats.bytesWritten) / (1024.0 * 1024.0),
                                      static_cast<double>(stats.replayBytes) / (1024.0 * 1024.0));
                    } else {
                        std::swprintf(line, 256, L"%ls %02d:%02d | %.1f FPS | %.2f MB | Drops: %llu",
                                      stats.paused ? L"PAUSED" : L"REC",
                                      mins, secs, stats.avgFps,
                                      static_cast<double>(stats.bytesWritten) / (1024.0 * 1024.0),
                                      static_cast<unsigned long long>(stats.videoDrops));
                    }
                    SetWindowTextW(st->statusLabel, line);
                } else if (st->wasRecording) {
                    st->wasRecording = false;
                    UpdateControlEnabledState(*st, false);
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
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW);
    wc.lpszClassName = kClassName;
    wc.hIcon = LoadIconW(hInstance, MAKEINTRESOURCEW(101));
    if (!wc.hIcon) wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wc.hIconSm = wc.hIcon;

    if (!RegisterClassExW(&wc)) {
        return 1;
    }

    UiState state{};
    constexpr DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT rc{0, 0, 478, 360};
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

    // Safely join background updater thread before UiState leaves scope (prevents use-after-free).
    state.shuttingDown.store(true, std::memory_order_release);
    JoinUpdateThread(state);
    return static_cast<int>(msg.wParam);
}

}  // namespace fr
