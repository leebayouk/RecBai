#include "app/win32_ui.h"
#include "app/recorder_engine.h"
#include "app/settings.h"
#include "app/updater.h"
#include "app/version.h"
#include "audio/wasapi_capture.h"
#include "capture/dxgi_capture.h"
#include "capture/wgc_capture.h"
#include "encode/encoder_factory.h"
#include "mux/quick_trim.h"
#include "ui/d2d_dropdown.h"
#include "ui/d2d_renderer.h"
#include "ui/info_dialogs.h"
#include "ui/status_overlay.h"
#include "ui/trim_studio.h"
#include "ui/ui_utils.h"
#include "util/logger.h"
#include "util/window_finder.h"

#include <ShlObj.h>
#include <commctrl.h>
#include <shellapi.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <cwchar>
#include <cwctype>
#include <deque>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace fr {
namespace {

constexpr UINT kWmTrayIcon = WM_APP + 1;
constexpr UINT kWmUpdateStatus = WM_APP + 2;
constexpr UINT kWmApplyUpdateExit = WM_APP + 3;
constexpr UINT kWmUpdateProgress = WM_APP + 4;
constexpr UINT kWmTrimCallback = WM_APP + 5;
constexpr UINT kWmOpenPendingReview = WM_APP + 7;
constexpr UINT kWmClipThumbReady = WM_APP + 8;

constexpr UINT_PTR kStatsTimerId = 1;
constexpr UINT_PTR kPreviewTimerId = 2;
constexpr UINT_PTR kAnimTimerId = 3;

constexpr int kHotkeyIdRecord = 1001;
constexpr int kHotkeyIdPause = 1002;
constexpr int kHotkeyIdMicMute = 1003;

constexpr float kMinDipWidth = 840.0f;
constexpr float kMinDipHeight = 584.0f;
constexpr int kResizeBorderDip = 6;

inline bool PtInDipRect(float x, float y, const D2D1_RECT_F& r) noexcept {
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

enum class HitId {
    None = 0,
    Logo, VerBadge, GpuPill, UpdateBtn, MinBtn, CloseBtn,
    NavRecord, NavClips, NavSettings,
    // Record Tab (Concept 1: Minimalist Single-Action Studio)
    ModeGame, ModeScreen, ModeWindow, TargetDrop, RefreshTargetBtn,
    RecordBtn, PauseBtn,
    QuickMicPill, QuickGameAudioPill, QuickPreviewPill, QuickQualityPill,
    RecentShowAllBtn, RecentCard0, RecentCard1, RecentCard2,
    // Settings Sub-Tabs
    SetSubVideo, SetSubAudio, SetSubGeneral,
    // Settings -> Video & Output
    CodecHevc, CodecH264, CodecAv1,
    SizeDrop, FormatMp4, FormatMkv,
    Fps0, Fps1, Fps2, Fps3, Fps4, Fps5, Fps6, Fps7,
    QualPresetDrop, QualSlider, AutoStopDrop,
    // Settings -> Audio Mixer
    AudioQualDrop, SysDevDrop, SysVolSlider,
    MicToggle, CleanMicModeBtn, MicBoostBtn, MicDevDrop, MicVolSlider,
    SetSepTracksToggle, SetPttToggle,
    // Settings -> General & Hotkeys
    SetHkRecBtn, SetHkPauseBtn, SetHkMicBtn, SetBrowseBtn, SetOpenDirBtn,
    SetCursorToggle, SetBeepToggle, SetHideToggle, SetOverlayToggle, SetOverlayCornerBtn, SetPostPopupToggle, SetPreviewToggle,
    SetCheckUpdateBtn, SetWhatsNewBtn, SetAboutBtn,
    // Library (Clips) Tab
    ClipsSearchBox, ClipsSortBtn, ClipsSelectAllBtn, ClipsBulkDeleteBtn, ClipsRefreshBtn, ClipsOpenDirBtn,
};

struct ClipEntry {
    std::wstring fullPath;
    std::wstring fileName;
    uint64_t sizeBytes = 0;
    FILETIME writeTime{};
    std::wstring dateText;
    double durationSec = 0.0;
    std::wstring durationText;
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> thumbBmp;
};

struct ClipThumbResult {
    std::wstring fullPath;
    std::vector<uint8_t> bgra;
    int width = 0;
    int height = 0;
    double durationSec = 0.0;
};

struct CachedClipThumb {
    FILETIME writeTime{};
    double durationSec = 0.0;
    std::wstring durationText;
    std::vector<uint8_t> bgra;
    int width = 0;
    int height = 0;
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> bmp;
};

struct ClipRowHit {
    D2D1_RECT_F rowRc{};
    D2D1_RECT_F checkRc{};
    D2D1_RECT_F thumbRc{};
    D2D1_RECT_F playRc{};
    D2D1_RECT_F trimRc{};
    D2D1_RECT_F delRc{};
    int clipIndex = -1;
};

struct UiLayout {
    // Top Header & Sub-Navigation
    D2D1_RECT_F logoRc{}, verRc{}, gpuPillRc{}, progressBarRc{}, updateBtnRc{}, minBtnRc{}, closeBtnRc{};
    D2D1_RECT_F tabGroupRc{}, navRecordRc{}, navClipsRc{}, navSettingsRc{}, statusPillRc{};
    D2D1_RECT_F footerRc{}, statusTextRc{}, footerRightRc{};

    // Record Tab (Concept 1: Minimalist Single-Action Studio)
    D2D1_RECT_F heroCardRc{}, modeGroupRc{}, modeGameRc{}, modeScreenRc{}, modeWindowRc{};
    D2D1_RECT_F targetDropRc{}, refreshTargetRc{};
    D2D1_POINT_2F recCenter{};
    float recRadius = 46.0f;
    D2D1_RECT_F recordBtnRc{}, pauseBtnRc{}, heroTitleRc{}, heroSubRc{};
    D2D1_RECT_F quickMicRc{}, quickGameAudioRc{}, quickPreviewRc{}, quickQualityRc{};
    D2D1_RECT_F recentHeaderRc{}, recentShowAllRc{}, recentCardRc[3]{};

    // Settings Tab (3 Clean Sub-Tabs: Video & Output | Audio | General)
    D2D1_RECT_F setSubGroupRc{}, setSubVideoRc{}, setSubAudioRc{}, setSubGeneralRc{}, storageRc{};
    // Video sub-tab
    D2D1_RECT_F videoCardRc{}, codecRc[3]{}, sizeDropRc{}, formatMp4Rc{}, formatMkvRc{};
    D2D1_RECT_F fpsRc[8]{}, qualPresetDropRc{}, qualSliderRc{}, qualReadoutRc{};
    D2D1_RECT_F autoCardRc{}, autoStopDropRc{};
    // Audio sub-tab
    D2D1_RECT_F gamePanelRc{}, micPanelRc{}, audioOptsCardRc{};
    D2D1_RECT_F audioQualDropRc{}, sysDevDropRc{}, sysVolSliderRc{}, sysVolValRc{}, sysVuRc{};
    D2D1_RECT_F micToggleRc{}, cleanMicModeRc{}, micBoostRc{}, micDevDropRc{}, micVolSliderRc{}, micVolValRc{}, micVuRc{};
    D2D1_RECT_F setSepTracksTogRc{}, setPttTogRc{};
    // General sub-tab
    D2D1_RECT_F setHotkeysCardRc{}, setHkRecRc{}, setHkPauseRc{}, setHkMicRc{}, setSavePathRc{}, setBrowseRc{}, setOpenDirRc{};
    D2D1_RECT_F setPrefsCardRc{}, setCursorTogRc{}, setBeepTogRc{}, setHideTogRc{}, setOverlayTogRc{}, setOverlayCornerRc{}, setPostPopupTogRc{}, setPreviewTogRc{};
    D2D1_RECT_F setAboutCardRc{}, setCheckUpdRc{}, setWhatsNewRc{}, setAboutRc{};

    // Library (Clips) Tab
    D2D1_RECT_F clipsCardRc{}, clipsSearchRc{}, clipsSortRc{}, clipsSelectAllRc{}, clipsBulkDelRc{}, clipsRefreshRc{}, clipsOpenDirRc{}, clipsListRc{};
    int clipsVisibleRows = 1;
    std::vector<int> filteredClipIndices;
    std::vector<ClipRowHit> clipRows;

    void ResetPreservingCapacity() noexcept {
        auto savedFiltered = std::move(filteredClipIndices);
        auto savedRows = std::move(clipRows);
        *this = UiLayout{};
        filteredClipIndices = std::move(savedFiltered);
        clipRows = std::move(savedRows);
        filteredClipIndices.clear();
        clipRows.clear();
    }
};

struct TrimCallbackPayload {
    int kind = 0;  // 0=status, 1=saved, 2=deleted
    std::wstring path;
    std::wstring text;
    bool doubleBeep = false;
};

struct UiState {
    HWND hwnd = nullptr;
    D2dRenderer renderer;
    D2dDropdown dropdown;
    StatusOverlay statusOverlay;
    InfoDialog infoDialog;
    TrimStudio trimStudio;

    HitId openDropdownId = HitId::None;
    HitId lastClosedDropdownId = HitId::None;
    ULONGLONG lastClosedDropdownTick = 0;

    UINT dpi = 96;
    bool handlingDpiChange = false;
    bool wasMinimized = false;
    bool usesDwmCorners = false;
    int logicalW = 920;
    int logicalH = 612;

    int activeTab = 0;  // 0=Record, 1=Library, 2=Settings
    int settingsSubTab = 0;  // 0=Video, 1=Audio, 2=General
    int lastAudioPreset = 2; // Remembers non-zero preset when toggling Game Audio pill
    HitId hoveredHit = HitId::None;
    HitId pressedHit = HitId::None;
    HitId focusedHit = HitId::None;
    bool keyboardFocusVisible = false;
    HitId draggingSlider = HitId::None;
    int hoveredClipRow = -1;
    int hoveredClipAction = 0;  // 0=none, 1=play, 2=trim, 3=delete
    int pressedClipRow = -1;
    int pressedClipAction = 0;
    int clipsScrollOffset = 0;
    float animClipsScroll = 0.0f;
    std::wstring clipsSearchQuery;
    std::unordered_set<std::wstring> selectedClips;
    std::unordered_map<std::wstring, CachedClipThumb> clipThumbCache;
    bool clipsSearchFocused = false;
    bool trackingMouseLeave = false;

    UiLayout layout{};

    HICON logoIconLarge = nullptr;

    // Live Confidence Preview (same-GPU or cross-GPU)
    std::unique_ptr<ICaptureSource> previewCapture;
    D3DContext previewCrossGpu;
    bool previewIsCrossGpu = false;
    std::wstring previewNotice;

    // Async clip thumbnail & duration worker
    std::thread clipThumbThread;
    std::mutex clipThumbMutex;
    std::condition_variable clipThumbCv;
    bool clipThumbStop = false;
    std::deque<std::wstring> clipThumbQueue;
    std::deque<ClipThumbResult> clipThumbResults;

    // Async TrimStudio -> UI thread callback queue
    std::mutex trimCbMutex;
    std::deque<TrimCallbackPayload> trimCbQueue;

    // Dynamic UI text & state
    std::wstring gpuPillText = L"Detecting GPU...";
    std::wstring timerText = L"00:00:00";
    std::wstring telemetryText = L"Ready  \u2022  Press F11 to record";
    std::wstring statusText = L"Ready  •  Zero-copy GPU recording saves automatically to Videos\\RecBai";
    std::wstring storageText = L"Storage: --";
    std::wstring outputPathText;
    RECT activeMonitorRect{0, 0, 1920, 1080};
    float sysPeak = 0.0f;
    float micPeak = 0.0f;
    float sysPeakHold = 0.0f;
    float micPeakHold = 0.0f;
    bool animTimerActive = false;
    float animNavX = 0.0f;
    bool animNavInit = false;
    float animModeX = 0.0f;
    bool animModeInit = false;
    float animSetSubX = 0.0f;
    bool animSetSubInit = false;
    float animRecHover = 0.0f;
    float animRecPress = 0.0f;
    float animRecMorph = 0.0f;
    float animTogPreview = 0.0f;
    float animTogMic = 0.0f;
    float animTogCursor = 1.0f;
    float animTogOverlay = 1.0f;
    float animTogPostPopup = 0.0f;
    float animTogBeep = 1.0f;
    float animTogHide = 0.0f;
    float animTogSepTracks = 0.0f;
    float animTogPtt = 0.0f;

    std::vector<AdapterInfo> gpus;
    size_t selectedGpuListIdx = 0;
    bool av1Supported = true;
    std::vector<WindowInfo> windows;
    int selectedWindowIdx = 0;
    HWND detectedGameHwnd = nullptr;
    std::wstring detectedGameTitle;
    HWND previewedGameHwnd = nullptr;
    bool previewedGameFullscreen = false;
    ULONGLONG lastGameProbeTick = 0;
    std::vector<MonitorInfo> monitors;
    std::vector<AudioDeviceInfo> sysDevices;
    std::vector<AudioDeviceInfo> micDevices;
    std::vector<ClipEntry> clips;

    int listeningHotkey = 0;  // 0=none, 1=Rec Key, 2=Pause Key, 3=Mic Mute/PTT Key
    bool recordHotkeyRegistered = false;
    bool pauseHotkeyRegistered = false;
    bool micMuteHotkeyRegistered = false;
    HHOOK fallbackKeyHook = nullptr;
    bool recordFallbackDown = false;
    bool pauseFallbackDown = false;
    bool micMuteFallbackDown = false;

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

void RequestRepaint(UiState& st) {
    if (st.hwnd && IsWindow(st.hwnd)) {
        InvalidateRect(st.hwnd, nullptr, FALSE);
    }
}

void SetUiStatus(UiState& st, const std::wstring& text) {
    st.statusText = text;
    RequestRepaint(st);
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

const wchar_t* OverlayCornerShortLabel(int corner) noexcept {
    static constexpr const wchar_t* kShort[4] = {L"TL", L"TR", L"BL", L"BR"};
    return kShort[std::clamp(corner, 0, 3)];
}

const wchar_t* OverlayCornerFullLabel(int corner) noexcept {
    static constexpr const wchar_t* kFull[4] = {L"Top-Left", L"Top-Right", L"Bottom-Left", L"Bottom-Right"};
    return kFull[std::clamp(corner, 0, 3)];
}

const wchar_t* ClipsSortLabel(int mode) noexcept {
    static constexpr const wchar_t* kSort[3] = {L"Sort: Newest", L"Sort: Largest", L"Sort: Longest"};
    return kSort[std::clamp(mode, 0, 2)];
}

void StartUiAnimation(UiState& st) {
    if (!st.hwnd || !IsWindow(st.hwnd) || !IsWindowVisible(st.hwnd) || IsIconic(st.hwnd)) return;
    if (!st.animTimerActive) {
        st.animTimerActive = true;
        SetTimer(st.hwnd, kAnimTimerId, 16, nullptr);
    }
}

void StopUiAnimation(UiState& st) {
    if (st.animTimerActive) {
        st.animTimerActive = false;
        if (st.hwnd && IsWindow(st.hwnd)) KillTimer(st.hwnd, kAnimTimerId);
    }
}

void SyncAnimationTargetsImmediate(UiState& st) {
    st.animNavInit = false;
    st.animModeInit = false;
    st.animSetSubInit = false;
    st.animRecHover = 0.0f;
    st.animRecPress = 0.0f;
    st.animRecMorph = st.engine.IsRecording() ? 1.0f : 0.0f;
    st.animTogPreview = st.settings.livePreview ? 1.0f : 0.0f;
    st.animTogMic = st.settings.enableMic ? 1.0f : 0.0f;
    st.animTogCursor = st.settings.captureCursor ? 1.0f : 0.0f;
    st.animTogOverlay = st.settings.showOverlay ? 1.0f : 0.0f;
    st.animTogPostPopup = st.settings.postRecordPopup ? 1.0f : 0.0f;
    st.animTogBeep = st.settings.audioCue ? 1.0f : 0.0f;
    st.animTogHide = st.settings.minimizeOnRecord ? 1.0f : 0.0f;
    st.animTogSepTracks = st.settings.separateAudioTracks ? 1.0f : 0.0f;
    st.animTogPtt = st.settings.pushToTalk ? 1.0f : 0.0f;
    st.animClipsScroll = static_cast<float>(st.clipsScrollOffset);
}

void TickUiAnimation(UiState& st) {
    if (!st.hwnd || !IsWindowVisible(st.hwnd) || IsIconic(st.hwnd)) {
        StopUiAnimation(st);
        return;
    }
    bool moving = false;
    auto approach = [&](float& cur, float target, float speed) {
        const float diff = target - cur;
        if (std::fabs(diff) <= 0.004f) {
            cur = target;
        } else {
            cur += diff * speed;
            moving = true;
        }
    };

    const D2D1_RECT_F targetTabRc = (st.activeTab == 0) ? st.layout.navRecordRc
                                  : (st.activeTab == 1) ? st.layout.navClipsRc
                                                        : st.layout.navSettingsRc;
    if (!st.animNavInit && targetTabRc.right > targetTabRc.left) {
        st.animNavX = targetTabRc.left;
        st.animNavInit = true;
    } else if (st.animNavInit) {
        approach(st.animNavX, targetTabRc.left, 0.28f);
    }

    if (st.activeTab == 0) {
        const D2D1_RECT_F targetModeRc = (st.settings.captureMode == 1) ? st.layout.modeGameRc
                                       : (st.settings.captureMode == 0) ? st.layout.modeScreenRc
                                                                        : st.layout.modeWindowRc;
        if (!st.animModeInit && targetModeRc.right > targetModeRc.left) {
            st.animModeX = targetModeRc.left;
            st.animModeInit = true;
        } else if (st.animModeInit) {
            approach(st.animModeX, targetModeRc.left, 0.30f);
        }
        approach(st.animRecHover, (st.hoveredHit == HitId::RecordBtn) ? 1.0f : 0.0f, 0.24f);
        approach(st.animRecPress, (st.pressedHit == HitId::RecordBtn) ? 1.0f : 0.0f, 0.36f);
        approach(st.animRecMorph, st.engine.IsRecording() ? 1.0f : 0.0f, 0.24f);
        // Keep the hero red REC button's ambient crimson aura breathing smoothly on the Record tab
        moving = true;
    } else if (st.activeTab == 2) {
        const D2D1_RECT_F targetSubRc = (st.settingsSubTab == 0) ? st.layout.setSubVideoRc
                                      : (st.settingsSubTab == 1) ? st.layout.setSubAudioRc
                                                                 : st.layout.setSubGeneralRc;
        if (!st.animSetSubInit && targetSubRc.right > targetSubRc.left) {
            st.animSetSubX = targetSubRc.left;
            st.animSetSubInit = true;
        } else if (st.animSetSubInit) {
            approach(st.animSetSubX, targetSubRc.left, 0.30f);
        }
    }

    approach(st.animTogPreview, st.settings.livePreview ? 1.0f : 0.0f, 0.28f);
    approach(st.animTogMic, st.settings.enableMic ? 1.0f : 0.0f, 0.28f);
    approach(st.animTogCursor, st.settings.captureCursor ? 1.0f : 0.0f, 0.28f);
    approach(st.animTogOverlay, st.settings.showOverlay ? 1.0f : 0.0f, 0.28f);
    approach(st.animTogPostPopup, st.settings.postRecordPopup ? 1.0f : 0.0f, 0.28f);
    approach(st.animTogBeep, st.settings.audioCue ? 1.0f : 0.0f, 0.28f);
    approach(st.animTogHide, st.settings.minimizeOnRecord ? 1.0f : 0.0f, 0.28f);
    approach(st.animTogSepTracks, st.settings.separateAudioTracks ? 1.0f : 0.0f, 0.28f);
    approach(st.animTogPtt, st.settings.pushToTalk ? 1.0f : 0.0f, 0.28f);
    if (st.activeTab == 1) {
        approach(st.animClipsScroll, static_cast<float>(st.clipsScrollOffset), 0.30f);
    }

    const bool recVis = st.engine.IsRecording() && !st.engine.IsPaused();
    if (recVis) {
        st.sysPeakHold = std::max(st.sysPeak, std::max(0.0f, st.sysPeakHold - 0.008f));
        st.micPeakHold = std::max(st.micPeak, std::max(0.0f, st.micPeakHold - 0.008f));
        moving = true;
    } else if (st.sysPeakHold > 0.001f || st.micPeakHold > 0.001f) {
        st.sysPeakHold = std::max(0.0f, st.sysPeakHold - 0.03f);
        st.micPeakHold = std::max(0.0f, st.micPeakHold - 0.03f);
        moving = true;
    }

    RequestRepaint(st);
    if (!moving) {
        StopUiAnimation(st);
    }
}

const wchar_t* CleanMicModeLabel(int mode) noexcept {
    if (mode <= 0) return L"Clean: Off";
    if (mode == 1) return L"Clean: Light";
    return L"Clean: Strong";
}

const wchar_t* MicBoostLabel(int boostDb) noexcept {
    if (boostDb >= 12) return L"+12 dB";
    if (boostDb >= 6) return L"+6 dB";
    return L"+0 dB";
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
                       : (codec == VideoCodec::AV1)  ? L"av1" : L"h264";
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
            if (!out.empty() && !lastSep) { out.push_back(L'_'); lastSep = true; }
            continue;
        }
        out.push_back(ch);
        lastSep = false;
        if (out.size() >= 32) break;
    }
    while (!out.empty() && (out.back() == L'_' || out.back() == L'.' || out.back() == L'-')) out.pop_back();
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

bool ContainsCaseInsensitive(const std::wstring& hay, const std::wstring& needle) {
    if (needle.empty()) return true;
    auto it = std::search(
        hay.begin(), hay.end(), needle.begin(), needle.end(),
        [](wchar_t a, wchar_t b) { return std::towlower(a) == std::towlower(b); });
    return it != hay.end();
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


std::wstring GetThumbCacheDir() {
    static const std::wstring dir = []() -> std::wstring {
        PWSTR localApp = nullptr;
        std::wstring base;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &localApp)) && localApp) {
            base = std::wstring(localApp) + L"\\RecBai";
            CoTaskMemFree(localApp);
            CreateDirectoryW(base.c_str(), nullptr);
            std::wstring thumbs = base + L"\\thumbs";
            CreateDirectoryW(thumbs.c_str(), nullptr);
            return thumbs;
        }
        return {};
    }();
    return dir;
}

std::wstring GetThumbCacheFilePath(const std::wstring& clipFullPath) {
    const std::wstring dir = GetThumbCacheDir();
    if (dir.empty()) return {};
    uint64_t h = 14695981039346656037ULL;
    for (wchar_t ch : clipFullPath) {
        const wchar_t lc = static_cast<wchar_t>(std::towlower(ch));
        h ^= static_cast<uint64_t>(lc);
        h *= 1099511628211ULL;
    }
    wchar_t hex[32]{};
    std::swprintf(hex, 32, L"%016llx.rbth", static_cast<unsigned long long>(h));
    return dir + L"\\" + hex;
}

struct DiskThumbHeader {
    uint32_t magic = 0x48544252u;  // "RBTH"
    uint32_t version = 1u;
    FILETIME writeTime{};
    double durationSec = 0.0;
    int32_t width = 0;
    int32_t height = 0;
};

bool LoadClipThumbFromDisk(const std::wstring& clipFullPath, const FILETIME& expectedFt, CachedClipThumb& out) {
    const std::wstring path = GetThumbCacheFilePath(clipFullPath);
    if (path.empty()) return false;
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) return false;
    DiskThumbHeader hdr{};
    in.read(reinterpret_cast<char*>(&hdr), sizeof(hdr));
    if (!in.good() || hdr.magic != 0x48544252u || hdr.version != 1u ||
        CompareFileTime(&hdr.writeTime, &expectedFt) != 0 ||
        hdr.width <= 0 || hdr.width > 512 || hdr.height <= 0 || hdr.height > 512) {
        return false;
    }
    const size_t bytes = static_cast<size_t>(hdr.width) * static_cast<size_t>(hdr.height) * 4u;
    out.bgra.resize(bytes);
    in.read(reinterpret_cast<char*>(out.bgra.data()), static_cast<std::streamsize>(bytes));
    if (!in.good()) {
        out.bgra.clear();
        return false;
    }
    out.writeTime = hdr.writeTime;
    out.durationSec = hdr.durationSec;
    out.durationText = ui::FormatDurationBadge(hdr.durationSec);
    out.width = hdr.width;
    out.height = hdr.height;
    return true;
}

