#pragma once

#include "capture/capture_source.h"
#include "capture/dxgi_capture.h"
#include "capture/wgc_capture.h"
#include "gpu/d3d_context.h"

#include <Windows.h>
#include <cstdint>
#include <memory>

namespace fr {

// Bandicam-style Game Capture mode:
// Tracks the active game window without process injection (including elevated / anti-cheat
// protected games like Valorant). Uses WGC for windowed games on Windows 11 and automatically
// switches to DXGI Desktop Duplication on the game's monitor for exclusive fullscreen,
// borderless fullscreen, minimized/Alt-Tabbed games, or when WGC is blocked by anti-cheat.
class GameCaptureSource final : public ICaptureSource {
public:
    bool Initialize(D3DContext& gpu, uint32_t fallbackMonitorIndex = 0, bool captureCursor = true, uint32_t targetFps = 0);

    CaptureResult AcquireFrame(uint32_t timeoutMs, CapturedFrame& outFrame) override;
    void PrepareFrameForEncode(CapturedFrame& frame) override;
    void ReleaseFrame() override;
    bool Recreate() override;

    uint32_t Width() const noexcept override;
    uint32_t Height() const noexcept override;
    const char* Name() const noexcept override;

    HWND TrackedWindow() const noexcept { return trackedHwnd_; }
    bool UsingDxgi() const noexcept { return usingDxgi_; }
    RECT ActiveMonitorRect() const noexcept { return activeMonitorRect_; }

private:
    void CheckActiveTarget();
    bool SwitchToDxgi(uint32_t outputIndex);
    bool SwitchToWgc(HWND hwnd);
    uint32_t ResolveOutputIndexForWindow(HWND hwnd) const noexcept;

    D3DContext* gpu_ = nullptr;
    uint32_t monitorIndex_ = 0;
    uint32_t activeDxgiOutput_ = 0;
    bool captureCursor_ = true;
    uint32_t targetFps_ = 0;

    HWND currentHwnd_ = nullptr;
    HWND trackedHwnd_ = nullptr;
    RECT activeMonitorRect_{0, 0, 0, 0};
    HWND failedWgcHwnd_ = nullptr;
    int64_t failedWgcUntilUs_ = 0;
    bool usingDxgi_ = false;
    int64_t lastProbeUs_ = 0;
    uint64_t lastWindowEpoch_ = 0;

    std::unique_ptr<ICaptureSource> active_;
};

}  // namespace fr
