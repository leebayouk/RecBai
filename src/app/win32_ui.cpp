#include "app/win32_ui.h"
#include "app/recorder_engine.h"
#include "app/updater.h"
#include "app/version.h"
#include "util/window_finder.h"

#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>

#include <atomic>
#include <mutex>
#include <cstdio>
#include <ctime>
#include <string>
#include <thread>
#include <vector>

namespace fr {
namespace {

constexpr UINT kWmTrayIcon = WM_APP + 1;
constexpr UINT kWmUpdateStatus = WM_APP + 2;
constexpr UINT kWmApplyUpdateExit = WM_APP + 3;
constexpr UINT_PTR kStatsTimerId = 1;
constexpr int kHotkeyToggleRecord = 1001;

enum ControlId : int {
    kIdModeCombo = 101,
    kIdWindowCombo = 102,
    kIdRefreshBtn = 103,
    kIdCodecCombo = 104,
    kIdFpsCombo = 105,
    kIdBitrateEdit = 106,
    kIdAudioCheck = 107,
    kIdCursorCheck = 108,
    kIdOutputEdit = 109,
    kIdBrowseBtn = 110,
    kIdRecordBtn = 111,
    kIdStatusLabel = 112,
    kIdGpuLabel = 113,
    kIdUpdateBtn = 114,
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
    HWND fpsCombo = nullptr;
    HWND bitrateEdit = nullptr;
    HWND audioCheck = nullptr;
    HWND cursorCheck = nullptr;
    HWND outputEdit = nullptr;
    HWND browseBtn = nullptr;
    HWND recordBtn = nullptr;
    HWND statusLabel = nullptr;

    NOTIFYICONDATAW trayIcon{};
    bool trayAdded = false;

    std::vector<WindowInfo> windows;
    RecorderEngine engine;
    bool wasRecording = false;