void SaveClipThumbToDisk(const std::wstring& clipFullPath, const CachedClipThumb& cached) {
    if (cached.bgra.empty() || cached.width <= 0 || cached.height <= 0) return;
    const std::wstring path = GetThumbCacheFilePath(clipFullPath);
    if (path.empty()) return;
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) return;
    DiskThumbHeader hdr{};
    hdr.writeTime = cached.writeTime;
    hdr.durationSec = cached.durationSec;
    hdr.width = cached.width;
    hdr.height = cached.height;
    out.write(reinterpret_cast<const char*>(&hdr), sizeof(hdr));
    out.write(reinterpret_cast<const char*>(cached.bgra.data()),
              static_cast<std::streamsize>(cached.bgra.size()));
}

void DeleteClipThumbFromDisk(const std::wstring& clipFullPath) {
    const std::wstring path = GetThumbCacheFilePath(clipFullPath);
    if (!path.empty()) DeleteFileW(path.c_str());
}

void PruneDiskThumbCache(size_t maxFiles = 200) {
    const std::wstring dir = GetThumbCacheDir();
    if (dir.empty()) return;
    struct ThumbFile { std::wstring path; FILETIME ft; };
    std::vector<ThumbFile> files;
    WIN32_FIND_DATAW fd{};
    HANDLE hFind = FindFirstFileW((dir + L"\\*.rbth").c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) return;
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) continue;
        files.push_back(ThumbFile{dir + L"\\" + fd.cFileName, fd.ftLastWriteTime});
    } while (FindNextFileW(hFind, &fd));
    FindClose(hFind);
    if (files.size() <= maxFiles) return;
    std::sort(files.begin(), files.end(), [](const ThumbFile& a, const ThumbFile& b) {
        return CompareFileTime(&a.ft, &b.ft) < 0;
    });
    const size_t toRemove = files.size() - maxFiles;
    for (size_t i = 0; i < toRemove; ++i) {
        DeleteFileW(files[i].path.c_str());
    }
}

// ==================== ASYNC CLIP THUMBNAIL & DURATION WORKER ====================

void StopClipThumbWorker(UiState& st) {
    {
        std::lock_guard<std::mutex> lock(st.clipThumbMutex);
        st.clipThumbStop = true;
        st.clipThumbQueue.clear();
        st.clipThumbResults.clear();
    }
    st.clipThumbCv.notify_all();
    if (st.clipThumbThread.joinable()) {
        st.clipThumbThread.join();
    }
    std::lock_guard<std::mutex> lock(st.clipThumbMutex);
    st.clipThumbStop = false;
}

void EnsureClipThumbWorkerRunning(UiState& st) {
    if (st.clipThumbThread.joinable()) return;
    st.clipThumbStop = false;
    st.clipThumbThread = std::thread([&st]() {
        while (true) {
            std::wstring pathW;
            {
                std::unique_lock<std::mutex> lock(st.clipThumbMutex);
                st.clipThumbCv.wait(lock, [&]() {
                    return st.clipThumbStop || !st.clipThumbQueue.empty();
                });
                if (st.clipThumbStop) break;
                pathW = std::move(st.clipThumbQueue.front());
                st.clipThumbQueue.pop_front();
            }

            ClipThumbResult res{};
            res.fullPath = pathW;
            const std::string utf8 = ui::WideToUtf8(pathW);
            if (ExtractVideoThumbnailAndDuration(utf8, 128, 72, res.bgra, res.width, res.height, res.durationSec) ||
                res.durationSec > 0.05) {
                {
                    std::lock_guard<std::mutex> lock(st.clipThumbMutex);
                    if (st.clipThumbStop) break;
                    st.clipThumbResults.push_back(std::move(res));
                }
                if (st.hwnd && !st.shuttingDown.load(std::memory_order_acquire)) {
                    PostMessageW(st.hwnd, kWmClipThumbReady, 0, 0);
                }
            }
        }
    });
}

void SortClipsList(UiState& st) {
    const int mode = std::clamp(st.settings.clipsSortMode, 0, 2);
    std::stable_sort(st.clips.begin(), st.clips.end(), [mode](const ClipEntry& a, const ClipEntry& b) {
        if (mode == 1) {
            if (a.sizeBytes != b.sizeBytes) return a.sizeBytes > b.sizeBytes;
        } else if (mode == 2) {
            if (std::fabs(a.durationSec - b.durationSec) > 0.05) return a.durationSec > b.durationSec;
        }
        return CompareFileTime(&a.writeTime, &b.writeTime) > 0;
    });
}

void DrainClipThumbResults(UiState& st) {
    std::deque<ClipThumbResult> ready;
    {
        std::lock_guard<std::mutex> lock(st.clipThumbMutex);
        ready.swap(st.clipThumbResults);
    }
    bool changed = false;
    for (auto& res : ready) {
        for (auto& clip : st.clips) {
            if (clip.fullPath == res.fullPath) {
                if (res.durationSec > 0.05) {
                    clip.durationSec = res.durationSec;
                    clip.durationText = ui::FormatDurationBadge(res.durationSec);
                }
                if (!res.bgra.empty() && res.width > 0 && res.height > 0 && st.renderer.IsReady()) {
                    clip.thumbBmp = st.renderer.CreateBitmapFromBgra(
                        res.bgra.data(), static_cast<uint32_t>(res.width), static_cast<uint32_t>(res.height));
                }
                if (st.clipThumbCache.size() >= 96 && st.clipThumbCache.find(clip.fullPath) == st.clipThumbCache.end()) {
                    st.clipThumbCache.erase(st.clipThumbCache.begin());
                }
                CachedClipThumb cached{};
                cached.writeTime = clip.writeTime;
                cached.durationSec = clip.durationSec;
                cached.durationText = clip.durationText;
                cached.bgra = std::move(res.bgra);
                cached.width = res.width;
                cached.height = res.height;
                cached.bmp = clip.thumbBmp;
                SaveClipThumbToDisk(clip.fullPath, cached);
                st.clipThumbCache[clip.fullPath] = std::move(cached);
                changed = true;
                break;
            }
        }
    }
    if (changed) {
        if (st.settings.clipsSortMode == 2) SortClipsList(st);
        if (st.activeTab == 0 || st.activeTab == 1) RequestRepaint(st);
    }
}

void ClearClipThumbnails(UiState& st) {
    for (auto& clip : st.clips) {
        clip.thumbBmp.Reset();
    }
    for (auto& [path, cached] : st.clipThumbCache) {
        cached.bmp.Reset();
    }
}

