#pragma once

#include <Windows.h>
#include <cstdint>
#include <string>
#include <vector>

namespace fr {

struct WindowInfo {
    HWND hwnd = nullptr;
    std::wstring title;
    std::wstring processName;
    std::wstring className;
    uint32_t width = 0;
    uint32_t height = 0;
    bool isMinimized = false;
    bool isFullscreen = false;
    bool isLikelyGame = false;
    int gameScore = 0;
};

// Enumerates capturable top-level windows (including Alt-Tabbed/minimized games and
// anti-cheat-protected windows like Valorant). Likely games are sorted first.
std::vector<WindowInfo> ListCapturableWindows(bool includeMinimized = true);

// Returns the first capturable window whose title or process name contains `substring` (case-insensitive).
HWND FindWindowByTitleSubstring(const std::wstring& substring);

// Finds the best currently running game window (visible or minimized), ignoring RecBai and system utilities.
bool FindBestGameWindow(WindowInfo& outInfo);

// Checks whether a specific HWND is a borderless fullscreen window covering its monitor.
bool IsWindowBorderlessFullscreen(HWND hwnd) noexcept;

// Monotonic foreground/minimize epoch bumped by SetWinEventHook for zero-polling game tracking.
void NotifyWindowStateChanged() noexcept;
uint64_t GetWindowStateEpoch() noexcept;

}  // namespace fr