    std::atomic<bool> updateBusy{false};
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

std::wstring MakeDefaultOutputPath(VideoCodec codec) {
    std::time_t now = std::time(nullptr);
    std::tm tmBuf{};
    localtime_s(&tmBuf, &now);

    wchar_t name[128]{};
#ifdef FR_ENABLE_FFMPEG
    (void)codec;
    std::swprintf(name, 128, L"RecBai_%04d%02d%02d_%02d%02d%02d.mkv",
                  tmBuf.tm_year + 1900, tmBuf.tm_mon + 1, tmBuf.tm_mday,
                  tmBuf.tm_hour, tmBuf.tm_min, tmBuf.tm_sec);
#else
    const wchar_t* ext = (codec == VideoCodec::HEVC) ? L"hevc"
                       : (codec == VideoCodec::AV1)  ? L"av1"
                                                     : L"h264";
    std::swprintf(name, 128, L"RecBai_%04d%02d%02d_%02d%02d%02d.%ls",
                  tmBuf.tm_year + 1900, tmBuf.tm_mon + 1, tmBuf.tm_mday,
                  tmBuf.tm_hour, tmBuf.tm_min, tmBuf.tm_sec, ext);
#endif
    return name;
}

std::wstring GetControlText(HWND ctrl) {
    const int len = GetWindowTextLengthW(ctrl);
    if (len <= 0) return {};
    std::wstring buf(static_cast<size_t>(len), L'\0');
    GetWindowTextW(ctrl, buf.data(), len + 1);
    return buf;
}

void PostUpdateStatus(UiState& st, const std::wstring& msg) {
    {
        std::lock_guard<std::mutex> lock(st.updateMutex);
        st.updateBanner = msg;
    }
    if (st.hwnd) {
        PostMessageW(st.hwnd, kWmUpdateStatus, 0, 0);
    }
}

void StartAutoUpdateCheck(UiState& st, bool manualTrigger) {
    if (st.updateBusy.exchange(true, std::memory_order_acq_rel)) {
        return;
    }

    std::thread([&st, manualTrigger]() {
        if (manualTrigger) {
            PostUpdateStatus(st, L"Checking GitHub for RecBai updates...");
        }

        const UpdateInfo info = CheckForGithubUpdate();
        if (info.available) {
            const std::wstring verW = Utf8ToWide(info.latestVersion);
            PostUpdateStatus(st, L"Downloading RecBai v" + verW + L"...");

            // Never interrupt an active recording; wait until stopped before replacing the binary.
            if (st.engine.IsRecording()) {
                {
                    std::lock_guard<std::mutex> lock(st.updateMutex);
                    st.pendingUpdateUrl = info.downloadUrl;
                    st.pendingUpdateVersion = info.latestVersion;
                }
                PostUpdateStatus(st, L"Update v" + verW + L" ready — will install after recording stops.");
                st.updateBusy.store(false, std::memory_order_release);
                return;
            }

            std::string err;
            if (DownloadAndInstallUpdate(info.downloadUrl, err)) {
                PostUpdateStatus(st, L"Installing RecBai v" + verW + L" and restarting...");
                PostMessageW(st.hwnd, kWmApplyUpdateExit, 0, 0);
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
    }).detach();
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

    std::thread([&st, url, ver]() {
        PostUpdateStatus(st, L"Installing RecBai v" + Utf8ToWide(ver) + L" and restarting...");
        std::string err;
        if (DownloadAndInstallUpdate(url, err)) {
            PostMessageW(st.hwnd, kWmApplyUpdateExit, 0, 0);
        } else {
            PostUpdateStatus(st, L"Update failed: " + Utf8ToWide(err));
        }
        st.updateBusy.store(false, std::memory_order_release);
    }).detach();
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

void UpdateControlEnabledState(UiState& st, bool recording) {
    const LRESULT modeIdx = SendMessageW(st.modeCombo, CB_GETCURSEL, 0, 0);
    const bool isWindowMode = (modeIdx == 2);

    EnableWindow(st.modeCombo, !recording);
    EnableWindow(st.windowCombo, !recording && isWindowMode);
    EnableWindow(st.refreshBtn, !recording && isWindowMode);
    EnableWindow(st.codecCombo, !recording);
    EnableWindow(st.fpsCombo, !recording);
    EnableWindow(st.bitrateEdit, !recording);
    EnableWindow(st.audioCheck, !recording);
    EnableWindow(st.cursorCheck, !recording);
    EnableWindow(st.outputEdit, !recording);
    EnableWindow(st.browseBtn, !recording);
    EnableWindow(st.updateBtn, !recording);

    SetWindowTextW(st.recordBtn, recording ? L"Stop Recording (F9)" : L"Start Recording (F9)");
}

VideoCodec SelectedCodec(const UiState& st) {
    const LRESULT idx = SendMessageW(st.codecCombo, CB_GETCURSEL, 0, 0);
    if (idx == 1) return VideoCodec::HEVC;
    if (idx == 2) return VideoCodec::AV1;
    return VideoCodec::H264;
}

void ToggleRecording(UiState& st) {
    if (st.engine.IsRecording()) {
        st.engine.Stop();
        UpdateControlEnabledState(st, false);
        const auto stats = st.engine.GetStats();
        wchar_t msg[256]{};
        std::swprintf(msg, 256, L"%ls | %.2f MB | Drops: %llu",
                      stats.statusText.c_str(),
                      static_cast<double>(stats.bytesWritten) / (1024.0 * 1024.0),
                      static_cast<unsigned long long>(stats.videoDrops));
        SetWindowTextW(st.statusLabel, msg);
        st.wasRecording = false;
        ApplyPendingUpdateIfAny(st);
        return;
    }

    RecorderConfig cfg{};
    const LRESULT modeIdx = SendMessageW(st.modeCombo, CB_GETCURSEL, 0, 0);
    if (modeIdx == 1) {
        cfg.mode = CaptureMode::Game;
    } else if (modeIdx == 2) {
        cfg.mode = CaptureMode::Window;
        const LRESULT winSel = SendMessageW(st.windowCombo, CB_GETCURSEL, 0, 0);
        if (winSel >= 0) {
            const std::wstring chosenTitle = GetControlText(st.windowCombo);
            cfg.targetWindow = FindWindowByTitleSubstring(chosenTitle);
        }
        if (!cfg.targetWindow) {
            SetWindowTextW(st.statusLabel, L"Select a valid window first (click Refresh).");
            return;
        }
    } else {
        cfg.mode = CaptureMode::Fullscreen;
    }

    cfg.codec = SelectedCodec(st);

    const LRESULT fpsIdx = SendMessageW(st.fpsCombo, CB_GETCURSEL, 0, 0);
    cfg.fps = (fpsIdx == 0) ? 30u : (fpsIdx == 2) ? 120u : 60u;

    const std::wstring brStr = GetControlText(st.bitrateEdit);
    try {
        cfg.bitrateKbps = static_cast<uint32_t>(std::stoul(brStr));
    } catch (...) {
        cfg.bitrateKbps = 15000;
    }

    cfg.enableAudio = (SendMessageW(st.audioCheck, BM_GETCHECK, 0, 0) == BST_CHECKED);
    cfg.captureCursor = (SendMessageW(st.cursorCheck, BM_GETCHECK, 0, 0) == BST_CHECKED);

    std::wstring outW = GetControlText(st.outputEdit);
    if (outW.empty()) {
        outW = MakeDefaultOutputPath(cfg.codec);
        SetWindowTextW(st.outputEdit, outW.c_str());
    }
    cfg.outputPath = WideToUtf8(outW);

    if (st.engine.Start(cfg)) {
        st.wasRecording = true;
        UpdateControlEnabledState(st, true);
        SetWindowTextW(st.statusLabel, L"Recording...");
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
    }
}

void AddTrayIcon(UiState& st) {
    if (st.trayAdded) return;
    st.trayIcon.cbSize = sizeof(st.trayIcon);
    st.trayIcon.hWnd = st.hwnd;
    st.trayIcon.uID = 1;
    st.trayIcon.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    st.trayIcon.uCallbackMessage = kWmTrayIcon;
    st.trayIcon.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wcscpy_s(st.trayIcon.szTip, L"RecBai (F9 to Start/Stop)");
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

void CreateChildControls(UiState& st, HINSTANCE hInst) {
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
        HWND lbl = CreateWindowExW(0, L"STATIC", text, WS_CHILD | WS_VISIBLE | SS_LEFT,
                                   x, y, w, h, st.hwnd,
                                   reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), hInst, nullptr);
        setFont(lbl, bold);
        return lbl;
    };

    st.gpuLabel = makeLabel(L"GPU: Probing...", 16, 14, 332, 20, kIdGpuLabel, true);

    st.updateBtn = CreateWindowExW(
        0, L"BUTTON", L"Check Update", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON | WS_TABSTOP,
        354, 10, 92, 24, st.hwnd,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdUpdateBtn)), hInst, nullptr);
    setFont(st.updateBtn);

    makeLabel(L"Capture Mode:", 16, 46, 100, 20);
    st.modeCombo = CreateWindowExW(
        0, L"COMBOBOX", nullptr,
        WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP,
        120, 42, 326, 120, st.hwnd,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdModeCombo)), hInst, nullptr);
    setFont(st.modeCombo);
    SendMessageW(st.modeCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Fullscreen (DXGI Monitor 0)"));
    SendMessageW(st.modeCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Game Capture (Auto WGC + DXGI)"));
    SendMessageW(st.modeCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Window Capture (WGC)"));
    SendMessageW(st.modeCombo, CB_SETCURSEL, 1, 0);

    makeLabel(L"Target Window:", 16, 80, 100, 20);
    st.windowCombo = CreateWindowExW(
        0, L"COMBOBOX", nullptr,
        WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP,
        120, 76, 252, 180, st.hwnd,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdWindowCombo)), hInst, nullptr);
    setFont(st.windowCombo);

    st.refreshBtn = CreateWindowExW(
        0, L"BUTTON", L"Refresh", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON | WS_TABSTOP,
        378, 76, 68, 24, st.hwnd,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdRefreshBtn)), hInst, nullptr);
    setFont(st.refreshBtn);

