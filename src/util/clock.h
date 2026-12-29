#pragma once

#include <Windows.h>
#include <avrt.h>
#include <timeapi.h>
#include <algorithm>
#include <atomic>
#include <cstdint>

namespace fr {

inline int64_t QpcTicksToMicroseconds(int64_t qpcTicks) noexcept {
    static const int64_t freq = []() {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        return f.QuadPart > 0 ? f.QuadPart : 1;
    }();

    // Avoid overflow for long uptimes by splitting seconds and remainder.
    const int64_t wholeSeconds = qpcTicks / freq;
    const int64_t remainder = qpcTicks % freq;
    return wholeSeconds * 1'000'000LL + (remainder * 1'000'000LL) / freq;
}

inline int64_t NowMicroseconds() noexcept {
    LARGE_INTEGER counter{};
    QueryPerformanceCounter(&counter);
    return QpcTicksToMicroseconds(counter.QuadPart);
}

class MmcssGuard {
public:
    explicit MmcssGuard(const wchar_t* taskName = L"Capture") noexcept {
        DWORD taskIndex = 0;
        handle_ = AvSetMmThreadCharacteristicsW(taskName, &taskIndex);
        if (handle_) {
            AvSetMmThreadPriority(handle_, AVRT_PRIORITY_HIGH);
        }
    }

    ~MmcssGuard() noexcept {
        if (handle_) {
            AvRevertMmThreadCharacteristics(handle_);
        }
    }

    MmcssGuard(const MmcssGuard&) = delete;
    MmcssGuard& operator=(const MmcssGuard&) = delete;


private:
    HANDLE handle_ = nullptr;
};

// Raises Windows scheduler timer resolution to 1 ms ONLY while recording so Sleep(1)/wait_for
// have crisp 1 ms pacing instead of 15.6 ms jitter, and restores default power-saving on stop.
class TimerResolutionGuard {
public:
    explicit TimerResolutionGuard(UINT periodMs = 1) noexcept : periodMs_(periodMs) {
        active_ = (timeBeginPeriod(periodMs_) == TIMERR_NOERROR);
    }

    ~TimerResolutionGuard() noexcept {
        if (active_) {
            timeEndPeriod(periodMs_);
        }
    }

    TimerResolutionGuard(const TimerResolutionGuard&) = delete;
    TimerResolutionGuard& operator=(const TimerResolutionGuard&) = delete;

private:
    UINT periodMs_ = 1;
    bool active_ = false;
};


// High-resolution Windows waitable timer (Windows 10 1803+ CREATE_WAITABLE_TIMER_HIGH_RESOLUTION)
// with automatic fallback to standard waitable timer. Enables exact 60.000 Hz (16.667 ms) pacing
// at ~0% CPU wait overhead without Sleep(1) jitter.
class HighResWaitableTimer {
public:
    HighResWaitableTimer() noexcept {
        constexpr DWORD kHighResFlag = 0x00000002u;  // CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
        timer_ = CreateWaitableTimerExW(nullptr, nullptr, kHighResFlag, TIMER_ALL_ACCESS);
        if (timer_) {
            highRes_ = true;
        } else {
            timer_ = CreateWaitableTimerExW(nullptr, nullptr, 0u, TIMER_ALL_ACCESS);
        }
    }

    ~HighResWaitableTimer() noexcept {
        if (timer_) {
            CloseHandle(timer_);
            timer_ = nullptr;
        }
    }

    HighResWaitableTimer(const HighResWaitableTimer&) = delete;
    HighResWaitableTimer& operator=(const HighResWaitableTimer&) = delete;

    bool IsHighRes() const noexcept { return highRes_; }

    void WaitUntilUs(int64_t targetUs, const std::atomic<bool>& stopFlag) const noexcept {
        while (!stopFlag.load(std::memory_order_acquire)) {
            const int64_t remUs = targetUs - NowMicroseconds();
            if (remUs <= 250) {
                return;
            }
            if (timer_) {
                const int64_t chunkUs = std::min<int64_t>(remUs, 25'000LL);
                LARGE_INTEGER due{};
                due.QuadPart = -(chunkUs * 10LL);  // relative 100-ns intervals
                if (SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE)) {
                    WaitForSingleObject(timer_, static_cast<DWORD>((chunkUs / 1000LL) + 15LL));
                    continue;
                }
            }
            Sleep(1);
        }
    }

private:
    HANDLE timer_ = nullptr;
    bool highRes_ = false;
};

}  // namespace fr
