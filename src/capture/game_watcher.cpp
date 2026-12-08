#include "capture/game_watcher.h"
#include "util/clock.h"
#include "util/game_detect.h"
#include "util/logger.h"
#include "util/window_finder.h"

#include <shellapi.h>
#include <wrl/client.h>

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

bool IsUsableForegroundWindow(HWND hwnd) noexcept {
    if (!hwnd || !IsWindow(hwnd) || !IsWindowVisible(hwnd) || IsIconic(hwnd)) {
        return false;
    }
    if (hwnd == GetDesktopWindow() || hwnd == GetShellWindow()) {
        return false;
    }
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == 0 || pid == GetCurrentProcessId()) {
        return false;
    }
    wchar_t clsBuf[128]{};
    const int clsLen = GetClassNameW(hwnd, clsBuf, 128);
    if (clsLen > 0 && IsIgnoredSystemOrAppClass(std::wstring(clsBuf, static_cast<size_t>(clsLen)))) {
        return false;
    }
    RECT rect{};
    if (!GetClientRect(hwnd, &rect)) {
        return false;
    }
    return (rect.right - rect.left) >= 320 && (rect.bottom - rect.top) >= 240;
}

}  // namespace

uint32_t GameCaptureSource::ResolveOutputIndexForWindow(HWND hwnd) const noexcept {
    if (!gpu_ || !gpu_->Adapter() || !hwnd || !IsWindow(hwnd)) {
        return monitorIndex_;
    }
    HMONITOR hMon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    if (!hMon) return monitorIndex_;

    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    const bool hasMonInfo = GetMonitorInfoW(hMon, &mi) != FALSE;

    for (UINT o = 0; ; ++o) {
        Microsoft::WRL::ComPtr<IDXGIOutput> output;
        if (gpu_->Adapter()->EnumOutputs(o, &output) == DXGI_ERROR_NOT_FOUND) {
            break;
        }
        if (!output) continue;
        DXGI_OUTPUT_DESC desc{};
        if (FAILED(output->GetDesc(&desc)) || !desc.AttachedToDesktop) continue;
        if (desc.Monitor == hMon) {
            return o;
        }
        if (hasMonInfo &&
            desc.DesktopCoordinates.left == mi.rcMonitor.left &&
            desc.DesktopCoordinates.top == mi.rcMonitor.top &&
            desc.DesktopCoordinates.right == mi.rcMonitor.right &&
            desc.DesktopCoordinates.bottom == mi.rcMonitor.bottom) {
            return o;
        }
    }
    return monitorIndex_;
}

bool GameCaptureSource::Initialize(D3DContext& gpu,
                                   uint32_t fallbackMonitorIndex,
                                   bool captureCursor,
                                   uint32_t targetFps) {
    gpu_ = &gpu;
    monitorIndex_ = fallbackMonitorIndex;
    activeDxgiOutput_ = fallbackMonitorIndex;
    captureCursor_ = captureCursor;
    targetFps_ = targetFps;
    currentHwnd_ = nullptr;
    failedWgcHwnd_ = nullptr;
    failedWgcUntilUs_ = 0;
    usingDxgi_ = false;
    lastProbeUs_ = NowMicroseconds();
    lastWindowEpoch_ = GetWindowStateEpoch();

    CheckActiveTarget();
    if (!active_) {
        return SwitchToDxgi(monitorIndex_);
    }
    return true;
}

bool GameCaptureSource::SwitchToDxgi(uint32_t outputIndex) {
    if (usingDxgi_ && active_ && activeDxgiOutput_ == outputIndex) {
        return true;
    }
    if (usingDxgi_) {
        active_.reset();
        usingDxgi_ = false;
    }
    auto dxgi = std::make_unique<DxgiCapture>();
    if (!dxgi->Initialize(*gpu_, outputIndex, captureCursor_)) {
        if (outputIndex != monitorIndex_) {
            dxgi = std::make_unique<DxgiCapture>();
            if (dxgi->Initialize(*gpu_, monitorIndex_, captureCursor_)) {
                outputIndex = monitorIndex_;
            } else {
                return false;
            }
        } else {
            return false;
        }
    }
    active_ = std::move(dxgi);
    usingDxgi_ = true;
    activeDxgiOutput_ = outputIndex;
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
    const int64_t now = NowMicroseconds();
    HWND fg = GetForegroundWindow();
    HWND target = nullptr;

    if (IsUsableForegroundWindow(fg)) {
        target = fg;
    } else {
        // When RecBai or Desktop is foreground (e.g., right after clicking Start Recording),
        // locate the best running game window (including Valorant behind RecBai or Alt-Tabbed).
        WindowInfo bestGame{};
        if (FindBestGameWindow(bestGame)) {
            target = bestGame.hwnd;
        }
    }

    const uint32_t targetOutput = target ? ResolveOutputIndexForWindow(target) : monitorIndex_;

    // Use DXGI Desktop Duplication (zero yellow border, lowest latency, works under Riot Vanguard) for:
    // 1. Exclusive fullscreen games
    // 2. Borderless fullscreen games covering the monitor
    // 3. Minimized / Alt-Tabbed games (ready on the game's monitor as soon as the user tabs back)
    // 4. Windows 10 where WGC does not support IsBorderRequired(false)
    if (IsExclusiveFullscreenActive() || !WgcCapture::SupportsBorderless() ||
        (target && (IsWindowBorderlessFullscreen(target) || IsIconic(target)))) {
        SwitchToDxgi(targetOutput);
        return;
    }

    if (target) {
        if (target == failedWgcHwnd_ && now < failedWgcUntilUs_) {
            SwitchToDxgi(targetOutput);
            return;
        }
        if (usingDxgi_ || target != currentHwnd_) {
            if (!SwitchToWgc(target)) {
                LogLine("WARN", "GameCapture: WGC failed for HWND 0x%p; falling back to DXGI output %u.",
                        static_cast<void*>(target), targetOutput);
                failedWgcHwnd_ = target;
                failedWgcUntilUs_ = now + 3'000'000LL;
                SwitchToDxgi(targetOutput);
            } else {
                failedWgcHwnd_ = nullptr;
                failedWgcUntilUs_ = 0;
            }
        }
    } else if (!active_) {
        SwitchToDxgi(monitorIndex_);
    }
}

CaptureResult GameCaptureSource::AcquireFrame(uint32_t timeoutMs, CapturedFrame& outFrame) {
    const int64_t now = NowMicroseconds();
    const uint64_t epoch = GetWindowStateEpoch();
    // React immediately to foreground/minimize WinEvents; run a 1.5s fallback check for display-mode changes.
    if (epoch != lastWindowEpoch_ || (now - lastProbeUs_) >= 1'500'000LL) {
        lastWindowEpoch_ = epoch;
        lastProbeUs_ = now;
        CheckActiveTarget();
    }

    if (!active_) {
        return CaptureResult::Error;
    }

    const CaptureResult res = active_->AcquireFrame(timeoutMs, outFrame);
    if (res == CaptureResult::Closed) {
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
    return SwitchToDxgi(activeDxgiOutput_);
}

uint32_t GameCaptureSource::Width() const noexcept {
    return active_ ? active_->Width() : 0;
}

uint32_t GameCaptureSource::Height() const noexcept {
    return active_ ? active_->Height() : 0;
}

const char* GameCaptureSource::Name() const noexcept {
    return usingDxgi_ ? "Game Capture (DXGI Fullscreen/Borderless)"
                      : "Game Capture (WGC Windowed)";
}

}  // namespace fr
