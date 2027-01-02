#include "app/win32_ui.h"
#include "app/recorder_engine.h"
#include "app/settings.h"
#include "app/updater.h"
#include "app/version.h"
#include "audio/wasapi_capture.h"
#include "capture/dxgi_capture.h"
#include "capture/wgc_capture.h"
#include "encode/encoder_factory.h"
#include "encode/hardware_advisor.h"
#include "mux/quick_trim.h"
#include "mux/stream_utils.h"
#include "ui/d2d_dropdown.h"
#include "ui/d2d_renderer.h"
#include "ui/info_dialogs.h"
#include "ui/status_overlay.h"
#include "ui/trim_studio.h"
#include "ui/ui_utils.h"
#include "util/clock.h"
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
constexpr UINT kWmStreamTestDone = WM_APP + 9;
constexpr UINT kWmReplaySaved = WM_APP + 10;

constexpr UINT_PTR kStatsTimerId = 1;
constexpr UINT_PTR kPreviewTimerId = 2;

constexpr int kHotkeyIdRecord = 1001;
constexpr int kHotkeyIdPause = 1002;
constexpr int kHotkeyIdMicMute = 1003;
constexpr int kHotkeyIdSaveReplay = 1004;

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
    OutModeRecord, OutModeLive, OutModeLiveRec,
    // Record Tab (Concept 1: Minimalist Single-Action Studio)
    ModeGame, ModeScreen, ModeWindow, TargetDrop, RefreshTargetBtn,
    RecordBtn, PauseBtn, SaveReplayBtn,
    QuickMicPill, QuickGameAudioPill, QuickMicVolSlider, QuickSysVolSlider,
    QuickPreviewPill, QuickQualityPill, QuickStreamTestBtn,
    RecentShowAllBtn, RecentCard0, RecentCard1, RecentCard2,
    // Settings Sub-Tabs
    SetSubVideo, SetSubAudio, SetSubStream, SetSubGeneral,
    // Settings -> Stream (Facebook Live / Custom RTMPS)
    StreamServiceDrop, StreamUrlPasteBtn, StreamUrlResetBtn, StreamTestBtn,
    StreamKeyRevealBtn, StreamKeyPasteBtn, StreamKeyClearBtn,
    StreamOpenFbBtn, StreamBitrateDrop, StreamResDrop, StreamFps30, StreamFps60,
    StreamDynBitrateTog, StreamDuckingTog, StreamBrbBrowseBtn, StreamBrbClearBtn, StreamApplyRecBtn,
    StreamOutModeRec, StreamOutModeLive, StreamOutModeBoth,
    // Settings -> Video & Output
    CodecHevc, CodecH264, CodecAv1,
    SizeDrop, FormatMp4, FormatMkv,
    Fps0, Fps1, Fps2, Fps3, Fps4, Fps5, Fps6, Fps7,
    QualPresetDrop, QualSlider, EncBackendAuto, EncBackendGpu, EncBackendCpu, EncPresetDrop, AutoStopDrop,
    // Settings -> Audio Mixer
    AudioQualDrop, SysDevDrop, SysVolSlider,
    MicToggle, CleanMicModeBtn, MicBoostBtn, MicDevDrop, MicVolSlider,
    SetSepTracksToggle, SetPttToggle, AudioSyncMinusBtn, AudioSyncResetBtn, AudioSyncPlusBtn,
    // Settings -> General & Hotkeys
    SetHkRecBtn, SetHkPauseBtn, SetHkMicBtn, SetHkReplayBtn, SetBrowseBtn, SetOpenDirBtn,
    SetCursorToggle, SetBeepToggle, SetHideToggle, SetOverlayToggle, SetOverlayCornerBtn, SetPostPopupToggle, SetPreviewToggle, SetWinterToggle,
    SetReplayToggle, SetReplayDurBtn,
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
    D2D1_RECT_F outModeGroupRc{}, outModeRecRc{}, outModeLiveRc{}, outModeBothRc{};
    D2D1_RECT_F tabGroupRc{}, navRecordRc{}, navClipsRc{}, navSettingsRc{}, statusPillRc{};
    D2D1_RECT_F footerRc{}, statusTextRc{}, footerRightRc{};

    // Record Tab (Concept 1: Minimalist Single-Action Studio)
    D2D1_RECT_F heroCardRc{}, mixerCardRc{}, previewStageRc{}, modeGroupRc{}, modeGameRc{}, modeScreenRc{}, modeWindowRc{};
    D2D1_RECT_F targetDropRc{}, refreshTargetRc{};
    D2D1_POINT_2F recCenter{};
    float recRadius = 46.0f;
    D2D1_RECT_F recordBtnRc{}, pauseBtnRc{}, saveReplayBtnRc{}, heroTitleRc{}, heroSubRc{};
    D2D1_RECT_F quickMicRc{}, quickGameAudioRc{}, quickMicVolSliderRc{}, quickSysVolSliderRc{};
    D2D1_RECT_F quickPreviewRc{}, quickQualityRc{}, quickTestRc{};
    D2D1_RECT_F recentHeaderRc{}, recentShowAllRc{}, recentCardRc[3]{};

    // Settings Tab (3 Clean Sub-Tabs: Video & Output | Audio | General)
    D2D1_RECT_F setSubGroupRc{}, setSubVideoRc{}, setSubAudioRc{}, setSubStreamRc{}, setSubGeneralRc{}, storageRc{};
    // Stream sub-tab
    D2D1_RECT_F streamDestCardRc{}, streamQualCardRc{};
    D2D1_RECT_F streamServiceDropRc{}, streamUrlBoxRc{}, streamUrlPasteRc{}, streamUrlResetRc{}, streamTestRc{};
    D2D1_RECT_F streamKeyBoxRc{}, streamKeyRevealRc{}, streamKeyPasteRc{}, streamKeyClearRc{}, streamOpenFbRc{};
    D2D1_RECT_F streamBitrateDropRc{}, streamResDropRc{}, streamFpsRc[2]{}, streamDynBrTogRc{}, streamDuckTogRc{}, streamBrbBoxRc{}, streamBrbBrowseRc{}, streamBrbClearRc{}, streamOutModeRc[3]{}, streamSpecBoxRc{}, streamApplyRecRc{};
    // Video sub-tab
    D2D1_RECT_F videoCardRc{}, codecRc[3]{}, sizeDropRc{}, formatMp4Rc{}, formatMkvRc{};
    D2D1_RECT_F fpsRc[8]{}, qualPresetDropRc{}, qualSliderRc{}, qualReadoutRc{}, estSizeBoxRc{};
    D2D1_RECT_F autoCardRc{}, encBackendRc[3]{}, encPresetDropRc{}, autoStopDropRc{}, hwAdvisorBoxRc{};
    // Audio sub-tab
    D2D1_RECT_F gamePanelRc{}, micPanelRc{}, audioOptsCardRc{};
    D2D1_RECT_F audioQualDropRc{}, sysDevDropRc{}, sysVolSliderRc{}, sysVolValRc{}, sysVuRc{};
    D2D1_RECT_F micToggleRc{}, cleanMicModeRc{}, micBoostRc{}, micDevDropRc{}, micVolSliderRc{}, micVolValRc{}, micVuRc{};
    D2D1_RECT_F setSepTracksTogRc{}, setPttTogRc{}, audioSyncMinusRc{}, audioSyncValRc{}, audioSyncPlusRc{};
    // General sub-tab
    D2D1_RECT_F setHotkeysCardRc{}, setHkRecRc{}, setHkPauseRc{}, setHkMicRc{}, setHkReplayRc{}, setSavePathRc{}, setBrowseRc{}, setOpenDirRc{};
    D2D1_RECT_F setPrefsCardRc{}, setCursorTogRc{}, setBeepTogRc{}, setHideTogRc{}, setOverlayTogRc{}, setOverlayCornerRc{}, setPostPopupTogRc{}, setPreviewTogRc{}, setWinterTogRc{}, setReplayTogRc{}, setReplayDurRc{};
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
    bool windowActive = true;
    bool usesDwmCorners = false;
    int logicalW = 920;
    int logicalH = 612;

    int activeTab = 0;  // 0=Record, 1=Library, 2=Settings
    int settingsSubTab = 0;  // 0=Video, 1=Audio, 2=Stream, 3=General
    struct StreamTestShared {
        std::atomic<bool> alive{true};
        std::atomic<bool> busy{false};
        std::mutex mutex;
        std::wstring status;
        bool hasRec = false;
        int latencyMs = 0;
        int uploadKbps = 0;
        int recBitrateKbps = 6000;
        int recResolution = 1;
        int recFpsIndex = 2;
        std::wstring recTier;
        std::wstring recRating;
    };
    bool streamKeyRevealed = false;
    std::shared_ptr<StreamTestShared> streamTest = std::make_shared<StreamTestShared>();
    std::thread streamTestThread;
    bool hasStreamRec = false;
    int lastTestLatencyMs = 0;
    int lastTestUploadKbps = 0;
    int recStreamBitrateKbps = 6000;
    int recStreamResolution = 1;
    int recStreamFpsIndex = 2;
    std::wstring recStreamTier;
    std::wstring recStreamRating;
    struct ReplaySaveShared {
        std::atomic<bool> alive{true};
        std::atomic<bool> busy{false};
        std::mutex mutex;
        bool ok = false;
        std::wstring path;
    };
    std::shared_ptr<ReplaySaveShared> replaySave = std::make_shared<ReplaySaveShared>();
    std::thread replaySaveThread;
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
    bool previewUsingDxgiFallback = false;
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
    int64_t lastAnimTickUs = 0;
    float animNavX = 0.0f;
    bool animNavInit = false;
    float animModeX = 0.0f;
    bool animModeInit = false;
    float animOutModeX = 0.0f;
    bool animOutModeInit = false;
    float animSetSubX = 0.0f;
    bool animSetSubInit = false;
    float animRecHover = 0.0f;
    float animRecPress = 0.0f;
    float animRecMorph = 0.0f;
    std::unordered_map<int, float> animHover;
    std::unordered_map<int, float> animPress;
    std::unordered_map<int, float> animClipRowHover;
    float animTogPreview = 0.0f;
    float animTogMic = 0.0f;
    float animTogCursor = 1.0f;
    float animTogOverlay = 1.0f;
    float animTogPostPopup = 0.0f;
    float animTogBeep = 1.0f;
    float animTogHide = 0.0f;
    float animTogSepTracks = 0.0f;
    float animTogPtt = 0.0f;
    float animTogWinter = 1.0f;
    float animTogDynBr = 1.0f;
    float animTogDuck = 1.0f;
    float animTogQuickMic = 0.0f;
    float animTogQuickSys = 1.0f;
    float animTogReplay = 0.0f;
    float animQualSlider = 0.78f;
    float animSysVolSlider = 0.67f;
    float animMicVolSlider = 0.67f;
    float animTabReveal = 1.0f;

    std::vector<AdapterInfo> gpus;
    size_t selectedGpuListIdx = 0;
    bool av1Supported = true;
    bool cachedCpuEncAvail = false;
    uint32_t cachedCpuThreads = 4;
    size_t cachedHwAdvGpuIdx = static_cast<size_t>(-1);
    int cachedHwAdvBitrate = -1;
    std::wstring cachedHwAdvText;
    std::vector<WindowInfo> windows;
    int selectedWindowIdx = 0;
    HWND detectedGameHwnd = nullptr;
    std::wstring detectedGameTitle;
    HWND previewedGameHwnd = nullptr;
    bool previewedGameFullscreen = false;
    ULONGLONG lastGameProbeTick = 0;
    ULONGLONG lastThumbPruneTick = 0;
    std::vector<MonitorInfo> monitors;
    std::vector<AudioDeviceInfo> sysDevices;
    std::vector<AudioDeviceInfo> micDevices;
    std::vector<ClipEntry> clips;

    int listeningHotkey = 0;  // 0=none, 1=Rec Key, 2=Pause Key, 3=Mic Mute/PTT Key, 4=Save Replay Key
    bool recordHotkeyRegistered = false;
    bool pauseHotkeyRegistered = false;
    bool micMuteHotkeyRegistered = false;
    bool replayHotkeyRegistered = false;
    HHOOK fallbackKeyHook = nullptr;
    bool recordFallbackDown = false;
    bool pauseFallbackDown = false;
    bool micMuteFallbackDown = false;
    bool replayFallbackDown = false;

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
    UINT statsTimerIntervalMs = 0;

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

const wchar_t* StreamResolutionLabel(int idx) noexcept {
    switch (idx) {
        case 1:  return L"1080p (1920x1080 FB Live)";
        case 2:  return L"936p (1664x936 Twitch/Kick)";
        case 3:  return L"720p (1280x720)";
        default: return L"Match Recording Size";
    }
}

const wchar_t* StreamServiceLabel(int svc) noexcept {
    return (svc == 1) ? L"Custom RTMP / RTMPS" : L"Facebook Live (RTMPS)";
}

const wchar_t* StreamBitrateLabel(int kbps) noexcept {
    switch (kbps) {
        case 2500: return L"2,500 Kbps (720p 30fps)";
        case 3500: return L"3,500 Kbps (720p 60fps)";
        case 4500: return L"4,500 Kbps (1080p 30fps)";
        case 6000: return L"6,000 Kbps (1080p 60fps)";
        case 8000: return L"8,000 Kbps (1080p60 High)";
        case 9000: return L"9,000 Kbps (1080p60 Max)";
        default:   return L"6,000 Kbps (1080p 60fps)";
    }
}

int StreamBitrateToIndex(int kbps) noexcept {
    constexpr int kRates[6] = {2500, 3500, 4500, 6000, 8000, 9000};
    for (int i = 0; i < 6; ++i) {
        if (kRates[i] == kbps) return i;
    }
    return 3;
}

int StreamIndexToBitrate(int idx) noexcept {
    constexpr int kRates[6] = {2500, 3500, 4500, 6000, 8000, 9000};
    return kRates[std::clamp(idx, 0, 5)];
}

OutputMode OutputModeIndexToEnum(int mode) noexcept {
    if (mode == 1) return OutputMode::LiveStream;
    if (mode == 2) return OutputMode::StreamAndRecord;
    return OutputMode::RecordLocal;
}

const wchar_t* EncoderPresetLabel(int preset) noexcept {
    switch (preset) {
        case 1:  return L"Quality (Sharpest)";
        case 2:  return L"Balanced";
        case 3:  return L"Speed (Lowest GPU)";
        default: return L"Auto (FPS Adaptive)";
    }
}

EncoderPreset EncoderPresetIndexToEnum(int preset) noexcept {
    switch (preset) {
        case 1:  return EncoderPreset::Quality;
        case 2:  return EncoderPreset::Balanced;
        case 3:  return EncoderPreset::Speed;
        default: return EncoderPreset::Auto;
    }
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
        st.lastAnimTickUs = NowMicroseconds();
    }
}

void StopUiAnimation(UiState& st) {
    st.animTimerActive = false;
    st.lastAnimTickUs = 0;
}

void SyncAnimationTargetsImmediate(UiState& st) {
    st.animNavInit = false;
    st.animModeInit = false;
    st.animOutModeInit = false;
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
    st.animTogWinter = st.settings.winterTheme ? 1.0f : 0.0f;
    st.animTogDynBr = st.settings.dynamicBitrate ? 1.0f : 0.0f;
    st.animTogDuck = st.settings.streamAudioDucking ? 1.0f : 0.0f;
    st.animTogQuickMic = (st.settings.enableMic && !(st.engine.IsRecording() && st.engine.IsMicMuted())) ? 1.0f : 0.0f;
    st.animTogQuickSys = (st.settings.audioQualityPreset != 0) ? 1.0f : 0.0f;
    st.animTogReplay = st.settings.replayBufferEnabled ? 1.0f : 0.0f;
    st.animQualSlider = std::clamp(static_cast<float>(std::clamp(st.settings.qualityPercent, 10, 100) - 10) / 90.0f, 0.0f, 1.0f);
    st.animSysVolSlider = std::clamp(static_cast<float>(st.settings.systemVolumePct) / 150.0f, 0.0f, 1.0f);
    st.animMicVolSlider = std::clamp(static_cast<float>(st.settings.micVolumePct) / 150.0f, 0.0f, 1.0f);
    st.animTabReveal = 1.0f;
    st.animClipsScroll = static_cast<float>(st.clipsScrollOffset);
    st.animHover.clear();
    st.animPress.clear();
    st.animClipRowHover.clear();
}

