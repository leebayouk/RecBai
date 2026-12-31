#pragma once

#include "mux/quick_trim.h"

#include <Windows.h>
#include <d2d1_1.h>
#include <dwrite.h>
#include <wrl/client.h>

#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace fr {

struct TrimStudioCallbacks {
    std::function<void(const std::wstring&)> onStatus;
    std::function<void(const std::wstring& newPath, const std::wstring& banner, bool playDoubleBeep)> onSaved;
    std::function<void(const std::wstring& deletedPath)> onDeleted;
};

// Native Direct2D Review & Trim Studio:
// - Zero-flicker Direct2D frame preview with sequential ~30 FPS video + WASAPI audio playback
// - Dual-thumb Start/End range timeline with async audio amplitude waveform
// - Pure Direct2D inline Name, Start, and End fields + lossless FFmpeg stream-copy trim
class TrimStudio {
public:
    ~TrimStudio();

    bool Open(HWND ownerHwnd,
              ID2D1Factory1* d2dFactory,
              IDWriteFactory* dwriteFactory,
              UINT dpi,
              const std::wstring& sourcePath,
              bool fromPostRecord,
              TrimStudioCallbacks callbacks);

    void Close();
    void Shutdown();

    bool IsOpen() const noexcept { return hwnd_ != nullptr && IsWindow(hwnd_); }
    bool IsBusy() const noexcept { return trimBusy_.load(std::memory_order_acquire); }
    HWND Hwnd() const noexcept { return hwnd_; }

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    void EnsureResources();
    void ComputeLayout();
    void Paint();
    void DrawLabel(const std::wstring& text,
                   const D2D1_RECT_F& rc,
                   IDWriteTextFormat* fmt,
                   const D2D1_COLOR_F& col,
                   DWRITE_TEXT_ALIGNMENT hAlign = DWRITE_TEXT_ALIGNMENT_LEADING,
                   DWRITE_PARAGRAPH_ALIGNMENT vAlign = DWRITE_PARAGRAPH_ALIGNMENT_CENTER);

    void StartPreviewWorker(const std::wstring& srcPathW, HWND targetHwnd);
    void StopPreviewWorker();
    void RequestPreviewFrame(double sec);
    void JoinTrimThread();

    void CommitActiveField();
    void SyncTimestampStrings();
    void TogglePlayback();
    void StopPlayback();
    void ToggleMute();
    void TriggerDelete();
    void TriggerSave(bool saveAsCopy);
    void StepPlayhead(double deltaSec);
    double DipXToSec(float dipX) const noexcept;
    float SecToDipX(double sec) const noexcept;

    HWND hwnd_ = nullptr;
    HWND ownerHwnd_ = nullptr;
    ID2D1Factory1* d2dFactory_ = nullptr;
    IDWriteFactory* dwriteFactory_ = nullptr;
    UINT dpi_ = 96;
    bool usesDwmCorners_ = false;
    bool trackingLeave_ = false;
    float dipW_ = 580.0f;
    float dipH_ = 556.0f;

    TrimStudioCallbacks callbacks_;
    std::wstring sourcePath_;
    std::wstring origDir_;
    std::wstring origStem_;
    std::wstring origExt_;
    std::wstring nameText_;
    std::wstring startText_;
    std::wstring endText_;
    std::wstring infoText_;

    double durationSec_ = 0.0;
    double startSec_ = 0.0;
    double endSec_ = 0.0;
    std::atomic<double> playheadSec_{0.0};
    bool playing_ = false;
    std::atomic<bool> audioMuted_{false};

    int activeField_ = 0;   // 0=none, 1=name, 2=start, 3=end
    int dragMode_ = 0;      // 0=none, 1=start handle, 2=end handle, 3=playhead
    int hoveredBtn_ = 0;    // 0=none, 1=play, 2=delete, 3=save, 4=cancel, 5=closeX, 6=mute, 7=saveCopy
    int pressedBtn_ = 0;

    // Layout rects (DIPs)
    D2D1_RECT_F closeBtnRc_{};
    D2D1_RECT_F previewCardRc_{};
    D2D1_RECT_F timelineCardRc_{};
    D2D1_RECT_F timelineTrackRc_{};
    D2D1_RECT_F playBtnRc_{};
    D2D1_RECT_F muteBtnRc_{};
    D2D1_RECT_F fieldsCardRc_{};
    D2D1_RECT_F nameFieldRc_{};
    D2D1_RECT_F startFieldRc_{};
    D2D1_RECT_F endFieldRc_{};
    D2D1_RECT_F infoRc_{};
    D2D1_RECT_F delBtnRc_{};
    D2D1_RECT_F saveCopyBtnRc_{};
    D2D1_RECT_F saveBtnRc_{};
    D2D1_RECT_F cancelBtnRc_{};

    Microsoft::WRL::ComPtr<ID2D1HwndRenderTarget> rt_;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush_;
    Microsoft::WRL::ComPtr<ID2D1Bitmap> previewBmp_;
    uint32_t previewBmpW_ = 0;
    uint32_t previewBmpH_ = 0;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmtTitle_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmtBody_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmtSmall_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmtBold_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmtCaption_;
    Microsoft::WRL::ComPtr<IDWriteInlineObject> ellipsisSign_;

    // Background preview & waveform worker
    VideoFramePreviewer previewer_;
    ClipAudioPlayer audioPlayer_;
    std::thread previewThread_;
    std::thread waveformThread_;
    std::mutex previewMutex_;
    std::condition_variable previewCv_;
    std::atomic<bool> previewStop_{false};
    std::atomic<bool> playActive_{false};
    std::atomic<uint64_t> playGen_{0};
    double playRangeStart_ = 0.0;
    double playRangeEnd_ = 0.0;
    double playAnchorSec_ = 0.0;
    int64_t playAnchorUs_ = 0;
    bool playNeedsSeek_ = false;
    bool previewHasReq_ = false;
    bool previewFailed_ = false;
    double previewReqSec_ = 0.0;
    int previewMaxW_ = 528;
    int previewMaxH_ = 280;
    std::vector<uint8_t> previewBgra_;
    int previewW_ = 0;
    int previewH_ = 0;
    bool previewDirty_ = false;
    std::vector<float> waveformPeaks_;

    // Background lossless trim worker
    std::thread trimThread_;
    std::atomic<bool> trimBusy_{false};
    std::atomic<bool> shuttingDown_{false};
};

}  // namespace fr