    makeLabel(L"Codec:", 16, 116, 52, 20);
    st.codecCombo = CreateWindowExW(
        0, L"COMBOBOX", nullptr,
        WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP,
        70, 112, 102, 100, st.hwnd,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdCodecCombo)), hInst, nullptr);
    setFont(st.codecCombo);
    SendMessageW(st.codecCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"H.264"));
    SendMessageW(st.codecCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"HEVC"));
    SendMessageW(st.codecCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"AV1"));
    SendMessageW(st.codecCombo, CB_SETCURSEL, 0, 0);

    makeLabel(L"FPS:", 184, 116, 34, 20);
    st.fpsCombo = CreateWindowExW(
        0, L"COMBOBOX", nullptr,
        WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP,
        220, 112, 68, 100, st.hwnd,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdFpsCombo)), hInst, nullptr);
    setFont(st.fpsCombo);
    SendMessageW(st.fpsCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"30"));
    SendMessageW(st.fpsCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"60"));
    SendMessageW(st.fpsCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"120"));
    SendMessageW(st.fpsCombo, CB_SETCURSEL, 1, 0);

    makeLabel(L"Kbps:", 300, 116, 42, 20);
    st.bitrateEdit = CreateWindowExW(
        WS_EX_CLIENTEDGE, L"EDIT", L"15000",
        WS_CHILD | WS_VISIBLE | ES_NUMBER | WS_TABSTOP,
        346, 112, 100, 23, st.hwnd,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdBitrateEdit)), hInst, nullptr);
    setFont(st.bitrateEdit);

    st.audioCheck = CreateWindowExW(
        0, L"BUTTON", L"Record System Audio (WASAPI)",
        WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX | WS_TABSTOP,
        16, 150, 215, 22, st.hwnd,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdAudioCheck)), hInst, nullptr);
    setFont(st.audioCheck);
    SendMessageW(st.audioCheck, BM_SETCHECK, BST_CHECKED, 0);

    st.cursorCheck = CreateWindowExW(
        0, L"BUTTON", L"Capture Mouse Cursor",
        WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX | WS_TABSTOP,
        245, 150, 200, 22, st.hwnd,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdCursorCheck)), hInst, nullptr);
    setFont(st.cursorCheck);
    SendMessageW(st.cursorCheck, BM_SETCHECK, BST_CHECKED, 0);

    makeLabel(L"Output File:", 16, 186, 80, 20);
    const std::wstring defaultOut = MakeDefaultOutputPath(VideoCodec::H264);
    st.outputEdit = CreateWindowExW(
        WS_EX_CLIENTEDGE, L"EDIT", defaultOut.c_str(),
        WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | WS_TABSTOP,
        100, 182, 272, 23, st.hwnd,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdOutputEdit)), hInst, nullptr);
    setFont(st.outputEdit);

    st.browseBtn = CreateWindowExW(
        0, L"BUTTON", L"Browse...", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON | WS_TABSTOP,
        378, 182, 68, 24, st.hwnd,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdBrowseBtn)), hInst, nullptr);
    setFont(st.browseBtn);

    st.recordBtn = CreateWindowExW(
        0, L"BUTTON", L"Start Recording (F9)",
        WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON | WS_TABSTOP,
        16, 222, 430, 38, st.hwnd,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdRecordBtn)), hInst, nullptr);
    setFont(st.recordBtn, true);

    const std::wstring readyMsg = L"RecBai v" + Utf8ToWide(kAppVersion) + L" — Press F9 or click Start Recording.";
    st.statusLabel = makeLabel(readyMsg.c_str(), 16, 272, 430, 24, kIdStatusLabel);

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
            RegisterHotKey(hwnd, kHotkeyToggleRecord, 0, VK_F9);
            SetTimer(hwnd, kStatsTimerId, 250, nullptr);
            AddTrayIcon(*st);
            StartAutoUpdateCheck(*st, false);  // Silent background check + auto-install on startup
            return 0;
        }
        case WM_COMMAND: {
            if (!st) break;
            const int id = LOWORD(wParam);
            const int code = HIWORD(wParam);
            if (id == kIdRecordBtn && code == BN_CLICKED) {
                ToggleRecording(*st);
            } else if (id == kIdRefreshBtn && code == BN_CLICKED) {
                PopulateWindowList(*st);
            } else if (id == kIdBrowseBtn && code == BN_CLICKED) {
                BrowseOutputFile(*st);
            } else if (id == kIdUpdateBtn && code == BN_CLICKED) {
                StartAutoUpdateCheck(*st, true);
            } else if (id == kIdModeCombo && code == CBN_SELCHANGE) {
                UpdateControlEnabledState(*st, st->engine.IsRecording());
            } else if (id == kIdCodecCombo && code == CBN_SELCHANGE && !st->engine.IsRecording()) {
                const std::wstring defName = MakeDefaultOutputPath(SelectedCodec(*st));
                SetWindowTextW(st->outputEdit, defName.c_str());
            }
            return 0;
        }
        case WM_HOTKEY: {
            if (st && static_cast<int>(wParam) == kHotkeyToggleRecord) {
                ToggleRecording(*st);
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
                    std::swprintf(line, 256, L"REC %02d:%02d | %.1f FPS | %.2f MB | Drops: %llu",
                                  mins, secs, stats.avgFps,
                                  static_cast<double>(stats.bytesWritten) / (1024.0 * 1024.0),
                                  static_cast<unsigned long long>(stats.videoDrops));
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
            if (st && st->engine.IsRecording()) {
                st->engine.Stop();
            }
            DestroyWindow(hwnd);
            return 0;
        }
        case WM_DESTROY: {
            if (st) {
                KillTimer(hwnd, kStatsTimerId);
                UnregisterHotKey(hwnd, kHotkeyToggleRecord);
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
    wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);

    if (!RegisterClassExW(&wc)) {
        return 1;
    }

    UiState state{};
    constexpr DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT rc{0, 0, 464, 308};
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
    return static_cast<int>(msg.wParam);
}

}  // namespace fr