void TickUiAnimation(UiState& st, float dtSec) {
    if (!st.hwnd || !IsWindowVisible(st.hwnd) || IsIconic(st.hwnd)) {
        StopUiAnimation(st);
        return;
    }
    // Frame-rate-independent exponential smoothing calibrated to 60 Hz so 60/75/120/144/165 Hz
    // VSync monitors all feel identically crisp and fluid.
    const float clampedDt = std::clamp(dtSec, 0.001f, 0.05f);
    const float frameScale = clampedDt * 60.0f;
    bool moving = false;
    auto approach = [&](float& cur, float target, float speedAt60Hz) {
        const float diff = target - cur;
        if (std::fabs(diff) <= 0.003f) {
            cur = target;
        } else {
            const float factor = 1.0f - std::pow(1.0f - std::clamp(speedAt60Hz, 0.01f, 0.99f), frameScale);
            cur += diff * factor;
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

    if (st.layout.outModeRecRc.right > st.layout.outModeRecRc.left) {
        const D2D1_RECT_F targetOutRc = (st.settings.outputMode == 0) ? st.layout.outModeRecRc
                                      : (st.settings.outputMode == 1) ? st.layout.outModeLiveRc
                                                                      : st.layout.outModeBothRc;
        if (!st.animOutModeInit) { st.animOutModeX = targetOutRc.left; st.animOutModeInit = true; }
        else approach(st.animOutModeX, targetOutRc.left, 0.30f);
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
        if (st.windowActive) {
            moving = true;
        }
    } else if (st.activeTab == 2) {
        const D2D1_RECT_F targetSubRc = (st.settingsSubTab == 0) ? st.layout.setSubVideoRc
                                      : (st.settingsSubTab == 1) ? st.layout.setSubAudioRc
                                      : (st.settingsSubTab == 2) ? st.layout.setSubStreamRc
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
    approach(st.animTogWinter, st.settings.winterTheme ? 1.0f : 0.0f, 0.28f);
    approach(st.animTogDynBr, st.settings.dynamicBitrate ? 1.0f : 0.0f, 0.28f);
    approach(st.animTogDuck, st.settings.streamAudioDucking ? 1.0f : 0.0f, 0.28f);
    approach(st.animTogQuickMic, (st.settings.enableMic && !(st.engine.IsRecording() && st.engine.IsMicMuted())) ? 1.0f : 0.0f, 0.28f);
    approach(st.animTogQuickSys, (st.settings.audioQualityPreset != 0) ? 1.0f : 0.0f, 0.28f);
    approach(st.animTogReplay, st.settings.replayBufferEnabled ? 1.0f : 0.0f, 0.28f);
    approach(st.animTabReveal, 1.0f, 0.30f);
    const float tgtQual = std::clamp(static_cast<float>(std::clamp(st.settings.qualityPercent, 10, 100) - 10) / 90.0f, 0.0f, 1.0f);
    const float tgtSysV = std::clamp(static_cast<float>(st.settings.systemVolumePct) / 150.0f, 0.0f, 1.0f);
    const float tgtMicV = std::clamp(static_cast<float>(st.settings.micVolumePct) / 150.0f, 0.0f, 1.0f);
    if (st.draggingSlider == HitId::QualSlider) st.animQualSlider = tgtQual; else approach(st.animQualSlider, tgtQual, 0.36f);
    if (st.draggingSlider == HitId::SysVolSlider || st.draggingSlider == HitId::QuickSysVolSlider) st.animSysVolSlider = tgtSysV; else approach(st.animSysVolSlider, tgtSysV, 0.36f);
    if (st.draggingSlider == HitId::MicVolSlider || st.draggingSlider == HitId::QuickMicVolSlider) st.animMicVolSlider = tgtMicV; else approach(st.animMicVolSlider, tgtMicV, 0.36f);
    if (st.settings.winterTheme && st.windowActive) moving = true;
    if (st.activeTab == 1) {
        approach(st.animClipsScroll, static_cast<float>(st.clipsScrollOffset), 0.30f);
    }

    // Smooth 60 FPS per-control hover & tactile click-press springs across every button/pill/card
    if (st.hoveredHit != HitId::None) {
        st.animHover.try_emplace(static_cast<int>(st.hoveredHit), 0.0f);
    }
    for (auto it = st.animHover.begin(); it != st.animHover.end(); ) {
        const float target = (it->first == static_cast<int>(st.hoveredHit)) ? 1.0f : 0.0f;
        const float speed = (target > it->second) ? 0.32f : 0.22f;
        approach(it->second, target, speed);
        if (target == 0.0f && it->second <= 0.004f) it = st.animHover.erase(it);
        else ++it;
    }

    if (st.pressedHit != HitId::None) {
        st.animPress.try_emplace(static_cast<int>(st.pressedHit), 0.0f);
    }
    for (auto it = st.animPress.begin(); it != st.animPress.end(); ) {
        const float target = (it->first == static_cast<int>(st.pressedHit)) ? 1.0f : 0.0f;
        const float speed = (target > it->second) ? 0.50f : 0.26f;
        approach(it->second, target, speed);
        if (target == 0.0f && it->second <= 0.004f) it = st.animPress.erase(it);
        else ++it;
    }

    if (st.activeTab == 1 && st.hoveredClipRow >= 0) {
        st.animClipRowHover.try_emplace(st.hoveredClipRow, 0.0f);
    }
    for (auto it = st.animClipRowHover.begin(); it != st.animClipRowHover.end(); ) {
        const float target = (st.activeTab == 1 && it->first == st.hoveredClipRow) ? 1.0f : 0.0f;
        const float speed = (target > it->second) ? 0.32f : 0.22f;
        approach(it->second, target, speed);
        if (target == 0.0f && it->second <= 0.004f) it = st.animClipRowHover.erase(it);
        else ++it;
    }

    const bool recVis = st.windowActive && st.engine.IsRecording() && !st.engine.IsPaused();
    if (recVis) {
        st.sysPeakHold = std::max(st.sysPeak, std::max(0.0f, st.sysPeakHold - 0.008f * frameScale));
        st.micPeakHold = std::max(st.micPeak, std::max(0.0f, st.micPeakHold - 0.008f * frameScale));
        moving = true;
    } else if (st.windowActive && (st.sysPeakHold > 0.001f || st.micPeakHold > 0.001f)) {
        st.sysPeakHold = std::max(0.0f, st.sysPeakHold - 0.03f * frameScale);
        st.micPeakHold = std::max(0.0f, st.micPeakHold - 0.03f * frameScale);
        moving = true;
    }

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

ID2D1Bitmap1* EnsureClipThumbBmp(UiState& st, ClipEntry& clip) {
    if (clip.thumbBmp) return clip.thumbBmp.Get();
    if (!st.renderer.IsReady()) return nullptr;
    auto cit = st.clipThumbCache.find(clip.fullPath);
    if (cit == st.clipThumbCache.end()) return nullptr;
    if (!cit->second.bmp && !cit->second.bgra.empty() && cit->second.width > 0 && cit->second.height > 0) {
        cit->second.bmp = st.renderer.CreateBitmapFromBgra(
            cit->second.bgra.data(), static_cast<uint32_t>(cit->second.width), static_cast<uint32_t>(cit->second.height));
    }
    clip.thumbBmp = cit->second.bmp;
    return clip.thumbBmp.Get();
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
            // Defer VRAM bitmap upload until the clip is actually visible in the viewport (faster startup & tray restore).
            if (cit->second.bmp) {
                entry.thumbBmp = cit->second.bmp;
            }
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

    const ULONGLONG nowPruneTick = GetTickCount64();
    if (st.lastThumbPruneTick == 0 || (nowPruneTick - st.lastThumbPruneTick) >= 300'000ULL) {
        st.lastThumbPruneTick = nowPruneTick;
        PruneDiskThumbCache(200);
    }
    SortClipsList(st);
    st.clipsScrollOffset = 0;
    st.animClipsScroll = 0.0f;

    std::vector<std::wstring> toDecode;
    const size_t maxQueue = std::min<size_t>(st.clips.size(), 40);
    for (size_t i = 0; i < maxQueue; ++i) {
        if (!st.clips[i].thumbBmp && st.clips[i].durationSec <= 0.05 &&
            st.clipThumbCache.find(st.clips[i].fullPath) == st.clipThumbCache.end()) {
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
                const bool distinctReplay =
                    (st.settings.hotkeySaveReplay != st.settings.hotkeyRecord || st.settings.hotkeySaveReplayMod != st.settings.hotkeyRecordMod) &&
                    (st.settings.hotkeySaveReplay != st.settings.hotkeyPause || st.settings.hotkeySaveReplayMod != st.settings.hotkeyPauseMod) &&
                    (st.settings.hotkeySaveReplay != st.settings.hotkeyMicMute || st.settings.hotkeySaveReplayMod != st.settings.hotkeyMicMuteMod);
                if (distinctReplay) {
                    checkBinding(st.replayHotkeyRegistered, st.settings.hotkeySaveReplayMod, st.settings.hotkeySaveReplay,
                                 st.replayFallbackDown, kHotkeyIdSaveReplay);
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
    UnregisterHotKey(st.hwnd, kHotkeyIdSaveReplay);
    UnhookFallbackHotkeys(st);
    st.recordHotkeyRegistered = false;
    st.pauseHotkeyRegistered = false;
    st.micMuteHotkeyRegistered = false;
    st.replayHotkeyRegistered = false;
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

    const bool hasDistinctReplay = (st.settings.hotkeySaveReplay != st.settings.hotkeyRecord ||
                                    st.settings.hotkeySaveReplayMod != st.settings.hotkeyRecordMod) &&
                                   (st.settings.hotkeySaveReplay != st.settings.hotkeyPause ||
                                    st.settings.hotkeySaveReplayMod != st.settings.hotkeyPauseMod) &&
                                   (st.settings.hotkeySaveReplay != st.settings.hotkeyMicMute ||
                                    st.settings.hotkeySaveReplayMod != st.settings.hotkeyMicMuteMod);
    st.replayHotkeyRegistered = hasDistinctReplay
                                    ? tryRegister(kHotkeyIdSaveReplay, st.settings.hotkeySaveReplayMod, st.settings.hotkeySaveReplay)
                                    : true;
    if (!st.recordHotkeyRegistered || !st.pauseHotkeyRegistered || !st.micMuteHotkeyRegistered || !st.replayHotkeyRegistered) {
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
    // Keep the main RecBai window screenshotable (WDA_NONE) by default.
    // Only exclude RecBai temporarily if Active Game Live Preview had to fall back to DXGI monitor capture
    // (e.g., anti-cheat games that block WGC), so RecBai never creates a hall-of-mirrors inside the game preview.
    const bool excludeForPreview = (!st.engine.IsRecording() && st.settings.livePreview &&
                                    st.settings.captureMode == 1 && st.previewUsingDxgiFallback);
    const bool excludeForActiveGameRec = (st.engine.IsRecording() && st.settings.captureMode == 1);
    ui::SetWindowCaptureExcluded(st.hwnd, excludeForPreview || excludeForActiveGameRec);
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
    st.previewUsingDxgiFallback = false;
    st.previewedGameHwnd = nullptr;
    st.previewedGameFullscreen = false;
    UpdateMainWindowCaptureExclusion(st);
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
        const bool isIconic = gameHwnd && IsWindow(gameHwnd) && IsIconic(gameHwnd);
        st.previewedGameFullscreen = isIconic;
        if (gameHwnd && IsWindow(gameHwnd) && IsWindowVisible(gameHwnd)) {
            // Always try WGC Window Capture first (even for borderless fullscreen games) so Live Preview
            // captures ONLY the game surface — zero RecBai window hall-of-mirrors and zero taskbar,
            // while keeping RecBai itself 100% screenshotable.
            if (!isIconic) {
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
        uint32_t targetAdapter = uiGpu.Info().adapterIndex;
        if (targetMonIdx >= 0 && static_cast<size_t>(targetMonIdx) < st.monitors.size()) {
            const auto& m = st.monitors[static_cast<size_t>(targetMonIdx)];
            outIdx = m.outputIndex;
            targetAdapter = m.adapterIndex;
        }
        // Always isolate DXGI Live Preview onto its own D3DContext so DxgiCapture's D3D11 cursor
        // shader pass never corrupts D2dRenderer's Direct2D device context state.
        if (st.previewCrossGpu.Initialize(targetAdapter)) {
            capGpu = &st.previewCrossGpu;
            st.previewIsCrossGpu = true;
        } else if (targetAdapter != uiGpu.Info().adapterIndex) {
            st.previewNotice = L"Secondary GPU preview failed to initialize";
            return;
        }
        auto dxgi = std::make_unique<DxgiCapture>();
        if (!dxgi->Initialize(*capGpu, outIdx, st.settings.captureCursor)) {
            st.previewCrossGpu.Reset();
            st.previewIsCrossGpu = false;
            st.previewNotice = L"Desktop preview unavailable";
            return;
        }
        st.previewCapture = std::move(dxgi);
        st.previewUsingDxgiFallback = (st.settings.captureMode == 1);
        UpdateMainWindowCaptureExclusion(st);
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
            const bool nextFs = nextHwnd && IsWindow(nextHwnd) && IsIconic(nextHwnd);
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
        st.previewCapture->PrepareFrameForEncode(frame);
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

void ComputeLayout(UiState& st);

void UpdateStatsTimerRate(UiState& st) noexcept {
    if (!st.hwnd) return;
    if (!st.engine.IsRecording()) {
        if (st.statsTimerIntervalMs != 0u) {
            KillTimer(st.hwnd, kStatsTimerId);
            st.statsTimerIntervalMs = 0u;
        }
        return;
    }
    const bool needFast = (IsWindowVisible(st.hwnd) && !IsIconic(st.hwnd)) ||
                          (st.settings.enableMic && st.settings.pushToTalk);
    const UINT desiredMs = needFast ? 100u : 500u;
    if (desiredMs != st.statsTimerIntervalMs) {
        SetTimer(st.hwnd, kStatsTimerId, desiredMs, nullptr);
        st.statsTimerIntervalMs = desiredMs;
    }
}

void HideMainWindowToTray(UiState& st, bool isAutoMinForRec) {
    if (isAutoMinForRec) st.autoMinimizedForRec = true;
    else st.wasMinimized = true;
    StopLivePreview(st);
    StopUiAnimation(st);
    ClearClipThumbnails(st);
    st.renderer.SuspendForHidden();
    if (!st.engine.IsRecording()) {
        ui::SetProcessEcoQos(true);
        ui::TrimIdleWorkingSet();
    }
    ShowWindow(st.hwnd, SW_HIDE);
    UpdateStatsTimerRate(st);
}

void FinalizeStoppedSession(UiState& st, const RecorderStats& stats, bool alwaysBeep) {
    UpdateStatsTimerRate(st);
    st.statusOverlay.Hide();
    st.wasRecording = false;
    UpdateMainWindowCaptureExclusion(st);
    const bool savedLocalFile = !st.activeRecordingPath.empty() && stats.bytesWritten > 0;
    if (!st.activeRecordingPath.empty()) {
        if (stats.bytesWritten > 0) st.lastSavedPath = st.activeRecordingPath;
        st.activeRecordingPath.clear();
    }
    UpdateTrayIconState(st, false, false);
    if (alwaysBeep || stats.bytesWritten > 0) {
        ui::PlayUiSoundCue(st.settings.audioCue, ui::UiSoundCue::StopRec, false);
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
        ui::SetProcessEcoQos(false);
        ShowWindow(st.hwnd, SW_RESTORE);
    }
    RefreshClipsList(st);
    RestartLivePreviewIfEnabled(st);
    ComputeLayout(st);
    if (savedLocalFile) QueueOrShowPostRecordReview(st);
    ApplyPendingUpdateIfAny(st);
    RequestRepaint(st);
}

void SwitchActiveTab(UiState& st, int newTab);

void RefreshActiveOverlayMonitor(UiState& st) noexcept {
    HMONITOR hMon = nullptr;
    if (st.settings.captureMode == 1) {
        // Active Game mode: follow the active foreground game window (or best detected game)
        // so stretched 4:3 resolutions, late game launches, and multi-monitor games keep the overlay on-screen.
        HWND fg = GetForegroundWindow();
        if (fg && fg != st.hwnd && fg != st.statusOverlay.Handle() &&
            fg != GetDesktopWindow() && fg != GetShellWindow() && !IsIconic(fg)) {
            hMon = MonitorFromWindow(fg, MONITOR_DEFAULTTONEAREST);
        } else if (st.detectedGameHwnd && IsWindow(st.detectedGameHwnd) && !IsIconic(st.detectedGameHwnd)) {
            hMon = MonitorFromWindow(st.detectedGameHwnd, MONITOR_DEFAULTTONEAREST);
        }
    } else if (st.settings.captureMode == 2) {
        if (st.selectedWindowIdx >= 0 && static_cast<size_t>(st.selectedWindowIdx) < st.windows.size()) {
            HWND wh = st.windows[static_cast<size_t>(st.selectedWindowIdx)].hwnd;
            if (wh && IsWindow(wh) && !IsIconic(wh)) {
                hMon = MonitorFromWindow(wh, MONITOR_DEFAULTTONEAREST);
            }
        }
    }
    if (!hMon) {
        POINT center{
            st.activeMonitorRect.left + (st.activeMonitorRect.right - st.activeMonitorRect.left) / 2,
            st.activeMonitorRect.top + (st.activeMonitorRect.bottom - st.activeMonitorRect.top) / 2
        };
        hMon = MonitorFromPoint(center, MONITOR_DEFAULTTOPRIMARY);
    }
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (hMon && GetMonitorInfoW(hMon, &mi) &&
        mi.rcMonitor.right > mi.rcMonitor.left && mi.rcMonitor.bottom > mi.rcMonitor.top) {
        st.activeMonitorRect = mi.rcMonitor;
    }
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
    ui::SetProcessEcoQos(false);
    cfg.codec = CodecIndexToEnum(st.settings.codec);
    cfg.encoderPreset = EncoderPresetIndexToEnum(st.settings.encoderPreset);
    cfg.encoderBackend = (st.settings.encoderBackend == 1) ? EncoderBackend::GpuHardware
                       : (st.settings.encoderBackend == 2) ? EncoderBackend::CpuSoftware
                                                           : EncoderBackend::Auto;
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
    cfg.audioSyncOffsetMs = std::clamp(st.settings.audioSyncOffsetMs, -250, 250);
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

    cfg.outputMode = OutputModeIndexToEnum(st.settings.outputMode);
    cfg.streamBitrateKbps = static_cast<uint32_t>(std::clamp(st.settings.streamBitrateKbps, 1500, 15000));
    cfg.dynamicBitrate = st.settings.dynamicBitrate;
    cfg.streamAudioDucking = st.settings.streamAudioDucking;
    cfg.enableReplayBuffer = st.settings.replayBufferEnabled;
    cfg.replayDurationSec = static_cast<uint32_t>(std::clamp(st.settings.replayDurationSec, 15, 90));
    cfg.brbImagePath = st.settings.brbImagePath;
    if (cfg.outputMode != OutputMode::RecordLocal) {
        if (st.settings.streamResolution == 1) { cfg.outWidth = 1920; cfg.outHeight = 1080; }
        else if (st.settings.streamResolution == 2) { cfg.outWidth = 1664; cfg.outHeight = 936; }
        else if (st.settings.streamResolution == 3) { cfg.outWidth = 1280; cfg.outHeight = 720; }
        cfg.fps = (st.settings.streamFps <= 30) ? 30u : 60u;
        const std::string serverUtf8 = ui::WideToUtf8(st.settings.streamServerUrl);
        const std::string keyUtf8 = ui::WideToUtf8(st.settings.streamKey);
        cfg.streamUrl = BuildFullStreamUrl(serverUtf8, keyUtf8);
        if (cfg.streamUrl.empty()) {
            st.settingsSubTab = 2;
            SwitchActiveTab(st, 2);
            SetUiStatus(st, L"Paste your Facebook Live / RTMP Stream Key in Settings -> Stream first.");
            return;
        }
    }
    const std::wstring outDir = ExtractDirectory(outW);
    if (!outDir.empty()) CreateDirectoryW(outDir.c_str(), nullptr);
    cfg.outputPath = ui::WideToUtf8(outW);

    StopLivePreview(st);
    UpdateMainWindowCaptureExclusion(st);
    ui::PlayUiSoundCue(st.settings.audioCue, ui::UiSoundCue::StartRec, true);

    if (st.engine.Start(cfg)) {
        st.pendingPostRecordReview = false;
        st.trimStudio.Close();
        st.activeRecordingPath = (cfg.outputMode == OutputMode::LiveStream) ? L"" : outW;
        st.wasRecording = true;
        UpdateMainWindowCaptureExclusion(st);
        ComputeLayout(st);
        UpdateTrayIconState(st, true, false);
        UpdateStatsTimerRate(st);
        st.timerText = L"00:00:00";
        st.telemetryText = L"Starting capture...";
        st.statusText = (cfg.outputMode == OutputMode::LiveStream)
                            ? L"Live stream in progress..."
                            : (cfg.outputMode == OutputMode::StreamAndRecord
                                   ? L"Live + Recording in progress..."
                                   : L"Recording in progress...");
        const bool isLiveStart = (cfg.outputMode != OutputMode::RecordLocal);
        st.statusOverlay.ShowOrUpdate(st.settings.showOverlay, st.activeMonitorRect, st.dpi,
                                      st.renderer.Factory(), st.renderer.DWrite(),
                                      st.settings.overlayCorner, isLiveStart ? L"LIVE 00:00" : L"REC 00:00",
                                      isLiveStart ? theme::kAccentBlueHi : theme::kAccentRedHi, true,
                                      cfg.startMicMuted);
        StartUiAnimation(st);
        RequestRepaint(st);

        if (st.settings.minimizeOnRecord && IsWindowVisible(st.hwnd)) {
            HideMainWindowToTray(st, true);
        }
    } else {
        RestartLivePreviewIfEnabled(st);
    }
}

void HandleMicMuteToggle(UiState& st) {
    if (!st.engine.IsRecording() || !st.settings.enableMic || st.settings.pushToTalk) return;
    const bool nextMuted = !st.engine.IsMicMuted();
    st.engine.SetMicMuted(nextMuted);
    ui::PlayUiSoundCue(st.settings.audioCue, nextMuted ? ui::UiSoundCue::MicMute : ui::UiSoundCue::MicUnmute, false);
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

void HandleSaveReplay(UiState& st) {
    if (!st.engine.IsRecording() || !st.engine.IsReplayBufferActive()) {
        SetUiStatus(st, L"Enable Instant Replay Buffer in Settings -> General and start a session first.");
        return;
    }
    if (!st.replaySave || st.replaySave->busy.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    if (st.replaySaveThread.joinable()) {
        st.replaySaveThread.join();
    }
    const std::wstring outDir = st.settings.outputDir.empty() ? GetDefaultVideosDir() : st.settings.outputDir;
    CreateDirectoryW(outDir.c_str(), nullptr);
    const VideoCodec activeCodec = st.engine.IsStreaming() ? VideoCodec::H264 : CodecIndexToEnum(st.settings.codec);
    const std::wstring replayPathW = MakeTimestampedPath(outDir, L"Replay", st.settings.outputFormat, activeCodec);
    const std::string replayPathUtf8 = ui::WideToUtf8(replayPathW);

    SetUiStatus(st, L"Saving Instant Replay...");
    HWND targetHwnd = st.hwnd;
    auto shared = st.replaySave;
    RecorderEngine* engPtr = &st.engine;
    st.replaySaveThread = std::thread([shared, engPtr, targetHwnd, replayPathW, replayPathUtf8]() {
        const bool ok = engPtr->SaveReplay(replayPathUtf8);
        if (shared->alive.load(std::memory_order_acquire)) {
            {
                std::lock_guard<std::mutex> lk(shared->mutex);
                shared->ok = ok;
                shared->path = replayPathW;
            }
            shared->busy.store(false, std::memory_order_release);
            if (IsWindow(targetHwnd)) PostMessageW(targetHwnd, kWmReplaySaved, 0, 0);
        }
    });
}

void HandlePauseToggle(UiState& st) {
    if (!st.engine.IsRecording()) return;
    if (st.engine.IsStreaming()) {
        const bool brbNow = st.engine.ToggleBrb();
        ui::PlayUiSoundCue(st.settings.audioCue, brbNow ? ui::UiSoundCue::Pause : ui::UiSoundCue::Resume, false);
        UpdateTrayIconState(st, true, brbNow);
        SetUiStatus(st, brbNow ? L"BRB Privacy Screen active (mic muted, stream stays live)."
                               : L"Returned from BRB Privacy Screen.");
        RequestRepaint(st);
        return;
    }
    if (st.engine.IsPaused()) {
        ui::PlayUiSoundCue(st.settings.audioCue, ui::UiSoundCue::Resume, true);
        const bool nowPaused = st.engine.TogglePause();
        UpdateTrayIconState(st, true, nowPaused);
        StartUiAnimation(st);
    } else {
        const bool nowPaused = st.engine.TogglePause();
        ui::PlayUiSoundCue(st.settings.audioCue, ui::UiSoundCue::Pause, false);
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
    const float navT = 54.0f;
    const float navH = 30.0f;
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

    // 2. Clean Left-Aligned Underline Navigation Bar (Record | Library | Settings)
    const float tabW = 84.0f;
    L.tabGroupRc = D2D1::RectF(pad, navT, pad + tabW * 3.0f, navT + navH);
    L.navRecordRc = D2D1::RectF(pad, navT, pad + tabW, navT + navH);
    L.navClipsRc = D2D1::RectF(L.navRecordRc.right, navT, L.navRecordRc.right + tabW, navT + navH);
    L.navSettingsRc = D2D1::RectF(L.navClipsRc.right, navT, L.navClipsRc.right + tabW, navT + navH);

    // Status pill in nav bar (used on Library/Settings; on Record tab it docks at the bottom of the Mixer card)
    const float statusMaxW = std::max(160.0f, (W - pad) - (L.tabGroupRc.right + 16.0f));
    const float statusW = std::min(248.0f, statusMaxW);
    L.statusPillRc = D2D1::RectF(W - pad - statusW, navT + 2.0f, W - pad, navT + navH - 2.0f);

    // 3. Subtle Footer Strip
    L.footerRc = D2D1::RectF(0.0f, H - footerH, W, H);
    L.statusTextRc = D2D1::RectF(pad, H - footerH, W - 336.0f, H);
    L.footerRightRc = D2D1::RectF(W - 330.0f, H - footerH, W - pad, H);

    const float contentL = pad;
    const float contentR = W - pad;
    const float contentW = contentR - contentL;
    const float contentT = navT + navH + 8.0f;
    const float contentB = H - footerH - 10.0f;

    if (st.activeTab == 0) {
        const float recentH = 118.0f;
        const float recentT = contentB - recentH;
        const float stageT = contentT;
        const float stageB = recentT - 10.0f;
        const float stageH = stageB - stageT;
        const float colGap = 12.0f;
        const float leftW = (contentW - colGap) * 0.50f;
        const float rightL = contentL + leftW + colGap;

        // Left Card: Studio Control | Right Card: Quick Audio & Stream Mixer
        L.heroCardRc = D2D1::RectF(contentL, stageT, contentL + leftW, stageB);
        L.mixerCardRc = D2D1::RectF(rightL, stageT, contentR, stageB);

        // --- Left Card (Studio Control) ---
        const float lInL = L.heroCardRc.left + 14.0f;
        const float lInR = L.heroCardRc.right - 14.0f;
        const float lInW = lInR - lInL;

        // Capture Source 3-segment switcher
        const float modeT = stageT + 38.0f;
        const float modeB = modeT + 28.0f;
        const float modeSegW = (lInW - 6.0f) / 3.0f;
        L.modeGroupRc = D2D1::RectF(lInL, modeT, lInR, modeB);
        L.modeGameRc = D2D1::RectF(lInL + 3.0f, modeT + 3.0f, lInL + 3.0f + modeSegW, modeB - 3.0f);
        L.modeScreenRc = D2D1::RectF(L.modeGameRc.right, modeT + 3.0f, L.modeGameRc.right + modeSegW, modeB - 3.0f);
        L.modeWindowRc = D2D1::RectF(L.modeScreenRc.right, modeT + 3.0f, lInR - 3.0f, modeB - 3.0f);

        // Target Dropdown + Refresh button
        const float tgtT = modeB + 7.0f;
        const float tgtB = tgtT + 26.0f;
        L.refreshTargetRc = D2D1::RectF(lInR - 26.0f, tgtT, lInR, tgtB);
        L.targetDropRc = D2D1::RectF(lInL, tgtT, L.refreshTargetRc.left - 6.0f, tgtB);

        // Bottom Output Mode switcher inside Left Card - baseline-aligned with Right Card status bar
        const float omB = stageB - 12.0f;
        const float omT = stageB - 38.0f;
        const float omLabelW = 86.0f;
        const float omGroupL = lInL + omLabelW;
        const float omGroupW = std::max(168.0f, lInR - omGroupL);
        const float omSegW = (omGroupW - 6.0f) / 3.0f;
        L.outModeGroupRc = D2D1::RectF(omGroupL, omT, lInR, omB);
        L.outModeRecRc = D2D1::RectF(omGroupL + 3.0f, omT + 3.0f, omGroupL + 3.0f + omSegW, omB - 3.0f);
        L.outModeLiveRc = D2D1::RectF(L.outModeRecRc.right, omT + 3.0f, L.outModeRecRc.right + omSegW, omB - 3.0f);
        L.outModeBothRc = D2D1::RectF(L.outModeLiveRc.right, omT + 3.0f, lInR - 3.0f, omB - 3.0f);

        // Center Hero REC/LIVE Button + Title + Hotkey Hint
        const float remTop = tgtB + 6.0f;
        const float remBot = omT - 6.0f;
        const float remH = std::max(120.0f, remBot - remTop);
        L.recRadius = (remH < 176.0f) ? 38.0f : 44.0f;
        const float blockH = L.recRadius * 2.0f + 40.0f;
        const float recCx = L.heroCardRc.left + leftW * 0.5f;
        const float recCy = remTop + (remH - blockH) * 0.5f + L.recRadius;
        L.recCenter = D2D1::Point2F(recCx, recCy);
        const float hitR = L.recRadius + 10.0f;
        L.recordBtnRc = D2D1::RectF(recCx - hitR, recCy - hitR, recCx + hitR, recCy + hitR);

        L.pauseBtnRc = D2D1::RectF(std::min(lInR - 78.0f, recCx + L.recRadius + 14.0f), recCy - 16.0f,
                                   std::min(lInR, recCx + L.recRadius + 92.0f), recCy + 16.0f);
        L.saveReplayBtnRc = D2D1::RectF(std::max(lInL, recCx - L.recRadius - 94.0f), recCy - 16.0f,
                                        std::max(lInL + 80.0f, recCx - L.recRadius - 14.0f), recCy + 16.0f);

        L.heroTitleRc = D2D1::RectF(lInL, recCy + L.recRadius + 8.0f, lInR, recCy + L.recRadius + 26.0f);
        L.heroSubRc = D2D1::RectF(lInL, L.heroTitleRc.bottom + 1.0f, lInR, L.heroTitleRc.bottom + 16.0f);

        // --- Right Card (Quick Audio & Stream Mixer / Live Preview) ---
        const float rInL = L.mixerCardRc.left + 14.0f;
        const float rInR = L.mixerCardRc.right - 14.0f;
        const float rInW = rInR - rInL;
        L.statusPillRc = D2D1::RectF(rInL, stageB - 38.0f, rInR, stageB - 12.0f);

        const bool previewActive = (!st.engine.IsRecording() && st.settings.livePreview);
        if (previewActive) {
            const float prevMaxH = std::max(120.0f, stageH - 140.0f);
            const float prevH = std::min(prevMaxH, rInW * (9.0f / 16.0f));
            const float prevW = prevH * (16.0f / 9.0f);
            const float prevX = rInL + (rInW - prevW) * 0.5f;
            const float prevY = stageT + 14.0f;
            L.previewStageRc = D2D1::RectF(prevX, prevY, prevX + prevW, prevY + prevH);

            const float gGap = 6.0f;
            const float cellW = (rInW - gGap) * 0.5f;
            const float cellH = 32.0f;
            const float row1T = L.previewStageRc.bottom + 8.0f;
            const float row2T = row1T + cellH + gGap;
            L.quickMicRc = D2D1::RectF(rInL, row1T, rInL + cellW, row1T + cellH);
            L.quickGameAudioRc = D2D1::RectF(rInL + cellW + gGap, row1T, rInR, row1T + cellH);
            L.quickPreviewRc = D2D1::RectF(rInL, row2T, rInL + cellW, row2T + cellH);
            L.quickQualityRc = D2D1::RectF(rInL + cellW + gGap, row2T, rInR, row2T + cellH);
            L.quickTestRc = D2D1::RectF(0.0f, 0.0f, 0.0f, 0.0f);
        } else {
            L.previewStageRc = D2D1::RectF(0.0f, 0.0f, 0.0f, 0.0f);
            const float rowsT = stageT + 38.0f;
            const float rowsB = L.statusPillRc.top - 8.0f;
            const float rGap = 7.0f;
            const float rowH = std::max(44.0f, ((rowsB - rowsT) - rGap * 3.0f) / 4.0f);
            L.quickMicRc = D2D1::RectF(rInL, rowsT, rInR, rowsT + rowH);
            L.quickGameAudioRc = D2D1::RectF(rInL, L.quickMicRc.bottom + rGap, rInR, L.quickMicRc.bottom + rGap + rowH);
            L.quickPreviewRc = D2D1::RectF(rInL, L.quickGameAudioRc.bottom + rGap, rInR, L.quickGameAudioRc.bottom + rGap + rowH);
            L.quickQualityRc = D2D1::RectF(rInL, L.quickPreviewRc.bottom + rGap, rInR, L.quickPreviewRc.bottom + rGap + rowH);
            L.quickMicVolSliderRc = D2D1::RectF(L.quickMicRc.left + 38.0f, L.quickMicRc.bottom - 20.0f, L.quickMicRc.right - 50.0f, L.quickMicRc.bottom - 4.0f);
            L.quickSysVolSliderRc = D2D1::RectF(L.quickGameAudioRc.left + 38.0f, L.quickGameAudioRc.bottom - 20.0f, L.quickGameAudioRc.right - 50.0f, L.quickGameAudioRc.bottom - 4.0f);
            if (st.settings.outputMode != 0) {
                L.quickTestRc = D2D1::RectF(rInR - 64.0f, L.quickQualityRc.top + (rowH - 24.0f) * 0.5f,
                                            rInR - 10.0f, L.quickQualityRc.top + (rowH + 24.0f) * 0.5f);
            } else {
                L.quickTestRc = D2D1::RectF(0.0f, 0.0f, 0.0f, 0.0f);
            }
        }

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
        const float subH = 30.0f;
        const float subW = 94.0f;
        L.setSubGroupRc = D2D1::RectF(contentL, contentT, contentL + subW * 4.0f + 6.0f, contentT + subH);
        L.setSubVideoRc = D2D1::RectF(contentL + 3.0f, contentT + 3.0f, contentL + 3.0f + subW, contentT + subH - 3.0f);
        L.setSubAudioRc = D2D1::RectF(L.setSubVideoRc.right, contentT + 3.0f, L.setSubVideoRc.right + subW, contentT + subH - 3.0f);
        L.setSubStreamRc = D2D1::RectF(L.setSubAudioRc.right, contentT + 3.0f, L.setSubAudioRc.right + subW, contentT + subH - 3.0f);
        L.setSubGeneralRc = D2D1::RectF(L.setSubStreamRc.right, contentT + 3.0f, L.setSubStreamRc.right + subW, contentT + subH - 3.0f);
        L.storageRc = D2D1::RectF(L.setSubGroupRc.right + 12.0f, contentT, contentR, contentT + subH);

        const float bodyT = contentT + subH + 10.0f;
        const float bodyH = std::max(260.0f, contentB - bodyT);
        const float colGap = 12.0f;
        const float halfW = (contentW - colGap) * 0.5f;
        const float leftR = contentL + halfW;
        const float rightL = leftR + colGap;

        if (st.settingsSubTab == 0) {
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
            L.estSizeBoxRc = D2D1::RectF(vL, L.qualSliderRc.bottom + 14.0f, vR, L.videoCardRc.bottom - 14.0f);

            const float aL = L.autoCardRc.left + 16.0f;
            const float aR = L.autoCardRc.right - 16.0f;
            float ay = L.autoCardRc.top + 36.0f;
            const float ebCtrlL = aL + 84.0f;
            const float ebW = ((aR - ebCtrlL) - 12.0f) / 3.0f;
            for (int i = 0; i < 3; ++i) {
                const float x0 = ebCtrlL + static_cast<float>(i) * (ebW + 6.0f);
                L.encBackendRc[i] = D2D1::RectF(x0, ay, x0 + ebW, ay + 26.0f);
            }
            ay += 34.0f;
            L.encPresetDropRc = D2D1::RectF(aL + 84.0f, ay, aR, ay + 28.0f);
            ay += 36.0f;
            L.autoStopDropRc = D2D1::RectF(aL + 84.0f, ay, aR, ay + 28.0f);
            ay += 54.0f;
            L.setSavePathRc = D2D1::RectF(aL, ay, aR, ay + 28.0f);
            ay += 34.0f;
            const float dirBtnW = ((aR - aL) - 8.0f) * 0.5f;
            L.setBrowseRc = D2D1::RectF(aL, ay, aL + dirBtnW, ay + 28.0f);
            L.setOpenDirRc = D2D1::RectF(L.setBrowseRc.right + 8.0f, ay, aR, ay + 28.0f);
            ay += 38.0f;
            L.hwAdvisorBoxRc = D2D1::RectF(aL, ay, aR, L.autoCardRc.bottom - 14.0f);
        } else if (st.settingsSubTab == 1) {
            const float chanH = std::min(200.0f, bodyH - 156.0f);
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
            const float oH = L.audioOptsCardRc.bottom - L.audioOptsCardRc.top;
            const float oStep = std::clamp((oH - 42.0f) / 3.0f, 34.0f, 44.0f);
            float oy = L.audioOptsCardRc.top + 34.0f;
            L.setSepTracksTogRc = D2D1::RectF(oR - 38.0f, oy, oR, oy + 18.0f);
            oy += oStep;
            L.setPttTogRc = D2D1::RectF(oR - 38.0f, oy, oR, oy + 18.0f);
            oy += oStep;
            L.audioSyncPlusRc = D2D1::RectF(oR - 30.0f, oy - 3.0f, oR, oy + 21.0f);
            L.audioSyncValRc = D2D1::RectF(L.audioSyncPlusRc.left - 62.0f, oy - 3.0f, L.audioSyncPlusRc.left - 4.0f, oy + 21.0f);
            L.audioSyncMinusRc = D2D1::RectF(L.audioSyncValRc.left - 34.0f, oy - 3.0f, L.audioSyncValRc.left - 4.0f, oy + 21.0f);
        } else if (st.settingsSubTab == 2) {
            L.streamDestCardRc = D2D1::RectF(contentL, bodyT, leftR, contentB);
            L.streamQualCardRc = D2D1::RectF(rightL, bodyT, contentR, contentB);

            const float sL = L.streamDestCardRc.left + 16.0f;
            const float sR = L.streamDestCardRc.right - 16.0f;
            float sy = L.streamDestCardRc.top + 42.0f;
            L.streamServiceDropRc = D2D1::RectF(sL + 66.0f, sy, sR, sy + 28.0f);
            sy += 44.0f;
            const float sBtnW3 = ((sR - sL) - 12.0f) / 3.0f;
            L.streamUrlBoxRc = D2D1::RectF(sL, sy + 18.0f, sR, sy + 46.0f);
            L.streamUrlPasteRc = D2D1::RectF(sL, sy + 52.0f, sL + sBtnW3, sy + 78.0f);
            L.streamUrlResetRc = D2D1::RectF(L.streamUrlPasteRc.right + 6.0f, sy + 52.0f, L.streamUrlPasteRc.right + 6.0f + sBtnW3, sy + 78.0f);
            L.streamTestRc = D2D1::RectF(L.streamUrlResetRc.right + 6.0f, sy + 52.0f, sR, sy + 78.0f);
            sy += 92.0f;
            L.streamKeyBoxRc = D2D1::RectF(sL, sy + 18.0f, sR, sy + 46.0f);
            L.streamKeyPasteRc = D2D1::RectF(sL, sy + 52.0f, sL + sBtnW3, sy + 78.0f);
            L.streamKeyRevealRc = D2D1::RectF(L.streamKeyPasteRc.right + 6.0f, sy + 52.0f, L.streamKeyPasteRc.right + 6.0f + sBtnW3, sy + 78.0f);
            L.streamKeyClearRc = D2D1::RectF(L.streamKeyRevealRc.right + 6.0f, sy + 52.0f, sR, sy + 78.0f);
            L.streamOpenFbRc = D2D1::RectF(sL, L.streamDestCardRc.bottom - 44.0f, sR, L.streamDestCardRc.bottom - 14.0f);

            const float qL = L.streamQualCardRc.left + 16.0f;
            const float qR = L.streamQualCardRc.right - 16.0f;
            float qy = L.streamQualCardRc.top + 36.0f;
            L.streamFpsRc[1] = D2D1::RectF(qR - 50.0f, qy, qR, qy + 26.0f);
            L.streamFpsRc[0] = D2D1::RectF(L.streamFpsRc[1].left - 54.0f, qy, L.streamFpsRc[1].left - 4.0f, qy + 26.0f);
            L.streamResDropRc = D2D1::RectF(qL + 72.0f, qy, L.streamFpsRc[0].left - 8.0f, qy + 26.0f);
            qy += 34.0f;
            L.streamBitrateDropRc = D2D1::RectF(qL + 72.0f, qy, qR, qy + 26.0f);
            qy += 36.0f;
            const float omW = ((qR - qL) - 12.0f) / 3.0f;
            for (int i = 0; i < 3; ++i) {
                const float x0 = qL + static_cast<float>(i) * (omW + 6.0f);
                L.streamOutModeRc[i] = D2D1::RectF(x0, qy + 16.0f, x0 + omW, qy + 42.0f);
            }
            qy += 50.0f;
            L.streamDynBrTogRc = D2D1::RectF(qR - 38.0f, qy + 3.0f, qR, qy + 21.0f);
            qy += 36.0f;
            L.streamDuckTogRc = D2D1::RectF(qR - 38.0f, qy + 3.0f, qR, qy + 21.0f);
            qy += 38.0f;
            L.streamBrbClearRc = D2D1::RectF(qR - 50.0f, qy + 16.0f, qR, qy + 42.0f);
            L.streamBrbBrowseRc = D2D1::RectF(L.streamBrbClearRc.left - 64.0f, qy + 16.0f, L.streamBrbClearRc.left - 6.0f, qy + 42.0f);
            L.streamBrbBoxRc = D2D1::RectF(qL, qy + 16.0f, L.streamBrbBrowseRc.left - 6.0f, qy + 42.0f);
            qy += 52.0f;
            L.streamSpecBoxRc = D2D1::RectF(qL, qy, qR, L.streamQualCardRc.bottom - 12.0f);
            if (st.hasStreamRec) {
                const float sbCy = (L.streamSpecBoxRc.top + L.streamSpecBoxRc.bottom) * 0.5f;
                L.streamApplyRecRc = D2D1::RectF(L.streamSpecBoxRc.right - 108.0f, sbCy - 14.0f,
                                                 L.streamSpecBoxRc.right - 10.0f, sbCy + 14.0f);
            } else {
                L.streamApplyRecRc = D2D1::RectF(0.0f, 0.0f, 0.0f, 0.0f);
            }
        } else {
            L.setHotkeysCardRc = D2D1::RectF(contentL, bodyT, leftR, bodyT + 178.0f);
            L.setAboutCardRc = D2D1::RectF(contentL, L.setHotkeysCardRc.bottom + 10.0f, leftR, contentB);
            L.setPrefsCardRc = D2D1::RectF(rightL, bodyT, contentR, contentB);

            const float hR = L.setHotkeysCardRc.right - 16.0f;
            L.setHkRecRc = D2D1::RectF(hR - 122.0f, L.setHotkeysCardRc.top + 34.0f, hR, L.setHotkeysCardRc.top + 58.0f);
            L.setHkPauseRc = D2D1::RectF(hR - 122.0f, L.setHotkeysCardRc.top + 66.0f, hR, L.setHotkeysCardRc.top + 90.0f);
            L.setHkMicRc = D2D1::RectF(hR - 122.0f, L.setHotkeysCardRc.top + 98.0f, hR, L.setHotkeysCardRc.top + 122.0f);
            L.setHkReplayRc = D2D1::RectF(hR - 122.0f, L.setHotkeysCardRc.top + 130.0f, hR, L.setHotkeysCardRc.top + 154.0f);

            const float aL = L.setAboutCardRc.left + 16.0f;
            const float aR = L.setAboutCardRc.right - 16.0f;
            const float aB = L.setAboutCardRc.bottom - 16.0f;
            const float aSpan = std::max(180.0f, (aR - aL) - 16.0f);
            const float updW = aSpan * 0.40f;
            const float wnW = aSpan * 0.34f;
            L.setCheckUpdRc = D2D1::RectF(aL, aB - 30.0f, aL + updW, aB);
            L.setWhatsNewRc = D2D1::RectF(L.setCheckUpdRc.right + 8.0f, aB - 30.0f, L.setCheckUpdRc.right + 8.0f + wnW, aB);
            L.setAboutRc = D2D1::RectF(L.setWhatsNewRc.right + 8.0f, aB - 30.0f, aR, aB);

            const float pR = L.setPrefsCardRc.right - 16.0f;
            float py = L.setPrefsCardRc.top + 34.0f;
            const float step = std::clamp((bodyH - 44.0f) / 8.0f, 36.0f, 48.0f);
            L.setCursorTogRc = D2D1::RectF(pR - 38.0f, py, pR, py + 18.0f); py += step;
            L.setBeepTogRc = D2D1::RectF(pR - 38.0f, py, pR, py + 18.0f); py += step;
            L.setHideTogRc = D2D1::RectF(pR - 38.0f, py, pR, py + 18.0f); py += step;
            L.setOverlayTogRc = D2D1::RectF(pR - 38.0f, py, pR, py + 18.0f);
            L.setOverlayCornerRc = D2D1::RectF(L.setOverlayTogRc.left - 88.0f, py - 2.0f, L.setOverlayTogRc.left - 8.0f, py + 20.0f); py += step;
            L.setPostPopupTogRc = D2D1::RectF(pR - 38.0f, py, pR, py + 18.0f); py += step;
            L.setPreviewTogRc = D2D1::RectF(pR - 38.0f, py, pR, py + 18.0f); py += step;
            L.setWinterTogRc = D2D1::RectF(pR - 38.0f, py, pR, py + 18.0f); py += step;
            L.setReplayTogRc = D2D1::RectF(pR - 38.0f, py, pR, py + 18.0f);
            L.setReplayDurRc = D2D1::RectF(L.setReplayTogRc.left - 56.0f, py - 2.0f, L.setReplayTogRc.left - 8.0f, py + 20.0f);
        }
    }
}

bool GetRectForHit(const UiState& st, HitId id, D2D1_RECT_F& outRc, float& outRad) noexcept {
    const UiLayout& L = st.layout;
    outRad = 7.0f;
    switch (id) {
        case HitId::Logo: outRc = L.logoRc; outRad = 8.0f; return true;
        case HitId::VerBadge: outRc = L.verRc; return true;
        case HitId::GpuPill: outRc = L.gpuPillRc; outRad = 12.0f; return true;
        case HitId::UpdateBtn: outRc = L.updateBtnRc; outRad = 8.0f; return true;
        case HitId::NavRecord: outRc = L.navRecordRc; outRad = 7.0f; return true;
        case HitId::NavClips: outRc = L.navClipsRc; outRad = 7.0f; return true;
        case HitId::NavSettings: outRc = L.navSettingsRc; outRad = 7.0f; return true;
        case HitId::OutModeRecord: outRc = L.outModeRecRc; outRad = 6.0f; return true;
        case HitId::OutModeLive: outRc = L.outModeLiveRc; outRad = 6.0f; return true;
        case HitId::OutModeLiveRec: outRc = L.outModeBothRc; outRad = 6.0f; return true;
        case HitId::ModeGame: outRc = L.modeGameRc; return true;
        case HitId::ModeScreen: outRc = L.modeScreenRc; return true;
        case HitId::ModeWindow: outRc = L.modeWindowRc; return true;
        case HitId::TargetDrop: outRc = L.targetDropRc; return true;
        case HitId::RefreshTargetBtn: outRc = L.refreshTargetRc; return true;
        case HitId::RecordBtn: outRc = L.recordBtnRc; outRad = L.recRadius + 10.0f; return true;
        case HitId::PauseBtn: outRc = L.pauseBtnRc; outRad = 16.0f; return true;
        case HitId::SaveReplayBtn: outRc = L.saveReplayBtnRc; outRad = 16.0f; return true;
        case HitId::QuickMicVolSlider: outRc = L.quickMicVolSliderRc; outRad = 4.0f; return true;
        case HitId::QuickSysVolSlider: outRc = L.quickSysVolSliderRc; outRad = 4.0f; return true;
        case HitId::QuickMicPill: outRc = L.quickMicRc; outRad = 9.0f; return true;
        case HitId::QuickGameAudioPill: outRc = L.quickGameAudioRc; outRad = 9.0f; return true;
        case HitId::QuickPreviewPill: outRc = L.quickPreviewRc; outRad = 9.0f; return true;
        case HitId::QuickQualityPill: outRc = L.quickQualityRc; outRad = 9.0f; return true;
        case HitId::QuickStreamTestBtn: outRc = L.quickTestRc; outRad = 6.0f; return true;
        case HitId::RecentShowAllBtn: outRc = L.recentShowAllRc; outRad = 7.0f; return true;
        case HitId::RecentCard0: outRc = L.recentCardRc[0]; outRad = 9.0f; return true;
        case HitId::RecentCard1: outRc = L.recentCardRc[1]; outRad = 9.0f; return true;
        case HitId::RecentCard2: outRc = L.recentCardRc[2]; outRad = 9.0f; return true;
        case HitId::SetSubVideo: outRc = L.setSubVideoRc; outRad = 7.0f; return true;
        case HitId::SetSubAudio: outRc = L.setSubAudioRc; outRad = 7.0f; return true;
        case HitId::SetSubStream: outRc = L.setSubStreamRc; outRad = 7.0f; return true;
        case HitId::StreamServiceDrop: outRc = L.streamServiceDropRc; return true;
        case HitId::StreamUrlPasteBtn: outRc = L.streamUrlPasteRc; return true;
        case HitId::StreamUrlResetBtn: outRc = L.streamUrlResetRc; return true;
        case HitId::StreamTestBtn: outRc = L.streamTestRc; return true;
        case HitId::StreamKeyRevealBtn: outRc = L.streamKeyRevealRc; return true;
        case HitId::StreamKeyPasteBtn: outRc = L.streamKeyPasteRc; return true;
        case HitId::StreamKeyClearBtn: outRc = L.streamKeyClearRc; return true;
        case HitId::StreamOpenFbBtn: outRc = L.streamOpenFbRc; return true;
        case HitId::StreamBitrateDrop: outRc = L.streamBitrateDropRc; return true;
        case HitId::StreamResDrop: outRc = L.streamResDropRc; return true;
        case HitId::StreamFps30: outRc = L.streamFpsRc[0]; outRad = 6.0f; return true;
        case HitId::StreamFps60: outRc = L.streamFpsRc[1]; outRad = 6.0f; return true;
        case HitId::StreamDynBitrateTog: outRc = L.streamDynBrTogRc; outRad = 9.0f; return true;
        case HitId::StreamDuckingTog: outRc = L.streamDuckTogRc; outRad = 9.0f; return true;
        case HitId::StreamBrbBrowseBtn: outRc = L.streamBrbBrowseRc; return true;
        case HitId::StreamBrbClearBtn: outRc = L.streamBrbClearRc; return true;
        case HitId::StreamApplyRecBtn: outRc = L.streamApplyRecRc; outRad = 7.0f; return true;
        case HitId::StreamOutModeRec: outRc = L.streamOutModeRc[0]; outRad = 6.0f; return true;
        case HitId::StreamOutModeLive: outRc = L.streamOutModeRc[1]; outRad = 6.0f; return true;
        case HitId::StreamOutModeBoth: outRc = L.streamOutModeRc[2]; outRad = 6.0f; return true;
        case HitId::SetSubGeneral: outRc = L.setSubGeneralRc; outRad = 7.0f; return true;
        case HitId::CodecHevc: outRc = L.codecRc[0]; outRad = 6.0f; return true;
        case HitId::CodecH264: outRc = L.codecRc[1]; outRad = 6.0f; return true;
        case HitId::CodecAv1: outRc = L.codecRc[2]; outRad = 6.0f; return true;
        case HitId::SizeDrop: outRc = L.sizeDropRc; return true;
        case HitId::FormatMp4: outRc = L.formatMp4Rc; outRad = 6.0f; return true;
        case HitId::FormatMkv: outRc = L.formatMkvRc; outRad = 6.0f; return true;
        case HitId::Fps0: case HitId::Fps1: case HitId::Fps2: case HitId::Fps3:
        case HitId::Fps4: case HitId::Fps5: case HitId::Fps6: case HitId::Fps7:
            outRc = L.fpsRc[static_cast<int>(id) - static_cast<int>(HitId::Fps0)]; outRad = 6.0f; return true;
        case HitId::QualPresetDrop: outRc = L.qualPresetDropRc; return true;
        case HitId::QualSlider: outRc = L.qualSliderRc; outRad = 6.0f; return true;
        case HitId::AudioQualDrop: outRc = L.audioQualDropRc; return true;
        case HitId::SysDevDrop: outRc = L.sysDevDropRc; return true;
        case HitId::SysVolSlider: outRc = L.sysVolSliderRc; outRad = 6.0f; return true;
        case HitId::MicToggle: outRc = L.micToggleRc; outRad = 9.0f; return true;
        case HitId::CleanMicModeBtn: outRc = L.cleanMicModeRc; outRad = 6.0f; return true;
        case HitId::MicBoostBtn: outRc = L.micBoostRc; outRad = 6.0f; return true;
        case HitId::MicDevDrop: outRc = L.micDevDropRc; return true;
        case HitId::MicVolSlider: outRc = L.micVolSliderRc; outRad = 6.0f; return true;
        case HitId::EncBackendAuto: outRc = L.encBackendRc[0]; outRad = 6.0f; return true;
        case HitId::EncBackendGpu: outRc = L.encBackendRc[1]; outRad = 6.0f; return true;
        case HitId::EncBackendCpu: outRc = L.encBackendRc[2]; outRad = 6.0f; return true;
        case HitId::EncPresetDrop: outRc = L.encPresetDropRc; return true;
        case HitId::AutoStopDrop: outRc = L.autoStopDropRc; return true;
        case HitId::ClipsSearchBox: outRc = L.clipsSearchRc; return true;
        case HitId::ClipsSortBtn: outRc = L.clipsSortRc; return true;
        case HitId::ClipsSelectAllBtn: outRc = L.clipsSelectAllRc; return true;
        case HitId::ClipsBulkDeleteBtn: outRc = L.clipsBulkDelRc; return true;
        case HitId::ClipsRefreshBtn: outRc = L.clipsRefreshRc; return true;
        case HitId::ClipsOpenDirBtn: outRc = L.clipsOpenDirRc; return true;
        case HitId::SetHkRecBtn: outRc = L.setHkRecRc; return true;
        case HitId::SetHkPauseBtn: outRc = L.setHkPauseRc; return true;
        case HitId::SetHkMicBtn: outRc = L.setHkMicRc; return true;
        case HitId::SetHkReplayBtn: outRc = L.setHkReplayRc; return true;
        case HitId::SetBrowseBtn: outRc = L.setBrowseRc; return true;
        case HitId::SetOpenDirBtn: outRc = L.setOpenDirRc; return true;
        case HitId::SetCursorToggle: outRc = L.setCursorTogRc; outRad = 10.0f; return true;
        case HitId::SetBeepToggle: outRc = L.setBeepTogRc; outRad = 10.0f; return true;
        case HitId::SetHideToggle: outRc = L.setHideTogRc; outRad = 10.0f; return true;
        case HitId::SetOverlayToggle: outRc = L.setOverlayTogRc; outRad = 10.0f; return true;
        case HitId::SetOverlayCornerBtn: outRc = L.setOverlayCornerRc; outRad = 6.0f; return true;
        case HitId::SetPostPopupToggle: outRc = L.setPostPopupTogRc; outRad = 10.0f; return true;
        case HitId::SetPreviewToggle: outRc = L.setPreviewTogRc; outRad = 10.0f; return true;
        case HitId::SetWinterToggle: outRc = L.setWinterTogRc; outRad = 10.0f; return true;
        case HitId::SetReplayToggle: outRc = L.setReplayTogRc; outRad = 10.0f; return true;
        case HitId::SetReplayDurBtn: outRc = L.setReplayDurRc; outRad = 6.0f; return true;
        case HitId::SetSepTracksToggle: outRc = L.setSepTracksTogRc; outRad = 9.0f; return true;
        case HitId::SetPttToggle: outRc = L.setPttTogRc; outRad = 9.0f; return true;
        case HitId::AudioSyncMinusBtn: outRc = L.audioSyncMinusRc; outRad = 6.0f; return true;
        case HitId::AudioSyncResetBtn: outRc = L.audioSyncValRc; outRad = 6.0f; return true;
        case HitId::AudioSyncPlusBtn: outRc = L.audioSyncPlusRc; outRad = 6.0f; return true;
        case HitId::SetCheckUpdateBtn: outRc = L.setCheckUpdRc; return true;
        case HitId::SetWhatsNewBtn: outRc = L.setWhatsNewRc; return true;
        case HitId::SetAboutBtn: outRc = L.setAboutRc; return true;
        default: return false;
    }
}

HitId HitTest(const UiState& st, float x, float y, int& outClipRow, int& outClipAct) {
    outClipRow = -1;
    outClipAct = 0;
    const UiLayout& L = st.layout;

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
        const float dx = x - L.recCenter.x;
        const float dy = y - L.recCenter.y;
        const float hitR = L.recRadius + 10.0f;
        if (dx * dx + dy * dy <= hitR * hitR) return HitId::RecordBtn;
        if (st.engine.IsRecording() && PtInDipRect(x, y, L.pauseBtnRc)) return HitId::PauseBtn;
        if (st.engine.IsRecording() && st.engine.IsReplayBufferActive() && PtInDipRect(x, y, L.saveReplayBtnRc)) return HitId::SaveReplayBtn;

        if (PtInDipRect(x, y, L.modeGameRc)) return HitId::ModeGame;
        if (PtInDipRect(x, y, L.modeScreenRc)) return HitId::ModeScreen;
        if (PtInDipRect(x, y, L.modeWindowRc)) return HitId::ModeWindow;
        if (PtInDipRect(x, y, L.outModeRecRc)) return HitId::OutModeRecord;
        if (PtInDipRect(x, y, L.outModeLiveRc)) return HitId::OutModeLive;
        if (PtInDipRect(x, y, L.outModeBothRc)) return HitId::OutModeLiveRec;
        if (PtInDipRect(x, y, L.targetDropRc)) return HitId::TargetDrop;
        if (PtInDipRect(x, y, L.refreshTargetRc)) return HitId::RefreshTargetBtn;

        if (L.quickMicVolSliderRc.right > L.quickMicVolSliderRc.left && PtInDipRect(x, y, L.quickMicVolSliderRc)) return HitId::QuickMicVolSlider;
        if (L.quickSysVolSliderRc.right > L.quickSysVolSliderRc.left && PtInDipRect(x, y, L.quickSysVolSliderRc)) return HitId::QuickSysVolSlider;
        if (PtInDipRect(x, y, L.quickMicRc)) return HitId::QuickMicPill;
        if (PtInDipRect(x, y, L.quickGameAudioRc)) return HitId::QuickGameAudioPill;
        if (PtInDipRect(x, y, L.quickPreviewRc)) return HitId::QuickPreviewPill;
        if (L.quickTestRc.right > L.quickTestRc.left && PtInDipRect(x, y, L.quickTestRc)) return HitId::QuickStreamTestBtn;
        if (PtInDipRect(x, y, L.quickQualityRc)) return HitId::QuickQualityPill;

        if (PtInDipRect(x, y, L.recentShowAllRc)) return HitId::RecentShowAllBtn;
        for (int i = 0; i < 3 && static_cast<size_t>(i) < st.clips.size(); ++i) {
            if (PtInDipRect(x, y, L.recentCardRc[i])) {
                return static_cast<HitId>(static_cast<int>(HitId::RecentCard0) + i);
            }
        }
    } else if (st.activeTab == 1) {
        if (PtInDipRect(x, y, L.clipsSearchRc)) return HitId::ClipsSearchBox;
        if (PtInDipRect(x, y, L.clipsSortRc)) return HitId::ClipsSortBtn;
        if (PtInDipRect(x, y, L.clipsSelectAllRc)) return HitId::ClipsSelectAllBtn;
        if (!st.selectedClips.empty() && PtInDipRect(x, y, L.clipsBulkDelRc)) return HitId::ClipsBulkDeleteBtn;
        if (PtInDipRect(x, y, L.clipsRefreshRc)) return HitId::ClipsRefreshBtn;
        if (PtInDipRect(x, y, L.clipsOpenDirRc)) return HitId::ClipsOpenDirBtn;
        if (PtInDipRect(x, y, L.clipsListRc)) {
            for (const auto& row : L.clipRows) {
                if (PtInDipRect(x, y, row.rowRc)) {
                    outClipRow = row.clipIndex;
                    if (PtInDipRect(x, y, row.checkRc)) outClipAct = 4;
                    else if (PtInDipRect(x, y, row.playRc) || PtInDipRect(x, y, row.thumbRc)) outClipAct = 1;
                    else if (PtInDipRect(x, y, row.trimRc)) outClipAct = 2;
                    else if (PtInDipRect(x, y, row.delRc)) outClipAct = 3;
                    return HitId::None;
                }
            }
        }
    } else {
        if (PtInDipRect(x, y, L.setSubVideoRc)) return HitId::SetSubVideo;
        if (PtInDipRect(x, y, L.setSubAudioRc)) return HitId::SetSubAudio;
        if (PtInDipRect(x, y, L.setSubStreamRc)) return HitId::SetSubStream;
        if (PtInDipRect(x, y, L.setSubGeneralRc)) return HitId::SetSubGeneral;

        if (st.settingsSubTab == 0) {
            if (PtInDipRect(x, y, L.codecRc[0])) return HitId::CodecHevc;
            if (PtInDipRect(x, y, L.codecRc[1])) return HitId::CodecH264;
            if (PtInDipRect(x, y, L.codecRc[2])) return HitId::CodecAv1;
            if (PtInDipRect(x, y, L.sizeDropRc)) return HitId::SizeDrop;
            if (PtInDipRect(x, y, L.formatMp4Rc)) return HitId::FormatMp4;
            if (PtInDipRect(x, y, L.formatMkvRc)) return HitId::FormatMkv;
            for (int i = 0; i < 8; ++i) {
                if (PtInDipRect(x, y, L.fpsRc[i])) return static_cast<HitId>(static_cast<int>(HitId::Fps0) + i);
            }
            if (PtInDipRect(x, y, L.qualPresetDropRc)) return HitId::QualPresetDrop;
            if (PtInDipRect(x, y, L.qualSliderRc)) return HitId::QualSlider;
            if (PtInDipRect(x, y, L.encBackendRc[0])) return HitId::EncBackendAuto;
            if (PtInDipRect(x, y, L.encBackendRc[1])) return HitId::EncBackendGpu;
            if (PtInDipRect(x, y, L.encBackendRc[2])) return HitId::EncBackendCpu;
            if (PtInDipRect(x, y, L.encPresetDropRc)) return HitId::EncPresetDrop;
            if (PtInDipRect(x, y, L.autoStopDropRc)) return HitId::AutoStopDrop;
            if (PtInDipRect(x, y, L.setBrowseRc) || PtInDipRect(x, y, L.setSavePathRc)) return HitId::SetBrowseBtn;
            if (PtInDipRect(x, y, L.setOpenDirRc)) return HitId::SetOpenDirBtn;
        } else if (st.settingsSubTab == 1) {
            if (PtInDipRect(x, y, L.audioQualDropRc)) return HitId::AudioQualDrop;
            if (PtInDipRect(x, y, L.sysDevDropRc)) return HitId::SysDevDrop;
            if (PtInDipRect(x, y, L.sysVolSliderRc)) return HitId::SysVolSlider;
            if (PtInDipRect(x, y, L.micToggleRc)) return HitId::MicToggle;
            if (PtInDipRect(x, y, L.cleanMicModeRc)) return HitId::CleanMicModeBtn;
            if (PtInDipRect(x, y, L.micBoostRc)) return HitId::MicBoostBtn;
            if (PtInDipRect(x, y, L.micDevDropRc)) return HitId::MicDevDrop;
            if (PtInDipRect(x, y, L.micVolSliderRc)) return HitId::MicVolSlider;
            if (PtInDipRect(x, y, L.setSepTracksTogRc)) return HitId::SetSepTracksToggle;
            if (PtInDipRect(x, y, L.setPttTogRc)) return HitId::SetPttToggle;
            if (PtInDipRect(x, y, L.audioSyncMinusRc)) return HitId::AudioSyncMinusBtn;
            if (PtInDipRect(x, y, L.audioSyncValRc)) return HitId::AudioSyncResetBtn;
            if (PtInDipRect(x, y, L.audioSyncPlusRc)) return HitId::AudioSyncPlusBtn;
        } else if (st.settingsSubTab == 2) {
            if (PtInDipRect(x, y, L.streamServiceDropRc)) return HitId::StreamServiceDrop;
            if (PtInDipRect(x, y, L.streamUrlPasteRc)) return HitId::StreamUrlPasteBtn;
            if (PtInDipRect(x, y, L.streamUrlResetRc)) return HitId::StreamUrlResetBtn;
            if (PtInDipRect(x, y, L.streamTestRc)) return HitId::StreamTestBtn;
            if (PtInDipRect(x, y, L.streamKeyPasteRc)) return HitId::StreamKeyPasteBtn;
            if (PtInDipRect(x, y, L.streamKeyRevealRc)) return HitId::StreamKeyRevealBtn;
            if (PtInDipRect(x, y, L.streamKeyClearRc)) return HitId::StreamKeyClearBtn;
            if (PtInDipRect(x, y, L.streamOpenFbRc)) return HitId::StreamOpenFbBtn;
            if (PtInDipRect(x, y, L.streamResDropRc)) return HitId::StreamResDrop;
            if (PtInDipRect(x, y, L.streamFpsRc[0])) return HitId::StreamFps30;
            if (PtInDipRect(x, y, L.streamFpsRc[1])) return HitId::StreamFps60;
            if (PtInDipRect(x, y, L.streamBitrateDropRc)) return HitId::StreamBitrateDrop;
            if (PtInDipRect(x, y, L.streamDynBrTogRc)) return HitId::StreamDynBitrateTog;
            if (PtInDipRect(x, y, L.streamDuckTogRc)) return HitId::StreamDuckingTog;
            if (PtInDipRect(x, y, L.streamBrbBrowseRc)) return HitId::StreamBrbBrowseBtn;
            if (PtInDipRect(x, y, L.streamBrbClearRc)) return HitId::StreamBrbClearBtn;
            if (L.streamApplyRecRc.right > L.streamApplyRecRc.left && PtInDipRect(x, y, L.streamApplyRecRc)) return HitId::StreamApplyRecBtn;
            if (PtInDipRect(x, y, L.streamOutModeRc[0])) return HitId::StreamOutModeRec;
            if (PtInDipRect(x, y, L.streamOutModeRc[1])) return HitId::StreamOutModeLive;
            if (PtInDipRect(x, y, L.streamOutModeRc[2])) return HitId::StreamOutModeBoth;
        } else {
            if (PtInDipRect(x, y, L.setHkRecRc)) return HitId::SetHkRecBtn;
            if (PtInDipRect(x, y, L.setHkPauseRc)) return HitId::SetHkPauseBtn;
            if (PtInDipRect(x, y, L.setHkMicRc)) return HitId::SetHkMicBtn;
            if (PtInDipRect(x, y, L.setHkReplayRc)) return HitId::SetHkReplayBtn;
            if (PtInDipRect(x, y, L.setCursorTogRc)) return HitId::SetCursorToggle;
            if (PtInDipRect(x, y, L.setBeepTogRc)) return HitId::SetBeepToggle;
            if (PtInDipRect(x, y, L.setHideTogRc)) return HitId::SetHideToggle;
            if (PtInDipRect(x, y, L.setOverlayTogRc)) return HitId::SetOverlayToggle;
            if (PtInDipRect(x, y, L.setOverlayCornerRc)) return HitId::SetOverlayCornerBtn;
            if (PtInDipRect(x, y, L.setPostPopupTogRc)) return HitId::SetPostPopupToggle;
            if (PtInDipRect(x, y, L.setPreviewTogRc)) return HitId::SetPreviewToggle;
            if (PtInDipRect(x, y, L.setWinterTogRc)) return HitId::SetWinterToggle;
            if (PtInDipRect(x, y, L.setReplayTogRc)) return HitId::SetReplayToggle;
            if (PtInDipRect(x, y, L.setReplayDurRc)) return HitId::SetReplayDurBtn;
            if (PtInDipRect(x, y, L.setCheckUpdRc)) return HitId::SetCheckUpdateBtn;
            if (PtInDipRect(x, y, L.setWhatsNewRc)) return HitId::SetWhatsNewBtn;
            if (PtInDipRect(x, y, L.setAboutRc)) return HitId::SetAboutBtn;
        }
    }
    return HitId::None;
}

bool IsHitInteractive(const UiState& st, HitId id) noexcept {
    if (id == HitId::None) return false;
    const bool rec = st.engine.IsRecording();
    switch (id) {
        case HitId::Logo: case HitId::VerBadge: case HitId::MinBtn: case HitId::CloseBtn:
        case HitId::NavRecord: case HitId::NavClips: case HitId::NavSettings:
        case HitId::SetSubVideo: case HitId::SetSubAudio: case HitId::SetSubStream: case HitId::SetSubGeneral:
        case HitId::StreamOpenFbBtn: case HitId::StreamKeyRevealBtn: case HitId::StreamTestBtn: case HitId::QuickStreamTestBtn:
        case HitId::RecordBtn: case HitId::SetOpenDirBtn:
        case HitId::SetWhatsNewBtn: case HitId::SetAboutBtn: case HitId::SetWinterToggle:
        case HitId::RecentShowAllBtn:
        case HitId::ClipsSearchBox: case HitId::ClipsSortBtn: case HitId::ClipsSelectAllBtn:
        case HitId::ClipsRefreshBtn: case HitId::ClipsOpenDirBtn:
            return true;
        case HitId::RecentCard0: return st.clips.size() >= 1;
        case HitId::RecentCard1: return st.clips.size() >= 2;
        case HitId::RecentCard2: return st.clips.size() >= 3;
        case HitId::QuickMicPill:
            return !rec || (st.settings.enableMic && !st.settings.pushToTalk);
        case HitId::ClipsBulkDeleteBtn:
            return !rec && !st.selectedClips.empty();
        case HitId::SetOverlayCornerBtn:
            return !rec && st.settings.showOverlay;
        case HitId::UpdateBtn: case HitId::SetCheckUpdateBtn:
            return !rec && !st.updateBusy.load(std::memory_order_acquire);
        case HitId::PauseBtn:
            return rec;
        case HitId::SaveReplayBtn:
            return rec && st.engine.IsReplayBufferActive();
        case HitId::QuickSysVolSlider:
            return st.settings.audioQualityPreset > 0;
        case HitId::QuickMicVolSlider:
            return st.settings.enableMic;
        case HitId::SetReplayDurBtn:
            return !rec && st.settings.replayBufferEnabled;
        case HitId::StreamBrbClearBtn:
            return !rec && !st.settings.brbImagePath.empty();
        case HitId::StreamApplyRecBtn:
            return !rec && st.hasStreamRec;
        case HitId::TargetDrop:
            return !rec && (st.settings.captureMode == 0 || st.settings.captureMode == 2);
        case HitId::RefreshTargetBtn:
            return !rec;
        case HitId::SysDevDrop:
            return !rec && st.settings.audioQualityPreset > 0;
        case HitId::SysVolSlider:
            return st.settings.audioQualityPreset > 0;
        case HitId::CleanMicModeBtn: case HitId::MicBoostBtn: case HitId::MicDevDrop:
            return !rec && st.settings.enableMic;
        case HitId::MicToggle:
            return !rec || (st.settings.enableMic && !st.settings.pushToTalk);
        case HitId::MicVolSlider:
            return st.settings.enableMic;
        case HitId::CodecAv1:
            return !rec && st.av1Supported;
        case HitId::GpuPill:
            return !rec && !st.gpus.empty();
        default:
            return !rec;
    }
}

std::vector<HitId> GetFocusableOrder(const UiState& st) {
    std::vector<HitId> candidates;
    if (st.activeTab == 0) {
        candidates = {
            HitId::NavRecord, HitId::NavClips, HitId::NavSettings,
            HitId::ModeGame, HitId::ModeScreen, HitId::ModeWindow, HitId::TargetDrop, HitId::RefreshTargetBtn,
            HitId::RecordBtn, HitId::PauseBtn,
            HitId::OutModeRecord, HitId::OutModeLive, HitId::OutModeLiveRec,
                             HitId::SaveReplayBtn, HitId::QuickMicPill, HitId::QuickMicVolSlider, HitId::QuickGameAudioPill, HitId::QuickSysVolSlider, HitId::QuickPreviewPill, HitId::QuickQualityPill, HitId::QuickStreamTestBtn,
            HitId::RecentShowAllBtn, HitId::RecentCard0, HitId::RecentCard1, HitId::RecentCard2
        };
    } else if (st.activeTab == 1) {
        candidates = {
            HitId::NavRecord, HitId::NavClips, HitId::NavSettings,
            HitId::ClipsSearchBox, HitId::ClipsSelectAllBtn, HitId::ClipsBulkDeleteBtn,
            HitId::ClipsSortBtn, HitId::ClipsRefreshBtn, HitId::ClipsOpenDirBtn
        };
    } else {
        candidates = {
            HitId::NavRecord, HitId::NavClips, HitId::NavSettings,
            HitId::SetSubVideo, HitId::SetSubAudio, HitId::SetSubStream, HitId::SetSubGeneral
        };
        if (st.settingsSubTab == 0) {
            for (HitId id : {HitId::CodecHevc, HitId::CodecH264, HitId::CodecAv1, HitId::SizeDrop, HitId::FormatMp4, HitId::FormatMkv,
                             HitId::Fps0, HitId::Fps1, HitId::Fps2, HitId::Fps3, HitId::Fps4, HitId::Fps5, HitId::Fps6, HitId::Fps7,
                             HitId::QualPresetDrop, HitId::QualSlider, HitId::EncBackendAuto, HitId::EncBackendGpu, HitId::EncBackendCpu, HitId::EncPresetDrop, HitId::AutoStopDrop, HitId::SetBrowseBtn, HitId::SetOpenDirBtn}) {
                candidates.push_back(id);
            }
        } else if (st.settingsSubTab == 1) {
            for (HitId id : {HitId::AudioQualDrop, HitId::SysDevDrop, HitId::SysVolSlider,
                             HitId::MicToggle, HitId::CleanMicModeBtn, HitId::MicBoostBtn, HitId::MicDevDrop, HitId::MicVolSlider,
                             HitId::SetSepTracksToggle, HitId::SetPttToggle, HitId::AudioSyncMinusBtn, HitId::AudioSyncResetBtn, HitId::AudioSyncPlusBtn}) {
                candidates.push_back(id);
            }
        } else if (st.settingsSubTab == 2) {
            for (HitId id : {HitId::StreamServiceDrop, HitId::StreamUrlPasteBtn, HitId::StreamUrlResetBtn,
                             HitId::StreamKeyPasteBtn, HitId::StreamKeyRevealBtn, HitId::StreamKeyClearBtn,
                             HitId::StreamTestBtn, HitId::StreamOpenFbBtn, HitId::StreamResDrop, HitId::StreamFps30, HitId::StreamFps60, HitId::StreamBitrateDrop,
                             HitId::StreamDynBitrateTog, HitId::StreamDuckingTog, HitId::StreamBrbBrowseBtn, HitId::StreamBrbClearBtn, HitId::StreamApplyRecBtn,
                             HitId::StreamOutModeRec, HitId::StreamOutModeLive, HitId::StreamOutModeBoth}) {
                candidates.push_back(id);
            }
        } else {
            for (HitId id : {HitId::SetHkRecBtn, HitId::SetHkPauseBtn, HitId::SetHkMicBtn, HitId::SetHkReplayBtn,
                             HitId::SetCursorToggle, HitId::SetBeepToggle, HitId::SetHideToggle,
                             HitId::SetOverlayCornerBtn, HitId::SetOverlayToggle, HitId::SetPostPopupToggle, HitId::SetPreviewToggle, HitId::SetWinterToggle, HitId::SetReplayDurBtn, HitId::SetReplayToggle,
                             HitId::SetCheckUpdateBtn, HitId::SetWhatsNewBtn, HitId::SetAboutBtn}) {
                candidates.push_back(id);
            }
        }
    }
    std::vector<HitId> out;
    for (HitId id : candidates) {
        if (IsHitInteractive(st, id)) out.push_back(id);
    }
    return out;
}

// ==================== DIRECT2D CONCEPT 1 MINIMALIST PAINTING ====================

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
    auto hovT = [&](HitId id) noexcept -> float {
        auto it = st.animHover.find(static_cast<int>(id));
        return (it != st.animHover.end()) ? it->second : 0.0f;
    };
    auto preT = [&](HitId id) noexcept -> float {
        auto it = st.animPress.find(static_cast<int>(id));
        return (it != st.animPress.end()) ? it->second : 0.0f;
    };
    auto rowHovT = [&](int clipIdx) noexcept -> float {
        auto it = st.animClipRowHover.find(clipIdx);
        return (it != st.animClipRowHover.end()) ? it->second : 0.0f;
    };
    auto btnFill = [&](HitId id, const D2D1_COLOR_F& idle, const D2D1_COLOR_F& hov,
                       const D2D1_COLOR_F& pre = theme::kSurfacePress) noexcept -> D2D1_COLOR_F {
        return theme::LerpColor(theme::LerpColor(idle, hov, hovT(id)), pre, preT(id));
    };
    auto pressRc = [&](const D2D1_RECT_F& rc, HitId id) noexcept -> D2D1_RECT_F {
        const float p = preT(id);
        if (p <= 0.01f) return rc;
        const float inset = 0.65f * p;
        const float dy = 0.75f * p;
        return D2D1::RectF(rc.left + inset, rc.top + dy, rc.right - inset, rc.bottom + dy - inset * 0.5f);
    };

    R.Clear(theme::kBg);

    // 1. Minimalist Top Bar (50 DIP) with crisp 1px divider
    R.FillRoundRect(D2D1::RectF(0.0f, 0.0f, W, 50.0f), 0.0f, theme::kSidebar);
    R.FillRoundRect(D2D1::RectF(0.0f, 49.0f, W, 50.0f), 0.0f, theme::kCardBorder);

    const float logoH = hovT(HitId::Logo);
    if (logoH > 0.01f) R.FillRoundRect(pressRc(L.logoRc, HitId::Logo), 8.0f, theme::LerpColor(theme::kSidebar, theme::kCard, logoH));
    R.DrawLogo(D2D1::RectF(L.logoRc.left + 2.0f, L.logoRc.top + 3.0f, L.logoRc.left + 24.0f, L.logoRc.top + 25.0f));
    R.DrawLabel(L"RecBai", D2D1::RectF(L.logoRc.left + 30.0f, L.logoRc.top, L.logoRc.right, L.logoRc.bottom),
                TextStyle::Brand, theme::kText);

    R.DrawButton(pressRc(L.verRc, HitId::VerBadge), 6.0f, L"v" + ui::Utf8ToWide(kAppVersion),
                 btnFill(HitId::VerBadge, theme::kCard, theme::kSurfaceHover),
                 theme::kCardBorder, theme::LerpColor(theme::kTextMuted, theme::kText, hovT(HitId::VerBadge)), TextStyle::Caption, false);

    // Header Right: Subtle GPU pill + Update + Window Controls
    const D2D1_RECT_F gpuRc = pressRc(L.gpuPillRc, HitId::GpuPill);
    const D2D1_COLOR_F gpuFill = rec ? theme::kDisabledBg : btnFill(HitId::GpuPill, theme::kCard, theme::kCardHover);
    const D2D1_COLOR_F gpuBorder = (!rec && st.gpus.size() > 1)
                                       ? theme::LerpColor(theme::kCardBorder, theme::kAccentAmber, hovT(HitId::GpuPill))
                                       : theme::kCardBorder;
    R.DrawCard(gpuRc, 12.0f, gpuFill, gpuBorder);
    R.FillRoundRect(D2D1::RectF(gpuRc.left + 8.0f, gpuRc.top + 8.5f,
                                gpuRc.left + 15.0f, gpuRc.top + 15.5f),
                    3.5f, rec ? theme::kAccentRedHi : theme::kAccentGreen);
    R.DrawLabel(st.gpuPillText,
                D2D1::RectF(gpuRc.left + 20.0f, gpuRc.top, gpuRc.right - 8.0f, gpuRc.bottom),
                TextStyle::Caption, rec ? theme::kDisabledText : theme::LerpColor(theme::kTextSec, theme::kText, hovT(HitId::GpuPill)));

    if (st.updateProgress >= 0) {
        R.DrawCard(L.progressBarRc, 5.0f, theme::kWell, theme::kCardBorder);
        const float pct = static_cast<float>(std::clamp(st.updateProgress, 0, 100)) / 100.0f;
        const float fillW = (L.progressBarRc.right - L.progressBarRc.left - 2.0f) * pct;
        if (fillW > 1.0f) {
            R.FillRoundRect(D2D1::RectF(L.progressBarRc.left + 1.0f, L.progressBarRc.top + 1.0f,
                                        L.progressBarRc.left + 1.0f + fillW, L.progressBarRc.bottom - 1.0f),
                            4.0f, (st.updateProgress >= 100) ? theme::kAccentGreen : theme::kAccentAmber);
        }
    }

    const bool updDisabled = rec || st.updateBusy.load(std::memory_order_acquire);
    R.DrawButton(pressRc(L.updateBtnRc, HitId::UpdateBtn), 7.0f, L"Update",
                 btnFill(HitId::UpdateBtn, theme::kCard, theme::kSurfaceHover),
                 theme::kCardBorder, theme::LerpColor(theme::kTextSec, theme::kText, hovT(HitId::UpdateBtn)), TextStyle::Caption, updDisabled);

    const D2D1_RECT_F minRc = pressRc(L.minBtnRc, HitId::MinBtn);
    R.DrawCard(minRc, 7.0f, btnFill(HitId::MinBtn, theme::kCard, theme::kSurfaceHover), theme::kCardBorder);
    R.DrawIcon(VectorIcon::Minimize, D2D1::RectF(minRc.left + 7.0f, minRc.top + 6.0f, minRc.right - 7.0f, minRc.bottom - 6.0f),
               theme::LerpColor(theme::kTextSec, theme::kText, hovT(HitId::MinBtn)), 1.5f);

    const D2D1_RECT_F closeRc = pressRc(L.closeBtnRc, HitId::CloseBtn);
    R.DrawCard(closeRc, 7.0f, btnFill(HitId::CloseBtn, theme::kCard, theme::kAccentRed, theme::kAccentRedDk),
               theme::LerpColor(theme::kCardBorder, theme::kAccentRed, hovT(HitId::CloseBtn)));
    R.DrawIcon(VectorIcon::Close, D2D1::RectF(closeRc.left + 8.0f, closeRc.top + 6.0f, closeRc.right - 8.0f, closeRc.bottom - 6.0f), theme::kText, 1.5f);

    // 2. Clean Left-Aligned Underline Navigation Bar (Record | Library | Settings)
    const bool liveModeSelected = (st.settings.outputMode != 0);
    const D2D1_COLOR_F navAccent = liveModeSelected ? theme::kAccentBlueHi : theme::kAccentAmber;

    R.FillRoundRect(D2D1::RectF(0.0f, L.tabGroupRc.bottom - 1.0f, W, L.tabGroupRc.bottom), 0.0f, theme::kCardBorder);
    const float navPillX = st.animNavInit ? st.animNavX
                                          : ((st.activeTab == 0) ? L.navRecordRc.left
                                           : (st.activeTab == 1) ? L.navClipsRc.left : L.navSettingsRc.left);
    const float navSegW = L.navRecordRc.right - L.navRecordRc.left;
    R.FillRoundRect(D2D1::RectF(navPillX + 6.0f, L.tabGroupRc.bottom - 2.5f, navPillX + navSegW - 6.0f, L.tabGroupRc.bottom),
                    1.5f, navAccent);
    auto drawTabLbl = [&](const D2D1_RECT_F& rc, HitId id, int idx, const wchar_t* lbl) {
        const bool active = (st.activeTab == idx);
        if (active) {
            R.FillRoundRect(D2D1::RectF(rc.left + 8.0f, rc.top + 11.5f, rc.left + 14.0f, rc.top + 17.5f), 3.0f, navAccent);
        }
        R.DrawLabel(lbl, D2D1::RectF(rc.left + (active ? 10.0f : 0.0f), rc.top, rc.right, rc.bottom - 2.0f),
                    active ? TextStyle::SmallBold : TextStyle::Small,
                    active ? theme::kText : theme::LerpColor(theme::kTextMuted, theme::kText, hovT(id)),
                    DWRITE_TEXT_ALIGNMENT_CENTER);
    };
    drawTabLbl(L.navRecordRc, HitId::NavRecord, 0, L"Record");
    drawTabLbl(L.navClipsRc, HitId::NavClips, 1, L"Library");
    drawTabLbl(L.navSettingsRc, HitId::NavSettings, 2, L"Settings");

    const auto curStats = rec ? st.engine.GetStats() : RecorderStats{};
    const D2D1_COLOR_F liveHealthCol = !rec ? theme::kAccentGreen
                                     : (curStats.streaming
                                            ? (curStats.brbActive ? theme::kAccentAmberHi
                                             : (curStats.streamHealth == StreamHealth::Reconnecting ? theme::kAccentRedHi
                                              : (curStats.streamHealth == StreamHealth::Congested ? theme::kAccentAmberHi : theme::kAccentGreen)))
                                            : (paused ? theme::kAccentAmberHi : theme::kAccentRedHi));
    std::wstring pillTxt;
    if (rec) {
        const wchar_t* tag = curStats.streaming
                                 ? (curStats.brbActive ? L"BRB  \u2022  "
                                  : (curStats.streamHealth == StreamHealth::Reconnecting ? L"RECONN  \u2022  "
                                   : (curStats.streamHealth == StreamHealth::Congested ? L"LIVE (ABR)  \u2022  " : L"LIVE  \u2022  ")))
                                 : (paused ? L"Paused  \u2022  " : L"REC  \u2022  ");
        pillTxt = std::wstring(tag) + st.timerText;
    } else if (st.settings.captureMode == 1) {
        pillTxt = st.detectedGameTitle.empty() ? L"Idle  \u2022  Waiting for active game" : (L"Ready  \u2022  " + st.detectedGameTitle);
    } else {
        pillTxt = L"Ready  \u2022  " + ActiveTargetLabel(st);
    }

    auto drawStatusBar = [&](const D2D1_RECT_F& rc, float rad) {
        R.DrawCard(rc, rad, theme::kWell, rec ? liveHealthCol : theme::kCardBorder);
        const float cy = (rc.top + rc.bottom) * 0.5f;
        R.FillRoundRect(D2D1::RectF(rc.left + 10.0f, cy - 3.5f, rc.left + 17.0f, cy + 3.5f), 3.5f, liveHealthCol);
        R.DrawLabel(pillTxt, D2D1::RectF(rc.left + 23.0f, rc.top, rc.right - 10.0f, rc.bottom),
                    TextStyle::Caption, rec ? theme::kText : theme::kTextSec,
                    DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true, false, false);
    };
    if (st.activeTab != 0) {
        drawStatusBar(L.statusPillRc, 12.0f);
    }

    // 3. Active Tab Content (subtle silky slide-in on tab/sub-tab switch)
    const float revealEased = 1.0f - (1.0f - st.animTabReveal) * (1.0f - st.animTabReveal);
    const float revealDy = (1.0f - revealEased) * 6.5f;
    if (revealDy > 0.05f) {
        R.PushClip(D2D1::RectF(0.0f, L.tabGroupRc.bottom, W, L.footerRc.top));
        R.SetTranslateY(revealDy);
    }
    if (st.activeTab == 0) {
        // --- LEFT CARD: STUDIO CONTROL ---
        R.DrawCard(L.heroCardRc, 12.0f, theme::kCard, theme::kCardBorder);
        const float lInL = L.heroCardRc.left + 14.0f;
        const float lInR = L.heroCardRc.right - 14.0f;
        R.DrawLabel(L"Studio Control", D2D1::RectF(lInL, L.heroCardRc.top + 10.0f, lInL + 150.0f, L.heroCardRc.top + 28.0f),
                    TextStyle::BodyBold, theme::kText);
        R.DrawLabel(L"CAPTURE SOURCE", D2D1::RectF(lInR - 130.0f, L.heroCardRc.top + 12.0f, lInR, L.heroCardRc.top + 28.0f),
                    TextStyle::Section, theme::kTextMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);

        // Capture Source 3-Segment Switcher
        R.DrawCard(L.modeGroupRc, 8.0f, theme::kWell, theme::kCardBorder);
        const float modePillX = st.animModeInit ? st.animModeX
                                                : ((st.settings.captureMode == 1) ? L.modeGameRc.left
                                                 : (st.settings.captureMode == 0) ? L.modeScreenRc.left : L.modeWindowRc.left);
        R.DrawCard(D2D1::RectF(modePillX, L.modeGameRc.top, modePillX + (L.modeGameRc.right - L.modeGameRc.left), L.modeGameRc.bottom),
                   6.0f, rec ? theme::kDisabledBg : (liveModeSelected ? theme::Rgba(24, 144, 255, 0.22f) : theme::kSurfaceHover),
                   rec ? theme::kCardBorder : (liveModeSelected ? theme::kAccentBlue : theme::Rgba(62, 66, 78)));
        auto drawModeLbl = [&](const D2D1_RECT_F& rc, HitId id, int modeIdx, const wchar_t* lbl) {
            const bool sel = (st.settings.captureMode == modeIdx);
            R.DrawLabel(lbl, rc, sel ? TextStyle::SmallBold : TextStyle::Caption,
                        rec ? theme::kDisabledText : (sel ? theme::kText : theme::LerpColor(theme::kTextMuted, theme::kText, hovT(id))),
                        DWRITE_TEXT_ALIGNMENT_CENTER);
        };
        drawModeLbl(L.modeGameRc, HitId::ModeGame, 1, L"Active Game");
        drawModeLbl(L.modeScreenRc, HitId::ModeScreen, 0, L"Entire Screen");
        drawModeLbl(L.modeWindowRc, HitId::ModeWindow, 2, L"Custom Window");

        // Target Field + Refresh Button
        const bool targetEnabled = !rec && (st.settings.captureMode == 0 || st.settings.captureMode == 2);
        if (targetEnabled) {
            R.DrawDropdownField(L.targetDropRc, ActiveTargetLabel(st), isHov(HitId::TargetDrop), st.openDropdownId == HitId::TargetDrop, false);
        } else {
            R.DrawCard(L.targetDropRc, 7.0f, theme::kWell, theme::kCardBorder);
            R.DrawLabel(ActiveTargetLabel(st),
                        D2D1::RectF(L.targetDropRc.left + 10.0f, L.targetDropRc.top, L.targetDropRc.right - 10.0f, L.targetDropRc.bottom),
                        TextStyle::Caption, rec ? theme::kDisabledText : theme::kTextSec, DWRITE_TEXT_ALIGNMENT_LEADING);
        }
        const D2D1_RECT_F refRc = pressRc(L.refreshTargetRc, HitId::RefreshTargetBtn);
        R.DrawCard(refRc, 7.0f, rec ? theme::kDisabledBg : btnFill(HitId::RefreshTargetBtn, theme::kSurface, theme::kSurfaceHover), theme::kCardBorder);
        R.DrawIcon(VectorIcon::Refresh, D2D1::RectF(refRc.left + 5.0f, refRc.top + 5.0f, refRc.right - 5.0f, refRc.bottom - 5.0f),
                   rec ? theme::kDisabledText : theme::LerpColor(theme::kTextSec, theme::kText, hovT(HitId::RefreshTargetBtn)), 1.35f);

        // Hero REC / LIVE / LIVE+REC Button
        const ULONGLONG nowMs = GetTickCount64();
        const float pulsePhase = static_cast<float>(nowMs % (rec ? 1300ULL : 2600ULL)) / (rec ? 1300.0f : 2600.0f);
        const float ripplePhase = static_cast<float>(nowMs % 1500ULL) / 1500.0f;
        const wchar_t* heroIdleLbl = (st.settings.outputMode == 2) ? L"LIVE+REC" : (st.settings.outputMode == 1 ? L"LIVE" : L"REC");
        R.PushClip(L.heroCardRc);
        R.DrawHeroRecordButton(L.recCenter, L.recRadius, rec, paused,
                               st.animRecHover, st.animRecPress, st.animRecMorph,
                               pulsePhase, ripplePhase, liveModeSelected, heroIdleLbl);
        R.PopClip();

        if (rec) {
            const bool isStream = st.engine.IsStreaming();
            const bool activeAlt = isStream ? st.engine.IsBrbActive() : paused;
            const D2D1_COLOR_F pFill = activeAlt ? theme::Rgba(245, 166, 35, 0.22f)
                                                 : btnFill(HitId::PauseBtn, theme::kSurface, theme::kSurfaceHover);
            const D2D1_RECT_F pRc = pressRc(L.pauseBtnRc, HitId::PauseBtn);
            R.DrawCard(pRc, 16.0f, pFill, activeAlt ? theme::kAccentAmber : theme::kCardBorder);
            R.DrawIcon(activeAlt ? VectorIcon::Play : (isStream ? VectorIcon::Eye : VectorIcon::Pause),
                       D2D1::RectF(pRc.left + 9.0f, pRc.top + 8.0f, pRc.left + 22.0f, pRc.bottom - 8.0f),
                       activeAlt ? theme::kAccentAmberHi : theme::kText, 1.5f);
            const wchar_t* pLbl = isStream ? (activeAlt ? L"Back" : L"BRB") : (paused ? L"Resume" : L"Pause");
            R.DrawLabel(pLbl, D2D1::RectF(pRc.left + 22.0f, pRc.top, pRc.right - 6.0f, pRc.bottom),
                        TextStyle::Caption, activeAlt ? theme::kAccentAmberHi : theme::kText, DWRITE_TEXT_ALIGNMENT_CENTER);
        }

        if (rec && st.engine.IsReplayBufferActive()) {
            const bool rpBusy = st.replaySave && st.replaySave->busy.load(std::memory_order_acquire);
            const D2D1_RECT_F rRc = pressRc(L.saveReplayBtnRc, HitId::SaveReplayBtn);
            R.DrawCard(rRc, 16.0f, btnFill(HitId::SaveReplayBtn, theme::kSurface, theme::kSurfaceHover),
                       rpBusy ? theme::kAccentAmber : theme::kAccentGreen);
            R.DrawIcon(VectorIcon::Film, D2D1::RectF(rRc.left + 9.0f, rRc.top + 8.0f, rRc.left + 22.0f, rRc.bottom - 8.0f),
                       rpBusy ? theme::kAccentAmberHi : theme::kAccentGreen, 1.45f);
            R.DrawLabel(rpBusy ? L"Saving" : L"Replay", D2D1::RectF(rRc.left + 22.0f, rRc.top, rRc.right - 6.0f, rRc.bottom),
                        TextStyle::Caption, theme::kText, DWRITE_TEXT_ALIGNMENT_CENTER);
        }

        if (rec) {
            R.DrawLabel(st.timerText, L.heroTitleRc, TextStyle::Timer,
                        paused ? theme::kAccentAmberHi : theme::kText,
                        DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true, false, false);
            R.DrawLabel(st.telemetryText, L.heroSubRc, TextStyle::Caption, theme::kTextSec,
                        DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true, false, false);
        } else {
            const wchar_t* idleTitle = (st.settings.outputMode == 1) ? L"START LIVE STREAM"
                                     : (st.settings.outputMode == 2) ? L"START LIVE + RECORD"
                                                                     : L"START RECORDING";
            R.DrawLabel(idleTitle, L.heroTitleRc, TextStyle::SmallBold, theme::kText, DWRITE_TEXT_ALIGNMENT_CENTER);
            const std::wstring hkHint = L"Press " + FormatHotkey(st.settings.hotkeyRecordMod, st.settings.hotkeyRecord) + L" hotkey";
            R.DrawLabel(hkHint, L.heroSubRc, TextStyle::Caption, theme::kTextMuted, DWRITE_TEXT_ALIGNMENT_CENTER);
        }

        // Bottom Output Mode Row inside Left Card
        R.DrawLabel(L"OUTPUT MODE:", D2D1::RectF(lInL, L.outModeGroupRc.top, L.outModeGroupRc.left - 4.0f, L.outModeGroupRc.bottom),
                    TextStyle::Caption, theme::kTextMuted);
        R.DrawCard(L.outModeGroupRc, 7.0f, theme::kWell, liveModeSelected ? theme::Rgba(24, 144, 255, 0.45f) : theme::kCardBorder);
        const float outPillX = st.animOutModeInit ? st.animOutModeX
                                                  : ((st.settings.outputMode == 0) ? L.outModeRecRc.left
                                                   : (st.settings.outputMode == 1) ? L.outModeLiveRc.left : L.outModeBothRc.left);
        R.DrawCard(D2D1::RectF(outPillX, L.outModeRecRc.top, outPillX + (L.outModeRecRc.right - L.outModeRecRc.left), L.outModeRecRc.bottom),
                   5.0f, rec ? theme::kDisabledBg : (liveModeSelected ? theme::Rgba(24, 144, 255, 0.28f) : theme::kSurfaceHover),
                   rec ? theme::kCardBorder : (liveModeSelected ? theme::kAccentBlue : theme::Rgba(62, 66, 78)));
        auto drawOutLbl = [&](const D2D1_RECT_F& rc, HitId id, int mIdx, const wchar_t* lbl) {
            const bool sel = (st.settings.outputMode == mIdx);
            R.DrawLabel(lbl, rc, sel ? TextStyle::SmallBold : TextStyle::Caption,
                        rec ? theme::kDisabledText : (sel ? theme::kText : theme::LerpColor(theme::kTextMuted, theme::kText, hovT(id))),
                        DWRITE_TEXT_ALIGNMENT_CENTER);
        };
        drawOutLbl(L.outModeRecRc, HitId::OutModeRecord, 0, L"Record");
        drawOutLbl(L.outModeLiveRc, HitId::OutModeLive, 1, L"Go Live");
        drawOutLbl(L.outModeBothRc, HitId::OutModeLiveRec, 2, L"Live+Rec");

        // --- RIGHT CARD: QUICK AUDIO & STREAM MIXER (OR LIVE PREVIEW) ---
        R.DrawCard(L.mixerCardRc, 12.0f, theme::kCard, theme::kCardBorder);
        const float rInL = L.mixerCardRc.left + 14.0f;
        const float rInR = L.mixerCardRc.right - 14.0f;

        const bool previewShown = (!rec && st.settings.livePreview && L.previewStageRc.right > L.previewStageRc.left);
        const bool micLiveMuted = rec && micOn && st.engine.IsMicMuted();

        if (previewShown) {
            R.DrawCard(L.previewStageRc, 9.0f, theme::kWell, theme::kCardBorder);
            if (R.HasPreviewFrame()) {
                const D2D1_RECT_F stageIn{L.previewStageRc.left + 2.0f, L.previewStageRc.top + 2.0f,
                                          L.previewStageRc.right - 2.0f, L.previewStageRc.bottom - 2.0f};
                R.DrawPreviewFrame(stageIn, 7.0f);
                const D2D1_RECT_F liveBadge{L.previewStageRc.left + 8.0f, L.previewStageRc.top + 8.0f,
                                            L.previewStageRc.left + 96.0f, L.previewStageRc.top + 26.0f};
                R.FillRoundRect(liveBadge, 5.0f, theme::Rgba(12, 13, 16, 0.86f));
                R.FillRoundRect(D2D1::RectF(liveBadge.left + 7.0f, liveBadge.top + 6.0f, liveBadge.left + 13.0f, liveBadge.top + 12.0f), 3.0f, theme::kAccentGreen);
                R.DrawLabel(L"LIVE 15 FPS", D2D1::RectF(liveBadge.left + 17.0f, liveBadge.top, liveBadge.right - 4.0f, liveBadge.bottom),
                            TextStyle::Caption, theme::kText);
            } else {
                const std::wstring waitMsg = st.previewNotice.empty() ? L"Starting live preview..." : st.previewNotice;
                R.DrawLabel(waitMsg, L.previewStageRc, TextStyle::Small, theme::kTextMuted, DWRITE_TEXT_ALIGNMENT_CENTER);
            }

            // Compact 2x2 quick toggles below the Live Preview
            auto drawCompactCell = [&](const D2D1_RECT_F& rawRc, HitId id, VectorIcon ico, const std::wstring& txt,
                                       bool active, bool disabled, const D2D1_COLOR_F& col) {
                const D2D1_RECT_F rc = disabled ? rawRc : pressRc(rawRc, id);
                R.DrawCard(rc, 7.0f, disabled ? theme::kDisabledBg : btnFill(id, theme::kSurface, theme::kSurfaceHover),
                           active ? theme::LerpColor(theme::kCardBorder, col, 0.45f + 0.4f * hovT(id)) : theme::kCardBorder);
                R.DrawIcon(ico, D2D1::RectF(rc.left + 9.0f, rc.top + 9.0f, rc.left + 22.0f, rc.bottom - 9.0f),
                           disabled ? theme::kDisabledText : (active ? col : theme::kTextMuted), 1.4f);
                R.DrawLabel(txt, D2D1::RectF(rc.left + 26.0f, rc.top, rc.right - 8.0f, rc.bottom),
                            TextStyle::Caption, disabled ? theme::kDisabledText : (active ? theme::kText : theme::kTextSec));
            };
            drawCompactCell(L.quickMicRc, HitId::QuickMicPill, micOn ? VectorIcon::Mic : VectorIcon::MicOff,
                            micOn ? L"Mic: On" : L"Mic: Off", micOn, false, theme::kAccentBlueHi);
            drawCompactCell(L.quickGameAudioRc, HitId::QuickGameAudioPill, VectorIcon::Volume,
                            sysAudioOn ? L"Game Audio: On" : L"Game Audio: Off", sysAudioOn, false, theme::kAccentAmber);
            drawCompactCell(L.quickPreviewRc, HitId::QuickPreviewPill, VectorIcon::Eye,
                            L"Preview: On", true, false, theme::kAccentGreen);
            wchar_t qShort[48]{};
            if (liveModeSelected) std::swprintf(qShort, 48, L"%d Kbps \u2022 %d FPS", st.settings.streamBitrateKbps, (st.settings.streamFps <= 30) ? 30 : 60);
            else std::swprintf(qShort, 48, L"%ls \u2022 %u FPS", CodecShortName(st.settings.codec), FpsIndexToValue(st.settings.fpsIndex));
            drawCompactCell(L.quickQualityRc, HitId::QuickQualityPill, VectorIcon::Sliders,
                            qShort, true, false, liveModeSelected ? theme::kAccentBlueHi : theme::kAccentAmber);
        } else {
            R.DrawLabel(liveModeSelected ? L"Quick Audio & Stream Mixer" : L"Quick Audio & Output Mixer",
                        D2D1::RectF(rInL, L.mixerCardRc.top + 10.0f, rInR, L.mixerCardRc.top + 28.0f),
                        TextStyle::BodyBold, theme::kText);

            auto drawMixerToggleRow = [&](const D2D1_RECT_F& rawRc, HitId id, VectorIcon ico,
                                          const std::wstring& title, const std::wstring& sub,
                                          bool active, bool disabled, const D2D1_COLOR_F& col,
                                          float togAnim, float peakLevel = -1.0f) {
                const D2D1_RECT_F rc = disabled ? rawRc : pressRc(rawRc, id);
                const float ht = disabled ? 0.0f : hovT(id);
                R.DrawCard(rc, 9.0f, disabled ? theme::kDisabledBg : btnFill(id, theme::kSurface, theme::kSurfaceHover),
                           (!disabled && active) ? theme::LerpColor(theme::kCardBorder, col, 0.25f + 0.50f * ht)
                                                 : theme::LerpColor(theme::kCardBorder, theme::kSurfaceHover, ht));
                const float cy = (rc.top + rc.bottom) * 0.5f;
                R.DrawIcon(ico, D2D1::RectF(rc.left + 12.0f, cy - 8.5f, rc.left + 29.0f, cy + 8.5f),
                           disabled ? theme::kDisabledText : (active ? col : theme::kTextMuted), 1.55f);

                const D2D1_RECT_F togRc{rc.right - 46.0f, cy - 9.0f, rc.right - 10.0f, cy + 9.0f};
                const float textRight = (peakLevel >= 0.0f) ? (togRc.left - 76.0f) : (togRc.left - 10.0f);
                R.DrawLabel(title, D2D1::RectF(rc.left + 38.0f, cy - 16.0f, textRight, cy + 1.0f),
                            TextStyle::SmallBold, disabled ? theme::kDisabledText : theme::kText);
                R.DrawLabel(sub, D2D1::RectF(rc.left + 38.0f, cy + 1.0f, textRight, cy + 16.0f),
                            TextStyle::Caption, theme::kTextMuted);

                if (peakLevel >= 0.0f) {
                    R.DrawMiniBarMeter(D2D1::RectF(togRc.left - 70.0f, cy - 3.0f, togRc.left - 10.0f, cy + 3.0f), peakLevel, col);
                }
                const D2D1_COLOR_F colHi = theme::LerpColor(col, theme::kText, 0.18f);
                R.DrawToggleSwitchAnimated(togRc, togAnim, isHov(id), disabled, col, colHi);
            };

            auto drawMixerAudioSliderRow = [&](const D2D1_RECT_F& rawRc, const D2D1_RECT_F& sliderRc,
                                               HitId rowId, HitId sliderId, VectorIcon ico,
                                               const std::wstring& title, int volPct,
                                               bool active, bool toggleDisabled, bool sliderDisabled,
                                               const D2D1_COLOR_F& col, float togAnim, float peakLevel) {
                const D2D1_RECT_F rc = toggleDisabled ? rawRc : pressRc(rawRc, rowId);
                const float ht = toggleDisabled ? 0.0f : hovT(rowId);
                R.DrawCard(rc, 9.0f, toggleDisabled ? theme::kDisabledBg : btnFill(rowId, theme::kSurface, theme::kSurfaceHover),
                           (!toggleDisabled && active) ? theme::LerpColor(theme::kCardBorder, col, 0.25f + 0.50f * ht)
                                                       : theme::LerpColor(theme::kCardBorder, theme::kSurfaceHover, ht));
                const float topMidY = rc.top + 15.0f;
                R.DrawIcon(ico, D2D1::RectF(rc.left + 12.0f, topMidY - 8.0f, rc.left + 28.0f, topMidY + 8.0f),
                           toggleDisabled ? theme::kDisabledText : (active ? col : theme::kTextMuted), 1.5f);

                const D2D1_RECT_F togRc{rc.right - 46.0f, topMidY - 9.0f, rc.right - 10.0f, topMidY + 9.0f};
                const float titleRight = (peakLevel >= 0.0f) ? (togRc.left - 74.0f) : (togRc.left - 8.0f);
                R.DrawLabel(title, D2D1::RectF(rc.left + 38.0f, rc.top + 5.0f, titleRight, rc.top + 24.0f),
                            TextStyle::SmallBold, toggleDisabled ? theme::kDisabledText : theme::kText);
                if (peakLevel >= 0.0f) {
                    R.DrawMiniBarMeter(D2D1::RectF(togRc.left - 68.0f, topMidY - 3.0f, togRc.left - 8.0f, topMidY + 3.0f), peakLevel, col);
                }
                const D2D1_COLOR_F colHi = theme::LerpColor(col, theme::kText, 0.18f);
                R.DrawToggleSwitchAnimated(togRc, togAnim, isHov(rowId), toggleDisabled, col, colHi);

                const float smoothVol = (sliderId == HitId::QuickMicVolSlider) ? st.animMicVolSlider : st.animSysVolSlider;
                R.DrawSlider(sliderRc, smoothVol, col, isHov(sliderId) || st.draggingSlider == sliderId, sliderDisabled);
                wchar_t pctBuf[16]{};
                std::swprintf(pctBuf, 16, L"%d%%", volPct);
                R.DrawLabel(pctBuf, D2D1::RectF(sliderRc.right + 4.0f, sliderRc.top - 1.0f, rc.right - 10.0f, sliderRc.bottom + 1.0f),
                            TextStyle::Caption, sliderDisabled ? theme::kDisabledText : theme::kTextSec,
                            DWRITE_TEXT_ALIGNMENT_TRAILING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true, false, false);
            };

            // Row 1: Microphone + Inline Volume Slider
            std::wstring micTitle = micLiveMuted ? L"Microphone: Muted" : (micOn ? L"Microphone: On" : L"Microphone: Off");
            drawMixerAudioSliderRow(L.quickMicRc, L.quickMicVolSliderRc,
                                    HitId::QuickMicPill, HitId::QuickMicVolSlider,
                                    (micOn && !micLiveMuted) ? VectorIcon::Mic : VectorIcon::MicOff,
                                    micTitle, st.settings.micVolumePct,
                                    micOn && !micLiveMuted, rec && (!micOn || st.settings.pushToTalk), !micOn,
                                    micLiveMuted ? theme::kAccentRedHi : theme::kAccentBlueHi,
                                    st.animTogQuickMic, (rec && micOn) ? st.micPeak : -1.0f);

            // Row 2: Game Audio + Inline Volume Slider
            drawMixerAudioSliderRow(L.quickGameAudioRc, L.quickSysVolSliderRc,
                                    HitId::QuickGameAudioPill, HitId::QuickSysVolSlider,
                                    VectorIcon::Volume,
                                    sysAudioOn ? L"Game Audio: On" : L"Game Audio: Off", st.settings.systemVolumePct,
                                    sysAudioOn, rec, !sysAudioOn,
                                    theme::kAccentAmber,
                                    st.animTogQuickSys, (rec && sysAudioOn) ? st.sysPeak : -1.0f);

            // Row 3: Live Preview
            drawMixerToggleRow(L.quickPreviewRc, HitId::QuickPreviewPill, VectorIcon::Eye,
                               st.settings.livePreview ? L"Live Preview: On" : L"Live Preview: Off",
                               L"15 FPS zero-copy confidence preview",
                               st.settings.livePreview, rec, theme::kAccentGreen,
                               st.animTogPreview, -1.0f);

            // Row 4: Stream Destination / Recording Quality (+ Test button when Live)
            const D2D1_RECT_F qRc = rec ? L.quickQualityRc : pressRc(L.quickQualityRc, HitId::QuickQualityPill);
            const D2D1_COLOR_F qAcc = liveModeSelected ? theme::kAccentBlueHi : theme::kAccentAmber;
            R.DrawCard(qRc, 9.0f, rec ? theme::kDisabledBg : btnFill(HitId::QuickQualityPill, theme::kSurface, theme::kSurfaceHover),
                       theme::LerpColor(theme::kCardBorder, qAcc, 0.25f + 0.50f * hovT(HitId::QuickQualityPill)));
            const float qCy = (qRc.top + qRc.bottom) * 0.5f;
            R.DrawIcon(VectorIcon::Sliders, D2D1::RectF(qRc.left + 12.0f, qCy - 8.5f, qRc.left + 29.0f, qCy + 8.5f),
                       rec ? theme::kDisabledText : qAcc, 1.55f);
            const float qTxtR = (L.quickTestRc.right > L.quickTestRc.left) ? (L.quickTestRc.left - 8.0f) : (qRc.right - 72.0f);
            wchar_t qSubBuf[96]{};
            if (liveModeSelected) {
                const wchar_t* resTag = (st.settings.streamResolution == 1) ? L"1080p"
                                      : (st.settings.streamResolution == 2) ? L"936p"
                                      : (st.settings.streamResolution == 3) ? L"720p" : L"Native";
                std::swprintf(qSubBuf, 96, L"%ls \u2022 %d Kbps CBR \u2022 %ls%d",
                              st.settings.streamService == 0 ? L"FB Live" : L"RTMP", st.settings.streamBitrateKbps,
                              resTag, (st.settings.streamFps <= 30) ? 30 : 60);
                R.DrawLabel(L"Stream Destination", D2D1::RectF(qRc.left + 38.0f, qCy - 16.0f, qTxtR, qCy + 1.0f),
                            TextStyle::SmallBold, rec ? theme::kDisabledText : theme::kText);
                R.DrawLabel(qSubBuf, D2D1::RectF(qRc.left + 38.0f, qCy + 1.0f, qTxtR, qCy + 16.0f),
                            TextStyle::Caption, theme::kTextMuted, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true, false, false);
                const bool testBusy = st.streamTest && st.streamTest->busy.load(std::memory_order_acquire);
                R.DrawButton(pressRc(L.quickTestRc, HitId::QuickStreamTestBtn), 6.0f, testBusy ? L"..." : L"Test",
                             btnFill(HitId::QuickStreamTestBtn, theme::kCard, theme::kSurfaceHover),
                             theme::kAccentGreen, theme::kText, TextStyle::Caption, testBusy);
            } else {
                std::swprintf(qSubBuf, 96, L"%ls \u2022 %u FPS \u2022 %d%%",
                              CodecShortName(st.settings.codec), FpsIndexToValue(st.settings.fpsIndex), st.settings.qualityPercent);
                R.DrawLabel(L"Recording Quality", D2D1::RectF(qRc.left + 38.0f, qCy - 16.0f, qTxtR, qCy + 1.0f),
                            TextStyle::SmallBold, rec ? theme::kDisabledText : theme::kText);
                R.DrawLabel(qSubBuf, D2D1::RectF(qRc.left + 38.0f, qCy + 1.0f, qTxtR, qCy + 16.0f),
                            TextStyle::Caption, theme::kTextMuted, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true, false, false);
                R.DrawLabel(L"Settings \u203A", D2D1::RectF(qRc.right - 68.0f, qCy - 10.0f, qRc.right - 10.0f, qCy + 10.0f),
                            TextStyle::Caption, rec ? theme::kDisabledText : theme::kTextSec, DWRITE_TEXT_ALIGNMENT_TRAILING);
            }
        }

        // Bottom Status Bar inside Right Card
        drawStatusBar(L.statusPillRc, 7.0f);

        R.DrawLabel(L"Recent Captures", L.recentHeaderRc, TextStyle::BodyBold, theme::kText);
        wchar_t showAllBuf[32]{};
        std::swprintf(showAllBuf, 32, L"Show All (%zu)", st.clips.size());
        R.DrawButton(pressRc(L.recentShowAllRc, HitId::RecentShowAllBtn), 7.0f, showAllBuf,
                     btnFill(HitId::RecentShowAllBtn, theme::kCard, theme::kSurfaceHover),
                     theme::kCardBorder, theme::LerpColor(theme::kTextSec, theme::kText, hovT(HitId::RecentShowAllBtn)), TextStyle::Caption, false);

        if (st.clips.empty()) {
            const D2D1_RECT_F emptyRc{L.recentCardRc[0].left, L.recentCardRc[0].top, L.recentCardRc[2].right, L.recentCardRc[0].bottom};
            R.DrawCard(emptyRc, 10.0f, theme::kCard, theme::kCardBorder);
            R.DrawLabel(L"No captures yet  \u2022  Click REC or press " +
                            FormatHotkey(st.settings.hotkeyRecordMod, st.settings.hotkeyRecord) + L" to start recording",
                        emptyRc, TextStyle::Small, theme::kTextMuted, DWRITE_TEXT_ALIGNMENT_CENTER);
        } else {
            for (int i = 0; i < 3; ++i) {
                const D2D1_RECT_F& rawRc = L.recentCardRc[i];
                if (static_cast<size_t>(i) >= st.clips.size()) {
                    R.FillRoundRect(rawRc, 10.0f, theme::Rgba(18, 20, 24, 0.35f));
                    R.StrokeDashedRoundRect(rawRc, 10.0f, theme::Rgba(62, 68, 82, 0.65f), 1.0f);
                    continue;
                }
                auto& clip = st.clips[static_cast<size_t>(i)];
                const HitId cid = static_cast<HitId>(static_cast<int>(HitId::RecentCard0) + i);
                const float ht = hovT(cid);
                const D2D1_RECT_F cRc = pressRc(rawRc, cid);
                R.DrawCard(cRc, 10.0f,
                           btnFill(cid, theme::kCard, theme::kCardHover),
                           theme::LerpColor(theme::kCardBorder, theme::kAccentAmber, ht));

                const D2D1_RECT_F imgRc{cRc.left + 2.0f, cRc.top + 2.0f, cRc.right - 2.0f, cRc.bottom - 2.0f};
                if (ID2D1Bitmap1* bmp = EnsureClipThumbBmp(st, clip)) {
                    R.DrawClipThumbnail(bmp, imgRc, 8.0f, true, 1.0f + 0.055f * ht);
                } else {
                    R.FillRoundRect(imgRc, 8.0f, theme::kWell);
                    const float cx = (imgRc.left + imgRc.right) * 0.5f;
                    const float cy = (imgRc.top + imgRc.bottom) * 0.5f - 8.0f;
                    R.DrawIcon(VectorIcon::Film, D2D1::RectF(cx - 10.0f, cy - 10.0f, cx + 10.0f, cy + 10.0f), theme::kTextMuted, 1.4f);
                }

                // Smooth translucent Play overlay & subtle dark vignette on hover
                if (ht > 0.02f) {
                    R.FillRoundRect(imgRc, 8.0f, theme::Rgba(10, 11, 15, 0.28f * ht));
                    const float pcx = (imgRc.left + imgRc.right) * 0.5f;
                    const float pcy = (imgRc.top + imgRc.bottom - 22.0f) * 0.5f;
                    const float pr = 14.0f + 2.0f * ht;
                    const D2D1_RECT_F playCircle{pcx - pr, pcy - pr, pcx + pr, pcy + pr};
                    R.FillRoundRect(playCircle, pr, theme::Rgba(16, 18, 22, 0.84f * ht));
                    R.StrokeRoundRect(playCircle, pr, theme::Rgba(245, 166, 35, 0.85f * ht), 1.3f);
                    R.DrawIcon(VectorIcon::Play,
                               D2D1::RectF(pcx - 6.0f, pcy - 6.0f, pcx + 7.0f, pcy + 6.0f),
                               theme::Rgba(244, 245, 248, ht), 1.6f);
                }

                const D2D1_RECT_F capBar{cRc.left + 2.0f, cRc.bottom - 26.0f, cRc.right - 2.0f, cRc.bottom - 2.0f};
                R.FillRoundRect(capBar, 6.0f, theme::Rgba(10, 11, 14, 0.84f));
                std::wstring meta = clip.fileName;
                if (!clip.durationText.empty()) {
                    meta += L"  \u2022  " + clip.durationText;
                }
                R.DrawLabel(meta, D2D1::RectF(capBar.left + 8.0f, capBar.top, capBar.right - 8.0f, capBar.bottom),
                            TextStyle::Caption, theme::kText);
            }
        }
    } else if (st.activeTab == 1) {
        R.DrawCard(L.clipsCardRc, 12.0f, theme::kCard, theme::kCardBorder);
        wchar_t hdr[96]{};
        std::swprintf(hdr, 96, L"LIBRARY (%zu)", L.filteredClipIndices.size());
        R.DrawLabel(hdr, D2D1::RectF(L.clipsCardRc.left + 16.0f, L.clipsCardRc.top + 14.0f, L.clipsSearchRc.left - 10.0f, L.clipsCardRc.top + 36.0f), TextStyle::Title, theme::kText,
                    DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true, false, false);

        R.DrawCard(L.clipsSearchRc, 7.0f, theme::kWell, st.clipsSearchFocused ? theme::kAccentAmber : (isHov(HitId::ClipsSearchBox) ? theme::kSurfaceHover : theme::kCardBorder));
        R.DrawIcon(VectorIcon::Search, D2D1::RectF(L.clipsSearchRc.left + 8.0f, L.clipsSearchRc.top + 6.0f, L.clipsSearchRc.left + 21.0f, L.clipsSearchRc.bottom - 6.0f), theme::kTextMuted, 1.3f);
        const std::wstring searchDisp = st.clipsSearchQuery.empty()
                                            ? (st.clipsSearchFocused ? L"|" : L"Filter captures...")
                                            : (st.clipsSearchFocused ? (st.clipsSearchQuery + L"|") : st.clipsSearchQuery);
        R.DrawLabel(searchDisp, D2D1::RectF(L.clipsSearchRc.left + 26.0f, L.clipsSearchRc.top, L.clipsSearchRc.right - 8.0f, L.clipsSearchRc.bottom),
                    TextStyle::Small, st.clipsSearchQuery.empty() ? theme::kTextMuted : theme::kText,
                    DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true, false, false);

        const bool allSel = !L.filteredClipIndices.empty() &&
                            std::all_of(L.filteredClipIndices.begin(), L.filteredClipIndices.end(), [&](int idx) {
                                return st.selectedClips.find(st.clips[static_cast<size_t>(idx)].fullPath) != st.selectedClips.end();
                            });
        R.DrawButton(pressRc(L.clipsSelectAllRc, HitId::ClipsSelectAllBtn), 7.0f, allSel ? L"Clear" : L"Select",
                     btnFill(HitId::ClipsSelectAllBtn, theme::kSurface, theme::kSurfaceHover),
                     theme::LerpColor(theme::kCardBorder, theme::kSurfaceHover, hovT(HitId::ClipsSelectAllBtn)),
                     theme::kText, TextStyle::Caption, L.filteredClipIndices.empty());
        if (!st.selectedClips.empty()) {
            wchar_t delLbl[32]{};
            std::swprintf(delLbl, 32, L"Delete (%zu)", st.selectedClips.size());
            R.DrawButton(pressRc(L.clipsBulkDelRc, HitId::ClipsBulkDeleteBtn), 7.0f, delLbl,
                         btnFill(HitId::ClipsBulkDeleteBtn, theme::kAccentRed, theme::kAccentRedHi),
                         theme::kAccentRed, theme::kText, TextStyle::SmallBold, rec);
        }
        R.DrawButton(pressRc(L.clipsSortRc, HitId::ClipsSortBtn), 7.0f, ClipsSortLabel(st.settings.clipsSortMode),
                     btnFill(HitId::ClipsSortBtn, theme::kSurface, theme::kSurfaceHover),
                     theme::LerpColor(theme::kCardBorder, theme::kSurfaceHover, hovT(HitId::ClipsSortBtn)),
                     theme::kText, TextStyle::Caption, false);
        R.DrawButton(pressRc(L.clipsRefreshRc, HitId::ClipsRefreshBtn), 7.0f, L"Refresh",
                     btnFill(HitId::ClipsRefreshBtn, theme::kSurface, theme::kSurfaceHover),
                     theme::LerpColor(theme::kCardBorder, theme::kSurfaceHover, hovT(HitId::ClipsRefreshBtn)),
                     theme::kText, TextStyle::Caption, false);
        R.DrawButton(pressRc(L.clipsOpenDirRc, HitId::ClipsOpenDirBtn), 7.0f, L"Folder",
                     btnFill(HitId::ClipsOpenDirBtn, theme::kSurface, theme::kSurfaceHover),
                     theme::LerpColor(theme::kCardBorder, theme::kSurfaceHover, hovT(HitId::ClipsOpenDirBtn)),
                     theme::kText, TextStyle::Caption, false);

        if (L.filteredClipIndices.empty()) {
            const std::wstring emptyMsg = st.clips.empty()
                ? (L"No recordings found in your save folder yet.\nPress " +
                   FormatHotkey(st.settings.hotkeyRecordMod, st.settings.hotkeyRecord) + L" to record your first clip.")
                : L"No clips match your filter.";
            R.DrawLabel(emptyMsg, L.clipsListRc, TextStyle::Body, theme::kTextMuted,
                        DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, false, true);
        } else {
            R.PushClip(L.clipsListRc);
            for (const auto& row : L.clipRows) {
                auto& clip = st.clips[static_cast<size_t>(row.clipIndex)];
                const bool rowHov = (st.hoveredClipRow == row.clipIndex);
                const float rht = rowHovT(row.clipIndex);
                const bool rowSel = (st.selectedClips.find(clip.fullPath) != st.selectedClips.end());
                R.DrawCard(row.rowRc, 8.0f,
                           rowSel ? theme::LerpColor(theme::Rgba(44, 38, 26), theme::Rgba(56, 48, 32), rht)
                                  : theme::LerpColor(theme::kSurface, theme::kSurfaceHover, rht),
                           rowSel ? theme::kAccentAmber : theme::LerpColor(theme::kCardBorder, theme::Rgba(58, 63, 76), rht));
                R.DrawCheckbox(row.checkRc, rowSel, rowHov && st.hoveredClipAction == 4);

                R.DrawCard(row.thumbRc, 5.0f, theme::kWell, theme::kCardBorder);
                if (ID2D1Bitmap1* bmp = EnsureClipThumbBmp(st, clip)) {
                    R.DrawClipThumbnail(bmp,
                                        D2D1::RectF(row.thumbRc.left + 1.0f, row.thumbRc.top + 1.0f,
                                                    row.thumbRc.right - 1.0f, row.thumbRc.bottom - 1.0f), 4.0f);
                } else {
                    const float tcx = (row.thumbRc.left + row.thumbRc.right) * 0.5f;
                    const float tcy = (row.thumbRc.top + row.thumbRc.bottom) * 0.5f;
                    R.DrawIcon(VectorIcon::Film, D2D1::RectF(tcx - 8.0f, tcy - 8.0f, tcx + 8.0f, tcy + 8.0f), theme::kTextMuted, 1.3f);
                }
                if (!clip.durationText.empty()) {
                    const D2D1_RECT_F badge{row.thumbRc.right - 38.0f, row.thumbRc.bottom - 15.0f,
                                            row.thumbRc.right - 3.0f, row.thumbRc.bottom - 3.0f};
                    R.FillRoundRect(badge, 3.0f, theme::Rgba(10, 12, 16, 0.86f));
                    R.DrawLabel(clip.durationText, badge, TextStyle::Caption, theme::kText, DWRITE_TEXT_ALIGNMENT_CENTER);
                }

                const float txtL = row.thumbRc.right + 10.0f;
                R.DrawLabel(clip.fileName, D2D1::RectF(txtL, row.rowRc.top + 8.0f, row.playRc.left - 10.0f, row.rowRc.top + 28.0f), TextStyle::SmallBold, theme::kText);
                wchar_t meta[96]{};
                std::swprintf(meta, 96, L"%.2f MB  \u2022  %ls",
                              static_cast<double>(clip.sizeBytes) / (1024.0 * 1024.0), clip.dateText.c_str());
                R.DrawLabel(meta, D2D1::RectF(txtL, row.rowRc.top + 28.0f, row.playRc.left - 10.0f, row.rowRc.bottom - 8.0f), TextStyle::Caption, theme::kTextMuted);

                const D2D1_COLOR_F rowBtnBase = theme::LerpColor(theme::kCard, theme::kSurface, rht);
                const bool hPlay = (rowHov && st.hoveredClipAction == 1);
                const bool hTrim = (rowHov && st.hoveredClipAction == 2);
                const bool hDel = (rowHov && st.hoveredClipAction == 3);
                R.DrawButton(row.playRc, 6.0f, L"Play", hPlay ? theme::kSurfaceHover : rowBtnBase,
                             hPlay ? theme::kAccentBlue : theme::kCardBorder, theme::kText, TextStyle::Caption, false);
                R.DrawButton(row.trimRc, 6.0f, L"Trim", hTrim ? theme::kAccentAmber : rowBtnBase,
                             hTrim ? theme::kAccentAmber : theme::kCardBorder,
                             hTrim ? theme::kDarkText : theme::kText, TextStyle::Caption, rec);
                R.DrawButton(row.delRc, 6.0f, L"Delete", hDel ? theme::kAccentRed : rowBtnBase,
                             hDel ? theme::kAccentRed : theme::kCardBorder, theme::kText, TextStyle::Caption, rec);
            }
            R.PopClip();
            if (static_cast<int>(L.filteredClipIndices.size()) > L.clipsVisibleRows) {
                const float trackTop = L.clipsListRc.top + 2.0f;
                const float trackBot = L.clipsListRc.bottom - 2.0f;
                const float trackH = std::max(12.0f, trackBot - trackTop);
                const float thumbH = std::max(24.0f, trackH * (static_cast<float>(L.clipsVisibleRows) / static_cast<float>(L.filteredClipIndices.size())));
                const int maxScroll = std::max(1, static_cast<int>(L.filteredClipIndices.size()) - L.clipsVisibleRows);
                const float scrollNorm = std::clamp(st.animClipsScroll / static_cast<float>(maxScroll), 0.0f, 1.0f);
                const float thumbY = trackTop + (trackH - thumbH) * scrollNorm;
                R.FillRoundRect(D2D1::RectF(L.clipsListRc.right - 5.0f, trackTop, L.clipsListRc.right - 1.0f, trackBot), 2.0f, theme::kWell);
                R.FillRoundRect(D2D1::RectF(L.clipsListRc.right - 5.0f, thumbY, L.clipsListRc.right - 1.0f, thumbY + thumbH), 2.0f, theme::kCardBorder);
            }
        }
    } else {
        R.DrawCard(L.setSubGroupRc, 8.0f, theme::kCard, theme::kCardBorder);
        const float subPillX = st.animSetSubInit ? st.animSetSubX
                                                 : ((st.settingsSubTab == 0) ? L.setSubVideoRc.left
                                                  : (st.settingsSubTab == 1) ? L.setSubAudioRc.left
                                                  : (st.settingsSubTab == 2) ? L.setSubStreamRc.left
                                                                             : L.setSubGeneralRc.left);
        R.DrawCard(D2D1::RectF(subPillX, L.setSubVideoRc.top, subPillX + (L.setSubVideoRc.right - L.setSubVideoRc.left), L.setSubVideoRc.bottom),
                   6.0f, theme::kSurfaceHover, theme::Rgba(62, 66, 78));
        auto drawSubLbl = [&](const D2D1_RECT_F& rc, HitId id, int subIdx, const wchar_t* lbl) {
            const bool active = (st.settingsSubTab == subIdx);
            R.DrawLabel(lbl, rc, active ? TextStyle::SmallBold : TextStyle::Caption,
                        active ? theme::kText : theme::LerpColor(theme::kTextMuted, theme::kText, hovT(id)),
                        DWRITE_TEXT_ALIGNMENT_CENTER);
        };
        drawSubLbl(L.setSubVideoRc, HitId::SetSubVideo, 0, L"Video");
        drawSubLbl(L.setSubAudioRc, HitId::SetSubAudio, 1, L"Audio");
        drawSubLbl(L.setSubStreamRc, HitId::SetSubStream, 2, L"Stream");
        drawSubLbl(L.setSubGeneralRc, HitId::SetSubGeneral, 3, L"General");
        R.DrawLabel(st.storageText, L.storageRc, TextStyle::Caption, theme::kTextMuted,
                    DWRITE_TEXT_ALIGNMENT_TRAILING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true, false, false);

        if (st.settingsSubTab == 0) {
            R.DrawCard(L.videoCardRc, 12.0f, theme::kCard, theme::kCardBorder);
            const float vL = L.videoCardRc.left + 16.0f;
            R.DrawLabel(L"VIDEO & ENCODER", D2D1::RectF(vL, L.videoCardRc.top + 14.0f, L.videoCardRc.right - 16.0f, L.videoCardRc.top + 30.0f), TextStyle::Section, theme::kTextMuted);

            R.DrawLabel(L"Codec", D2D1::RectF(vL, L.codecRc[0].top, vL + 66.0f, L.codecRc[0].bottom), TextStyle::Small, theme::kTextSec);
            const wchar_t* codecLbls[3] = {L"HEVC", L"H.264", L"AV1"};
            const HitId codecIds[3] = {HitId::CodecHevc, HitId::CodecH264, HitId::CodecAv1};
            for (int i = 0; i < 3; ++i) {
                const bool disabled = rec || (i == 2 && !st.av1Supported);
                const bool sel = !disabled && (st.settings.codec == i);
                R.DrawButton(pressRc(L.codecRc[i], codecIds[i]), 6.0f, codecLbls[i],
                             sel ? theme::kSurfaceHover : btnFill(codecIds[i], theme::kWell, theme::kSurface),
                             sel ? theme::kAccentAmber : theme::LerpColor(theme::kCardBorder, theme::kSurfaceHover, hovT(codecIds[i])),
                             sel ? theme::kText : theme::LerpColor(theme::kTextSec, theme::kText, hovT(codecIds[i])), sel ? TextStyle::SmallBold : TextStyle::Small, disabled);
            }

            R.DrawLabel(L"Size", D2D1::RectF(vL, L.sizeDropRc.top, vL + 66.0f, L.sizeDropRc.bottom), TextStyle::Small, theme::kTextSec);
            R.DrawDropdownField(L.sizeDropRc, ResolutionLabel(st.settings.resolution), isHov(HitId::SizeDrop), st.openDropdownId == HitId::SizeDrop, rec);
            const bool isMp4 = (st.settings.outputFormat == 0);
            R.DrawButton(pressRc(L.formatMp4Rc, HitId::FormatMp4), 6.0f, L"MP4",
                         isMp4 ? theme::kSurfaceHover : btnFill(HitId::FormatMp4, theme::kWell, theme::kSurface),
                         isMp4 ? theme::kAccentAmber : theme::LerpColor(theme::kCardBorder, theme::kSurfaceHover, hovT(HitId::FormatMp4)),
                         isMp4 ? theme::kText : theme::LerpColor(theme::kTextSec, theme::kText, hovT(HitId::FormatMp4)),
                         isMp4 ? TextStyle::SmallBold : TextStyle::Caption, rec);
            R.DrawButton(pressRc(L.formatMkvRc, HitId::FormatMkv), 6.0f, L"MKV",
                         !isMp4 ? theme::kSurfaceHover : btnFill(HitId::FormatMkv, theme::kWell, theme::kSurface),
                         !isMp4 ? theme::kAccentAmber : theme::LerpColor(theme::kCardBorder, theme::kSurfaceHover, hovT(HitId::FormatMkv)),
                         !isMp4 ? theme::kText : theme::LerpColor(theme::kTextSec, theme::kText, hovT(HitId::FormatMkv)),
                         !isMp4 ? TextStyle::SmallBold : TextStyle::Caption, rec);

            R.DrawLabel(L"Framerate", D2D1::RectF(vL, L.fpsRc[0].top, vL + 66.0f, L.fpsRc[0].bottom), TextStyle::Small, theme::kTextSec);
            const wchar_t* fpsLbls[8] = {L"30", L"48", L"60", L"75", L"90", L"120", L"144", L"165"};
            for (int i = 0; i < 8; ++i) {
                const bool sel = (st.settings.fpsIndex == i);
                const HitId fid = static_cast<HitId>(static_cast<int>(HitId::Fps0) + i);
                R.DrawButton(pressRc(L.fpsRc[i], fid), 6.0f, fpsLbls[i],
                             sel ? theme::kSurfaceHover : btnFill(fid, theme::kWell, theme::kSurface),
                             sel ? theme::kAccentAmber : theme::LerpColor(theme::kCardBorder, theme::kSurfaceHover, hovT(fid)),
                             sel ? theme::kText : theme::LerpColor(theme::kTextSec, theme::kText, hovT(fid)), sel ? TextStyle::SmallBold : TextStyle::Caption, rec);
            }

            R.DrawLabel(L"Quality", D2D1::RectF(vL, L.qualPresetDropRc.top, vL + 66.0f, L.qualPresetDropRc.bottom), TextStyle::Small, theme::kTextSec);
            R.DrawDropdownField(L.qualPresetDropRc, QualityPresetLabel(st.settings.videoQualityPreset), isHov(HitId::QualPresetDrop), st.openDropdownId == HitId::QualPresetDrop, rec);
            wchar_t qBuf[32]{};
            std::swprintf(qBuf, 32, L"%d%% \u2022 QP %u", st.settings.qualityPercent, QualityPercentToQp(st.settings.qualityPercent));
            R.DrawLabel(qBuf, L.qualReadoutRc, TextStyle::Caption, theme::kAccentAmberHi,
                        DWRITE_TEXT_ALIGNMENT_TRAILING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true, false, false);
            R.DrawSlider(L.qualSliderRc, st.animQualSlider,
                         theme::kAccentAmber, isHov(HitId::QualSlider) || st.draggingSlider == HitId::QualSlider, rec);

            if (L.estSizeBoxRc.bottom - L.estSizeBoxRc.top >= 44.0f) {
                uint32_t estW = 1920u, estH = 1080u;
                if (st.settings.resolution == 0) {
                    if (!st.monitors.empty()) {
                        const size_t mIdx = std::min(static_cast<size_t>(std::max(0, st.settings.monitorIndex)),
                                                     st.monitors.size() - 1u);
                        if (st.monitors[mIdx].width >= 320u && st.monitors[mIdx].height >= 240u) {
                            estW = st.monitors[mIdx].width;
                            estH = st.monitors[mIdx].height;
                        }
                    }
                } else if (st.settings.resolution == 1) { estW = 1920u; estH = 1080u; }
                else if (st.settings.resolution == 2)   { estW = 1600u; estH = 900u; }
                else if (st.settings.resolution == 3)   { estW = 1280u; estH = 720u; }
                else if (st.settings.resolution == 4)   { estW = 854u;  estH = 480u; }

                const uint32_t estFps = FpsIndexToValue(st.settings.fpsIndex);
                const uint32_t estQp = QualityPercentToQp(st.settings.qualityPercent);
                const uint32_t estAudioKbps = (st.settings.audioQualityPreset == 0)
                                                  ? 0u
                                                  : AudioPresetToBitrate(st.settings.audioQualityPreset);
                const int estAudioTracks = (estAudioKbps == 0u) ? 0
                                         : ((st.settings.separateAudioTracks && st.settings.enableMic) ? 3 : 1);
                const auto est = EstimateRecordingSize(
                    st.settings.codec, estW, estH, estFps, estQp, estAudioKbps, estAudioTracks);

                R.DrawCard(L.estSizeBoxRc, 8.0f, theme::kWell, theme::kCardBorder);
                const float eL = L.estSizeBoxRc.left + 12.0f;
                const float eR = L.estSizeBoxRc.right - 12.0f;
                const float eCy = (L.estSizeBoxRc.top + L.estSizeBoxRc.bottom) * 0.5f;

                wchar_t perMinBuf[48]{};
                if (est.mbPerMin >= 1024.0) {
                    std::swprintf(perMinBuf, 48, L"~%.2f GB / min", est.mbPerMin / 1024.0);
                } else if (est.mbPerMin >= 10.0) {
                    std::swprintf(perMinBuf, 48, L"~%.0f MB / min", est.mbPerMin);
                } else {
                    std::swprintf(perMinBuf, 48, L"~%.1f MB / min", est.mbPerMin);
                }

                wchar_t perHrBuf[48]{};
                if (est.gbPerHour >= 1.0) {
                    std::swprintf(perHrBuf, 48, L"~%.1f GB / hr", est.gbPerHour);
                } else {
                    std::swprintf(perHrBuf, 48, L"~%.0f MB / hr", est.mbPerMin * 60.0);
                }

                wchar_t detailBuf[128]{};
                std::swprintf(detailBuf, 128, L"~%.1f Mbps avg  \u2022  %ls  \u2022  %ls %up%u",
                              est.totalKbps / 1000.0, perHrBuf, CodecShortName(st.settings.codec), estH, estFps);

                R.DrawLabel(L"ESTIMATED SIZE", D2D1::RectF(eL, eCy - 20.0f, eR - 110.0f, eCy - 2.0f),
                            TextStyle::Section, theme::kTextMuted);
                R.DrawLabel(perMinBuf, D2D1::RectF(eR - 128.0f, eCy - 22.0f, eR, eCy),
                            TextStyle::BodyBold, theme::kAccentAmberHi,
                            DWRITE_TEXT_ALIGNMENT_TRAILING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, false, false, false);
                R.DrawLabel(detailBuf, D2D1::RectF(eL, eCy + 2.0f, eR, eCy + 20.0f),
                            TextStyle::Caption, theme::kTextSec,
                            DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true, false, false);
            }

            R.DrawCard(L.autoCardRc, 12.0f, theme::kCard, theme::kCardBorder);
            const float aL = L.autoCardRc.left + 16.0f;
            R.DrawLabel(L"ENCODER ENGINE & OUTPUT", D2D1::RectF(aL, L.autoCardRc.top + 12.0f, L.autoCardRc.right - 16.0f, L.autoCardRc.top + 28.0f), TextStyle::Section, theme::kTextMuted);
            R.DrawLabel(L"Hardware", D2D1::RectF(aL, L.encBackendRc[0].top, aL + 78.0f, L.encBackendRc[0].bottom), TextStyle::Small, theme::kTextSec);
            const wchar_t* ebLbls[3] = {L"Auto", L"GPU", L"CPU x264"};
            const HitId ebIds[3] = {HitId::EncBackendAuto, HitId::EncBackendGpu, HitId::EncBackendCpu};
            const bool cpuEncAvail = st.cachedCpuEncAvail;
            for (int i = 0; i < 3; ++i) {
                const bool dis = rec || (i == 2 && !cpuEncAvail);
                const bool sel = !dis && (st.settings.encoderBackend == i);
                R.DrawButton(pressRc(L.encBackendRc[i], ebIds[i]), 6.0f, ebLbls[i],
                             sel ? theme::kSurfaceHover : btnFill(ebIds[i], theme::kWell, theme::kSurface),
                             sel ? theme::kAccentAmber : theme::LerpColor(theme::kCardBorder, theme::kSurfaceHover, hovT(ebIds[i])),
                             sel ? theme::kText : theme::LerpColor(theme::kTextSec, theme::kText, hovT(ebIds[i])),
                             sel ? TextStyle::SmallBold : TextStyle::Caption, dis);
            }
            R.DrawLabel(L"Preset", D2D1::RectF(aL, L.encPresetDropRc.top, aL + 78.0f, L.encPresetDropRc.bottom), TextStyle::Small, theme::kTextSec);
            R.DrawDropdownField(L.encPresetDropRc, EncoderPresetLabel(st.settings.encoderPreset), isHov(HitId::EncPresetDrop), st.openDropdownId == HitId::EncPresetDrop, rec);
            R.DrawLabel(L"Auto-Stop", D2D1::RectF(aL, L.autoStopDropRc.top, aL + 78.0f, L.autoStopDropRc.bottom), TextStyle::Small, theme::kTextSec);
            R.DrawDropdownField(L.autoStopDropRc, AutoStopLabel(st.settings.autoStopMode), isHov(HitId::AutoStopDrop), st.openDropdownId == HitId::AutoStopDrop, rec);

            R.DrawLabel(L"Save Folder", D2D1::RectF(aL, L.setSavePathRc.top - 18.0f, L.autoCardRc.right - 16.0f, L.setSavePathRc.top - 2.0f), TextStyle::Caption, theme::kTextMuted);
            R.DrawCard(L.setSavePathRc, 7.0f, theme::kWell, theme::kCardBorder);
            R.DrawLabel(st.settings.outputDir.empty() ? GetDefaultVideosDir() : st.settings.outputDir,
                        D2D1::RectF(L.setSavePathRc.left + 10.0f, L.setSavePathRc.top, L.setSavePathRc.right - 10.0f, L.setSavePathRc.bottom), TextStyle::Small, theme::kTextSec);
            R.DrawButton(pressRc(L.setBrowseRc, HitId::SetBrowseBtn), 7.0f, L"Choose Folder...",
                         btnFill(HitId::SetBrowseBtn, theme::kSurface, theme::kSurfaceHover),
                         theme::LerpColor(theme::kCardBorder, theme::kAccentAmber, hovT(HitId::SetBrowseBtn) * 0.6f),
                         theme::kText, TextStyle::Small, rec);
            R.DrawButton(pressRc(L.setOpenDirRc, HitId::SetOpenDirBtn), 7.0f, L"Open Folder",
                         btnFill(HitId::SetOpenDirBtn, theme::kSurface, theme::kSurfaceHover),
                         theme::LerpColor(theme::kCardBorder, theme::kSurfaceHover, hovT(HitId::SetOpenDirBtn)),
                         theme::kText, TextStyle::Small, false);
            if (L.hwAdvisorBoxRc.bottom - L.hwAdvisorBoxRc.top >= 44.0f) {
                if (st.cachedHwAdvText.empty() ||
                    st.cachedHwAdvGpuIdx != st.selectedGpuListIdx ||
                    st.cachedHwAdvBitrate != st.settings.streamBitrateKbps) {
                    HardwareProfile hwProf{};
                    hwProf.cpuThreads = st.cachedCpuThreads;
                    hwProf.hasCpuX264 = cpuEncAvail;
                    if (!st.gpus.empty()) {
                        const size_t gi = (st.selectedGpuListIdx < st.gpus.size()) ? st.selectedGpuListIdx : 0u;
                        hwProf.gpuVendor = st.gpus[gi].vendor;
                        hwProf.gpuName = st.gpus[gi].name;
                    }
                    const auto liveDec = RecommendBestEncoder(hwProf, true, static_cast<uint32_t>(st.settings.streamBitrateKbps));
                    const auto recDec = RecommendBestEncoder(hwProf, false, 15000);
                    wchar_t hwBuf[256]{};
                    std::swprintf(hwBuf, 256,
                                  L"Auto-Detect (%uT CPU) \u2022 Live: %ls \u2022 Rec: %ls\n%ls",
                                  hwProf.cpuThreads, liveDec.shortLabel, recDec.shortLabel, liveDec.reason);
                    st.cachedHwAdvText = hwBuf;
                    st.cachedHwAdvGpuIdx = st.selectedGpuListIdx;
                    st.cachedHwAdvBitrate = st.settings.streamBitrateKbps;
                }
                R.DrawCard(L.hwAdvisorBoxRc, 8.0f, theme::kWell, theme::kCardBorder);
                R.DrawLabel(st.cachedHwAdvText,
                            D2D1::RectF(L.hwAdvisorBoxRc.left + 10.0f, L.hwAdvisorBoxRc.top + 6.0f,
                                        L.hwAdvisorBoxRc.right - 10.0f, L.hwAdvisorBoxRc.bottom - 6.0f),
                            TextStyle::Caption, theme::kTextSec, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, false, true);
            }
        } else if (st.settingsSubTab == 1) {
            R.DrawCard(L.gamePanelRc, 12.0f, theme::kCard, theme::kCardBorder);
            R.DrawCard(L.micPanelRc, 12.0f, theme::kCard, theme::kCardBorder);
            R.DrawCard(L.audioOptsCardRc, 12.0f, theme::kCard, theme::kCardBorder);

            const float gL = L.gamePanelRc.left + 16.0f;
            R.DrawLabel(L"GAME AUDIO", D2D1::RectF(gL, L.audioQualDropRc.top, L.audioQualDropRc.left - 8.0f, L.audioQualDropRc.bottom), TextStyle::Section, theme::kTextMuted);
            R.DrawDropdownField(L.audioQualDropRc, AudioPresetLabel(st.settings.audioQualityPreset), isHov(HitId::AudioQualDrop), st.openDropdownId == HitId::AudioQualDrop, rec);
            R.DrawDropdownField(L.sysDevDropRc, SelectedAudioDeviceLabel(st.sysDevices, st.settings.sysAudioDeviceId, L"Default Output"), isHov(HitId::SysDevDrop), st.openDropdownId == HitId::SysDevDrop, rec || !sysAudioOn);
            R.DrawLabel(L"Volume", D2D1::RectF(gL, L.sysVolSliderRc.top, gL + 42.0f, L.sysVolSliderRc.bottom), TextStyle::Caption, sysAudioOn ? theme::kTextSec : theme::kDisabledText);
            R.DrawSlider(L.sysVolSliderRc, st.animSysVolSlider, theme::kAccentAmber, isHov(HitId::SysVolSlider) || st.draggingSlider == HitId::SysVolSlider, !sysAudioOn);
            wchar_t volBuf[16]{};
            std::swprintf(volBuf, 16, L"%d%%", st.settings.systemVolumePct);
            R.DrawLabel(volBuf, L.sysVolValRc, TextStyle::Caption, sysAudioOn ? theme::kTextSec : theme::kDisabledText,
                        DWRITE_TEXT_ALIGNMENT_TRAILING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true, false, false);
            R.DrawSegmentedVuMeter(L.sysVuRc, sysAudioOn ? st.sysPeak : 0.0f, 24, sysAudioOn ? st.sysPeakHold : -1.0f);

            const float mL = L.micPanelRc.left + 16.0f;
            const bool micLiveMuted = rec && micOn && st.engine.IsMicMuted();
            R.DrawLabel(micLiveMuted ? L"MUTE" : L"MIC", D2D1::RectF(mL, L.micToggleRc.top, L.micToggleRc.left - 2.0f, L.micToggleRc.bottom),
                        TextStyle::Section, micLiveMuted ? theme::kAccentRedHi : theme::kTextMuted);
            R.DrawToggleSwitchAnimated(L.micToggleRc, rec ? (micLiveMuted ? 0.0f : 1.0f) : st.animTogMic,
                                       isHov(HitId::MicToggle), rec && (!micOn || st.settings.pushToTalk));
            const bool cleanActive = micOn && st.settings.cleanMicMode > 0;
            R.DrawButton(pressRc(L.cleanMicModeRc, HitId::CleanMicModeBtn), 6.0f, CleanMicModeLabel(st.settings.cleanMicMode),
                         cleanActive ? btnFill(HitId::CleanMicModeBtn, theme::Rgba(26, 56, 46), theme::Rgba(34, 72, 58))
                                     : btnFill(HitId::CleanMicModeBtn, theme::kSurface, theme::kSurfaceHover),
                         cleanActive ? theme::kAccentGreen : theme::kCardBorder,
                         cleanActive ? theme::kText : theme::kTextSec, TextStyle::Caption, rec || !micOn);
            const bool boostActive = micOn && st.settings.micBoostDb > 0;
            R.DrawButton(pressRc(L.micBoostRc, HitId::MicBoostBtn), 6.0f, MicBoostLabel(st.settings.micBoostDb),
                         boostActive ? btnFill(HitId::MicBoostBtn, theme::Rgba(62, 46, 20), theme::Rgba(80, 58, 24))
                                     : btnFill(HitId::MicBoostBtn, theme::kSurface, theme::kSurfaceHover),
                         boostActive ? theme::kAccentAmber : theme::kCardBorder,
                         boostActive ? theme::kAccentAmberHi : theme::kTextSec, TextStyle::Caption, rec || !micOn);
            R.DrawDropdownField(L.micDevDropRc, SelectedAudioDeviceLabel(st.micDevices, st.settings.micAudioDeviceId, L"Default Microphone"), isHov(HitId::MicDevDrop), st.openDropdownId == HitId::MicDevDrop, rec || !micOn);
            R.DrawLabel(L"Volume", D2D1::RectF(mL, L.micVolSliderRc.top, mL + 42.0f, L.micVolSliderRc.bottom), TextStyle::Caption, micOn ? theme::kTextSec : theme::kDisabledText);
            R.DrawSlider(L.micVolSliderRc, st.animMicVolSlider, theme::kAccentBlueHi, isHov(HitId::MicVolSlider) || st.draggingSlider == HitId::MicVolSlider, !micOn);
            std::swprintf(volBuf, 16, L"%d%%", st.settings.micVolumePct);
            R.DrawLabel(volBuf, L.micVolValRc, TextStyle::Caption, micOn ? theme::kTextSec : theme::kDisabledText,
                        DWRITE_TEXT_ALIGNMENT_TRAILING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true, false, false);
            R.DrawSegmentedVuMeter(L.micVuRc, micOn ? st.micPeak : 0.0f, 24, micOn ? st.micPeakHold : -1.0f);

            const float oL = L.audioOptsCardRc.left + 16.0f;
            auto drawAudioOpt = [&](const D2D1_RECT_F& togRc, HitId id, const wchar_t* title, const wchar_t* sub, float animVal) {
                R.DrawLabel(title, D2D1::RectF(oL, togRc.top - 5.0f, togRc.left - 12.0f, togRc.top + 13.0f), TextStyle::Body, theme::kText);
                R.DrawLabel(sub, D2D1::RectF(oL, togRc.top + 13.0f, togRc.left - 12.0f, togRc.top + 28.0f), TextStyle::Caption, theme::kTextMuted);
                R.DrawToggleSwitchAnimated(togRc, animVal, isHov(id), rec);
            };
            drawAudioOpt(L.setSepTracksTogRc, HitId::SetSepTracksToggle, L"Separate Audio Tracks", L"Save Mixed (Track 1) + Game (Track 2) + Mic (Track 3) in MP4/MKV", st.animTogSepTracks);
            drawAudioOpt(L.setPttTogRc, HitId::SetPttToggle, L"Push-to-Talk Mic Mode", L"Keep mic muted during recording until Mic Hotkey is held down", st.animTogPtt);
            R.DrawLabel(L"Audio Sync Offset", D2D1::RectF(oL, L.audioSyncValRc.top - 2.0f, L.audioSyncMinusRc.left - 12.0f, L.audioSyncValRc.top + 14.0f), TextStyle::Body, theme::kText);
            R.DrawLabel(L"Use negative ms if game audio feels late on stream (click value to reset)", D2D1::RectF(oL, L.audioSyncValRc.top + 14.0f, L.audioSyncMinusRc.left - 12.0f, L.audioSyncValRc.top + 28.0f), TextStyle::Caption, theme::kTextMuted);
            R.DrawButton(pressRc(L.audioSyncMinusRc, HitId::AudioSyncMinusBtn), 6.0f, L"-",
                         btnFill(HitId::AudioSyncMinusBtn, theme::kSurface, theme::kSurfaceHover),
                         theme::LerpColor(theme::kCardBorder, theme::kAccentAmber, hovT(HitId::AudioSyncMinusBtn) * 0.6f), theme::kText, TextStyle::SmallBold, rec);
            wchar_t syncBuf[24]{};
            if (st.settings.audioSyncOffsetMs > 0) std::swprintf(syncBuf, 24, L"+%d ms", st.settings.audioSyncOffsetMs);
            else std::swprintf(syncBuf, 24, L"%d ms", st.settings.audioSyncOffsetMs);
            R.DrawButton(pressRc(L.audioSyncValRc, HitId::AudioSyncResetBtn), 6.0f, syncBuf,
                         btnFill(HitId::AudioSyncResetBtn, theme::kWell, theme::kSurface),
                         (st.settings.audioSyncOffsetMs != 0) ? theme::kAccentAmber : theme::kCardBorder,
                         (st.settings.audioSyncOffsetMs != 0) ? theme::kAccentAmberHi : theme::kTextSec, TextStyle::Caption, rec);
            R.DrawButton(pressRc(L.audioSyncPlusRc, HitId::AudioSyncPlusBtn), 6.0f, L"+",
                         btnFill(HitId::AudioSyncPlusBtn, theme::kSurface, theme::kSurfaceHover),
                         theme::LerpColor(theme::kCardBorder, theme::kAccentAmber, hovT(HitId::AudioSyncPlusBtn) * 0.6f), theme::kText, TextStyle::SmallBold, rec);
        } else if (st.settingsSubTab == 2) {
            R.DrawCard(L.streamDestCardRc, 12.0f, theme::kCard, theme::kCardBorder);
            const float sL = L.streamDestCardRc.left + 16.0f;
            const float sR = L.streamDestCardRc.right - 16.0f;
            R.DrawLabel(L"FACEBOOK LIVE / RTMP DESTINATION", D2D1::RectF(sL, L.streamDestCardRc.top + 14.0f, sR, L.streamDestCardRc.top + 30.0f), TextStyle::Section, theme::kAccentBlueHi);

            R.DrawLabel(L"Service", D2D1::RectF(sL, L.streamServiceDropRc.top, sL + 60.0f, L.streamServiceDropRc.bottom), TextStyle::Small, theme::kTextSec);
            R.DrawDropdownField(L.streamServiceDropRc, StreamServiceLabel(st.settings.streamService), isHov(HitId::StreamServiceDrop), st.openDropdownId == HitId::StreamServiceDrop, rec);

            R.DrawLabel(L"Server URL (RTMPS / RTMP)", D2D1::RectF(sL, L.streamUrlBoxRc.top - 18.0f, sR, L.streamUrlBoxRc.top - 2.0f), TextStyle::Caption, theme::kTextMuted);
            R.DrawCard(L.streamUrlBoxRc, 7.0f, theme::kWell, theme::kCardBorder);
            R.DrawLabel(st.settings.streamServerUrl.empty() ? kFacebookLiveRtmpsUrlW : st.settings.streamServerUrl,
                        D2D1::RectF(L.streamUrlBoxRc.left + 10.0f, L.streamUrlBoxRc.top, L.streamUrlBoxRc.right - 10.0f, L.streamUrlBoxRc.bottom),
                        TextStyle::Caption, theme::kTextSec);
            R.DrawButton(pressRc(L.streamUrlPasteRc, HitId::StreamUrlPasteBtn), 6.0f, L"Paste URL",
                         btnFill(HitId::StreamUrlPasteBtn, theme::kSurface, theme::kSurfaceHover), theme::kCardBorder, theme::kText, TextStyle::Caption, rec);
            R.DrawButton(pressRc(L.streamUrlResetRc, HitId::StreamUrlResetBtn), 6.0f, L"Reset FB",
                         btnFill(HitId::StreamUrlResetBtn, theme::kSurface, theme::kSurfaceHover), theme::kCardBorder, theme::kTextSec, TextStyle::Caption, rec);
            const bool testBusy = st.streamTest && st.streamTest->busy.load(std::memory_order_acquire);
            R.DrawButton(pressRc(L.streamTestRc, HitId::StreamTestBtn), 6.0f, testBusy ? L"Testing..." : L"Test Server",
                         btnFill(HitId::StreamTestBtn, theme::kSurface, theme::kSurfaceHover), theme::kAccentGreen, theme::kText, TextStyle::Caption, testBusy);

            R.DrawLabel(L"Stream Key (kept private on screen)", D2D1::RectF(sL, L.streamKeyBoxRc.top - 18.0f, sR, L.streamKeyBoxRc.top - 2.0f), TextStyle::Caption, theme::kTextMuted);
            R.DrawCard(L.streamKeyBoxRc, 7.0f, theme::kWell, st.settings.streamKey.empty() ? theme::kAccentAmber : theme::kCardBorder);
            const std::wstring keyDisp = st.streamKeyRevealed
                                             ? (st.settings.streamKey.empty() ? L"Not set (click Paste Key)" : st.settings.streamKey)
                                             : MaskStreamKey(st.settings.streamKey);
            R.DrawLabel(keyDisp, D2D1::RectF(L.streamKeyBoxRc.left + 10.0f, L.streamKeyBoxRc.top, L.streamKeyBoxRc.right - 10.0f, L.streamKeyBoxRc.bottom),
                        TextStyle::Caption, st.settings.streamKey.empty() ? theme::kTextMuted : theme::kText);
            R.DrawButton(pressRc(L.streamKeyPasteRc, HitId::StreamKeyPasteBtn), 6.0f, L"Paste Key",
                         btnFill(HitId::StreamKeyPasteBtn, theme::kAccentBlue, theme::kAccentBlueHi), theme::kAccentBlue, theme::kText, TextStyle::Caption, rec);
            R.DrawButton(pressRc(L.streamKeyRevealRc, HitId::StreamKeyRevealBtn), 6.0f, st.streamKeyRevealed ? L"Hide" : L"Show",
                         btnFill(HitId::StreamKeyRevealBtn, theme::kSurface, theme::kSurfaceHover), theme::kCardBorder, theme::kText, TextStyle::Caption, false);
            R.DrawButton(pressRc(L.streamKeyClearRc, HitId::StreamKeyClearBtn), 6.0f, L"Clear",
                         btnFill(HitId::StreamKeyClearBtn, theme::kSurface, theme::kAccentRed), theme::kCardBorder, theme::kTextSec, TextStyle::Caption, rec || st.settings.streamKey.empty());

            R.DrawButton(pressRc(L.streamOpenFbRc, HitId::StreamOpenFbBtn), 7.0f, L"Open Facebook Live Producer (Get Key)",
                         btnFill(HitId::StreamOpenFbBtn, theme::kSurface, theme::kSurfaceHover), theme::kAccentBlue, theme::kAccentBlueHi, TextStyle::SmallBold, false);

            R.DrawCard(L.streamQualCardRc, 12.0f, theme::kCard, theme::kCardBorder);
            const float qL = L.streamQualCardRc.left + 16.0f;
            const float qR = L.streamQualCardRc.right - 16.0f;
            R.DrawLabel(L"STREAM QUALITY & MODE", D2D1::RectF(qL, L.streamQualCardRc.top + 14.0f, qR, L.streamQualCardRc.top + 30.0f), TextStyle::Section, theme::kTextMuted);

            R.DrawLabel(L"Stream Size", D2D1::RectF(qL, L.streamResDropRc.top, qL + 68.0f, L.streamResDropRc.bottom), TextStyle::Small, theme::kTextSec);
            R.DrawDropdownField(L.streamResDropRc, StreamResolutionLabel(st.settings.streamResolution), isHov(HitId::StreamResDrop), st.openDropdownId == HitId::StreamResDrop, rec);
            const wchar_t* sfLbls[2] = {L"30 fps", L"60 fps"};
            const HitId sfIds[2] = {HitId::StreamFps30, HitId::StreamFps60};
            const int curSfIdx = (st.settings.streamFps <= 30) ? 0 : 1;
            for (int i = 0; i < 2; ++i) {
                const bool sel = (curSfIdx == i);
                R.DrawButton(pressRc(L.streamFpsRc[i], sfIds[i]), 6.0f, sfLbls[i],
                             sel ? theme::Rgba(24, 144, 255, 0.28f) : btnFill(sfIds[i], theme::kWell, theme::kSurface),
                             sel ? theme::kAccentBlue : theme::LerpColor(theme::kCardBorder, theme::kSurfaceHover, hovT(sfIds[i])),
                             sel ? theme::kText : theme::LerpColor(theme::kTextSec, theme::kText, hovT(sfIds[i])),
                             sel ? TextStyle::SmallBold : TextStyle::Caption, rec);
            }

            R.DrawLabel(L"Bitrate", D2D1::RectF(qL, L.streamBitrateDropRc.top, qL + 68.0f, L.streamBitrateDropRc.bottom), TextStyle::Small, theme::kTextSec);
            R.DrawDropdownField(L.streamBitrateDropRc, StreamBitrateLabel(st.settings.streamBitrateKbps), isHov(HitId::StreamBitrateDrop), st.openDropdownId == HitId::StreamBitrateDrop, rec);

            R.DrawLabel(L"Output Mode", D2D1::RectF(qL, L.streamOutModeRc[0].top - 16.0f, qR, L.streamOutModeRc[0].top - 2.0f), TextStyle::Caption, theme::kTextMuted);
            const wchar_t* omLbls[3] = {L"Record Only", L"Go Live", L"Live + Rec"};
            const HitId omIds[3] = {HitId::StreamOutModeRec, HitId::StreamOutModeLive, HitId::StreamOutModeBoth};
            for (int i = 0; i < 3; ++i) {
                const bool sel = (st.settings.outputMode == i);
                R.DrawButton(pressRc(L.streamOutModeRc[i], omIds[i]), 6.0f, omLbls[i],
                             sel ? (i == 0 ? theme::kSurfaceHover : theme::Rgba(24, 144, 255, 0.28f)) : btnFill(omIds[i], theme::kWell, theme::kSurface),
                             sel ? (i == 0 ? theme::kAccentAmber : theme::kAccentBlue) : theme::kCardBorder,
                             sel ? theme::kText : theme::kTextSec, sel ? TextStyle::SmallBold : TextStyle::Caption, rec);
            }

            R.DrawLabel(L"Dynamic Bitrate (Auto-ABR)", D2D1::RectF(qL, L.streamDynBrTogRc.top - 4.0f, L.streamDynBrTogRc.left - 10.0f, L.streamDynBrTogRc.top + 12.0f), TextStyle::Small, theme::kText);
            R.DrawLabel(L"Adapts CBR on congestion + auto-reconnects", D2D1::RectF(qL, L.streamDynBrTogRc.top + 12.0f, L.streamDynBrTogRc.left - 10.0f, L.streamDynBrTogRc.top + 26.0f), TextStyle::Caption, theme::kTextMuted);
            R.DrawToggleSwitchAnimated(L.streamDynBrTogRc, st.animTogDynBr, isHov(HitId::StreamDynBitrateTog), rec);

            R.DrawLabel(L"Stream Mic Ducking (-5 dB)", D2D1::RectF(qL, L.streamDuckTogRc.top - 4.0f, L.streamDuckTogRc.left - 10.0f, L.streamDuckTogRc.top + 12.0f), TextStyle::Small, theme::kText);
            R.DrawLabel(L"Softly lowers game audio while you speak", D2D1::RectF(qL, L.streamDuckTogRc.top + 12.0f, L.streamDuckTogRc.left - 10.0f, L.streamDuckTogRc.top + 26.0f), TextStyle::Caption, theme::kTextMuted);
            R.DrawToggleSwitchAnimated(L.streamDuckTogRc, st.animTogDuck, isHov(HitId::StreamDuckingTog), rec);

            R.DrawLabel(L"BRB Privacy Image (PNG / JPG)", D2D1::RectF(qL, L.streamBrbBoxRc.top - 16.0f, qR, L.streamBrbBoxRc.top - 1.0f), TextStyle::Caption, theme::kTextMuted);
            R.DrawCard(L.streamBrbBoxRc, 7.0f, theme::kWell, theme::kCardBorder);
            std::wstring brbLabel = L"Default Standby Screen";
            if (!st.settings.brbImagePath.empty()) {
                const size_t slash = st.settings.brbImagePath.find_last_of(L"\\/");
                brbLabel = (slash != std::wstring::npos) ? st.settings.brbImagePath.substr(slash + 1) : st.settings.brbImagePath;
            }
            R.DrawLabel(brbLabel, D2D1::RectF(L.streamBrbBoxRc.left + 10.0f, L.streamBrbBoxRc.top, L.streamBrbBoxRc.right - 8.0f, L.streamBrbBoxRc.bottom),
                        TextStyle::Caption, st.settings.brbImagePath.empty() ? theme::kTextMuted : theme::kText);
            R.DrawButton(pressRc(L.streamBrbBrowseRc, HitId::StreamBrbBrowseBtn), 6.0f, L"Browse",
                         btnFill(HitId::StreamBrbBrowseBtn, theme::kSurface, theme::kSurfaceHover), theme::kCardBorder, theme::kText, TextStyle::Caption, rec);
            R.DrawButton(pressRc(L.streamBrbClearRc, HitId::StreamBrbClearBtn), 6.0f, L"Clear",
                         btnFill(HitId::StreamBrbClearBtn, theme::kSurface, theme::kAccentRed), theme::kCardBorder, theme::kTextSec, TextStyle::Caption, rec || st.settings.brbImagePath.empty());

            const bool testRunning = st.streamTest && st.streamTest->busy.load(std::memory_order_acquire);
            R.DrawCard(L.streamSpecBoxRc, 8.0f, theme::kWell,
                       st.hasStreamRec ? theme::Rgba(46, 204, 138, 0.45f) : theme::kCardBorder);
            if (testRunning) {
                R.DrawLabel(
                    L"Testing RTMPS server latency & upload bandwidth...\n"
                    L"Measuring sustained speed (~4s) to suggest your best CBR bitrate.",
                    D2D1::RectF(L.streamSpecBoxRc.left + 10.0f, L.streamSpecBoxRc.top + 6.0f, L.streamSpecBoxRc.right - 10.0f, L.streamSpecBoxRc.bottom - 6.0f),
                    TextStyle::Caption, theme::kAccentAmberHi, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, false, true);
            } else if (st.hasStreamRec) {
                const float txtR = (L.streamApplyRecRc.right > L.streamApplyRecRc.left)
                                       ? (L.streamApplyRecRc.left - 8.0f)
                                       : (L.streamSpecBoxRc.right - 10.0f);
                wchar_t recBuf[192]{};
                std::swprintf(recBuf, 192,
                              L"Upload: %.1f Mbps (%d ms) \u2022 %ls\n"
                              L"Suggested: %d Kbps \u2022 %ls",
                              static_cast<double>(st.lastTestUploadKbps) / 1000.0,
                              st.lastTestLatencyMs,
                              st.recStreamRating.c_str(),
                              st.recStreamBitrateKbps,
                              st.recStreamTier.c_str());
                R.DrawLabel(recBuf,
                            D2D1::RectF(L.streamSpecBoxRc.left + 10.0f, L.streamSpecBoxRc.top + 6.0f, txtR, L.streamSpecBoxRc.bottom - 6.0f),
                            TextStyle::Caption, theme::kText, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, false, true, false);
                R.DrawButton(pressRc(L.streamApplyRecRc, HitId::StreamApplyRecBtn), 7.0f, L"Apply Suggested",
                             btnFill(HitId::StreamApplyRecBtn, theme::Rgba(26, 68, 52), theme::kAccentGreen),
                             theme::kAccentGreen,
                             theme::LerpColor(theme::kText, theme::kDarkText, hovT(HitId::StreamApplyRecBtn)),
                             TextStyle::Caption, rec);
            } else {
                R.DrawLabel(
                    L"FB Live: H.264 CBR \u2022 2s GOP \u2022 AAC 128k \u2022 RTMPS 443\n"
                    L"Click Test Server to measure upload speed & suggest best bitrate.",
                    D2D1::RectF(L.streamSpecBoxRc.left + 10.0f, L.streamSpecBoxRc.top + 6.0f, L.streamSpecBoxRc.right - 10.0f, L.streamSpecBoxRc.bottom - 6.0f),
                    TextStyle::Caption, theme::kTextSec, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, false, true);
            }
        } else {
            R.DrawCard(L.setHotkeysCardRc, 12.0f, theme::kCard, theme::kCardBorder);
            const float hL = L.setHotkeysCardRc.left + 16.0f;
            R.DrawLabel(L"GLOBAL HOTKEYS", D2D1::RectF(hL, L.setHotkeysCardRc.top + 12.0f, L.setHotkeysCardRc.right - 16.0f, L.setHotkeysCardRc.top + 28.0f), TextStyle::Section, theme::kTextMuted);

            const std::wstring recK = (st.listeningHotkey == 1) ? L"Press key..." : FormatHotkey(st.settings.hotkeyRecordMod, st.settings.hotkeyRecord);
            const std::wstring pauK = (st.listeningHotkey == 2) ? L"Press key..." : FormatHotkey(st.settings.hotkeyPauseMod, st.settings.hotkeyPause);
            const std::wstring micK = (st.listeningHotkey == 3) ? L"Press key..." : FormatHotkey(st.settings.hotkeyMicMuteMod, st.settings.hotkeyMicMute);
            R.DrawLabel(L"Start / Stop Hotkey", D2D1::RectF(hL, L.setHkRecRc.top, L.setHkRecRc.left - 8.0f, L.setHkRecRc.bottom), TextStyle::Small, theme::kText);
            auto drawHkBtn = [&](const D2D1_RECT_F& bRc, HitId hid, int listenIdx, const std::wstring& kTxt) {
                const bool listening = (st.listeningHotkey == listenIdx);
                R.DrawButton(pressRc(bRc, hid), 7.0f, kTxt,
                             listening ? theme::kAccentAmber : btnFill(hid, theme::kSurface, theme::kSurfaceHover),
                             listening ? theme::kAccentAmber : theme::LerpColor(theme::kCardBorder, theme::kAccentAmber, hovT(hid) * 0.55f),
                             listening ? theme::kDarkText : theme::kText, TextStyle::SmallBold, rec);
            };
            drawHkBtn(L.setHkRecRc, HitId::SetHkRecBtn, 1, recK);
            R.DrawLabel(L"Pause / Live BRB Hotkey", D2D1::RectF(hL, L.setHkPauseRc.top, L.setHkPauseRc.left - 8.0f, L.setHkPauseRc.bottom), TextStyle::Small, theme::kText);
            drawHkBtn(L.setHkPauseRc, HitId::SetHkPauseBtn, 2, pauK);
            R.DrawLabel(st.settings.pushToTalk ? L"Push-to-Talk Hotkey" : L"Mic Mute Hotkey", D2D1::RectF(hL, L.setHkMicRc.top, L.setHkMicRc.left - 8.0f, L.setHkMicRc.bottom), TextStyle::Small, theme::kText);
            drawHkBtn(L.setHkMicRc, HitId::SetHkMicBtn, 3, micK);
            const std::wstring repK = (st.listeningHotkey == 4) ? L"Press key..." : FormatHotkey(st.settings.hotkeySaveReplayMod, st.settings.hotkeySaveReplay);
            R.DrawLabel(L"Save Instant Replay", D2D1::RectF(hL, L.setHkReplayRc.top, L.setHkReplayRc.left - 8.0f, L.setHkReplayRc.bottom), TextStyle::Small, theme::kText);
            drawHkBtn(L.setHkReplayRc, HitId::SetHkReplayBtn, 4, repK);

            R.DrawCard(L.setAboutCardRc, 12.0f, theme::kCard, theme::kCardBorder);
            const float aL = L.setAboutCardRc.left + 16.0f;
            const float aR = L.setAboutCardRc.right - 16.0f;
            R.DrawLabel(L"RECBAI STUDIO", D2D1::RectF(aL, L.setAboutCardRc.top + 14.0f, aR, L.setAboutCardRc.top + 30.0f), TextStyle::Section, theme::kTextMuted);
            R.DrawLabel(L"RecBai v" + ui::Utf8ToWide(kAppVersion) + L"  (Pure Win32 + Direct2D / D3D11)",
                        D2D1::RectF(aL, L.setAboutCardRc.top + 38.0f, aR, L.setAboutCardRc.top + 60.0f), TextStyle::BodyBold, theme::kText);
            R.DrawLabel(L"Two-Column Studio Dashboard, Facebook Live RTMPS streaming, Instant Replay (F9), Clean Mic DSP & lossless Trim Studio.\nCtrl+1/2/3 tabs  \u2022  Built by leebayouk & Gemini.",
                        D2D1::RectF(aL, L.setAboutCardRc.top + 62.0f, aR, L.setCheckUpdRc.top - 10.0f),
                        TextStyle::Small, theme::kTextMuted, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, false, true);
            const float updHov = hovT(HitId::SetCheckUpdateBtn);
            R.DrawButton(pressRc(L.setCheckUpdRc, HitId::SetCheckUpdateBtn), 7.0f, L"Check Updates",
                         btnFill(HitId::SetCheckUpdateBtn, theme::kSurface, theme::kAccentAmber),
                         theme::LerpColor(theme::kCardBorder, theme::kAccentAmber, updHov),
                         theme::LerpColor(theme::kText, theme::kDarkText, updHov), TextStyle::Small, updDisabled);
            R.DrawButton(pressRc(L.setWhatsNewRc, HitId::SetWhatsNewBtn), 7.0f, L"What's New",
                         btnFill(HitId::SetWhatsNewBtn, theme::kSurface, theme::kSurfaceHover),
                         theme::LerpColor(theme::kCardBorder, theme::kSurfaceHover, hovT(HitId::SetWhatsNewBtn)),
                         theme::kText, TextStyle::Small, false);
            R.DrawButton(pressRc(L.setAboutRc, HitId::SetAboutBtn), 7.0f, L"About",
                         btnFill(HitId::SetAboutBtn, theme::kSurface, theme::kSurfaceHover),
                         theme::LerpColor(theme::kCardBorder, theme::kSurfaceHover, hovT(HitId::SetAboutBtn)),
                         theme::kText, TextStyle::Small, false);

            R.DrawCard(L.setPrefsCardRc, 12.0f, theme::kCard, theme::kCardBorder);
            const float pL = L.setPrefsCardRc.left + 16.0f;
            R.DrawLabel(L"RECORDING PREFERENCES", D2D1::RectF(pL, L.setPrefsCardRc.top + 14.0f, L.setPrefsCardRc.right - 16.0f, L.setPrefsCardRc.top + 30.0f), TextStyle::Section, theme::kTextMuted);

            auto drawPrefRow = [&](const D2D1_RECT_F& togRc, HitId id, const wchar_t* title, const wchar_t* sub, float animVal, float textRightOverride = 0.0f) {
                const float txtR = (textRightOverride > 0.0f) ? textRightOverride : (togRc.left - 12.0f);
                R.DrawLabel(title, D2D1::RectF(pL, togRc.top - 5.0f, txtR, togRc.top + 13.0f), TextStyle::Body, theme::kText);
                R.DrawLabel(sub, D2D1::RectF(pL, togRc.top + 13.0f, txtR, togRc.top + 28.0f), TextStyle::Caption, theme::kTextMuted);
                R.DrawToggleSwitchAnimated(togRc, animVal, isHov(id), rec);
            };
            drawPrefRow(L.setCursorTogRc, HitId::SetCursorToggle, L"Capture Mouse Cursor", L"Hardware-blended cursor with zero extra CPU overhead", st.animTogCursor);
            drawPrefRow(L.setBeepTogRc, HitId::SetBeepToggle, L"Audio Cue Sound", L"Crisp water-drop bubble cue on Start, Pause, Resume, and Stop", st.animTogBeep);
            drawPrefRow(L.setHideTogRc, HitId::SetHideToggle, L"Hide Window on Record", L"Hide main window to system tray automatically on start", st.animTogHide);
            drawPrefRow(L.setOverlayTogRc, HitId::SetOverlayToggle, L"In-Game Status Overlay", L"Click-through Direct2D REC badge hidden from recordings", st.animTogOverlay, L.setOverlayCornerRc.left - 8.0f);
            R.DrawButton(pressRc(L.setOverlayCornerRc, HitId::SetOverlayCornerBtn), 6.0f, OverlayCornerFullLabel(st.settings.overlayCorner),
                         btnFill(HitId::SetOverlayCornerBtn, theme::kSurface, theme::kSurfaceHover),
                         theme::LerpColor(theme::kCardBorder, theme::kSurfaceHover, hovT(HitId::SetOverlayCornerBtn)),
                         theme::kText, TextStyle::Caption, rec || !st.settings.showOverlay);
            drawPrefRow(L.setPostPopupTogRc, HitId::SetPostPopupToggle, L"Review & Trim After Recording", L"Open Direct2D Trim Studio when you switch back after stopping", st.animTogPostPopup);
            drawPrefRow(L.setPreviewTogRc, HitId::SetPreviewToggle, L"Live Confidence Preview", L"15 FPS background preview on the Record screen (auto-pauses on record)", st.animTogPreview);
            drawPrefRow(L.setWinterTogRc, HitId::SetWinterToggle, L"Winter Snow Theme", L"Frosted winter atmosphere with smooth VSync falling snow across the UI", st.animTogWinter);
            drawPrefRow(L.setReplayTogRc, HitId::SetReplayToggle, L"Instant Replay Buffer", L"Keep last N seconds in RAM to save highlights anytime", st.animTogReplay, L.setReplayDurRc.left - 8.0f);
            wchar_t durBuf[16]{};
            std::swprintf(durBuf, 16, L"%ds", st.settings.replayDurationSec);
            R.DrawButton(pressRc(L.setReplayDurRc, HitId::SetReplayDurBtn), 6.0f, durBuf,
                         btnFill(HitId::SetReplayDurBtn, theme::kSurface, theme::kSurfaceHover),
                         theme::LerpColor(theme::kCardBorder, theme::kAccentAmber, hovT(HitId::SetReplayDurBtn) * 0.55f),
                         theme::kTextSec, TextStyle::Caption, rec || !st.settings.replayBufferEnabled);
        }
    }

    if (revealDy > 0.05f) {
        R.SetTranslateY(0.0f);
        R.PopClip();
    }

    if (st.keyboardFocusVisible && st.focusedHit != HitId::None) {
        D2D1_RECT_F fRc{};
        float fRad = 7.0f;
        if (GetRectForHit(st, st.focusedHit, fRc, fRad)) {
            R.DrawFocusRing(fRc, fRad);
        }
    }

    R.FillRoundRect(L.footerRc, 0.0f, theme::kSidebar);
    R.FillRoundRect(D2D1::RectF(0.0f, H - 22.0f, W, H - 21.0f), 0.0f, theme::kCardBorder);
    R.DrawLabel(rec ? st.telemetryText : st.statusText, L.statusTextRc, TextStyle::Caption, theme::kTextMuted,
                DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true, false, false);
    std::wstring hkBadge = FormatHotkey(st.settings.hotkeyRecordMod, st.settings.hotkeyRecord) +
                           (liveModeSelected ? L" Live  \u2022  " : L" Rec  \u2022  ") +
                           FormatHotkey(st.settings.hotkeyPauseMod, st.settings.hotkeyPause) +
                           (liveModeSelected ? L" BRB" : L" Pause");
    if (st.settings.enableMic) {
        hkBadge += L"  \u2022  " + FormatHotkey(st.settings.hotkeyMicMuteMod, st.settings.hotkeyMicMute) +
                   (st.settings.pushToTalk ? L" PTT" : L" Mic");
    }
    if (st.settings.replayBufferEnabled) {
        hkBadge += L"  \u2022  " + FormatHotkey(st.settings.hotkeySaveReplayMod, st.settings.hotkeySaveReplay) + L" Replay";
    }
    R.DrawLabel(hkBadge, L.footerRightRc, TextStyle::Caption, theme::kTextMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);

    if (st.settings.winterTheme) {
        const float snowSec = static_cast<float>(GetTickCount64() % 3600000ULL) * 0.001f;
        R.DrawWinterSnowOverlay(snowSec);
    }

    if (!st.usesDwmCorners) {
        R.StrokeRoundRect(D2D1::RectF(0.0f, 0.0f, W, H), static_cast<float>(ui::kWindowRadiusDip), theme::kCardBorder, 1.0f);
    }

    if (!R.EndDraw()) {
        ClearClipThumbnails(st);
        RequestRepaint(st);
    }
}

// ==================== INTERACTION, DROPDOWNS & KEYBOARD NAVIGATION ====================

RECT DipRectToScreenRect(HWND hwnd, const D2D1_RECT_F& r, UINT dpi) {
    POINT tl{ui::DipToPx(r.left, dpi), ui::DipToPx(r.top, dpi)};
    POINT br{ui::DipToPx(r.right, dpi), ui::DipToPx(r.bottom, dpi)};
    ClientToScreen(hwnd, &tl);
    ClientToScreen(hwnd, &br);
    return RECT{tl.x, tl.y, br.x, br.y};
}

void UpdateSliderFromDipX(UiState& st, HitId sliderId, float dipX) {
    const D2D1_RECT_F rc = (sliderId == HitId::QualSlider)        ? st.layout.qualSliderRc
                         : (sliderId == HitId::SysVolSlider)      ? st.layout.sysVolSliderRc
                         : (sliderId == HitId::QuickSysVolSlider) ? st.layout.quickSysVolSliderRc
                         : (sliderId == HitId::QuickMicVolSlider) ? st.layout.quickMicVolSliderRc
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
            st.animQualSlider = t;
            RequestRepaint(st);
        }
    } else if ((sliderId == HitId::SysVolSlider || sliderId == HitId::QuickSysVolSlider) && st.settings.audioQualityPreset > 0) {
        const int pct = std::clamp(static_cast<int>(std::lround(t * 150.0f)), 0, 150);
        if (pct != st.settings.systemVolumePct) {
            st.settings.systemVolumePct = pct;
            st.engine.SetSystemVolume(static_cast<float>(pct) / 100.0f);
            st.animSysVolSlider = t;
            RequestRepaint(st);
        }
    } else if ((sliderId == HitId::MicVolSlider || sliderId == HitId::QuickMicVolSlider) && st.settings.enableMic) {
        const int pct = std::clamp(static_cast<int>(std::lround(t * 150.0f)), 0, 150);
        if (pct != st.settings.micVolumePct) {
            st.settings.micVolumePct = pct;
            st.engine.SetMicVolume(static_cast<float>(pct) / 100.0f);
            st.animMicVolSlider = t;
            RequestRepaint(st);
        }
    }
}

void StepFocusedSlider(UiState& st, int deltaPct) {
    if (st.focusedHit == HitId::QualSlider && !st.engine.IsRecording()) {
        st.settings.qualityPercent = std::clamp(st.settings.qualityPercent + deltaPct, 10, 100);
        st.settings.qp = QualityPercentToQp(st.settings.qualityPercent);
        st.settings.videoQualityPreset = 4;
        SaveAppSettings(st.settings);
        RequestRepaint(st);
    } else if (st.focusedHit == HitId::SysVolSlider && st.settings.audioQualityPreset > 0) {
        st.settings.systemVolumePct = std::clamp(st.settings.systemVolumePct + deltaPct, 0, 150);
        st.engine.SetSystemVolume(static_cast<float>(st.settings.systemVolumePct) / 100.0f);
        SaveAppSettings(st.settings);
        RequestRepaint(st);
    } else if (st.focusedHit == HitId::MicVolSlider && st.settings.enableMic) {
        st.settings.micVolumePct = std::clamp(st.settings.micVolumePct + deltaPct, 0, 150);
        st.engine.SetMicVolume(static_cast<float>(st.settings.micVolumePct) / 100.0f);
        SaveAppSettings(st.settings);
        RequestRepaint(st);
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
            for (const auto& w : st.windows) {
                items.push_back(w.isMinimized ? (w.title + L" (Minimized)") : w.title);
            }
            sel = st.selectedWindowIdx;
            onSel = [&st](int idx) {
                st.selectedWindowIdx = idx;
                RestartLivePreviewIfEnabled(st);
            };
        } else return;
    } else if (id == HitId::SizeDrop) {
        anchor = st.layout.sizeDropRc;
        for (int i = 0; i < 5; ++i) items.push_back(ResolutionLabel(i));
        sel = st.settings.resolution;
        onSel = [&st](int idx) { st.settings.resolution = idx; SaveAppSettings(st.settings); RequestRepaint(st); };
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
        onSel = [&st](int idx) { st.settings.audioQualityPreset = idx; if (idx > 0) st.lastAudioPreset = idx; SaveAppSettings(st.settings); RequestRepaint(st); };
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
    } else if (id == HitId::EncPresetDrop) {
        anchor = st.layout.encPresetDropRc;
        for (int i = 0; i < 4; ++i) items.emplace_back(EncoderPresetLabel(i));
        sel = st.settings.encoderPreset;
        onSel = [&st](int idx) {
            st.settings.encoderPreset = std::clamp(idx, 0, 3);
            SaveAppSettings(st.settings);
            SetUiStatus(st, L"Encoder preset set to " + std::wstring(EncoderPresetLabel(st.settings.encoderPreset)) + L".");
        };
    } else if (id == HitId::StreamServiceDrop) {
        anchor = st.layout.streamServiceDropRc;
        items.push_back(StreamServiceLabel(0));
        items.push_back(StreamServiceLabel(1));
        sel = st.settings.streamService;
        onSel = [&st](int idx) {
            st.settings.streamService = std::clamp(idx, 0, 1);
            if (st.settings.streamService == 0) {
                st.settings.streamServerUrl = kFacebookLiveRtmpsUrlW;
            }
            SaveAppSettings(st.settings);
            SetUiStatus(st, std::wstring(StreamServiceLabel(st.settings.streamService)) + L" selected.");
        };
    } else if (id == HitId::StreamResDrop) {
        anchor = st.layout.streamResDropRc;
        for (int i = 0; i < 4; ++i) items.push_back(StreamResolutionLabel(i));
        sel = st.settings.streamResolution;
        onSel = [&st](int idx) {
            st.settings.streamResolution = std::clamp(idx, 0, 3);
            SaveAppSettings(st.settings);
            SetUiStatus(st, L"Stream resolution set to " + std::wstring(StreamResolutionLabel(st.settings.streamResolution)) + L".");
        };
    } else if (id == HitId::StreamBitrateDrop) {
        anchor = st.layout.streamBitrateDropRc;
        constexpr int kRates[6] = {2500, 3500, 4500, 6000, 8000, 9000};
        for (int r : kRates) items.push_back(StreamBitrateLabel(r));
        sel = StreamBitrateToIndex(st.settings.streamBitrateKbps);
        onSel = [&st](int idx) {
            st.settings.streamBitrateKbps = StreamIndexToBitrate(idx);
            // If user picks a 1080p bitrate preset for Facebook Live while Stream Size was on 936p/720p,
            // auto-align Stream Size to exact 1080p so Facebook does not downscale the feed to 720p.
            bool synced1080 = false;
            if (st.settings.streamService == 0 && st.settings.streamBitrateKbps >= 4500 &&
                (st.settings.streamResolution == 2 || st.settings.streamResolution == 3)) {
                st.settings.streamResolution = 1;
                synced1080 = true;
            }
            SaveAppSettings(st.settings);
            SetUiStatus(st, synced1080
                                ? (L"Stream set to 1080p @ " + std::wstring(StreamBitrateLabel(st.settings.streamBitrateKbps)) + L".")
                                : (L"Stream bitrate set to " + std::wstring(StreamBitrateLabel(st.settings.streamBitrateKbps)) + L"."));
        };
    } else if (id == HitId::AutoStopDrop) {
        anchor = st.layout.autoStopDropRc;
        for (int i = 0; i < 10; ++i) items.push_back(AutoStopLabel(i));
        sel = st.settings.autoStopMode;
        onSel = [&st](int idx) { st.settings.autoStopMode = idx; SaveAppSettings(st.settings); RequestRepaint(st); };
    } else return;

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
            if (!st.shuttingDown.load(std::memory_order_acquire)) RequestRepaint(st);
        });
    if (!opened) {
        st.openDropdownId = HitId::None;
        RequestRepaint(st);
    }
}

void OpenClipContextMenu(UiState& st, const std::wstring& clipPath, POINT screenPt) {
    if (clipPath.empty()) return;
    st.dropdown.Close();
    const bool rec = st.engine.IsRecording();

    std::vector<std::wstring> items = {
        L"Play Video",
        rec ? L"Trim & Rename (Stop Rec first)" : L"Trim & Rename...",
        L"Copy Video File",
        L"Copy File Path",
        L"Show in Explorer",
        rec ? L"Delete Clip (Stop Rec first)" : L"Delete Clip"
    };

    const RECT anchor{screenPt.x, screenPt.y, screenPt.x + 1, screenPt.y + 1};
    st.dropdown.Open(
        st.hwnd, st.renderer.Factory(), st.renderer.DWrite(), st.dpi,
        anchor, std::move(items), -1,
        [&st, clipPath](int idx) {
            const bool isRec = st.engine.IsRecording();
            if (idx == 0) {
                ShellExecuteW(nullptr, L"open", clipPath.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            } else if (idx == 1) {
                if (isRec) {
                    SetUiStatus(st, L"Stop recording before opening Trim Studio.");
                } else {
                    st.lastSavedPath = clipPath;
                    OpenReviewTrimStudio(st, false);
                }
            } else if (idx == 2) {
                if (ui::CopyFileToClipboard(st.hwnd, clipPath)) {
                    SetUiStatus(st, L"Video file copied to clipboard (Ctrl+V in Discord or Explorer).");
                } else {
                    SetUiStatus(st, L"Could not copy video file to clipboard.");
                }
            } else if (idx == 3) {
                if (ui::CopyTextToClipboard(st.hwnd, clipPath)) {
                    SetUiStatus(st, L"File path copied to clipboard.");
                } else {
                    SetUiStatus(st, L"Could not copy file path.");
                }
            } else if (idx == 4) {
                ui::RevealFileInExplorer(clipPath);
            } else if (idx == 5) {
                if (isRec) {
                    SetUiStatus(st, L"Stop recording before deleting clips.");
                } else if (DeleteFileW(clipPath.c_str())) {
                    if (st.lastSavedPath == clipPath) st.lastSavedPath.clear();
                    st.selectedClips.erase(clipPath);
                    st.clipThumbCache.erase(clipPath);
                    DeleteClipThumbFromDisk(clipPath);
                    RefreshClipsList(st);
                    UpdateStorageFreeText(st);
                    SetUiStatus(st, L"Clip deleted.");
                } else {
                    SetUiStatus(st, L"Could not delete clip (file may be open).");
                }
            }
        },
        [&st]() {
            if (!st.shuttingDown.load(std::memory_order_acquire)) RequestRepaint(st);
        });
}

void SwitchActiveTab(UiState& st, int newTab) {
    if (st.activeTab == newTab) return;
    st.dropdown.Close();
    st.clipsSearchFocused = false;
    st.activeTab = newTab;
    st.focusedHit = HitId::None;
    st.animTabReveal = 0.0f;
    if (newTab == 0) {
        RestartLivePreviewIfEnabled(st);
    } else if (newTab == 1) {
        StopLivePreview(st);
        RefreshClipsList(st);
    } else {
        StopLivePreview(st);
    }
    ComputeLayout(st);
    StartUiAnimation(st);
    RequestRepaint(st);
}

void HandleClick(UiState& st, HitId id, int clipRow, int clipAct) {
    const bool rec = st.engine.IsRecording();

    if (id != HitId::ClipsSearchBox) {
        st.clipsSearchFocused = false;
    }

    if (st.activeTab == 1 && clipRow >= 0 && static_cast<size_t>(clipRow) < st.clips.size()) {
        const std::wstring clipPath = st.clips[static_cast<size_t>(clipRow)].fullPath;
        if (clipAct == 4) {
            if (st.selectedClips.find(clipPath) != st.selectedClips.end()) {
                st.selectedClips.erase(clipPath);
            } else {
                st.selectedClips.insert(clipPath);
            }
            RequestRepaint(st);
        } else if (clipAct == 1) {
            ShellExecuteW(nullptr, L"open", clipPath.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        } else if (clipAct == 2 && !rec) {
            st.lastSavedPath = clipPath;
            OpenReviewTrimStudio(st, false);
        } else if (clipAct == 3 && !rec) {
            if (DeleteFileW(clipPath.c_str())) {
                if (st.lastSavedPath == clipPath) st.lastSavedPath.clear();
                st.selectedClips.erase(clipPath);
                st.clipThumbCache.erase(clipPath);
                DeleteClipThumbFromDisk(clipPath);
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
            HideMainWindowToTray(st, false);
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
            const size_t idx = static_cast<size_t>(static_cast<int>(id) - static_cast<int>(HitId::RecentCard0));
            if (idx < st.clips.size()) {
                ShellExecuteW(nullptr, L"open", st.clips[idx].fullPath.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            }
            return;
        }
        case HitId::SetSubVideo:
        case HitId::SetSubAudio:
        case HitId::SetSubStream:
        case HitId::SetSubGeneral: {
            const int sub = (id == HitId::SetSubVideo) ? 0 : (id == HitId::SetSubAudio ? 1 : (id == HitId::SetSubStream ? 2 : 3));
            if (st.settingsSubTab != sub) {
                st.dropdown.Close();
                st.settingsSubTab = sub;
                st.animTabReveal = 0.0f;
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
        case HitId::AudioQualDrop: case HitId::SysDevDrop: case HitId::MicDevDrop: case HitId::EncPresetDrop: case HitId::AutoStopDrop:
        case HitId::StreamServiceDrop: case HitId::StreamResDrop: case HitId::StreamBitrateDrop:
            OpenControlDropdown(st, id);
            return;
        case HitId::QuickPreviewPill:
        case HitId::SetPreviewToggle:
            if (rec) return;
            st.settings.livePreview = !st.settings.livePreview;
            st.animModeInit = false;
            SaveAppSettings(st.settings);
            ComputeLayout(st);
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
            StartUiAnimation(st);
            RequestRepaint(st);
            return;
        case HitId::QuickQualityPill:
            if (rec) return;
            st.settingsSubTab = (st.settings.outputMode != 0) ? 2 : 0;
            SwitchActiveTab(st, 2);
            return;
        case HitId::StreamFps30:
        case HitId::StreamFps60: {
            if (rec) return;
            st.settings.streamFps = (id == HitId::StreamFps30) ? 30 : 60;
            SaveAppSettings(st.settings);
            SetUiStatus(st, st.settings.streamFps == 30
                                ? L"Live stream FPS set to 30 fps (local recording FPS unchanged)."
                                : L"Live stream FPS set to 60 fps (local recording FPS unchanged).");
            RequestRepaint(st);
            return;
        }
        case HitId::OutModeRecord:
        case HitId::OutModeLive:
        case HitId::OutModeLiveRec:
        case HitId::StreamOutModeRec:
        case HitId::StreamOutModeLive:
        case HitId::StreamOutModeBoth: {
            if (rec) return;
            const int om = (id == HitId::OutModeRecord || id == HitId::StreamOutModeRec) ? 0
                         : (id == HitId::OutModeLive || id == HitId::StreamOutModeLive) ? 1 : 2;
            if (st.settings.outputMode != om) {
                st.settings.outputMode = om;
                SaveAppSettings(st.settings);
                ComputeLayout(st);
                StartUiAnimation(st);
                SetUiStatus(st, om == 0 ? L"Mode: Record Locally."
                                        : (om == 1 ? L"Mode: Go Live (Facebook Live / RTMPS)."
                                                   : L"Mode: Go Live + Save Local Recording."));
            }
            return;
        }
        case HitId::StreamUrlPasteBtn: {
            if (rec) return;
            const std::wstring pasted = ui::ReadTextFromClipboard(st.hwnd);
            if (!pasted.empty() && IsRtmpStreamUrl(ui::WideToUtf8(pasted))) {
                st.settings.streamServerUrl = pasted;
                st.settings.streamService = (pasted == kFacebookLiveRtmpsUrlW) ? 0 : 1;
                SaveAppSettings(st.settings);
                SetUiStatus(st, L"Stream Server URL pasted.");
            } else {
                SetUiStatus(st, L"Clipboard does not contain a valid rtmp:// or rtmps:// URL.");
            }
            return;
        }
        case HitId::StreamUrlResetBtn:
            if (rec) return;
            st.settings.streamService = 0;
            st.settings.streamServerUrl = kFacebookLiveRtmpsUrlW;
            SaveAppSettings(st.settings);
            SetUiStatus(st, L"Server URL reset to Facebook Live (RTMPS).");
            return;
        case HitId::StreamKeyPasteBtn: {
            if (rec) return;
            const std::wstring pasted = ui::ReadTextFromClipboard(st.hwnd);
            if (!pasted.empty()) {
                st.settings.streamKey = pasted;
                SaveAppSettings(st.settings);
                SetUiStatus(st, L"Stream Key pasted and saved.");
            } else {
                SetUiStatus(st, L"Clipboard is empty. Copy your Stream Key from Facebook Live Producer first.");
            }
            return;
        }
        case HitId::StreamKeyRevealBtn:
            st.streamKeyRevealed = !st.streamKeyRevealed;
            RequestRepaint(st);
            return;
        case HitId::StreamKeyClearBtn:
            if (rec) return;
            st.settings.streamKey.clear();
            SaveAppSettings(st.settings);
            SetUiStatus(st, L"Stream Key cleared.");
            return;
        case HitId::StreamApplyRecBtn: {
            if (rec || !st.hasStreamRec) return;
            st.settings.streamBitrateKbps = st.recStreamBitrateKbps;
            st.settings.streamResolution = st.recStreamResolution;
            st.settings.streamFps = (FpsIndexToValue(st.recStreamFpsIndex) <= 30u) ? 30 : 60;
            SaveAppSettings(st.settings);
            ComputeLayout(st);
            wchar_t abuf[128]{};
            std::swprintf(abuf, 128, L"Applied suggested stream settings: %d Kbps CBR (%ls).",
                          st.settings.streamBitrateKbps, st.recStreamTier.c_str());
            SetUiStatus(st, abuf);
            RequestRepaint(st);
            return;
        }
        case HitId::QuickStreamTestBtn:
        case HitId::StreamTestBtn: {
            if (!st.streamTest || st.streamTest->busy.exchange(true, std::memory_order_acq_rel)) return;
            if (st.streamTestThread.joinable()) st.streamTestThread.join();
            const std::string urlUtf8 = ui::WideToUtf8(st.settings.streamServerUrl.empty() ? kFacebookLiveRtmpsUrlW : st.settings.streamServerUrl);
            ParsedStreamEndpoint ep{};
            if (!ParseStreamEndpoint(urlUtf8, ep)) {
                st.streamTest->busy.store(false, std::memory_order_release);
                SetUiStatus(st, L"Invalid Server URL. Must start with rtmps:// or rtmp://");
                return;
            }
            SetUiStatus(st, L"Testing " + ui::Utf8ToWide(ep.host) + L" & measuring upload speed (~4s)...");
            RequestRepaint(st);
            HWND targetHwnd = st.hwnd;
            auto shared = st.streamTest;
            st.streamTestThread = std::thread([shared, targetHwnd, ep]() {
                auto res = ui::TestRtmpEndpointWinHttp(ui::Utf8ToWide(ep.host), ep.port, ep.tls);
                int upKbps = 0;
                bool speedOk = false;
                if (shared->alive.load(std::memory_order_acquire)) {
                    speedOk = ui::MeasureUploadBandwidthKbps(shared->alive, upKbps);
                }
                if (shared->alive.load(std::memory_order_acquire)) {
                    std::lock_guard<std::mutex> lk(shared->mutex);
                    if (speedOk && upKbps > 0) {
                        const auto rec = RecommendStreamSettings(upKbps, res.latencyMs);
                        shared->hasRec = true;
                        shared->latencyMs = res.latencyMs;
                        shared->uploadKbps = upKbps;
                        shared->recBitrateKbps = rec.bitrateKbps;
                        shared->recResolution = rec.streamResolution;
                        shared->recFpsIndex = rec.fpsIndex;
                        shared->recTier = rec.tierLabel;
                        shared->recRating = rec.qualityRating;
                        wchar_t msgBuf[192]{};
                        if (res.reachable) {
                            std::swprintf(msgBuf, 192,
                                          L"Upload: %.1f Mbps (%d ms) \u2022 Suggested: %d Kbps (%ls) — click Apply in Stream Settings.",
                                          static_cast<double>(upKbps) / 1000.0, res.latencyMs,
                                          rec.bitrateKbps, rec.tierLabel);
                        } else {
                            std::swprintf(msgBuf, 192,
                                          L"Upload: %.1f Mbps \u2022 Suggested: %d Kbps (%ls) — warning: ingest server unreachable.",
                                          static_cast<double>(upKbps) / 1000.0, rec.bitrateKbps, rec.tierLabel);
                        }
                        shared->status = msgBuf;
                    } else {
                        shared->hasRec = false;
                        shared->status = res.message + L" (upload speed test unavailable)";
                    }
                    shared->busy.store(false, std::memory_order_release);
                    if (IsWindow(targetHwnd)) PostMessageW(targetHwnd, kWmStreamTestDone, 0, 0);
                }
            });
            return;
        }
        case HitId::StreamDynBitrateTog:
            if (rec) return;
            st.settings.dynamicBitrate = !st.settings.dynamicBitrate;
            SaveAppSettings(st.settings);
            StartUiAnimation(st);
            SetUiStatus(st, st.settings.dynamicBitrate ? L"Dynamic Bitrate (Auto-ABR) enabled." : L"Dynamic Bitrate disabled.");
            return;
        case HitId::StreamDuckingTog:
            if (rec) return;
            st.settings.streamAudioDucking = !st.settings.streamAudioDucking;
            SaveAppSettings(st.settings);
            StartUiAnimation(st);
            SetUiStatus(st, st.settings.streamAudioDucking ? L"Stream Mic Ducking (-5 dB) enabled." : L"Stream Mic Ducking disabled.");
            return;
        case HitId::StreamBrbBrowseBtn: {
            if (rec) return;
            std::wstring chosen;
            if (ui::PickImageFileDialog(st.hwnd, chosen)) {
                st.settings.brbImagePath = chosen;
                SaveAppSettings(st.settings);
                SetUiStatus(st, L"Custom BRB Privacy Image selected.");
            }
            return;
        }
        case HitId::StreamBrbClearBtn:
            if (rec) return;
            st.settings.brbImagePath.clear();
            SaveAppSettings(st.settings);
            SetUiStatus(st, L"BRB Privacy Image reset to default standby screen.");
            return;
        case HitId::StreamOpenFbBtn:
            ShellExecuteW(nullptr, L"open", L"https://www.facebook.com/live/create", nullptr, nullptr, SW_SHOWNORMAL);
            return;
        case HitId::RecordBtn:
            ToggleRecording(st);
            return;
        case HitId::PauseBtn:
            HandlePauseToggle(st);
            return;
        case HitId::SaveReplayBtn:
            HandleSaveReplay(st);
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
        case HitId::EncBackendAuto:
        case HitId::EncBackendGpu:
        case HitId::EncBackendCpu: {
            if (rec) return;
            const int nb = (id == HitId::EncBackendAuto) ? 0 : (id == HitId::EncBackendGpu ? 1 : 2);
            if (nb == 2 && !st.cachedCpuEncAvail) {
                SetUiStatus(st, L"CPU x264 encoder is unavailable in this FFmpeg build.");
                return;
            }
            st.settings.encoderBackend = nb;
            SaveAppSettings(st.settings);
            SetUiStatus(st, nb == 0 ? L"Encoder engine set to Auto (picks best CPU/GPU for your hardware)."
                                    : (nb == 1 ? L"Encoder engine locked to GPU Hardware."
                                               : L"Encoder engine set to CPU Software (x264)."));
            RequestRepaint(st);
            return;
        }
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
        case HitId::SetReplayToggle:
            if (rec) return;
            st.settings.replayBufferEnabled = !st.settings.replayBufferEnabled;
            SaveAppSettings(st.settings);
            StartUiAnimation(st);
            SetUiStatus(st, st.settings.replayBufferEnabled ? L"Instant Replay Buffer enabled." : L"Instant Replay Buffer disabled.");
            return;
        case HitId::SetReplayDurBtn: {
            if (rec || !st.settings.replayBufferEnabled) return;
            const int d = st.settings.replayDurationSec;
            st.settings.replayDurationSec = (d < 30) ? 30 : (d < 60 ? 60 : (d < 90 ? 90 : 15));
            SaveAppSettings(st.settings);
            wchar_t dbuf[64]{};
            std::swprintf(dbuf, 64, L"Instant Replay buffer length set to %d seconds.", st.settings.replayDurationSec);
            SetUiStatus(st, dbuf);
            return;
        }
        case HitId::SetWinterToggle:
            st.settings.winterTheme = !st.settings.winterTheme;
            SaveAppSettings(st.settings);
            StartUiAnimation(st);
            SetUiStatus(st, st.settings.winterTheme ? L"Winter snow theme enabled." : L"Winter snow theme disabled.");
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
        case HitId::AudioSyncMinusBtn:
        case HitId::AudioSyncResetBtn:
        case HitId::AudioSyncPlusBtn: {
            if (rec) return;
            if (id == HitId::AudioSyncMinusBtn) st.settings.audioSyncOffsetMs = std::max(-250, st.settings.audioSyncOffsetMs - 10);
            else if (id == HitId::AudioSyncPlusBtn) st.settings.audioSyncOffsetMs = std::min(250, st.settings.audioSyncOffsetMs + 10);
            else st.settings.audioSyncOffsetMs = 0;
            SaveAppSettings(st.settings);
            wchar_t sbuf[64]{};
            std::swprintf(sbuf, 64, L"Audio Sync Offset set to %+d ms.", st.settings.audioSyncOffsetMs);
            SetUiStatus(st, sbuf);
            RequestRepaint(st);
            return;
        }
        case HitId::SetPttToggle:
            if (rec) return;
            st.settings.pushToTalk = !st.settings.pushToTalk;
            SaveAppSettings(st.settings);
            UpdateStatsTimerRate(st);
            RegisterConfiguredHotkeys(st);
            StartUiAnimation(st);
            SetUiStatus(st, st.settings.pushToTalk ? L"Push-to-Talk enabled (hold Mic Hotkey to speak)." : L"Mic Hotkey set to Toggle Mute.");
            return;
        case HitId::SetHkRecBtn:
        case HitId::SetHkPauseBtn:
        case HitId::SetHkMicBtn:
        case HitId::SetHkReplayBtn: {
            if (rec) return;
            const int target = (id == HitId::SetHkRecBtn) ? 1 : (id == HitId::SetHkPauseBtn ? 2 : (id == HitId::SetHkMicBtn ? 3 : 4));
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
    st.cachedCpuEncAvail = IsCpuSoftwareEncoderAvailable();
    st.cachedCpuThreads = std::max(2u, std::thread::hardware_concurrency());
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
            if (wParam == TRUE) {
                if (IsZoomed(hwnd)) {
                    auto* params = reinterpret_cast<NCCALCSIZE_PARAMS*>(lParam);
                    HMONITOR hMon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
                    MONITORINFO mi{};
                    mi.cbSize = sizeof(mi);
                    if (hMon && GetMonitorInfoW(hMon, &mi)) {
                        params->rgrc[0] = mi.rcWork;
                    }
                }
                return 0;
            }
            break;
        case WM_NCPAINT:
            if (st && !st->usesDwmCorners) return 0;
            break;
        case WM_NCACTIVATE:
            if (st && !st->usesDwmCorners) return TRUE;
            break;
        case WM_DISPLAYCHANGE: {
            if (st) {
                st->monitors = D3DContext::ListDisplayMonitors();
                if (st->engine.IsRecording()) {
                    RefreshActiveOverlayMonitor(*st);
                }
            }
            return 0;
        }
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
                    st->hoveredHit = h;
                    st->hoveredClipRow = cRow;
                    st->hoveredClipAction = cAct;
                    StartUiAnimation(*st);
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
                    StartUiAnimation(*st);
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
                if (h != HitId::None) StartUiAnimation(*st);
                if ((h == HitId::QualSlider || h == HitId::SysVolSlider || h == HitId::MicVolSlider ||
                     h == HitId::QuickSysVolSlider || h == HitId::QuickMicVolSlider) &&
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
                if (prevPressed != HitId::None) StartUiAnimation(*st);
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
        case WM_RBUTTONUP: {
            if (st) {
                const float dx = ui::PxToDip(static_cast<short>(LOWORD(lParam)), st->dpi);
                const float dy = ui::PxToDip(static_cast<short>(HIWORD(lParam)), st->dpi);
                int cRow = -1, cAct = 0;
                const HitId h = HitTest(*st, dx, dy, cRow, cAct);
                POINT pt{static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam))};
                ClientToScreen(hwnd, &pt);
                if (h == HitId::RecentCard0 || h == HitId::RecentCard1 || h == HitId::RecentCard2) {
                    const size_t idx = static_cast<size_t>(static_cast<int>(h) - static_cast<int>(HitId::RecentCard0));
                    if (idx < st->clips.size()) {
                        OpenClipContextMenu(*st, st->clips[idx].fullPath, pt);
                    }
                } else if (st->activeTab == 1 && cRow >= 0 && static_cast<size_t>(cRow) < st->clips.size()) {
                    OpenClipContextMenu(*st, st->clips[static_cast<size_t>(cRow)].fullPath, pt);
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
                    (st->focusedHit == HitId::QualSlider || (st->focusedHit == HitId::SysVolSlider || st->focusedHit == HitId::QuickSysVolSlider) || (st->focusedHit == HitId::MicVolSlider || st->focusedHit == HitId::QuickMicVolSlider))) {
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
            else if (hkId == kHotkeyIdSaveReplay) HandleSaveReplay(*st);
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
                        ui::PlayUiSoundCue(st->settings.audioCue, it.doubleBeep ? ui::UiSoundCue::TrimSaved : ui::UiSoundCue::Resume, false);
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
                    if (st->settings.showOverlay) {
                        static ULONGLONG sLastMonCheckTick = 0;
                        const ULONGLONG nowTick = GetTickCount64();
                        if ((nowTick - sLastMonCheckTick) >= 500ULL) {
                            sLastMonCheckTick = nowTick;
                            RefreshActiveOverlayMonitor(*st);
                        }
                    }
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
                        const wchar_t* ovTag = stats.streaming
                                                   ? (stats.brbActive ? L"BRB"
                                                    : (stats.streamHealth == StreamHealth::Reconnecting ? L"RECONN" : L"LIVE"))
                                                   : L"REC";
                        if (hrs > 0) std::swprintf(ovBuf, 32, L"%ls %d:%02d:%02d", ovTag, hrs, mins, secs);
                        else std::swprintf(ovBuf, 32, L"%ls %02d:%02d", ovTag, mins, secs);
                        const D2D1_COLOR_F ovCol = stats.streaming
                                                       ? (stats.brbActive ? theme::kAccentAmberHi
                                                        : (stats.streamHealth == StreamHealth::Reconnecting ? theme::kAccentRedHi
                                                         : (stats.streamHealth == StreamHealth::Congested ? theme::kAccentAmberHi : theme::kAccentGreen)))
                                                       : theme::kAccentRedHi;
                        st->statusOverlay.ShowOrUpdate(st->settings.showOverlay, st->activeMonitorRect, st->dpi,
                                                       st->renderer.Factory(), st->renderer.DWrite(),
                                                       st->settings.overlayCorner, ovBuf, ovCol, !stats.brbActive, showMicMuteBadge);
                    }

                    if (IsWindowVisible(hwnd) && !IsIconic(hwnd)) {
                        wchar_t timerBuf[64]{};
                        std::swprintf(timerBuf, 64, L"%02d:%02d:%02d", hrs, mins, secs);
                        st->timerText = timerBuf;

                        wchar_t telBuf[160]{};
                        if (stats.streaming && stats.activeBitrateKbps > 0 &&
                            stats.activeBitrateKbps < static_cast<uint32_t>(st->settings.streamBitrateKbps)) {
                            std::swprintf(telBuf, 160, L"%.1f FPS (%.0f cap)  \u2022  %.1f ms  \u2022  %.1f Mbps (ABR %uk)  \u2022  Drops %llu",
                                          stats.avgFps,
                                          stats.uniqueFps,
                                          stats.encodeMs,
                                          stats.bitrateMbps,
                                          stats.activeBitrateKbps,
                                          static_cast<unsigned long long>(stats.videoDrops));
                        } else if (stats.streaming) {
                            std::swprintf(telBuf, 160, L"%.1f FPS (%.0f cap)  \u2022  %.1f ms  \u2022  %.1f Mbps  \u2022  Drops %llu",
                                          stats.avgFps,
                                          stats.uniqueFps,
                                          stats.encodeMs,
                                          stats.bitrateMbps,
                                          static_cast<unsigned long long>(stats.videoDrops));
                        } else {
                            std::swprintf(telBuf, 160, L"%.1f FPS  \u2022  %.1f ms  \u2022  %.1f Mbps  \u2022  %.2f MB  \u2022  Drops %llu",
                                          stats.avgFps,
                                          stats.encodeMs,
                                          stats.bitrateMbps,
                                          static_cast<double>(stats.bytesWritten) / (1024.0 * 1024.0),
                                          static_cast<unsigned long long>(stats.videoDrops));
                        }
                        st->telemetryText = telBuf;

                        st->sysPeak = std::max(stats.sysAudioLevel, st->sysPeak * 0.72f);
                        st->micPeak = std::max(stats.micAudioLevel, st->micPeak * 0.72f);
                        st->sysPeakHold = std::max(st->sysPeakHold, st->sysPeak);
                        st->micPeakHold = std::max(st->micPeakHold, st->micPeak);
                        if (st->windowActive && IsWindowVisible(hwnd) && !IsIconic(hwnd)) {
                            RequestRepaint(*st);
                        }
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
                    HideMainWindowToTray(*st, false);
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
                        st->animNavInit = false;
                        st->animModeInit = false;
                        st->animOutModeInit = false;
                        st->animSetSubInit = false;
                        ComputeLayout(*st);
                        if (st->wasMinimized && wParam == SIZE_RESTORED) {
                            st->wasMinimized = false;
                            ui::SetProcessEcoQos(false);
                            UpdateStatsTimerRate(*st);
                            RefreshClipsList(*st);
                            RestartLivePreviewIfEnabled(*st);
                            if (st->activeTab == 0 || st->settings.winterTheme || (st->engine.IsRecording() && !st->engine.IsPaused())) StartUiAnimation(*st);
                        }
                        RequestRepaint(*st);
                    }
                }
            }
            return 0;
        }
        case WM_ACTIVATE:
            if (st) {
                st->windowActive = (LOWORD(wParam) != WA_INACTIVE);
                if (st->windowActive) {
                    if (st->activeTab == 0 || st->settings.winterTheme || st->engine.IsRecording()) {
                        StartUiAnimation(*st);
                    }
                    RequestRepaint(*st);
                } else {
                    // Stop background VSync D2D rendering & idle live preview while unfocused so GPU/CPU stay at 0%.
                    StopUiAnimation(*st);
                    if (!st->engine.IsRecording()) {
                        StopLivePreview(*st);
                    }
                }
            }
            if (st && st->windowActive &&
                !st->engine.IsRecording() && !st->shuttingDown.load(std::memory_order_acquire)) {
                if (st->activeTab == 0) {
                    PopulateSourcesAndDevices(*st, false);
                    RestartLivePreviewIfEnabled(*st);
                    RequestRepaint(*st);
                }
                if (st->pendingPostRecordReview) {
                    PostMessageW(hwnd, kWmOpenPendingReview, 0, 0);
                }
            }
            return 0;
        case kWmReplaySaved:
            if (st && st->replaySave) {
                bool ok = false;
                std::wstring savedPath;
                { std::lock_guard<std::mutex> lk(st->replaySave->mutex); ok = st->replaySave->ok; savedPath = st->replaySave->path; }
                if (ok && !savedPath.empty()) {
                    ui::PlayUiSoundCue(st->settings.audioCue, ui::UiSoundCue::TrimSaved, false);
                    st->lastSavedPath = savedPath;
                    RefreshClipsList(*st);
                    UpdateStorageFreeText(*st);
                    const size_t sl = savedPath.find_last_of(L"\\/");
                    const std::wstring fn = (sl != std::wstring::npos) ? savedPath.substr(sl + 1) : savedPath;
                    SetUiStatus(*st, L"Instant Replay saved: " + fn);
                } else {
                    SetUiStatus(*st, L"Instant Replay buffer needs at least 1 keyframe (wait 2s).");
                }
                RequestRepaint(*st);
            }
            return 0;
        case kWmStreamTestDone:
            if (st && st->streamTest) {
                std::wstring testMsg;
                {
                    std::lock_guard<std::mutex> lk(st->streamTest->mutex);
                    testMsg = st->streamTest->status;
                    st->hasStreamRec = st->streamTest->hasRec;
                    st->lastTestLatencyMs = st->streamTest->latencyMs;
                    st->lastTestUploadKbps = st->streamTest->uploadKbps;
                    st->recStreamBitrateKbps = st->streamTest->recBitrateKbps;
                    st->recStreamResolution = st->streamTest->recResolution;
                    st->recStreamFpsIndex = st->streamTest->recFpsIndex;
                    st->recStreamTier = st->streamTest->recTier;
                    st->recStreamRating = st->streamTest->recRating;
                }
                ComputeLayout(*st);
                if (!testMsg.empty()) SetUiStatus(*st, testMsg);
                RequestRepaint(*st);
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
                if (st) {
                    st->wasMinimized = false;
                    ui::SetProcessEcoQos(false);
                }
                ShowWindow(hwnd, SW_RESTORE);
                SetForegroundWindow(hwnd);
                if (st) {
                    UpdateStatsTimerRate(*st);
                    RefreshClipsList(*st);
                    RestartLivePreviewIfEnabled(*st);
                    if (st->activeTab == 0 || st->settings.winterTheme || (st->engine.IsRecording() && !st->engine.IsPaused())) StartUiAnimation(*st);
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
                        ui::SetProcessEcoQos(false);
                        ShowWindow(hwnd, SW_RESTORE);
                        SetForegroundWindow(hwnd);
                        UpdateStatsTimerRate(*st);
                        RefreshClipsList(*st);
                        RestartLivePreviewIfEnabled(*st);
                        if (st->activeTab == 0 || st->settings.winterTheme || (st->engine.IsRecording() && !st->engine.IsPaused())) StartUiAnimation(*st);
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
                if (st->streamTest) st->streamTest->alive.store(false, std::memory_order_release);
                if (st->replaySave) st->replaySave->alive.store(false, std::memory_order_release);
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
                st->statsTimerIntervalMs = 0u;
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
                UnregisterHotKey(hwnd, kHotkeyIdSaveReplay);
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
    bool runningLoop = true;
    auto dispatchOne = [&](const MSG& m) {
        if (state.listeningHotkey != 0 && (m.message == WM_KEYDOWN || m.message == WM_SYSKEYDOWN)) {
            const UINT vk = static_cast<UINT>(m.wParam);
            if (vk == VK_ESCAPE) {
                state.listeningHotkey = 0;
                RegisterConfiguredHotkeys(state);
                SetUiStatus(state, L"Hotkey capture cancelled.");
                return;
            }
            if (IsModifierVk(vk)) return;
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
                } else if (state.listeningHotkey == 3) {
                    state.settings.hotkeyMicMute = vk;
                    state.settings.hotkeyMicMuteMod = mod;
                } else {
                    state.settings.hotkeySaveReplay = vk;
                    state.settings.hotkeySaveReplayMod = mod;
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
                return;
            }
        }
        TranslateMessage(&m);
        DispatchMessageW(&m);
    };

    while (runningLoop) {
        const bool vsyncAnim = state.animTimerActive && IsWindowVisible(hwnd) && !IsIconic(hwnd);
        if (vsyncAnim) {
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                if (msg.message == WM_QUIT) { runningLoop = false; break; }
                dispatchOne(msg);
            }
            if (!runningLoop) break;
            if (state.animTimerActive && IsWindowVisible(hwnd) && !IsIconic(hwnd)) {
                state.renderer.WaitForVSync(17);
                const int64_t nowUs = NowMicroseconds();
                const float dtSec = (state.lastAnimTickUs > 0)
                                        ? static_cast<float>(nowUs - state.lastAnimTickUs) * 1e-6f
                                        : (1.0f / 60.0f);
                state.lastAnimTickUs = nowUs;
                TickUiAnimation(state, dtSec);
                PaintMainWindowD2d(state);
                ValidateRect(hwnd, nullptr);
            }
        } else {
            const BOOL gm = GetMessageW(&msg, nullptr, 0, 0);
            if (gm <= 0) break;
            dispatchOne(msg);
        }
    }

    if (winEventHook) {
        UnhookWinEvent(winEventHook);
    }
    state.shuttingDown.store(true, std::memory_order_release);
    StopClipThumbWorker(state);
    state.trimStudio.Shutdown();
    if (state.streamTestThread.joinable()) state.streamTestThread.join();
    if (state.replaySaveThread.joinable()) state.replaySaveThread.join();
    JoinUpdateThread(state);
    return static_cast<int>(msg.wParam);
}

}  // namespace fr
