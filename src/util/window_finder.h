#pragma once

#include <Windows.h>
#include <cstdint>
#include <string>
#include <vector>

namespace fr {

struct WindowInfo {
    HWND hwnd = nullptr;
    std::wstring title;
    uint32_t width = 0;
    uint32_t height = 0;
};

// Enumerates visible, non-cloaked top-level windows suitable for WGC capture.
std::vector<WindowInfo> ListCapturableWindows();

// Returns the first capturable window whose title contains `substring` (case-insensitive).
HWND FindWindowByTitleSubstring(const std::wstring& substring);

}  // namespace fr
