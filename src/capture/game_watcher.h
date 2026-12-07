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
// Tracks the active foreground window without process injection.
// Uses WGC for borderless/windowed games and automatically switches to
// DXGI Desktop Duplication when exclusive fullscreen (D3D fullscreen) is active.
class GameCaptureSource final : public ICaptureSource {
public:
    bool Initialize(D3DContext& gpu, uint32_t fallbackMonitorIndex = 0, bool captureCursor = true, uint32_t targetFps = 0);

    CaptureResult AcquireFrame(uint32_t timeoutMs, CapturedFrame& outFrame) override;
    void ReleaseFrame() override;
    bool Recreate() override;

    uint32_t Width() const noexcept override;
    uint32_t Height() const noexcept override;
    const char* Name() const noexcept override;

private:
    void CheckActiveTarget();
    bool SwitchToDxgi();
    bool SwitchToWgc(HWND hwnd);

    D3DContext* gpu_ = nullptr;
    uint32_t monitorIndex_ = 0;
    bool captureCursor_ = true;
    uint32_t targetFps_ = 0;

    HWND currentHwnd_ = nullptr;
    bool usingDxgi_ = false;
    int64_t lastProbeUs_ = 0;

    std::unique_ptr<ICaptureSource> active_;
};

}  // namespace fr
