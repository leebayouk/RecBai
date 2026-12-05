#pragma once

#include <Windows.h>
#include <avrt.h>
#include <cstdint>

namespace fr {

inline int64_t NowMicroseconds() noexcept {
    static const int64_t freq = []() {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        return f.QuadPart > 0 ? f.QuadPart : 1;
    }();

    LARGE_INTEGER counter{};
    QueryPerformanceCounter(&counter);
    // Avoid overflow for long uptimes by splitting seconds and remainder.
    const int64_t wholeSeconds = counter.QuadPart / freq;
    const int64_t remainder = counter.QuadPart % freq;
    return wholeSeconds * 1'000'000LL + (remainder * 1'000'000LL) / freq;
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

    bool IsActive() const noexcept { return handle_ != nullptr; }

private:
    HANDLE handle_ = nullptr;
};

}  // namespace fr
