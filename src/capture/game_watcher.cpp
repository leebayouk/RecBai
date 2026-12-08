#include "capture/game_watcher.h"
#include "util/clock.h"

#include <shellapi.h>
#include <memory>

namespace fr {
namespace {

bool IsExclusiveFullscreenActive() noexcept {
    QUERY_USER_NOTIFICATION_STATE state = QUNS_ACCEPTS_NOTIFICATIONS;
    if (SUCCEEDED(SHQueryUserNotificationState(&state))) {
        return state == QUNS_RUNNING_D3D_FULL_SCREEN;
    }
    return false;
}

bool IsBorderlessFullscreenWindow(HWND hwnd) noexcept {
    if (!hwnd || !IsWindowVisible(hwnd) || IsIconic(hwnd)) {
        return false;
    }
    HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    if (!mon) return false;
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) return false;
    RECT wr{};
    if (!GetWindowRect(hwnd, &wr)) return false;
    return (wr.left <= mi.rcMonitor.left + 2) &&
           (wr.top <= mi.rcMonitor.top + 2) &&
           (wr.right >= mi.rcMonitor.right - 2) &&
           (wr.bottom >= mi.rcMonitor.bottom - 2);
}

bool IsUsableGameWindow(HWND hwnd) noexcept {
    if (!hwnd || !IsWindowVisible(hwnd) || IsIconic(hwnd)) {
        return false;
    }
    if (hwnd == GetDesktopWindow() || hwnd == GetShellWindow()) {
        return false;
    }
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == GetCurrentProcessId()) {
        return false;  // Never capture RecBai's own UI/About window at 508x412
    }
    RECT rect{};
    if (!GetClientRect(hwnd, &rect)) {
        return false;
    }
    return (rect.right - rect.left) >= 320 && (rect.bottom - rect.top) >= 240;
}

}  // namespace

bool GameCaptureSource::Initialize(D3DContext& gpu,
                                   uint32_t fallbackMonitorIndex,
                                   bool captureCursor,
                                   uint32_t targetFps) {
    gpu_ = &gpu;
    monitorIndex_ = fallbackMonitorIndex;
    captureCursor_ = captureCursor;
    targetFps_ = targetFps;
    currentHwnd_ = nullptr;
    usingDxgi_ = false;
    lastProbeUs_ = 0;

    CheckActiveTarget();
    if (!active_) {
        return SwitchToDxgi();
    }
    return true;
}

bool GameCaptureSource::SwitchToDxgi() {
    if (usingDxgi_) {
        active_.reset();
        usingDxgi_ = false;
    }
    auto dxgi = std::make_unique<DxgiCapture>();
    if (!dxgi->Initialize(*gpu_, monitorIndex_, captureCursor_)) {
        return false;
    }
    active_ = std::move(dxgi);
    usingDxgi_ = true;
    currentHwnd_ = nullptr;
    return true;
}

bool GameCaptureSource::SwitchToWgc(HWND hwnd) {
    auto wgc = std::make_unique<WgcCapture>();
    if (!wgc->InitializeForWindow(*gpu_, hwnd, captureCursor_, targetFps_)) {
        return false;
    }
    active_ = std::move(wgc);
    usingDxgi_ = false;
    currentHwnd_ = hwnd;
    return true;
}

void GameCaptureSource::CheckActiveTarget() {
    HWND fg = GetForegroundWindow();
    // Use DXGI Desktop Duplication (zero yellow capture border, lowest latency) for:
    // 1. Exclusive fullscreen games
    // 2. Borderless fullscreen games covering the monitor
    // 3. Windows 10 where WGC does not support IsBorderRequired(false)
    if (IsExclusiveFullscreenActive() || !WgcCapture::SupportsBorderless() ||
        IsBorderlessFullscreenWindow(fg)) {
        if (!usingDxgi_) {
            SwitchToDxgi();
        }
        return;
    }

    if (IsUsableGameWindow(fg)) {
        if (usingDxgi_ || fg != currentHwnd_) {
            if (!SwitchToWgc(fg) && !active_) {
                SwitchToDxgi();
            }
        }
    } else if (!active_) {
        SwitchToDxgi();
    }
}

CaptureResult GameCaptureSource::AcquireFrame(uint32_t timeoutMs, CapturedFrame& outFrame) {
    const int64_t now = NowMicroseconds();
    // Re-evaluate foreground window / fullscreen state every 250 ms (negligible overhead).
    if (now - lastProbeUs_ >= 250'000LL) {
        lastProbeUs_ = now;
        CheckActiveTarget();
    }

    if (!active_) {
        return CaptureResult::Error;
    }

    const CaptureResult res = active_->AcquireFrame(timeoutMs, outFrame);
    if (res == CaptureResult::Closed) {
        // Target game window closed; fall back cleanly to desktop duplication or new foreground.
        currentHwnd_ = nullptr;
        active_.reset();
        CheckActiveTarget();
        return CaptureResult::Timeout;
    }
    return res;
}

void GameCaptureSource::ReleaseFrame() {
    if (active_) {
        active_->ReleaseFrame();
    }
}

bool GameCaptureSource::Recreate() {
    if (active_ && active_->Recreate()) {
        return true;
    }
    return SwitchToDxgi();
}

uint32_t GameCaptureSource::Width() const noexcept {
    return active_ ? active_->Width() : 0;
}

uint32_t GameCaptureSource::Height() const noexcept {
    return active_ ? active_->Height() : 0;
}

const char* GameCaptureSource::Name() const noexcept {
    return usingDxgi_ ? "Game Capture (DXGI Exclusive Fullscreen)"
                      : "Game Capture (WGC Borderless/Windowed)";
}

}  // namespace fr