void RefreshClipsList(UiState& st) {
    {
        std::lock_guard<std::mutex> lock(st.clipThumbMutex);
        st.clipThumbQueue.clear();
        st.clipThumbResults.clear();
    }
    st.clips.clear();

    const std::wstring dir = st.settings.outputDir.empty() ? GetDefaultVideosDir() : st.settings.outputDir;
    if (dir.empty()) return;

    const std::wstring search = (dir.back() == L'\\' || dir.back() == L'/') ? (dir + L"*") : (dir + L"\\*");
    WIN32_FIND_DATAW fd{};
    HANDLE hFind = FindFirstFileW(search.c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) {
        st.selectedClips.clear();
        return;
    }

    std::unordered_set<std::wstring> presentPaths;
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) continue;
        std::wstring fn(fd.cFileName);
        if (!ui::EndsWithInsensitiveW(fn, L".mp4") && !ui::EndsWithInsensitiveW(fn, L".mkv")) continue;

        ClipEntry entry{};
        entry.fileName = fn;
        entry.fullPath = (dir.back() == L'\\' || dir.back() == L'/') ? (dir + fn) : (dir + L"\\" + fn);
        entry.sizeBytes = (static_cast<uint64_t>(fd.nFileSizeHigh) << 32) | static_cast<uint64_t>(fd.nFileSizeLow);
        entry.writeTime = fd.ftLastWriteTime;
        presentPaths.insert(entry.fullPath);

        FILETIME localFt{};
        SYSTEMTIME sysT{};
        if (FileTimeToLocalFileTime(&fd.ftLastWriteTime, &localFt) && FileTimeToSystemTime(&localFt, &sysT)) {
            wchar_t dt[64]{};
            std::swprintf(dt, 64, L"%04u-%02u-%02u %02u:%02u", sysT.wYear, sysT.wMonth, sysT.wDay, sysT.wHour, sysT.wMinute);
            entry.dateText = dt;
        }

        auto cit = st.clipThumbCache.find(entry.fullPath);
        if (cit == st.clipThumbCache.end() || CompareFileTime(&cit->second.writeTime, &entry.writeTime) != 0) {
            CachedClipThumb diskCached{};
            if (LoadClipThumbFromDisk(entry.fullPath, entry.writeTime, diskCached)) {
                if (st.clipThumbCache.size() >= 96) st.clipThumbCache.erase(st.clipThumbCache.begin());
                auto [insIt, _] = st.clipThumbCache.insert_or_assign(entry.fullPath, std::move(diskCached));
                cit = insIt;
            }
        }
        if (cit != st.clipThumbCache.end() && CompareFileTime(&cit->second.writeTime, &entry.writeTime) == 0) {
            entry.durationSec = cit->second.durationSec;
            entry.durationText = cit->second.durationText;
            if (!cit->second.bmp && !cit->second.bgra.empty() && cit->second.width > 0 && cit->second.height > 0 && st.renderer.IsReady()) {
                cit->second.bmp = st.renderer.CreateBitmapFromBgra(
                    cit->second.bgra.data(), static_cast<uint32_t>(cit->second.width), static_cast<uint32_t>(cit->second.height));
            }
            entry.thumbBmp = cit->second.bmp;
        }

        st.clips.push_back(std::move(entry));
    } while (FindNextFileW(hFind, &fd) && st.clips.size() < 120);
    FindClose(hFind);

    // Prune deleted files from selection & cache
    for (auto it = st.selectedClips.begin(); it != st.selectedClips.end(); ) {
        if (presentPaths.find(*it) == presentPaths.end()) it = st.selectedClips.erase(it);
        else ++it;
    }
    for (auto it = st.clipThumbCache.begin(); it != st.clipThumbCache.end(); ) {
        if (presentPaths.find(it->first) == presentPaths.end()) it = st.clipThumbCache.erase(it);
        else ++it;
    }

    PruneDiskThumbCache(200);
    SortClipsList(st);
    st.clipsScrollOffset = 0;
    st.animClipsScroll = 0.0f;

    std::vector<std::wstring> toDecode;
    const size_t maxQueue = std::min<size_t>(st.clips.size(), 40);
    for (size_t i = 0; i < maxQueue; ++i) {
        if (!st.clips[i].thumbBmp && st.clips[i].durationSec <= 0.05) {
            toDecode.push_back(st.clips[i].fullPath);
        }
    }
    if (!toDecode.empty()) {
        EnsureClipThumbWorkerRunning(st);
        {
            std::lock_guard<std::mutex> lock(st.clipThumbMutex);
            for (auto& p : toDecode) st.clipThumbQueue.push_back(std::move(p));
        }
        st.clipThumbCv.notify_one();
    }
}

// ==================== HOTKEYS, TRAY & UPDATER ====================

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
                    if (isUp) { keyDownFlag = false; return; }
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
                if (!st.settings.pushToTalk) {
                    checkBinding(st.micMuteHotkeyRegistered, st.settings.hotkeyMicMuteMod, st.settings.hotkeyMicMute,
                                 st.micMuteFallbackDown, kHotkeyIdMicMute);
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
    st.micMuteFallbackDown = false;
}

bool RegisterConfiguredHotkeys(UiState& st) {
    UnregisterHotKey(st.hwnd, kHotkeyIdRecord);
    UnregisterHotKey(st.hwnd, kHotkeyIdPause);
    UnregisterHotKey(st.hwnd, kHotkeyIdMicMute);
    UnhookFallbackHotkeys(st);
    st.recordHotkeyRegistered = false;
    st.pauseHotkeyRegistered = false;
    st.micMuteHotkeyRegistered = false;
    if (st.listeningHotkey != 0) return true;

    auto tryRegister = [&](int id, UINT mod, UINT vk) -> bool {
        if (vk == VK_F12 && mod == 0) return false;
        return RegisterHotKey(st.hwnd, id, mod | MOD_NOREPEAT, vk) != 0;
    };

    st.recordHotkeyRegistered = tryRegister(kHotkeyIdRecord, st.settings.hotkeyRecordMod, st.settings.hotkeyRecord);
    const bool hasDistinctPause = (st.settings.hotkeyPause != st.settings.hotkeyRecord ||
                                   st.settings.hotkeyPauseMod != st.settings.hotkeyRecordMod);
    st.pauseHotkeyRegistered = hasDistinctPause
                                   ? tryRegister(kHotkeyIdPause, st.settings.hotkeyPauseMod, st.settings.hotkeyPause)
                                   : true;
    const bool hasDistinctMic = !st.settings.pushToTalk &&
        (st.settings.hotkeyMicMute != st.settings.hotkeyRecord || st.settings.hotkeyMicMuteMod != st.settings.hotkeyRecordMod) &&
        (st.settings.hotkeyMicMute != st.settings.hotkeyPause || st.settings.hotkeyMicMuteMod != st.settings.hotkeyPauseMod);
    st.micMuteHotkeyRegistered = hasDistinctMic
                                     ? tryRegister(kHotkeyIdMicMute, st.settings.hotkeyMicMuteMod, st.settings.hotkeyMicMute)
                                     : true;

    if (!st.recordHotkeyRegistered || !st.pauseHotkeyRegistered || !st.micMuteHotkeyRegistered) {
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
    for (int y = 7; y < sz; ++y) {
        for (int x = 7; x < sz; ++x) {
            const float dx = static_cast<float>(x) - 12.0f;
            const float dy = static_cast<float>(y) - 12.0f;
            const float d2 = dx * dx + dy * dy;
            if (d2 <= 16.0f) {
                const size_t idx = (static_cast<size_t>(y) * sz + static_cast<size_t>(x)) * 4;
                if (d2 <= 9.5f) {
                    px[idx + 0] = GetBValue(dotColor);
                    px[idx + 1] = GetGValue(dotColor);
                    px[idx + 2] = GetRValue(dotColor);
                    px[idx + 3] = 255;
                } else {
                    px[idx + 0] = 20; px[idx + 1] = 20; px[idx + 2] = 24; px[idx + 3] = 255;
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
    const std::wstring tip = L"RecBai - GPU Recorder (" +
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
        tip = L"RecBai - GPU Recorder (" + key + L")";
    } else if (paused) {
        st.trayIcon.hIcon = st.trayIconPause ? st.trayIconPause : st.trayIconIdle;
        tip = L"RecBai - PAUSED";
    } else {
        st.trayIcon.hIcon = st.trayIconRec ? st.trayIconRec : st.trayIconIdle;
        tip = L"RecBai - RECORDING (" + key + L" to stop)";
    }
    wcsncpy_s(st.trayIcon.szTip, tip.c_str(), _TRUNCATE);
    st.trayIcon.uFlags = NIF_ICON | NIF_TIP;
    Shell_NotifyIconW(NIM_MODIFY, &st.trayIcon);
}

void RemoveTrayIcon(UiState& st) {
    if (st.trayAdded) {
        Shell_NotifyIconW(NIM_DELETE, &st.trayIcon);
        st.trayAdded = false;
    }
}

void RecreateOverlayResources(UiState& st, UINT dpi) {
    dpi = (dpi > 0) ? dpi : 96u;
    if (st.logoIconLarge) { DestroyIcon(st.logoIconLarge); st.logoIconLarge = nullptr; }
    st.logoIconLarge = static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(101),
                                                     IMAGE_ICON, ui::S(32, dpi), ui::S(32, dpi), LR_DEFAULTCOLOR));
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
            const std::wstring verW = ui::Utf8ToWide(info.latestVersion);
            if (st.engine.IsRecording()) {
                {
                    std::lock_guard<std::mutex> lock(st.updateMutex);
                    st.pendingUpdateUrl = info.downloadUrl;
                    st.pendingUpdateVersion = info.latestVersion;
                }
                st.updateBusy.store(false, std::memory_order_release);
                PostUpdateStatus(st, L"Update v" + verW + L" ready - installs after recording stops.");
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
                PostUpdateStatus(st, L"Update v" + verW + L" ready - installs after recording stops.");
                return;
            } else {
                if (!st.shuttingDown.load(std::memory_order_acquire) && st.hwnd) {
                    PostMessageW(st.hwnd, kWmUpdateProgress, static_cast<WPARAM>(-1), 0);
                }
                if (manual) {
                    st.updateBusy.store(false, std::memory_order_release);
                    PostUpdateStatus(st, L"Update download failed: " + ui::Utf8ToWide(err));
                    return;
                }
            }
        } else if (manual) {
            st.updateBusy.store(false, std::memory_order_release);
            if (!info.error.empty()) PostUpdateStatus(st, L"Update check failed: " + ui::Utf8ToWide(info.error));
            else PostUpdateStatus(st, L"You are up to date (v" + ui::Utf8ToWide(kAppVersion) + L").");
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
        PostUpdateStatus(st, L"Downloading RecBai v" + ui::Utf8ToWide(ver) + L"...");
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
            PostUpdateStatus(st, L"Installing RecBai v" + ui::Utf8ToWide(ver) + L" and restarting...");
            if (!st.shuttingDown.load(std::memory_order_acquire)) {
                PostMessageW(st.hwnd, kWmApplyUpdateExit, 0, 0);
            }
        } else if (!st.shuttingDown.load(std::memory_order_acquire) && st.hwnd) {
            PostMessageW(st.hwnd, kWmUpdateProgress, static_cast<WPARAM>(-1), 0);
        }
        st.updateBusy.store(false, std::memory_order_release);
    });
}

// ==================== MULTI-MONITOR / CROSS-GPU LIVE PREVIEW ====================

void UpdateMainWindowCaptureExclusion(UiState& st) noexcept {
    if (!st.hwnd || !IsWindow(st.hwnd)) return;
    // Exclude RecBai's own UI from DWM capture in Active Game and Window modes so RecBai
    // never appears on top of the game in Live Preview or recorded videos.
    const bool exclude = (st.settings.captureMode != 0);
    ui::SetWindowCaptureExcluded(st.hwnd, exclude);
}

void StopLivePreview(UiState& st) {
    if (st.hwnd) KillTimer(st.hwnd, kPreviewTimerId);
    if (st.previewCapture) {
        st.previewCapture->ReleaseFrame();
        st.previewCapture.reset();
    }
    st.renderer.ClearPreviewFrame();
    st.previewCrossGpu.Reset();
    st.previewIsCrossGpu = false;
    st.previewedGameHwnd = nullptr;
    st.previewedGameFullscreen = false;
}

