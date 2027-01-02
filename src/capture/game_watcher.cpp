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
    trackedHwnd_ = nullptr;
    activeMonitorRect_ = RECT{0, 0, 0, 0};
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
    activeMonitorRect_ = RECT{0, 0, static_cast<LONG>(active_->Width()), static_cast<LONG>(active_->Height())};
    if (gpu_ && gpu_->Adapter()) {
        Microsoft::WRL::ComPtr<IDXGIOutput> out;
        if (SUCCEEDED(gpu_->Adapter()->EnumOutputs(outputIndex, &out)) && out) {
            DXGI_OUTPUT_DESC desc{};
            if (SUCCEEDED(out->GetDesc(&desc))) {
                activeMonitorRect_ = desc.DesktopCoordinates;
            }
        }
    }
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
    HWND target = nullptr;

    // Always prefer an explicitly detected running game window (even if the user clicked RecBai
    // or another desktop app); fall back to the active foreground window if no known game is running.
    WindowInfo bestGame{};
    if (FindBestGameWindow(bestGame) && bestGame.hwnd && IsWindow(bestGame.hwnd)) {
        target = bestGame.hwnd;
    } else {
        HWND fg = GetForegroundWindow();
        if (IsUsableForegroundWindow(fg)) {
            target = fg;
        }
    }

    trackedHwnd_ = target;
    const uint32_t targetOutput = target ? ResolveOutputIndexForWindow(target) : monitorIndex_;

    // On Windows 11 (where WGC supports borderless capture), isolate non-exclusive-fullscreen
    // games directly via WGC so overlapping windows/taskbar never appear and there is no yellow border.
    if (target && !IsExclusiveFullscreenActive() && !IsIconic(target) && WgcCapture::SupportsBorderless()) {
        if (target != failedWgcHwnd_ || now >= failedWgcUntilUs_) {
            if (usingDxgi_ || target != currentHwnd_) {
                if (SwitchToWgc(target)) {
                    failedWgcHwnd_ = nullptr;
                    failedWgcUntilUs_ = 0;
                    return;
                }
                LogLine("WARN", "GameCapture: WGC failed for HWND 0x%p; falling back to DXGI with GPU window crop.",
                        static_cast<void*>(target));
                failedWgcHwnd_ = target;
                failedWgcUntilUs_ = now + 3'000'000LL;
            } else {
                return;  // Already capturing this exact game via WGC
            }
        }
    }

    // On Windows 10 (no borderless WGC API), exclusive fullscreen, or anti-cheat fallback:
    // Use zero-copy DXGI Desktop Duplication (zero yellow border) paired with live GPU window cropping
    // to trackedHwnd_ in RecorderEngine so windowed games never capture the whole desktop/taskbar.
    (void)SwitchToDxgi(targetOutput);
}

CaptureResult GameCaptureSource::AcquireFrame(uint32_t timeoutMs, CapturedFrame& outFrame) {
    const int64_t now = NowMicroseconds();
    const uint64_t epoch = GetWindowStateEpoch();
    if (epoch != lastWindowEpoch_) {
        lastWindowEpoch_ = epoch;
        lastProbeUs_ = now;
        CheckActiveTarget();
    } else if ((now - lastProbeUs_) >= 1'500'000LL) {
        lastProbeUs_ = now;
        // Fast path: skip full EnumWindows + OpenProcess scans while the tracked game stays
        // valid, visible, non-minimized, and foreground; only check exclusive-fullscreen transitions.
        if (trackedHwnd_ && IsWindow(trackedHwnd_) && IsWindowVisible(trackedHwnd_) &&
            !IsIconic(trackedHwnd_) && GetForegroundWindow() == trackedHwnd_) {
            const bool exclFs = IsExclusiveFullscreenActive();
            if (exclFs) {
                if (!usingDxgi_) {
                    (void)SwitchToDxgi(ResolveOutputIndexForWindow(trackedHwnd_));
                }
            } else if (usingDxgi_ && WgcCapture::SupportsBorderless() &&
                       (trackedHwnd_ != failedWgcHwnd_ || now >= failedWgcUntilUs_)) {
                if (SwitchToWgc(trackedHwnd_)) {
                    failedWgcHwnd_ = nullptr;
                    failedWgcUntilUs_ = 0;
                } else {
                    failedWgcHwnd_ = trackedHwnd_;
                    failedWgcUntilUs_ = now + 3'000'000LL;
                }
            }
        } else {
            CheckActiveTarget();
        }
    }

    if (!active_) {
        return CaptureResult::AccessLost;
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

void GameCaptureSource::PrepareFrameForEncode(CapturedFrame& frame) {
    if (active_) {
        active_->PrepareFrameForEncode(frame);
    }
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
