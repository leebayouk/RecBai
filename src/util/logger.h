#pragma once

#include <Windows.h>

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <mutex>
#include <string>

namespace fr {

inline void LogLine(const char* level, const char* fmt, ...) {
    static std::mutex logMutex;
    std::lock_guard<std::mutex> lock(logMutex);

    static const std::wstring logPath = []() {
        wchar_t exePath[MAX_PATH]{};
        GetModuleFileNameW(nullptr, exePath, MAX_PATH);
        std::wstring p(exePath);
        const size_t slash = p.find_last_of(L"\\/");
        const std::wstring dir = (slash != std::wstring::npos) ? p.substr(0, slash) : L".";
        return dir + L"\\recbai.log";
    }();

    static bool checkedSize = false;
    std::ios::openmode mode = std::ios::app;
    if (!checkedSize) {
        checkedSize = true;
        WIN32_FILE_ATTRIBUTE_DATA fad{};
        if (GetFileAttributesExW(logPath.c_str(), GetFileExInfoStandard, &fad)) {
            const uint64_t bytes =
                (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | static_cast<uint64_t>(fad.nFileSizeLow);
            if (bytes > 2ULL * 1024ULL * 1024ULL) {
                mode = std::ios::trunc;
            }
        }
    }

    char msg[1024]{};
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(msg, sizeof(msg), fmt, args);
    va_end(args);

    std::time_t now = std::time(nullptr);
    std::tm tmBuf{};
    localtime_s(&tmBuf, &now);
    char ts[32]{};
    std::snprintf(ts, sizeof(ts), "%02d:%02d:%02d", tmBuf.tm_hour, tmBuf.tm_min, tmBuf.tm_sec);

    std::ofstream out(logPath, mode);
    if (out.is_open()) {
        out << "[" << ts << "] [" << level << "] " << msg << "\n";
    }
}

}  // namespace fr