void StartLivePreview(UiState& st) {
    StopLivePreview(st);
    st.previewNotice.clear();
    UpdateMainWindowCaptureExclusion(st);

    if (!st.settings.livePreview || st.activeTab != 0 || st.engine.IsRecording() ||
        !st.hwnd || !IsWindowVisible(st.hwnd) || IsIconic(st.hwnd) || !st.renderer.IsReady()) {
        return;
    }

    D3DContext& uiGpu = st.renderer.Gpu();
    if (!uiGpu.Device()) {
        st.previewNotice = L"Preview unavailable (D3D11 not ready)";
        return;
    }

    // Isolate WGC Live Preview onto its own D3DContext so CreateFreeThreaded's background thread
    // never contends with D2dRenderer's Direct2D device on the UI thread.
    auto tryStartIsolatedWgcPreview = [&](HWND target) -> bool {
        if (!st.previewCrossGpu.Initialize(uiGpu.Info().adapterIndex)) {
            return false;
        }
        auto wgc = std::make_unique<WgcCapture>();
        if (wgc->InitializeForWindow(st.previewCrossGpu, target, st.settings.captureCursor, 15u)) {
            st.previewCapture = std::move(wgc);
            st.previewIsCrossGpu = true;
            return true;
        }
        st.previewCrossGpu.Reset();
        st.previewIsCrossGpu = false;
        return false;
    };

    HWND previewMonitorFallbackHwnd = nullptr;
    if (st.settings.captureMode == 1) {
        if (!st.detectedGameHwnd || !IsWindow(st.detectedGameHwnd)) {
            WindowInfo bestGame{};
            if (FindBestGameWindow(bestGame)) {
                st.detectedGameHwnd = bestGame.hwnd;
                st.detectedGameTitle = bestGame.title + (bestGame.isMinimized ? L" (Minimized)" : L"");
            } else {
                st.detectedGameHwnd = nullptr;
                st.detectedGameTitle.clear();
            }
        }
        HWND gameHwnd = st.detectedGameHwnd;
        st.previewedGameHwnd = gameHwnd;
        const bool isFsOrIconic = gameHwnd && IsWindow(gameHwnd) &&
                                  (IsIconic(gameHwnd) || IsWindowBorderlessFullscreen(gameHwnd));
        st.previewedGameFullscreen = isFsOrIconic;
        if (gameHwnd && IsWindow(gameHwnd) && IsWindowVisible(gameHwnd)) {
            if (!isFsOrIconic) {
                (void)tryStartIsolatedWgcPreview(gameHwnd);
            }
            if (!st.previewCapture) {
                previewMonitorFallbackHwnd = gameHwnd;
            }
        }
    } else if (st.settings.captureMode == 2) {
        if (st.windows.empty() || st.selectedWindowIdx < 0 ||
            static_cast<size_t>(st.selectedWindowIdx) >= st.windows.size()) {
            st.previewNotice = L"Select a window to preview";
            return;
        }
        HWND targetHwnd = st.windows[static_cast<size_t>(st.selectedWindowIdx)].hwnd;
        if (!targetHwnd || !IsWindow(targetHwnd) || !IsWindowVisible(targetHwnd)) {
            st.previewNotice = L"Selected window is closed - click Refresh";
            return;
        }
        if (!IsIconic(targetHwnd)) {
            (void)tryStartIsolatedWgcPreview(targetHwnd);
        }
        if (!st.previewCapture) {
            previewMonitorFallbackHwnd = targetHwnd;
        }
    }
    if (!st.previewCapture) {
        uint32_t outIdx = 0;
        D3DContext* capGpu = &uiGpu;
        int targetMonIdx = -1;
        if (st.settings.captureMode == 0 && !st.monitors.empty()) {
            targetMonIdx = std::clamp(st.settings.monitorIndex, 0, static_cast<int>(st.monitors.size() - 1));
        } else if (!st.monitors.empty() && (previewMonitorFallbackHwnd || (st.settings.captureMode == 1 && st.detectedGameHwnd && IsWindow(st.detectedGameHwnd)))) {
            HWND monHwnd = previewMonitorFallbackHwnd ? previewMonitorFallbackHwnd : st.detectedGameHwnd;
            HMONITOR hMon = MonitorFromWindow(monHwnd, MONITOR_DEFAULTTONEAREST);
            MONITORINFO mi{};
            mi.cbSize = sizeof(mi);
            if (hMon && GetMonitorInfoW(hMon, &mi)) {
                for (size_t i = 0; i < st.monitors.size(); ++i) {
                    if (st.monitors[i].desktopRect.left == mi.rcMonitor.left &&
                        st.monitors[i].desktopRect.top == mi.rcMonitor.top &&
                        st.monitors[i].desktopRect.right == mi.rcMonitor.right &&
                        st.monitors[i].desktopRect.bottom == mi.rcMonitor.bottom) {
                        targetMonIdx = static_cast<int>(i);
                        break;
                    }
                }
            }
        }
        if (targetMonIdx >= 0 && static_cast<size_t>(targetMonIdx) < st.monitors.size()) {
            const auto& m = st.monitors[static_cast<size_t>(targetMonIdx)];
            outIdx = m.outputIndex;
            if (m.adapterIndex != uiGpu.Info().adapterIndex) {
                if (st.previewCrossGpu.Initialize(m.adapterIndex)) {
                    capGpu = &st.previewCrossGpu;
                    st.previewIsCrossGpu = true;
                } else {
                    st.previewNotice = L"Secondary GPU preview failed to initialize";
                    return;
                }
            }
        }
        auto dxgi = std::make_unique<DxgiCapture>();
        if (!dxgi->Initialize(*capGpu, outIdx, st.settings.captureCursor)) {
            st.previewCrossGpu.Reset();
            st.previewIsCrossGpu = false;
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

    if (st.settings.captureMode == 1) {
        const ULONGLONG nowTick = GetTickCount64();
        if (nowTick - st.lastGameProbeTick >= 1000ULL) {
            st.lastGameProbeTick = nowTick;
            WindowInfo bestGame{};
            const bool found = FindBestGameWindow(bestGame);
            const HWND nextHwnd = found ? bestGame.hwnd : nullptr;
            const std::wstring nextTitle = found ? (bestGame.title + (bestGame.isMinimized ? L" (Minimized)" : L"")) : L"";
            const bool nextFs = nextHwnd && IsWindow(nextHwnd) &&
                                (IsIconic(nextHwnd) || IsWindowBorderlessFullscreen(nextHwnd));
            const bool titleChanged = (nextTitle != st.detectedGameTitle);
            st.detectedGameHwnd = nextHwnd;
            st.detectedGameTitle = nextTitle;
            if (nextHwnd != st.previewedGameHwnd || nextFs != st.previewedGameFullscreen) {
                StartLivePreview(st);
                RequestRepaint(st);
                return;
            }
            if (titleChanged) {
                RequestRepaint(st);
            }
        }
    }

    CapturedFrame frame{};
    const CaptureResult res = st.previewCapture->AcquireFrame(0, frame);
    if (res == CaptureResult::Frame && frame.texture) {
        bool updated = false;
        if (st.previewIsCrossGpu && st.previewCrossGpu.Device() && st.previewCrossGpu.ImmediateContext()) {
            updated = st.renderer.UpdatePreviewFrameCrossGpu(
                st.previewCrossGpu.Device(), st.previewCrossGpu.ImmediateContext(),
                frame.texture, frame.width, frame.height);
        } else {
            updated = st.renderer.UpdatePreviewFrame(frame.texture, frame.width, frame.height);
        }
        if (updated) RequestRepaint(st);
        st.previewCapture->ReleaseFrame();
    } else if (res == CaptureResult::AccessLost) {
        if (!st.previewCapture->Recreate()) {
            StopLivePreview(st);
            st.previewNotice = L"Preview paused (display mode changed)";
            RequestRepaint(st);
        }
    } else if (res == CaptureResult::Closed || res == CaptureResult::Error) {
        if (st.settings.captureMode == 1) {
            WindowInfo bestGame{};
            if (FindBestGameWindow(bestGame)) {
                st.detectedGameHwnd = bestGame.hwnd;
                st.detectedGameTitle = bestGame.title + (bestGame.isMinimized ? L" (Minimized)" : L"");
            } else {
                st.detectedGameHwnd = nullptr;
                st.detectedGameTitle.clear();
            }
            StartLivePreview(st);
            RequestRepaint(st);
        } else {
            StopLivePreview(st);
            st.previewNotice = L"Target window closed";
            RequestRepaint(st);
        }
    }
}

// ==================== SOURCES, TRIM STUDIO & RECORDING ====================

void OpenReviewTrimStudio(UiState& st, bool fromPostRecord) {
    if (st.engine.IsRecording() || st.trimStudio.IsBusy()) return;
    st.pendingPostRecordReview = false;

    auto postCb = [&st](TrimCallbackPayload p) {
        if (st.shuttingDown.load(std::memory_order_acquire)) return;
        {
            std::lock_guard<std::mutex> lock(st.trimCbMutex);
            st.trimCbQueue.push_back(std::move(p));
        }
        if (st.hwnd) PostMessageW(st.hwnd, kWmTrimCallback, 0, 0);
    };

    TrimStudioCallbacks cbs{};
    cbs.onStatus = [postCb](const std::wstring& text) {
        postCb(TrimCallbackPayload{0, {}, text, false});
    };
    cbs.onSaved = [postCb](const std::wstring& newPath, const std::wstring& banner, bool dbl) {
        postCb(TrimCallbackPayload{1, newPath, banner, dbl});
    };
    cbs.onDeleted = [postCb](const std::wstring& delPath) {
        postCb(TrimCallbackPayload{2, delPath, L"Recording deleted.", false});
    };

    st.trimStudio.Open(st.hwnd, st.renderer.Factory(), st.renderer.DWrite(), st.dpi,
                       st.lastSavedPath, fromPostRecord, std::move(cbs));
}

void QueueOrShowPostRecordReview(UiState& st) {
    if (!st.settings.postRecordPopup || st.lastSavedPath.empty()) return;
    const bool recBaiFocused =
        IsWindowVisible(st.hwnd) && !IsIconic(st.hwnd) && (GetForegroundWindow() == st.hwnd);
    if (recBaiFocused) {
        OpenReviewTrimStudio(st, true);
    } else {
        st.pendingPostRecordReview = true;
    }
}

void RefreshCodecSupport(UiState& st) {
    if (st.renderer.Gpu().Device()) {
        st.av1Supported = IsHardwareCodecSupported(
            st.renderer.Gpu(), VideoCodec::AV1, st.settings.preferredGpuIndex);
    } else {
        st.av1Supported = false;
    }
    LogLine("INFO", "Codec capability probe: AV1=%s (adapter=%d).",
            st.av1Supported ? "supported" : "unavailable",
            st.settings.preferredGpuIndex);
    if (!st.av1Supported && st.settings.codec == 2) {
        st.settings.codec = 0;  // Fall back to HEVC when AV1 is unsupported
        st.outputPathText = MakeTimestampedPath(
            st.settings.outputDir, L"RecBai", st.settings.outputFormat, CodecIndexToEnum(st.settings.codec));
        SaveAppSettings(st.settings);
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
    if (st.gpus.size() > 1) std::swprintf(buf, 256, L"%ls  \u2022  %ls  \u21C4", info.name.c_str(), tag);
    else std::swprintf(buf, 256, L"%ls  \u2022  %ls", info.name.c_str(), tag);
    st.gpuPillText = buf;
}

void PopulateSourcesAndDevices(UiState& st, bool includeAudioDevices) {
    st.monitors = D3DContext::ListDisplayMonitors();
    st.settings.monitorIndex = st.monitors.empty()
                                   ? 0
                                   : std::clamp(st.settings.monitorIndex, 0, static_cast<int>(st.monitors.size() - 1));

    HWND prevWin = (st.selectedWindowIdx >= 0 && static_cast<size_t>(st.selectedWindowIdx) < st.windows.size())
                       ? st.windows[static_cast<size_t>(st.selectedWindowIdx)].hwnd : nullptr;
    st.windows.clear();
    for (auto& w : ListCapturableWindows(true)) {
        if (w.hwnd != st.hwnd) st.windows.push_back(std::move(w));
    }
    st.selectedWindowIdx = 0;
    if (prevWin) {
        for (size_t i = 0; i < st.windows.size(); ++i) {
            if (st.windows[i].hwnd == prevWin) { st.selectedWindowIdx = static_cast<int>(i); break; }
        }
    }

    WindowInfo bestGame{};
    if (FindBestGameWindow(bestGame)) {
        st.detectedGameHwnd = bestGame.hwnd;
        st.detectedGameTitle = bestGame.title + (bestGame.isMinimized ? L" (Minimized)" : L"");
    } else {
        st.detectedGameHwnd = nullptr;
        st.detectedGameTitle.clear();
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
        if (!st.detectedGameTitle.empty()) {
            return L"Detected: " + st.detectedGameTitle;
        }
        return L"Auto-detecting active game window";
    }
    if (!st.windows.empty() && st.selectedWindowIdx >= 0 &&
        static_cast<size_t>(st.selectedWindowIdx) < st.windows.size()) {
        const auto& w = st.windows[static_cast<size_t>(st.selectedWindowIdx)];
        return w.isMinimized ? (w.title + L" (Minimized)") : w.title;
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
        st.telemetryText = L"Ready  \u2022  Press " +
                           FormatHotkey(st.settings.hotkeyRecordMod, st.settings.hotkeyRecord) + L" to record";
    }
}

void FinalizeStoppedSession(UiState& st, const RecorderStats& stats, bool alwaysBeep) {
    KillTimer(st.hwnd, kStatsTimerId);
    st.statusOverlay.Hide();
    st.wasRecording = false;
    if (!st.activeRecordingPath.empty()) {
        if (stats.bytesWritten > 0) st.lastSavedPath = st.activeRecordingPath;
        st.activeRecordingPath.clear();
    }
    UpdateTrayIconState(st, false, false);
    if (alwaysBeep || stats.bytesWritten > 0) {
        ui::PlayCueBeepAsync(st.settings.audioCue, 520, 90);
    }
    st.sysPeak = 0.0f;
    st.micPeak = 0.0f;
    st.sysPeakHold = 0.0f;
    st.micPeakHold = 0.0f;
    st.timerText = L"00:00:00";

    wchar_t msg[256]{};
    std::swprintf(msg, 256, L"%ls  \u2022  %.2f MB  \u2022  Drops: %llu",
                  stats.statusText.c_str(),
                  static_cast<double>(stats.bytesWritten) / (1024.0 * 1024.0),
                  static_cast<unsigned long long>(stats.videoDrops));
    st.telemetryText = msg;
    st.statusText = msg;
    st.outputPathText = MakeTimestampedPath(
        st.settings.outputDir, L"RecBai", st.settings.outputFormat, CodecIndexToEnum(st.settings.codec));
    UpdateStorageFreeText(st);
    if (st.autoMinimizedForRec) {
        st.autoMinimizedForRec = false;
        ShowWindow(st.hwnd, SW_RESTORE);
    }
    RefreshClipsList(st);
    RestartLivePreviewIfEnabled(st);
    if (stats.bytesWritten > 0) QueueOrShowPostRecordReview(st);
    ApplyPendingUpdateIfAny(st);
    RequestRepaint(st);
}

void ToggleRecording(UiState& st) {
    st.dropdown.Close();
    if (st.listeningHotkey != 0) {
        st.listeningHotkey = 0;
        RegisterConfiguredHotkeys(st);
    }

    if (st.engine.IsRecording()) {
        st.engine.Stop();
        FinalizeStoppedSession(st, st.engine.GetStats(), true);
        return;
    }

    SaveAppSettings(st.settings);

    RecorderConfig cfg{};
    HWND detectedGameForSession = nullptr;
    if (st.settings.captureMode == 1) {
        cfg.mode = CaptureMode::Game;
        WindowInfo bestGame{};
        if (FindBestGameWindow(bestGame)) {
            detectedGameForSession = bestGame.hwnd;
            st.detectedGameHwnd = bestGame.hwnd;
            st.detectedGameTitle = bestGame.title + (bestGame.isMinimized ? L" (Minimized)" : L"");
        }
    } else if (st.settings.captureMode == 2) {
        cfg.mode = CaptureMode::Window;
        if (st.selectedWindowIdx >= 0 && static_cast<size_t>(st.selectedWindowIdx) < st.windows.size()) {
            HWND itemHwnd = st.windows[static_cast<size_t>(st.selectedWindowIdx)].hwnd;
            if (itemHwnd && IsWindow(itemHwnd) && IsWindowVisible(itemHwnd)) {
                cfg.targetWindow = itemHwnd;
            } else {
                cfg.targetWindow = FindWindowByTitleSubstring(st.windows[static_cast<size_t>(st.selectedWindowIdx)].title);
            }
        }
        if (!cfg.targetWindow) {
            SetUiStatus(st, L"Selected window closed - click Refresh.");
            return;
        }
        if (IsIconic(cfg.targetWindow)) {
            ShowWindowAsync(cfg.targetWindow, SW_RESTORE);
            for (int wait = 0; wait < 10 && IsIconic(cfg.targetWindow); ++wait) {
                Sleep(20);
            }
            // If UIPI/anti-cheat prevents restoring an elevated window (e.g. Valorant or Admin Discord),
            // RecorderEngine will automatically capture its monitor with GPU window cropping.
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
                          : (detectedGameForSession ? detectedGameForSession : GetForegroundWindow());
        if (monRef == st.hwnd) monRef = nullptr;
        HMONITOR hMon = monRef ? MonitorFromWindow(monRef, MONITOR_DEFAULTTONEAREST)
                               : MonitorFromWindow(st.hwnd, MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (hMon && GetMonitorInfoW(hMon, &mi)) {
            st.activeMonitorRect = mi.rcMonitor;
            if (cfg.mode == CaptureMode::Game) {
                if (st.monitors.empty()) st.monitors = D3DContext::ListDisplayMonitors();
                for (const auto& m : st.monitors) {
                    if (m.desktopRect.left == mi.rcMonitor.left &&
                        m.desktopRect.top == mi.rcMonitor.top &&
                        m.desktopRect.right == mi.rcMonitor.right &&
                        m.desktopRect.bottom == mi.rcMonitor.bottom) {
                        cfg.displayAdapterIndex = static_cast<int>(m.adapterIndex);
                        cfg.monitorIndex = m.outputIndex;
                        break;
                    }
                }
            }
        } else {
            st.activeMonitorRect = RECT{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
        }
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
    else if (cfg.mode == CaptureMode::Game) {
        autoPrefix = ExtractWindowPrefix(detectedGameForSession ? detectedGameForSession : GetForegroundWindow());
    }

    const size_t outSlash = outW.find_last_of(L"\\/");
    const std::wstring curFileName = (outSlash != std::wstring::npos) ? outW.substr(outSlash + 1) : outW;
    if (outW.empty() || curFileName.rfind(L"RecBai_", 0) == 0) {
        const std::wstring dir = st.settings.outputDir.empty() ? GetDefaultVideosDir() : st.settings.outputDir;
        outW = MakeTimestampedPath(dir, autoPrefix.c_str(), st.settings.outputFormat, cfg.codec);
        st.outputPathText = outW;
    }

    cfg.enableSystemAudio = (st.settings.audioQualityPreset > 0);
    cfg.enableMic = st.settings.enableMic;
    cfg.separateAudioTracks = st.settings.separateAudioTracks;
    cfg.startMicMuted = st.settings.enableMic && st.settings.pushToTalk;
    cfg.cleanMicMode = st.settings.cleanMicMode;
    cfg.micBoostDb = st.settings.micBoostDb;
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
    cfg.outputPath = ui::WideToUtf8(outW);

    StopLivePreview(st);
    UpdateMainWindowCaptureExclusion(st);
    ui::PlayCueBeepSync(st.settings.audioCue, 880, 75);

    if (st.engine.Start(cfg)) {
        st.pendingPostRecordReview = false;
        st.trimStudio.Close();
        st.activeRecordingPath = outW;
        st.wasRecording = true;
        UpdateTrayIconState(st, true, false);
        SetTimer(st.hwnd, kStatsTimerId, 100, nullptr);
        st.timerText = L"00:00:00";
        st.telemetryText = L"Starting capture...";
        st.statusText = L"Recording in progress...";
        st.statusOverlay.ShowOrUpdate(st.settings.showOverlay, st.activeMonitorRect, st.dpi,
                                      st.renderer.Factory(), st.renderer.DWrite(),
                                      st.settings.overlayCorner, L"REC 00:00", theme::kAccentRedHi, true,
                                      cfg.startMicMuted);
        StartUiAnimation(st);
        RequestRepaint(st);

        if (st.settings.minimizeOnRecord && IsWindowVisible(st.hwnd)) {
            st.autoMinimizedForRec = true;
            StopUiAnimation(st);
            ClearClipThumbnails(st);
            st.renderer.SuspendForHidden();
            ShowWindow(st.hwnd, SW_HIDE);
        }
    } else {
        RestartLivePreviewIfEnabled(st);
    }
}

void HandleMicMuteToggle(UiState& st) {
    if (!st.engine.IsRecording() || !st.settings.enableMic || st.settings.pushToTalk) return;
    const bool nextMuted = !st.engine.IsMicMuted();
    st.engine.SetMicMuted(nextMuted);
    ui::PlayCueBeepAsync(st.settings.audioCue, nextMuted ? 440 : 680, 45);
    SetUiStatus(st, nextMuted ? L"Microphone muted." : L"Microphone live.");
}

bool IsPushToTalkHeld(const UiState& st) noexcept {
    if ((GetAsyncKeyState(static_cast<int>(st.settings.hotkeyMicMute)) & 0x8000) == 0) return false;
    const UINT m = st.settings.hotkeyMicMuteMod;
    if ((m & MOD_CONTROL) && (GetAsyncKeyState(VK_CONTROL) & 0x8000) == 0) return false;
    if ((m & MOD_ALT) && (GetAsyncKeyState(VK_MENU) & 0x8000) == 0) return false;
    if ((m & MOD_SHIFT) && (GetAsyncKeyState(VK_SHIFT) & 0x8000) == 0) return false;
    return true;
}

void HandlePauseToggle(UiState& st) {
    if (!st.engine.IsRecording()) return;
    if (st.engine.IsPaused()) {
        ui::PlayCueBeepSync(st.settings.audioCue, 780, 60);
        const bool nowPaused = st.engine.TogglePause();
        UpdateTrayIconState(st, true, nowPaused);
        StartUiAnimation(st);
    } else {
        const bool nowPaused = st.engine.TogglePause();
        ui::PlayCueBeepAsync(st.settings.audioCue, 620, 60, false, 25);
        UpdateTrayIconState(st, true, nowPaused);
    }
    RequestRepaint(st);
}

void PickSaveFolder(UiState& st) {
    const std::wstring curDir = st.settings.outputDir.empty() ? GetDefaultVideosDir() : st.settings.outputDir;
    std::wstring chosenDir;
    if (ui::PickOutputFolderDialog(st.hwnd, curDir, chosenDir)) {
        st.settings.outputDir = chosenDir;
        st.outputPathText = MakeTimestampedPath(
            chosenDir, L"RecBai", st.settings.outputFormat, CodecIndexToEnum(st.settings.codec));
        SaveAppSettings(st.settings);
        UpdateStorageFreeText(st);
        RefreshClipsList(st);
        SetUiStatus(st, L"Save folder set to " + chosenDir);
    }
}

void OpenVideosFolder(const UiState& st) {
    std::wstring dir = ExtractDirectory(st.outputPathText);
    if (dir.empty()) dir = st.settings.outputDir.empty() ? GetDefaultVideosDir() : st.settings.outputDir;
    CreateDirectoryW(dir.c_str(), nullptr);
    ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

// ==================== DIRECT2D FLUENT LAYOUT, FOCUS & HIT-TESTING ====================

void ComputeLayout(UiState& st) {
    UiLayout& L = st.layout;
    L.ResetPreservingCapacity();

    const float W = std::max(kMinDipWidth, st.renderer.DipWidth());
    const float H = std::max(kMinDipHeight, st.renderer.DipHeight());
    const float hdrH = 50.0f;
    const float navT = 58.0f;
    const float navH = 32.0f;
    const float footerH = 22.0f;
    const float pad = 20.0f;

    // 1. Minimal Top Header Bar (Logo + Version on Left | GPU + Update + Window Controls on Right)
    L.logoRc = D2D1::RectF(pad, 11.0f, pad + 108.0f, 39.0f);
    L.verRc = D2D1::RectF(L.logoRc.right + 4.0f, 15.0f, L.logoRc.right + 56.0f, 35.0f);

    L.closeBtnRc = D2D1::RectF(W - pad - 28.0f, 12.0f, W - pad, 38.0f);
    L.minBtnRc = D2D1::RectF(L.closeBtnRc.left - 34.0f, 12.0f, L.closeBtnRc.left - 6.0f, 38.0f);
    L.updateBtnRc = D2D1::RectF(L.minBtnRc.left - 66.0f, 12.0f, L.minBtnRc.left - 8.0f, 38.0f);

    float gpuRight = L.updateBtnRc.left - 8.0f;
    if (st.updateProgress >= 0) {
        L.progressBarRc = D2D1::RectF(L.updateBtnRc.left - 64.0f, 20.0f, L.updateBtnRc.left - 8.0f, 30.0f);
        gpuRight = L.progressBarRc.left - 8.0f;
    }
    const float gpuW = std::clamp(W * 0.24f, 150.0f, 224.0f);
    L.gpuPillRc = D2D1::RectF(gpuRight - gpuW, 13.0f, gpuRight, 37.0f);

    // 2. Centered Segmented Navigation Pill (Record | Library | Settings) + Right Status Pill
    const float tabW = 86.0f;
    const float tabGroupW = tabW * 3.0f + 6.0f;
    const float tabGroupL = std::max(pad, (W - tabGroupW) * 0.5f);
    L.tabGroupRc = D2D1::RectF(tabGroupL, navT, tabGroupL + tabGroupW, navT + navH);
    L.navRecordRc = D2D1::RectF(tabGroupL + 3.0f, navT + 3.0f, tabGroupL + 3.0f + tabW, navT + navH - 3.0f);
    L.navClipsRc = D2D1::RectF(L.navRecordRc.right, navT + 3.0f, L.navRecordRc.right + tabW, navT + navH - 3.0f);
    L.navSettingsRc = D2D1::RectF(L.navClipsRc.right, navT + 3.0f, L.navClipsRc.right + tabW, navT + navH - 3.0f);

    const float statusMaxW = std::max(150.0f, (W - pad) - (L.tabGroupRc.right + 12.0f));
    const float statusW = std::min(248.0f, statusMaxW);
    L.statusPillRc = D2D1::RectF(W - pad - statusW, navT + 2.0f, W - pad, navT + navH - 2.0f);

    // 3. Subtle Footer Strip
    L.footerRc = D2D1::RectF(0.0f, H - footerH, W, H);
    L.statusTextRc = D2D1::RectF(pad, H - footerH, W - 260.0f, H);
    L.footerRightRc = D2D1::RectF(W - 254.0f, H - footerH, W - pad, H);

    const float contentL = pad;
    const float contentR = W - pad;
    const float contentW = contentR - contentL;
    const float contentT = navT + navH + 10.0f;
    const float contentB = H - footerH - 10.0f;

    if (st.activeTab == 0) {
        // ===== CONCEPT 1: THE MINIMALIST SINGLE-ACTION STUDIO =====
        const float recentH = 122.0f;
        const float recentT = contentB - recentH;
        const float pillsH = 40.0f;
        const float pillsB = recentT - 12.0f;
        const float pillsT = pillsB - pillsH;
        const float heroT = contentT;
        const float heroB = pillsT - 10.0f;
        const float heroH = heroB - heroT;

        L.heroCardRc = D2D1::RectF(contentL, heroT, contentR, heroB);

        // Centered 3-segment Mode Switcher inside top of Hero Card
        const float modeSegW = 104.0f;
        const float modeGroupW = modeSegW * 3.0f + 6.0f;
        const float modeGroupL = contentL + (contentW - modeGroupW) * 0.5f;
        const float modeT = heroT + 14.0f;
        L.modeGroupRc = D2D1::RectF(modeGroupL, modeT, modeGroupL + modeGroupW, modeT + 30.0f);
        L.modeGameRc = D2D1::RectF(modeGroupL + 3.0f, modeT + 3.0f, modeGroupL + 3.0f + modeSegW, modeT + 27.0f);
        L.modeScreenRc = D2D1::RectF(L.modeGameRc.right, modeT + 3.0f, L.modeGameRc.right + modeSegW, modeT + 27.0f);
        L.modeWindowRc = D2D1::RectF(L.modeScreenRc.right, modeT + 3.0f, L.modeScreenRc.right + modeSegW, modeT + 27.0f);

        // Subtle Target Selector Row directly under Mode Switcher
        const float tgtW = std::min(306.0f, contentW - 80.0f);
        const float tgtL = contentL + (contentW - (tgtW + 30.0f)) * 0.5f;
        const float tgtT = L.modeGroupRc.bottom + 8.0f;
        L.targetDropRc = D2D1::RectF(tgtL, tgtT, tgtL + tgtW, tgtT + 24.0f);
        L.refreshTargetRc = D2D1::RectF(L.targetDropRc.right + 6.0f, tgtT, L.targetDropRc.right + 30.0f, tgtT + 24.0f);

        // Centerpiece Tactile Circular Red REC Button
        L.recRadius = (heroH < 282.0f) ? 42.0f : 47.0f;
        const float availTop = L.targetDropRc.bottom + 4.0f;
        const float availBot = heroB - 50.0f;
        L.recCenter = D2D1::Point2F(contentL + contentW * 0.5f, availTop + (availBot - availTop) * 0.5f);
        const float hitR = L.recRadius + 10.0f;
        L.recordBtnRc = D2D1::RectF(L.recCenter.x - hitR, L.recCenter.y - hitR,
                                    L.recCenter.x + hitR, L.recCenter.y + hitR);

        // Compact Pause Pill neatly to the right of the REC button while recording
        L.pauseBtnRc = D2D1::RectF(L.recCenter.x + L.recRadius + 24.0f, L.recCenter.y - 17.0f,
                                   L.recCenter.x + L.recRadius + 106.0f, L.recCenter.y + 17.0f);

        L.heroTitleRc = D2D1::RectF(contentL + 24.0f, L.recCenter.y + L.recRadius + 11.0f,
                                    contentR - 24.0f, L.recCenter.y + L.recRadius + 31.0f);
        L.heroSubRc = D2D1::RectF(contentL + 24.0f, L.heroTitleRc.bottom + 1.0f,
                                  contentR - 24.0f, L.heroTitleRc.bottom + 18.0f);

        // 4 Flat Quick-Toggle Pills below Hero Card
        const float pGap = 8.0f;
        const float pillW = (contentW - pGap * 3.0f) / 4.0f;
        L.quickMicRc = D2D1::RectF(contentL, pillsT, contentL + pillW, pillsB);
        L.quickGameAudioRc = D2D1::RectF(L.quickMicRc.right + pGap, pillsT, L.quickMicRc.right + pGap + pillW, pillsB);
        L.quickPreviewRc = D2D1::RectF(L.quickGameAudioRc.right + pGap, pillsT, L.quickGameAudioRc.right + pGap + pillW, pillsB);
        L.quickQualityRc = D2D1::RectF(L.quickPreviewRc.right + pGap, pillsT, contentR, pillsB);

        // Recent Captures Shelf at Bottom
        L.recentHeaderRc = D2D1::RectF(contentL, recentT, contentL + 180.0f, recentT + 22.0f);
        L.recentShowAllRc = D2D1::RectF(contentR - 92.0f, recentT, contentR, recentT + 22.0f);
        const float rcTop = recentT + 28.0f;
        const float rcGap = 10.0f;
        const float rcW = (contentW - rcGap * 2.0f) / 3.0f;
        for (int i = 0; i < 3; ++i) {
            const float x0 = contentL + static_cast<float>(i) * (rcW + rcGap);
            L.recentCardRc[i] = D2D1::RectF(x0, rcTop, x0 + rcW, contentB);
        }
    } else if (st.activeTab == 1) {
        // ===== LIBRARY (CLIPS) TAB =====
        L.clipsCardRc = D2D1::RectF(contentL, contentT, contentR, contentB);
        L.clipsOpenDirRc = D2D1::RectF(contentR - 74.0f, contentT + 12.0f, contentR - 14.0f, contentT + 38.0f);
        L.clipsRefreshRc = D2D1::RectF(L.clipsOpenDirRc.left - 64.0f, contentT + 12.0f, L.clipsOpenDirRc.left - 6.0f, contentT + 38.0f);
        L.clipsSortRc = D2D1::RectF(L.clipsRefreshRc.left - 96.0f, contentT + 12.0f, L.clipsRefreshRc.left - 6.0f, contentT + 38.0f);
        float rightEdge = L.clipsSortRc.left - 6.0f;
        if (!st.selectedClips.empty()) {
            L.clipsBulkDelRc = D2D1::RectF(rightEdge - 82.0f, contentT + 12.0f, rightEdge, contentT + 38.0f);
            rightEdge = L.clipsBulkDelRc.left - 6.0f;
        }
        L.clipsSelectAllRc = D2D1::RectF(rightEdge - 58.0f, contentT + 12.0f, rightEdge, contentT + 38.0f);
        const float searchL = std::max(contentL + 126.0f, L.clipsSelectAllRc.left - 220.0f);
        L.clipsSearchRc = D2D1::RectF(searchL, contentT + 12.0f, L.clipsSelectAllRc.left - 6.0f, contentT + 38.0f);
        L.clipsListRc = D2D1::RectF(contentL + 14.0f, contentT + 48.0f, contentR - 14.0f, contentB - 14.0f);

        L.filteredClipIndices.clear();
        for (size_t i = 0; i < st.clips.size(); ++i) {
            if (ContainsCaseInsensitive(st.clips[i].fileName, st.clipsSearchQuery)) {
                L.filteredClipIndices.push_back(static_cast<int>(i));
            }
        }

        const float rowH = 58.0f;
        const float listH = std::max(58.0f, L.clipsListRc.bottom - L.clipsListRc.top);
        const int visible = std::max(1, static_cast<int>(listH / rowH));
        L.clipsVisibleRows = visible;
        const bool hasScroll = static_cast<int>(L.filteredClipIndices.size()) > visible;
        const float rowRight = hasScroll ? (L.clipsListRc.right - 10.0f) : L.clipsListRc.right;
        const int maxScroll = std::max(0, static_cast<int>(L.filteredClipIndices.size()) - visible);
        st.clipsScrollOffset = std::clamp(st.clipsScrollOffset, 0, maxScroll);
        st.animClipsScroll = std::clamp(st.animClipsScroll, 0.0f, static_cast<float>(maxScroll));

        L.clipRows.clear();
        const int baseRow = std::clamp(static_cast<int>(std::floor(st.animClipsScroll)), 0, maxScroll);
        const float fracOffset = (st.animClipsScroll - static_cast<float>(baseRow)) * rowH;
        for (int r = 0; r <= visible; ++r) {
            const int fIdx = baseRow + r;
            if (fIdx >= static_cast<int>(L.filteredClipIndices.size())) break;
            const float y0 = L.clipsListRc.top + static_cast<float>(r) * rowH - fracOffset;
            if (y0 + rowH < L.clipsListRc.top + 4.0f || y0 > L.clipsListRc.bottom - 4.0f) continue;
            ClipRowHit hit{};
            hit.clipIndex = L.filteredClipIndices[static_cast<size_t>(fIdx)];
            hit.rowRc = D2D1::RectF(L.clipsListRc.left, y0 + 2.0f, rowRight, y0 + rowH - 2.0f);
            const float chkCy = (hit.rowRc.top + hit.rowRc.bottom) * 0.5f;
            hit.checkRc = D2D1::RectF(hit.rowRc.left + 8.0f, chkCy - 8.0f, hit.rowRc.left + 24.0f, chkCy + 8.0f);
            hit.thumbRc = D2D1::RectF(hit.checkRc.right + 8.0f, hit.rowRc.top + 5.0f, hit.checkRc.right + 86.0f, hit.rowRc.bottom - 5.0f);
            hit.delRc = D2D1::RectF(hit.rowRc.right - 64.0f, hit.rowRc.top + 13.0f, hit.rowRc.right - 8.0f, hit.rowRc.bottom - 13.0f);
            hit.trimRc = D2D1::RectF(hit.delRc.left - 62.0f, hit.rowRc.top + 13.0f, hit.delRc.left - 6.0f, hit.rowRc.bottom - 13.0f);
            hit.playRc = D2D1::RectF(hit.trimRc.left - 60.0f, hit.rowRc.top + 13.0f, hit.trimRc.left - 6.0f, hit.rowRc.bottom - 13.0f);
            L.clipRows.push_back(hit);
        }
    } else {
        // ===== SETTINGS TAB (3 Clean Sub-Tabs: Video & Output | Audio | General) =====
        const float subH = 30.0f;
        const float subW = 112.0f;
        L.setSubGroupRc = D2D1::RectF(contentL, contentT, contentL + subW * 3.0f + 6.0f, contentT + subH);
        L.setSubVideoRc = D2D1::RectF(contentL + 3.0f, contentT + 3.0f, contentL + 3.0f + subW, contentT + subH - 3.0f);
        L.setSubAudioRc = D2D1::RectF(L.setSubVideoRc.right, contentT + 3.0f, L.setSubVideoRc.right + subW, contentT + subH - 3.0f);
        L.setSubGeneralRc = D2D1::RectF(L.setSubAudioRc.right, contentT + 3.0f, L.setSubAudioRc.right + subW, contentT + subH - 3.0f);
        L.storageRc = D2D1::RectF(L.setSubGroupRc.right + 12.0f, contentT, contentR, contentT + subH);

        const float bodyT = contentT + subH + 10.0f;
        const float bodyH = std::max(260.0f, contentB - bodyT);
        const float colGap = 12.0f;
        const float halfW = (contentW - colGap) * 0.5f;
        const float leftR = contentL + halfW;
        const float rightL = leftR + colGap;

        if (st.settingsSubTab == 0) {
            // Sub-tab 0: Video & Output
            L.videoCardRc = D2D1::RectF(contentL, bodyT, leftR, contentB);
            L.autoCardRc = D2D1::RectF(rightL, bodyT, contentR, contentB);

            const float vL = L.videoCardRc.left + 16.0f;
            const float vR = L.videoCardRc.right - 16.0f;
            const float vCtrlL = vL + 72.0f;
            float vy = L.videoCardRc.top + 42.0f;

            const float cW = ((vR - vCtrlL) - 12.0f) / 3.0f;
            for (int i = 0; i < 3; ++i) {
                const float x0 = vCtrlL + static_cast<float>(i) * (cW + 6.0f);
                L.codecRc[i] = D2D1::RectF(x0, vy, x0 + cW, vy + 28.0f);
            }
            vy += 42.0f;
            L.formatMkvRc = D2D1::RectF(vR - 54.0f, vy, vR, vy + 28.0f);
            L.formatMp4Rc = D2D1::RectF(L.formatMkvRc.left - 58.0f, vy, L.formatMkvRc.left - 6.0f, vy + 28.0f);
            L.sizeDropRc = D2D1::RectF(vCtrlL, vy, L.formatMp4Rc.left - 8.0f, vy + 28.0f);
            vy += 42.0f;

            const float fW = ((vR - vCtrlL) - 18.0f) / 4.0f;
            for (int i = 0; i < 8; ++i) {
                const int row = i / 4;
                const int col = i % 4;
                const float x0 = vCtrlL + static_cast<float>(col) * (fW + 6.0f);
                const float y0 = vy + static_cast<float>(row) * 32.0f;
                L.fpsRc[i] = D2D1::RectF(x0, y0, x0 + fW, y0 + 26.0f);
            }
            vy += 76.0f;
            L.qualReadoutRc = D2D1::RectF(vR - 86.0f, vy, vR, vy + 26.0f);
            L.qualPresetDropRc = D2D1::RectF(vCtrlL, vy, L.qualReadoutRc.left - 8.0f, vy + 26.0f);
            vy += 34.0f;
            L.qualSliderRc = D2D1::RectF(vCtrlL, vy, vR, vy + 20.0f);

            const float aL = L.autoCardRc.left + 16.0f;
            const float aR = L.autoCardRc.right - 16.0f;
            float ay = L.autoCardRc.top + 42.0f;
            L.autoStopDropRc = D2D1::RectF(aL + 84.0f, ay, aR, ay + 28.0f);
            ay += 54.0f;
            L.setSavePathRc = D2D1::RectF(aL, ay, aR, ay + 30.0f);
            ay += 40.0f;
            L.setBrowseRc = D2D1::RectF(aL, ay, aL + 126.0f, ay + 30.0f);
            L.setOpenDirRc = D2D1::RectF(L.setBrowseRc.right + 8.0f, ay, L.setBrowseRc.right + 128.0f, ay + 30.0f);
        } else if (st.settingsSubTab == 1) {
            // Sub-tab 1: Audio Mixer & Multi-Track
            const float chanH = std::min(220.0f, bodyH - 122.0f);
            L.gamePanelRc = D2D1::RectF(contentL, bodyT, leftR, bodyT + chanH);
            L.micPanelRc = D2D1::RectF(rightL, bodyT, contentR, bodyT + chanH);
            L.audioOptsCardRc = D2D1::RectF(contentL, L.gamePanelRc.bottom + 12.0f, contentR, contentB);

            const float gL = L.gamePanelRc.left + 16.0f;
            const float gR = L.gamePanelRc.right - 16.0f;
            float gy = L.gamePanelRc.top + 16.0f;
            L.audioQualDropRc = D2D1::RectF(gR - 126.0f, gy, gR, gy + 26.0f);
            gy += 40.0f;
            L.sysDevDropRc = D2D1::RectF(gL, gy, gR, gy + 28.0f);
            gy += 44.0f;
            L.sysVolValRc = D2D1::RectF(gR - 42.0f, gy, gR, gy + 20.0f);
            L.sysVolSliderRc = D2D1::RectF(gL + 44.0f, gy, L.sysVolValRc.left - 6.0f, gy + 20.0f);
            gy += 32.0f;
            L.sysVuRc = D2D1::RectF(gL, gy, gR, gy + 9.0f);

            const float mL = L.micPanelRc.left + 16.0f;
            const float mR = L.micPanelRc.right - 16.0f;
            float my = L.micPanelRc.top + 16.0f;
            L.micToggleRc = D2D1::RectF(mL + 46.0f, my + 4.0f, mL + 80.0f, my + 22.0f);
            L.micBoostRc = D2D1::RectF(mR - 54.0f, my, mR, my + 26.0f);
            L.cleanMicModeRc = D2D1::RectF(L.micToggleRc.right + 8.0f, my, L.micBoostRc.left - 6.0f, my + 26.0f);
            my += 40.0f;
            L.micDevDropRc = D2D1::RectF(mL, my, mR, my + 28.0f);
            my += 44.0f;
            L.micVolValRc = D2D1::RectF(mR - 42.0f, my, mR, my + 20.0f);
            L.micVolSliderRc = D2D1::RectF(mL + 44.0f, my, L.micVolValRc.left - 6.0f, my + 20.0f);
            my += 32.0f;
            L.micVuRc = D2D1::RectF(mL, my, mR, my + 9.0f);

            const float oR = L.audioOptsCardRc.right - 16.0f;
            const float optStep = std::clamp((L.audioOptsCardRc.bottom - L.audioOptsCardRc.top - 32.0f) * 0.5f, 36.0f, 48.0f);
            float oy = L.audioOptsCardRc.top + 22.0f;
            L.setSepTracksTogRc = D2D1::RectF(oR - 38.0f, oy, oR, oy + 18.0f);
            oy += optStep;
            L.setPttTogRc = D2D1::RectF(oR - 38.0f, oy, oR, oy + 18.0f);
        } else {
            // Sub-tab 2: Hotkeys, Preferences & About
            L.setHotkeysCardRc = D2D1::RectF(contentL, bodyT, leftR, bodyT + 158.0f);
            L.setAboutCardRc = D2D1::RectF(contentL, L.setHotkeysCardRc.bottom + 10.0f, leftR, contentB);
            L.setPrefsCardRc = D2D1::RectF(rightL, bodyT, contentR, contentB);

            const float hR = L.setHotkeysCardRc.right - 16.0f;
            L.setHkRecRc = D2D1::RectF(hR - 122.0f, L.setHotkeysCardRc.top + 36.0f, hR, L.setHotkeysCardRc.top + 62.0f);
            L.setHkPauseRc = D2D1::RectF(hR - 122.0f, L.setHotkeysCardRc.top + 72.0f, hR, L.setHotkeysCardRc.top + 98.0f);
            L.setHkMicRc = D2D1::RectF(hR - 122.0f, L.setHotkeysCardRc.top + 108.0f, hR, L.setHotkeysCardRc.top + 134.0f);

            const float aL = L.setAboutCardRc.left + 16.0f;
            const float aB = L.setAboutCardRc.bottom - 16.0f;
            L.setCheckUpdRc = D2D1::RectF(aL, aB - 30.0f, aL + 118.0f, aB);
            L.setWhatsNewRc = D2D1::RectF(L.setCheckUpdRc.right + 8.0f, aB - 30.0f, L.setCheckUpdRc.right + 100.0f, aB);
            L.setAboutRc = D2D1::RectF(L.setWhatsNewRc.right + 8.0f, aB - 30.0f, std::min(L.setAboutCardRc.right - 16.0f, L.setWhatsNewRc.right + 78.0f), aB);

            const float pR = L.setPrefsCardRc.right - 16.0f;
            float py = L.setPrefsCardRc.top + 40.0f;
            const float step = std::clamp((bodyH - 56.0f) / 6.0f, 44.0f, 58.0f);
            L.setCursorTogRc = D2D1::RectF(pR - 38.0f, py, pR, py + 18.0f); py += step;
            L.setBeepTogRc = D2D1::RectF(pR - 38.0f, py, pR, py + 18.0f); py += step;
            L.setHideTogRc = D2D1::RectF(pR - 38.0f, py, pR, py + 18.0f); py += step;
            L.setOverlayTogRc = D2D1::RectF(pR - 38.0f, py, pR, py + 18.0f);
            L.setOverlayCornerRc = D2D1::RectF(L.setOverlayTogRc.left - 88.0f, py - 2.0f, L.setOverlayTogRc.left - 8.0f, py + 20.0f); py += step;
            L.setPostPopupTogRc = D2D1::RectF(pR - 38.0f, py, pR, py + 18.0f); py += step;
            L.setPreviewTogRc = D2D1::RectF(pR - 38.0f, py, pR, py + 18.0f);
        }
    }
    (void)hdrH;
}

bool GetRectForHit(const UiState& st, HitId id, D2D1_RECT_F& outRc, float& outRad) noexcept {
    const UiLayout& L = st.layout;
    outRad = 7.0f;
    switch (id) {
        case HitId::Logo:
        case HitId::SetAboutBtn:
            st.infoDialog.ShowAbout(st.hwnd, st.renderer.Factory(), st.renderer.DWrite(), st.dpi, st.logoIconLarge,
                                    [&st]() {
                                        st.infoDialog.ShowWhatsNew(st.hwnd, st.renderer.Factory(), st.renderer.DWrite(), st.dpi, st.logoIconLarge);
                                    });
            return;
        case HitId::VerBadge:
        case HitId::SetWhatsNewBtn:
            st.infoDialog.ShowWhatsNew(st.hwnd, st.renderer.Factory(), st.renderer.DWrite(), st.dpi, st.logoIconLarge);
            return;
        case HitId::GpuPill:
            if (rec) return;
            if (st.gpus.size() > 1) {
                st.selectedGpuListIdx = (st.selectedGpuListIdx + 1) % st.gpus.size();
                const auto& sel = st.gpus[st.selectedGpuListIdx];
                st.settings.preferredGpuIndex = static_cast<int>(sel.adapterIndex);
                UpdateGpuPillText(st);
                RefreshCodecSupport(st);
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
            StopUiAnimation(st);
            ClearClipThumbnails(st);
            st.renderer.SuspendForHidden();
            ShowWindow(st.hwnd, SW_HIDE);
            return;
        case HitId::CloseBtn:
            PostMessageW(st.hwnd, WM_CLOSE, 0, 0);
            return;
        case HitId::NavRecord:   SwitchActiveTab(st, 0); return;
        case HitId::NavClips:    SwitchActiveTab(st, 1); return;
        case HitId::NavSettings: SwitchActiveTab(st, 2); return;
        case HitId::RecentShowAllBtn: SwitchActiveTab(st, 1); return;
        case HitId::RecentCard0:
        case HitId::RecentCard1:
        case HitId::RecentCard2: {
            if (rec) return;
            const size_t idx = static_cast<size_t>(static_cast<int>(id) - static_cast<int>(HitId::RecentCard0));
            if (idx < st.clips.size()) {
                st.lastSavedPath = st.clips[idx].fullPath;
                OpenReviewTrimStudio(st, false);
            }
            return;
        }
        case HitId::SetSubVideo:
        case HitId::SetSubAudio:
        case HitId::SetSubGeneral: {
            const int sub = (id == HitId::SetSubVideo) ? 0 : (id == HitId::SetSubAudio ? 1 : 2);
            if (st.settingsSubTab != sub) {
                st.dropdown.Close();
                st.settingsSubTab = sub;
                st.focusedHit = HitId::None;
                StartUiAnimation(st);
                RequestRepaint(st);
            }
            return;
        }
        case HitId::ModeScreen:
        case HitId::ModeGame:
        case HitId::ModeWindow: {
            if (rec) return;
            const int m = (id == HitId::ModeScreen) ? 0 : (id == HitId::ModeGame ? 1 : 2);
            if (st.settings.captureMode != m) {
                st.settings.captureMode = m;
                UpdateMainWindowCaptureExclusion(st);
                PopulateSourcesAndDevices(st, false);
                SaveAppSettings(st.settings);
                StartUiAnimation(st);
                RestartLivePreviewIfEnabled(st);
            }
            return;
        }
        case HitId::RefreshTargetBtn:
            if (!rec) {
                PopulateSourcesAndDevices(st, true);
                RestartLivePreviewIfEnabled(st);
                SetUiStatus(st, st.settings.captureMode == 1 && !st.detectedGameTitle.empty()
                                    ? (L"Detected game: " + st.detectedGameTitle)
                                    : L"Refreshed sources and audio devices.");
            }
            return;
        case HitId::TargetDrop: case HitId::SizeDrop: case HitId::QualPresetDrop:
        case HitId::AudioQualDrop: case HitId::SysDevDrop: case HitId::MicDevDrop: case HitId::AutoStopDrop:
            OpenControlDropdown(st, id);
            return;
        case HitId::QuickPreviewPill:
        case HitId::SetPreviewToggle:
            if (rec) return;
            st.settings.livePreview = !st.settings.livePreview;
            SaveAppSettings(st.settings);
            StartUiAnimation(st);
            RestartLivePreviewIfEnabled(st);
            return;
        case HitId::QuickGameAudioPill:
            if (rec) return;
            if (st.settings.audioQualityPreset > 0) {
                st.lastAudioPreset = st.settings.audioQualityPreset;
                st.settings.audioQualityPreset = 0;
                SetUiStatus(st, L"Game Audio muted.");
            } else {
                st.settings.audioQualityPreset = std::clamp(st.lastAudioPreset, 1, 4);
                SetUiStatus(st, L"Game Audio enabled.");
            }
            SaveAppSettings(st.settings);
            RequestRepaint(st);
            return;
        case HitId::QuickQualityPill:
            if (rec) return;
            st.settingsSubTab = 0;
            SwitchActiveTab(st, 2);
            return;
        case HitId::RecordBtn:
            ToggleRecording(st);
            return;
        case HitId::PauseBtn:
            HandlePauseToggle(st);
            return;
        case HitId::SetOpenDirBtn:
        case HitId::ClipsOpenDirBtn:
            OpenVideosFolder(st);
            return;
        case HitId::SetBrowseBtn:
            if (!rec) PickSaveFolder(st);
            return;
        case HitId::CodecHevc:
        case HitId::CodecH264:
        case HitId::CodecAv1:
            if (rec || (id == HitId::CodecAv1 && !st.av1Supported)) return;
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
        case HitId::QuickMicPill:
        case HitId::MicToggle:
            if (rec) {
                HandleMicMuteToggle(st);
                return;
            }
            st.settings.enableMic = !st.settings.enableMic;
            SaveAppSettings(st.settings);
            StartUiAnimation(st);
            SetUiStatus(st, st.settings.enableMic ? L"Microphone enabled." : L"Microphone disabled.");
            return;
        case HitId::CleanMicModeBtn:
            if (rec || !st.settings.enableMic) return;
            st.settings.cleanMicMode = (st.settings.cleanMicMode + 1) % 3;
            SaveAppSettings(st.settings);
            SetUiStatus(st, std::wstring(CleanMicModeLabel(st.settings.cleanMicMode)) + L".");
            return;
        case HitId::MicBoostBtn:
            if (rec || !st.settings.enableMic) return;
            st.settings.micBoostDb = (st.settings.micBoostDb == 0) ? 6 : (st.settings.micBoostDb == 6 ? 12 : 0);
            SaveAppSettings(st.settings);
            SetUiStatus(st, L"Mic Boost set to " + std::wstring(MicBoostLabel(st.settings.micBoostDb)) + L".");
            return;
        case HitId::SetCursorToggle:
            if (rec) return;
            st.settings.captureCursor = !st.settings.captureCursor;
            SaveAppSettings(st.settings);
            StartUiAnimation(st);
            RestartLivePreviewIfEnabled(st);
            return;
        case HitId::SetBeepToggle:
            if (rec) return;
            st.settings.audioCue = !st.settings.audioCue;
            SaveAppSettings(st.settings);
            StartUiAnimation(st);
            RequestRepaint(st);
            return;
        case HitId::SetHideToggle:
            if (rec) return;
            st.settings.minimizeOnRecord = !st.settings.minimizeOnRecord;
            SaveAppSettings(st.settings);
            StartUiAnimation(st);
            RequestRepaint(st);
            return;
        case HitId::SetOverlayToggle:
            if (rec) return;
            st.settings.showOverlay = !st.settings.showOverlay;
            SaveAppSettings(st.settings);
            StartUiAnimation(st);
            RequestRepaint(st);
            return;
        case HitId::SetOverlayCornerBtn:
            if (rec || !st.settings.showOverlay) return;
            st.settings.overlayCorner = (st.settings.overlayCorner + 1) % 4;
            SaveAppSettings(st.settings);
            SetUiStatus(st, L"Overlay corner set to " + std::wstring(OverlayCornerFullLabel(st.settings.overlayCorner)) + L".");
            return;
        case HitId::SetPostPopupToggle:
            if (rec) return;
            st.settings.postRecordPopup = !st.settings.postRecordPopup;
            SaveAppSettings(st.settings);
            StartUiAnimation(st);
            RequestRepaint(st);
            return;
        case HitId::SetSepTracksToggle:
            if (rec) return;
            st.settings.separateAudioTracks = !st.settings.separateAudioTracks;
            SaveAppSettings(st.settings);
            StartUiAnimation(st);
            SetUiStatus(st, st.settings.separateAudioTracks ? L"Separate Game & Mic tracks enabled." : L"Single mixed audio track enabled.");
            return;
        case HitId::SetPttToggle:
            if (rec) return;
            st.settings.pushToTalk = !st.settings.pushToTalk;
            SaveAppSettings(st.settings);
            RegisterConfiguredHotkeys(st);
            StartUiAnimation(st);
            SetUiStatus(st, st.settings.pushToTalk ? L"Push-to-Talk enabled (hold Mic Hotkey to speak)." : L"Mic Hotkey set to Toggle Mute.");
            return;
        case HitId::SetHkRecBtn:
        case HitId::SetHkPauseBtn:
        case HitId::SetHkMicBtn: {
            if (rec) return;
            const int target = (id == HitId::SetHkRecBtn) ? 1 : (id == HitId::SetHkPauseBtn ? 2 : 3);
            st.listeningHotkey = (st.listeningHotkey == target) ? 0 : target;
            RegisterConfiguredHotkeys(st);
            SetUiStatus(st, st.listeningHotkey != 0
                                ? L"Press any key (or Ctrl/Alt/Shift + key)... Esc to cancel."
                                : L"Hotkey unchanged.");
            return;
        }
        case HitId::ClipsSearchBox:
            st.clipsSearchFocused = true;
            RequestRepaint(st);
            return;
        case HitId::ClipsSortBtn:
            st.settings.clipsSortMode = (st.settings.clipsSortMode + 1) % 3;
            SaveAppSettings(st.settings);
            SortClipsList(st);
            st.clipsScrollOffset = 0;
            st.animClipsScroll = 0.0f;
            SetUiStatus(st, std::wstring(ClipsSortLabel(st.settings.clipsSortMode)) + L".");
            return;
        case HitId::ClipsSelectAllBtn: {
            if (st.layout.filteredClipIndices.empty()) return;
            const bool allSel = std::all_of(st.layout.filteredClipIndices.begin(), st.layout.filteredClipIndices.end(), [&](int idx) {
                return st.selectedClips.find(st.clips[static_cast<size_t>(idx)].fullPath) != st.selectedClips.end();
            });
            if (allSel) {
                for (int idx : st.layout.filteredClipIndices) st.selectedClips.erase(st.clips[static_cast<size_t>(idx)].fullPath);
            } else {
                for (int idx : st.layout.filteredClipIndices) st.selectedClips.insert(st.clips[static_cast<size_t>(idx)].fullPath);
            }
            RequestRepaint(st);
            return;
        }
        case HitId::ClipsBulkDeleteBtn: {
            if (rec || st.selectedClips.empty()) return;
            int deleted = 0;
            int failed = 0;
            std::vector<std::wstring> toDelete(st.selectedClips.begin(), st.selectedClips.end());
            for (const auto& p : toDelete) {
                if (DeleteFileW(p.c_str())) {
                    if (st.lastSavedPath == p) st.lastSavedPath.clear();
                    st.selectedClips.erase(p);
                    st.clipThumbCache.erase(p);
                    DeleteClipThumbFromDisk(p);
                    ++deleted;
                } else {
                    ++failed;
                }
            }
            RefreshClipsList(st);
            UpdateStorageFreeText(st);
            wchar_t msg[128]{};
            if (failed == 0) std::swprintf(msg, 128, L"Deleted %d clip%ls.", deleted, deleted == 1 ? L"" : L"s");
            else std::swprintf(msg, 128, L"Deleted %d clip%ls (%d in use).", deleted, deleted == 1 ? L"" : L"s", failed);
            SetUiStatus(st, msg);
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
    RecreateOverlayResources(st, st.dpi);

    const int physW = ui::DipToPx(static_cast<float>(st.logicalW), st.dpi);
    const int physH = ui::DipToPx(static_cast<float>(st.logicalH), st.dpi);
    int initX = (GetSystemMetrics(SM_CXSCREEN) - physW) / 2;
    int initY = (GetSystemMetrics(SM_CYSCREEN) - physH) / 2;
    ui::ClampPopupToWorkArea(initX, initY, physW, physH, nullptr);
    SetWindowPos(st.hwnd, nullptr, initX, initY, physW, physH, SWP_NOZORDER | SWP_NOACTIVATE);
    st.usesDwmCorners = ui::ApplyWindowRounding(st.hwnd, physW, physH, st.dpi);
    UpdateMainWindowCaptureExclusion(st);

    st.renderer.Initialize(st.hwnd, static_cast<uint32_t>(physW), static_cast<uint32_t>(physH), st.dpi);
    if (st.logoIconLarge) st.renderer.LoadAppLogoIcon(st.logoIconLarge);

    st.gpus = D3DContext::ListHardwareAdapters();
    st.selectedGpuListIdx = 0;
    if (!st.gpus.empty()) {
        bool foundSaved = false;
        if (st.settings.preferredGpuIndex >= 0) {
            for (size_t i = 0; i < st.gpus.size(); ++i) {
                if (static_cast<int>(st.gpus[i].adapterIndex) == st.settings.preferredGpuIndex) {
                    st.selectedGpuListIdx = i; foundSaved = true; break;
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
    RefreshCodecSupport(st);
    if (st.settings.videoQualityPreset < 4) ApplyVideoQualityPreset(st, st.settings.videoQualityPreset);

    st.outputPathText = MakeTimestampedPath(
        st.settings.outputDir, L"RecBai", st.settings.outputFormat, CodecIndexToEnum(st.settings.codec));

    if (st.settings.audioQualityPreset > 0) {
        st.lastAudioPreset = st.settings.audioQualityPreset;
    }
    PopulateSourcesAndDevices(st, true);
    RefreshClipsList(st);
    UpdateStorageFreeText(st);
    RefreshIdleTelemetry(st);
    SyncAnimationTargetsImmediate(st);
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
            ui::ApplyDarkTitleBarAndMica(hwnd);
            InitializeUiState(*st);
            AddTrayIcon(*st);
            StartUpdateCheck(*st, false);
            return 0;
        }
        case WM_NCCALCSIZE:
            if (wParam == TRUE) return 0;
            break;
        case WM_NCPAINT:
            if (st && !st->usesDwmCorners) return 0;
            break;
        case WM_NCACTIVATE:
            if (st && !st->usesDwmCorners) return TRUE;
            break;
        case WM_DPICHANGED: {
            if (st) {
                const UINT newDpi = HIWORD(wParam);
                const auto* suggested = reinterpret_cast<const RECT*>(lParam);
                if (newDpi > 0 && newDpi != st->dpi) {
                    st->dpi = newDpi;
                    RecreateOverlayResources(*st, newDpi);
                }
                const int targetW = ui::DipToPx(static_cast<float>(st->logicalW), st->dpi);
                const int targetH = ui::DipToPx(static_cast<float>(st->logicalH), st->dpi);
                const int x = suggested ? suggested->left : 0;
                const int y = suggested ? suggested->top : 0;
                const UINT flags = (suggested ? 0u : SWP_NOMOVE) | SWP_NOZORDER | SWP_NOACTIVATE;
                st->handlingDpiChange = true;
                SetWindowPos(hwnd, nullptr, x, y, targetW, targetH, flags);
                st->handlingDpiChange = false;
                st->usesDwmCorners = ui::ApplyWindowRounding(hwnd, targetW, targetH, st->dpi);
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
                mmi->ptMinTrackSize.x = ui::DipToPx(kMinDipWidth, dpi);
                mmi->ptMinTrackSize.y = ui::DipToPx(kMinDipHeight, dpi);
                mmi->ptMaxTrackSize.x = ui::DipToPx(1440.0f, dpi);
                mmi->ptMaxTrackSize.y = ui::DipToPx(960.0f, dpi);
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
            const int b = ui::S(kResizeBorderDip, dpi);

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
                const float dx = ui::PxToDip(pt.x, dpi);
                const float dy = ui::PxToDip(pt.y, dpi);
                if (dy >= 0.0f && dy < 50.0f) {
                    int dummyRow = -1, dummyAct = 0;
                    if (HitTest(*st, dx, dy, dummyRow, dummyAct) == HitId::None) return HTCAPTION;
                }
            }
            return HTCLIENT;
        }
        case WM_ENTERSIZEMOVE:
            if (st) st->dropdown.Close();
            return 0;
        case WM_EXITSIZEMOVE: {
            if (st) {
                RECT cr{};
                GetClientRect(hwnd, &cr);
                st->logicalW = std::clamp(static_cast<int>(std::lround(ui::PxToDip(cr.right - cr.left, st->dpi))),
                                          static_cast<int>(kMinDipWidth), 1440);
                st->logicalH = std::clamp(static_cast<int>(std::lround(ui::PxToDip(cr.bottom - cr.top, st->dpi))),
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
                if (st->hoveredHit == HitId::ClipsSearchBox) {
                    SetCursor(LoadCursorW(nullptr, IDC_IBEAM));
                    return TRUE;
                }
                const bool clipInteractive = (st->hoveredClipAction == 1 || st->hoveredClipAction == 4) ||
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
                const float dx = ui::PxToDip(static_cast<short>(LOWORD(lParam)), st->dpi);
                const float dy = ui::PxToDip(static_cast<short>(HIWORD(lParam)), st->dpi);
                if (st->draggingSlider != HitId::None) {
                    UpdateSliderFromDipX(*st, st->draggingSlider, dx);
                    return 0;
                }
                int cRow = -1, cAct = 0;
                const HitId h = HitTest(*st, dx, dy, cRow, cAct);
                if (h != st->hoveredHit || cRow != st->hoveredClipRow || cAct != st->hoveredClipAction) {
                    if (h == HitId::RecordBtn || st->hoveredHit == HitId::RecordBtn) StartUiAnimation(*st);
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
                const int maxScroll = std::max(0, static_cast<int>(st->layout.filteredClipIndices.size()) - st->layout.clipsVisibleRows);
                st->clipsScrollOffset = std::clamp(st->clipsScrollOffset + ((delta > 0) ? -2 : 2), 0, maxScroll);
                StartUiAnimation(*st);
                RequestRepaint(*st);
            }
            return 0;
        }
        case WM_LBUTTONDOWN: {
            if (st) {
                st->keyboardFocusVisible = false;
                const float dx = ui::PxToDip(static_cast<short>(LOWORD(lParam)), st->dpi);
                const float dy = ui::PxToDip(static_cast<short>(HIWORD(lParam)), st->dpi);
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
                const float dx = ui::PxToDip(static_cast<short>(LOWORD(lParam)), st->dpi);
                const float dy = ui::PxToDip(static_cast<short>(HIWORD(lParam)), st->dpi);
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
                    if (h != HitId::ClipsSearchBox) st->clipsSearchFocused = false;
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
        case WM_KEYDOWN: {
            if (!st || st->listeningHotkey != 0) break;
            const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;

            if (ctrl && (wParam == '1' || wParam == '2' || wParam == '3')) {
                SwitchActiveTab(*st, static_cast<int>(wParam - '1'));
                return 0;
            }
            if (wParam == VK_ESCAPE) {
                if (st->clipsSearchFocused) {
                    if (!st->clipsSearchQuery.empty()) {
                        st->clipsSearchQuery.clear();
                        st->clipsScrollOffset = 0;
                        st->animClipsScroll = 0.0f;
                    } else {
                        st->clipsSearchFocused = false;
                    }
                    RequestRepaint(*st);
                    return 0;
                }
                if (st->keyboardFocusVisible) {
                    st->keyboardFocusVisible = false;
                    st->focusedHit = HitId::None;
                    RequestRepaint(*st);
                    return 0;
                }
            }
            if (wParam == VK_TAB) {
                const auto order = GetFocusableOrder(*st);
                if (!order.empty()) {
                    size_t nextIdx = 0;
                    auto it = std::find(order.begin(), order.end(), st->focusedHit);
                    if (it != order.end()) {
                        const size_t cur = static_cast<size_t>(std::distance(order.begin(), it));
                        nextIdx = shift ? ((cur + order.size() - 1) % order.size()) : ((cur + 1) % order.size());
                    } else if (shift) {
                        nextIdx = order.size() - 1;
                    }
                    st->focusedHit = order[nextIdx];
                    st->keyboardFocusVisible = true;
                    st->clipsSearchFocused = (st->focusedHit == HitId::ClipsSearchBox);
                    RequestRepaint(*st);
                }
                return 0;
            }
            if (st->keyboardFocusVisible && st->focusedHit != HitId::None) {
                if ((wParam == VK_LEFT || wParam == VK_RIGHT) &&
                    (st->focusedHit == HitId::QualSlider || st->focusedHit == HitId::SysVolSlider || st->focusedHit == HitId::MicVolSlider)) {
                    StepFocusedSlider(*st, (wParam == VK_RIGHT) ? 5 : -5);
                    return 0;
                }
                if ((wParam == VK_RETURN || (wParam == VK_SPACE && !st->clipsSearchFocused)) &&
                    st->focusedHit != HitId::ClipsSearchBox) {
                    HandleClick(*st, st->focusedHit, -1, 0);
                    return 0;
                }
            }
            break;
        }
        case WM_CHAR: {
            if (st && st->activeTab == 1 && st->clipsSearchFocused) {
                const wchar_t ch = static_cast<wchar_t>(wParam);
                if (ch == L'\b') {
                    if (!st->clipsSearchQuery.empty()) {
                        st->clipsSearchQuery.pop_back();
                        st->clipsScrollOffset = 0;
                        st->animClipsScroll = 0.0f;
                        RequestRepaint(*st);
                    }
                } else if (ch >= 32 && st->clipsSearchQuery.size() < 48) {
                    st->clipsSearchQuery.push_back(ch);
                    st->clipsScrollOffset = 0;
                    st->animClipsScroll = 0.0f;
                    RequestRepaint(*st);
                }
                return 0;
            }
            break;
        }
        case WM_HOTKEY: {
            if (!st || st->listeningHotkey != 0) break;
            const int hkId = static_cast<int>(wParam);
            if (hkId == kHotkeyIdRecord) ToggleRecording(*st);
            else if (hkId == kHotkeyIdPause) HandlePauseToggle(*st);
            else if (hkId == kHotkeyIdMicMute) HandleMicMuteToggle(*st);
            return 0;
        }
        case kWmUpdateStatus: {
            if (st) {
                if (wParam == 0 && !st->engine.IsRecording()) {
                    std::lock_guard<std::mutex> lock(st->updateMutex);
                    st->statusText = st->updateBanner;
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
        case kWmClipThumbReady: {
            if (st) DrainClipThumbResults(*st);
            return 0;
        }
        case kWmTrimCallback: {
            if (st) {
                std::deque<TrimCallbackPayload> items;
                {
                    std::lock_guard<std::mutex> lock(st->trimCbMutex);
                    items.swap(st->trimCbQueue);
                }
                for (const auto& it : items) {
                    if (it.kind == 1) {
                        st->lastSavedPath = it.path;
                        ui::PlayCueBeepAsync(st->settings.audioCue, 760, 70, it.doubleBeep);
                        RefreshClipsList(*st);
                        UpdateStorageFreeText(*st);
                        SetUiStatus(*st, it.text);
                    } else if (it.kind == 2) {
                        if (st->lastSavedPath == it.path) st->lastSavedPath.clear();
                        RefreshClipsList(*st);
                        UpdateStorageFreeText(*st);
                        SetUiStatus(*st, it.text);
                    } else {
                        SetUiStatus(*st, it.text);
                    }
                }
            }
            return 0;
        }
        case kWmApplyUpdateExit:
            if (st && !st->engine.IsRecording()) PostMessageW(hwnd, WM_CLOSE, 0, 0);
            return 0;
        case WM_TIMER: {
            if (!st) break;
            if (wParam == kAnimTimerId) {
                TickUiAnimation(*st);
                return 0;
            }
            if (wParam == kPreviewTimerId) {
                TickLivePreview(*st);
                return 0;
            }
            if (wParam == kStatsTimerId) {
                if (st->engine.IsRecording() && st->settings.enableMic && st->settings.pushToTalk) {
                    st->engine.SetMicMuted(!IsPushToTalkHeld(*st));
                }
                const auto stats = st->engine.GetStats();
                if (stats.recording) {
                    const int totalSec = static_cast<int>(stats.elapsedSec);
                    const int hrs = totalSec / 3600;
                    const int mins = (totalSec % 3600) / 60;
                    const int secs = totalSec % 60;
                    const bool showMicMuteBadge = st->settings.enableMic && stats.micMuted;

                    wchar_t ovBuf[32]{};
                    if (stats.paused) {
                        st->statusOverlay.ShowOrUpdate(st->settings.showOverlay, st->activeMonitorRect, st->dpi,
                                                       st->renderer.Factory(), st->renderer.DWrite(),
                                                       st->settings.overlayCorner, L"PAUSED", theme::kAccentAmber, false, showMicMuteBadge);
                    } else {
                        if (hrs > 0) std::swprintf(ovBuf, 32, L"REC %d:%02d:%02d", hrs, mins, secs);
                        else std::swprintf(ovBuf, 32, L"REC %02d:%02d", mins, secs);
                        st->statusOverlay.ShowOrUpdate(st->settings.showOverlay, st->activeMonitorRect, st->dpi,
                                                       st->renderer.Factory(), st->renderer.DWrite(),
                                                       st->settings.overlayCorner, ovBuf, theme::kAccentRedHi, true, showMicMuteBadge);
                    }

                    if (IsWindowVisible(hwnd) && !IsIconic(hwnd)) {
                        wchar_t timerBuf[64]{};
                        std::swprintf(timerBuf, 64, L"%02d:%02d:%02d", hrs, mins, secs);
                        st->timerText = timerBuf;

                        wchar_t telBuf[128]{};
                        std::swprintf(telBuf, 128, L"%.1f FPS  \u2022  %.1f Mbps  \u2022  %.2f MB  \u2022  Drops %llu",
                                      stats.avgFps,
                                      stats.bitrateMbps,
                                      static_cast<double>(stats.bytesWritten) / (1024.0 * 1024.0),
                                      static_cast<unsigned long long>(stats.videoDrops));
                        st->telemetryText = telBuf;

                        st->sysPeak = std::max(stats.sysAudioLevel, st->sysPeak * 0.72f);
                        st->micPeak = std::max(stats.micAudioLevel, st->micPeak * 0.72f);
                        st->sysPeakHold = std::max(st->sysPeakHold, st->sysPeak);
                        st->micPeakHold = std::max(st->micPeakHold, st->micPeak);
                        RequestRepaint(*st);
                    }
                } else if (st->wasRecording) {
                    FinalizeStoppedSession(*st, stats, false);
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
                    StopUiAnimation(*st);
                    ClearClipThumbnails(*st);
                    st->renderer.SuspendForHidden();
                    ShowWindow(hwnd, SW_HIDE);
                    return 0;
                }
                const int cw = LOWORD(lParam);
                const int ch = HIWORD(lParam);
                if (cw > 0 && ch > 0) {
                    if (!st->handlingDpiChange) {
                        st->logicalW = std::clamp(static_cast<int>(std::lround(ui::PxToDip(cw, st->dpi))),
                                                  static_cast<int>(kMinDipWidth), 1440);
                        st->logicalH = std::clamp(static_cast<int>(std::lround(ui::PxToDip(ch, st->dpi))),
                                                  static_cast<int>(kMinDipHeight), 960);
                    }
                    st->usesDwmCorners = ui::ApplyWindowRounding(hwnd, cw, ch, st->dpi);
                    if (st->renderer.IsReady()) {
                        st->renderer.Resize(static_cast<uint32_t>(cw), static_cast<uint32_t>(ch), st->dpi);
                        ComputeLayout(*st);
                        if (st->wasMinimized && wParam == SIZE_RESTORED) {
                            st->wasMinimized = false;
                            RefreshClipsList(*st);
                            RestartLivePreviewIfEnabled(*st);
                            if (st->activeTab == 0 || (st->engine.IsRecording() && !st->engine.IsPaused())) StartUiAnimation(*st);
                        }
                        RequestRepaint(*st);
                    }
                }
            }
            return 0;
        }
        case WM_ACTIVATE:
            if (st && LOWORD(wParam) != WA_INACTIVE &&
                !st->engine.IsRecording() && !st->shuttingDown.load(std::memory_order_acquire)) {
                if (st->activeTab == 0) {
                    PopulateSourcesAndDevices(*st, false);
                    if (st->settings.livePreview && st->settings.captureMode == 1) {
                        const bool nextFs = st->detectedGameHwnd && IsWindow(st->detectedGameHwnd) &&
                                            (IsIconic(st->detectedGameHwnd) || IsWindowBorderlessFullscreen(st->detectedGameHwnd));
                        if (st->detectedGameHwnd != st->previewedGameHwnd || nextFs != st->previewedGameFullscreen) {
                            StartLivePreview(*st);
                        }
                    }
                    RequestRepaint(*st);
                }
                if (st->pendingPostRecordReview) {
                    PostMessageW(hwnd, kWmOpenPendingReview, 0, 0);
                }
            }
            return 0;
        case kWmOpenPendingReview:
            if (st && st->pendingPostRecordReview && !st->engine.IsRecording() &&
                !st->shuttingDown.load(std::memory_order_acquire)) {
                OpenReviewTrimStudio(*st, true);
            }
            return 0;
        case kWmTrayIcon:
            if (lParam == WM_LBUTTONUP || lParam == WM_LBUTTONDBLCLK) {
                if (st) st->wasMinimized = false;
                ShowWindow(hwnd, SW_RESTORE);
                SetForegroundWindow(hwnd);
                if (st) {
                    RefreshClipsList(*st);
                    RestartLivePreviewIfEnabled(*st);
                    if (st->activeTab == 0 || (st->engine.IsRecording() && !st->engine.IsPaused())) StartUiAnimation(*st);
                }
            } else if (lParam == WM_RBUTTONUP && st) {
                HMENU menu = CreatePopupMenu();
                if (menu) {
                    const bool rec = st->engine.IsRecording();
                    const bool paused = st->engine.IsPaused();
                    AppendMenuW(menu, MF_STRING, 1, L"Show RecBai");
                    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
                    AppendMenuW(menu, MF_STRING, 2, rec ? L"Stop Recording" : L"Start Recording");
                    if (rec) {
                        AppendMenuW(menu, MF_STRING, 3, paused ? L"Resume Recording" : L"Pause Recording");
                    }
                    AppendMenuW(menu, MF_STRING, 4, L"Open Videos Folder");
                    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
                    AppendMenuW(menu, MF_STRING, 5, L"Exit");
                    POINT pt{};
                    GetCursorPos(&pt);
                    SetForegroundWindow(hwnd);
                    const UINT cmd = static_cast<UINT>(TrackPopupMenu(
                        menu, TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY, pt.x, pt.y, 0, hwnd, nullptr));
                    DestroyMenu(menu);
                    if (cmd == 1) {
                        st->wasMinimized = false;
                        ShowWindow(hwnd, SW_RESTORE);
                        SetForegroundWindow(hwnd);
                        RefreshClipsList(*st);
                        RestartLivePreviewIfEnabled(*st);
                        if (st->activeTab == 0 || (st->engine.IsRecording() && !st->engine.IsPaused())) StartUiAnimation(*st);
                    } else if (cmd == 2) {
                        ToggleRecording(*st);
                    } else if (cmd == 3) {
                        HandlePauseToggle(*st);
                    } else if (cmd == 4) {
                        OpenVideosFolder(*st);
                    } else if (cmd == 5) {
                        PostMessageW(hwnd, WM_CLOSE, 0, 0);
                    }
                }
            }
            return 0;
        case WM_CLOSE:
            if (st) {
                st->shuttingDown.store(true, std::memory_order_release);
                StopLivePreview(*st);
                StopClipThumbWorker(*st);
                if (st->engine.IsRecording()) st->engine.Stop();
                SaveAppSettings(st->settings);
            }
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            if (st) {
                st->shuttingDown.store(true, std::memory_order_release);
                KillTimer(hwnd, kStatsTimerId);
                KillTimer(hwnd, kPreviewTimerId);
                StopUiAnimation(*st);
                StopLivePreview(*st);
                StopClipThumbWorker(*st);
                ClearClipThumbnails(*st);
                st->dropdown.Close();
                st->infoDialog.Close();
                st->statusOverlay.Destroy();
                st->trimStudio.Shutdown();
                UnregisterHotKey(hwnd, kHotkeyIdRecord);
                UnregisterHotKey(hwnd, kHotkeyIdPause);
                UnregisterHotKey(hwnd, kHotkeyIdMicMute);
                UnhookFallbackHotkeys(*st);
                RemoveTrayIcon(*st);
                st->engine.Stop();
                st->renderer.Shutdown();
                if (st->logoIconLarge) DestroyIcon(st->logoIconLarge);
                if (st->trayIconRec) DestroyIcon(st->trayIconRec);
                if (st->trayIconPause) DestroyIcon(st->trayIconPause);
            }
            PostQuitMessage(0);
            return 0;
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
    wc.lpszClassName = kClassName;
    wc.hIcon = LoadIconW(hInstance, MAKEINTRESOURCEW(101));
    if (!wc.hIcon) wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wc.hIconSm = wc.hIcon;

    if (!RegisterClassExW(&wc)) return 1;

    UiState state{};
    constexpr DWORD style = WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
    const std::wstring title = L"RecBai v" + ui::Utf8ToWide(kAppVersion);
    HWND hwnd = CreateWindowExW(
        0, kClassName, title.c_str(),
        style, CW_USEDEFAULT, CW_USEDEFAULT,
        920, 612,
        nullptr, nullptr, hInstance, &state);
    if (!hwnd) return 1;

    if (startMinimized) {
        state.renderer.SuspendForHidden();
        ShowWindow(hwnd, SW_HIDE);
    } else {
        ShowWindow(hwnd, nCmdShow);
        UpdateWindow(hwnd);
        RestartLivePreviewIfEnabled(state);
        StartUiAnimation(state);
        const std::wstring curVer = ui::Utf8ToWide(kAppVersion);
        if (state.settings.lastSeenVersion != curVer) {
            state.settings.lastSeenVersion = curVer;
            SaveAppSettings(state.settings);
            state.infoDialog.ShowWhatsNew(hwnd, state.renderer.Factory(), state.renderer.DWrite(), state.dpi, state.logoIconLarge);
        }
    }

    HWINEVENTHOOK winEventHook = SetWinEventHook(
        EVENT_SYSTEM_FOREGROUND,
        EVENT_SYSTEM_MINIMIZEEND,
        nullptr,
        [](HWINEVENTHOOK, DWORD event, HWND, LONG idObject, LONG, DWORD, DWORD) {
            if (idObject == OBJID_WINDOW &&
                (event == EVENT_SYSTEM_FOREGROUND || event == EVENT_SYSTEM_MINIMIZEEND)) {
                NotifyWindowStateChanged();
            }
        },
        0, 0,
        WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);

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
                } else if (state.listeningHotkey == 2) {
                    state.settings.hotkeyPause = vk;
                    state.settings.hotkeyPauseMod = mod;
                } else {
                    state.settings.hotkeyMicMute = vk;
                    state.settings.hotkeyMicMuteMod = mod;
                }
                state.listeningHotkey = 0;
                SaveAppSettings(state.settings);
                const bool hkOk = RegisterConfiguredHotkeys(state);
                UpdateTrayIconState(state, state.engine.IsRecording(), state.engine.IsPaused());
                RefreshIdleTelemetry(state);
                const std::wstring keyName = FormatHotkey(mod, vk);
                const bool clashRecPause = (state.settings.hotkeyRecord == state.settings.hotkeyPause &&
                                            state.settings.hotkeyRecordMod == state.settings.hotkeyPauseMod);
                const bool clashRecMic = (state.settings.hotkeyRecord == state.settings.hotkeyMicMute &&
                                          state.settings.hotkeyRecordMod == state.settings.hotkeyMicMuteMod);
                const bool clashPauseMic = (state.settings.hotkeyPause == state.settings.hotkeyMicMute &&
                                            state.settings.hotkeyPauseMod == state.settings.hotkeyMicMuteMod);
                if (clashRecPause || clashRecMic || clashPauseMic) {
                    SetUiStatus(state, L"Hotkey set to " + keyName + L" (matches other key - pick a unique key).");
                } else if (!hkOk) {
                    SetUiStatus(state, L"Hotkey " + keyName + L" may be in use by another app.");
                } else {
                    SetUiStatus(state, L"Hotkey set to " + keyName + L".");
                }
                continue;
            }
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (winEventHook) {
        UnhookWinEvent(winEventHook);
    }
    state.shuttingDown.store(true, std::memory_order_release);
    StopClipThumbWorker(state);
    state.trimStudio.Shutdown();
    JoinUpdateThread(state);
    return static_cast<int>(msg.wParam);
}

}  // namespace fr
