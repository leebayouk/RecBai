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

    constexpr uint64_t kMaxLogBytes = 4ULL * 1024ULL * 1024ULL;
    static std::wstring logPath;
    static std::wstring prevLogPath;
    static uint64_t approxBytes = 0;
    static std::ofstream logFile = []() {
        wchar_t exePath[MAX_PATH]{};
        GetModuleFileNameW(nullptr, exePath, MAX_PATH);
        std::wstring p(exePath);
        const size_t slash = p.find_last_of(L"\\/");
        const std::wstring dir = (slash != std::wstring::npos) ? p.substr(0, slash) : L".";
        logPath = dir + L"\\recbai.log";
        prevLogPath = dir + L"\\recbai.prev.log";

        std::ios::openmode mode = std::ios::app;
        WIN32_FILE_ATTRIBUTE_DATA fad{};
        if (GetFileAttributesExW(logPath.c_str(), GetFileExInfoStandard, &fad)) {
            const uint64_t bytes =
                (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | static_cast<uint64_t>(fad.nFileSizeLow);
            if (bytes > 2ULL * 1024ULL * 1024ULL) {
                MoveFileExW(logPath.c_str(), prevLogPath.c_str(), MOVEFILE_REPLACE_EXISTING);
                mode = std::ios::trunc;
                approxBytes = 0;
            } else {
                approxBytes = bytes;
            }
        }
        return std::ofstream(logPath, mode);
    }();

    if (!logFile.is_open()) {
        return;
    }

    if (approxBytes >= kMaxLogBytes && !logPath.empty()) {
        logFile.flush();
        logFile.close();
        MoveFileExW(logPath.c_str(), prevLogPath.c_str(), MOVEFILE_REPLACE_EXISTING);
        logFile.open(logPath, std::ios::trunc);
        approxBytes = 0;
        if (!logFile.is_open()) {
            return;
        }
    }

    char msg[1024]{};
    va_list args;
    va_start(args, fmt);
    const int msgLen = std::vsnprintf(msg, sizeof(msg), fmt, args);
    va_end(args);

    std::time_t now = std::time(nullptr);
    std::tm tmBuf{};
    localtime_s(&tmBuf, &now);
    char ts[32]{};
    std::snprintf(ts, sizeof(ts), "%02d:%02d:%02d", tmBuf.tm_hour, tmBuf.tm_min, tmBuf.tm_sec);

    logFile << "[" << ts << "] [" << level << "] " << msg << "\n";
    logFile.flush();
    approxBytes += static_cast<uint64_t>(20 + (msgLen > 0 ? msgLen : 0));
}

}  // namespace fr
