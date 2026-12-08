#pragma once

#include <Windows.h>
#include <avrt.h>
#include <timeapi.h>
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

}  // namespace fr
