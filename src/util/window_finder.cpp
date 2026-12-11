#include "util/window_finder.h"
#include "util/game_detect.h"

#include <dwmapi.h>

#include <algorithm>
#include <atomic>
#include <string>
#include <vector>

namespace fr {
namespace {

std::atomic<uint64_t> gWindowStateEpoch{1};

bool IsWindowCloaked(HWND hwnd) noexcept {
    DWORD cloaked = 0;
    const HRESULT hr = DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
    return SUCCEEDED(hr) && cloaked != 0;
}

std::wstring QueryWindowProcessStem(HWND hwnd) {
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == 0) return {};
    HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!hProc) return {};  // Anti-cheat (e.g. Riot Vanguard) may deny access; caller handles empty stem cleanly.
    wchar_t exeBuf[MAX_PATH]{};
    DWORD sz = MAX_PATH;
    std::wstring out;
    if (QueryFullProcessImageNameW(hProc, 0, exeBuf, &sz)) {
        std::wstring full(exeBuf);
        const size_t slash = full.find_last_of(L"\\/");
        std::wstring name = (slash != std::wstring::npos) ? full.substr(slash + 1) : full;
        const size_t dot = name.find_last_of(L'.');
        if (dot != std::wstring::npos) name.resize(dot);
        out = std::move(name);
    }
    CloseHandle(hProc);
    return out;
}

std::wstring QueryWindowClassName(HWND hwnd) {
    wchar_t buf[128]{};
    const int n = GetClassNameW(hwnd, buf, 128);
    return (n > 0) ? std::wstring(buf, static_cast<size_t>(n)) : std::wstring{};
}

bool TryBuildWindowInfo(HWND hwnd, bool includeMinimized, WindowInfo& outInfo) {
    if (!hwnd || !IsWindow(hwnd) || !IsWindowVisible(hwnd)) {
        return false;
    }
    if (hwnd == GetDesktopWindow() || hwnd == GetShellWindow()) {
        return false;
    }

    const bool minimized = IsIconic(hwnd) != FALSE;
    if (minimized && !includeMinimized) {
        return false;
    }

    const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    const LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if ((exStyle & WS_EX_TOOLWINDOW) != 0) {
        return false;
    }

    // Allow owned windows if WS_EX_APPWINDOW is set or if their owner is hidden (common in game launchers/engines).
    HWND owner = GetWindow(hwnd, GW_OWNER);
    if (owner != nullptr && (exStyle & WS_EX_APPWINDOW) == 0 && IsWindowVisible(owner)) {
        return false;
    }

    if (!minimized && IsWindowCloaked(hwnd)) {
        return false;
    }

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == 0 || pid == GetCurrentProcessId()) {
        return false;
    }

    const std::wstring className = QueryWindowClassName(hwnd);
    if (IsIgnoredSystemOrAppClass(className)) {
        return false;
    }

    // Read dimensions: use client rect when visible, or normal restored rect when Alt-Tabbed/minimized.
    uint32_t w = 0;
    uint32_t h = 0;
    if (!minimized) {
        RECT cr{};
        if (GetClientRect(hwnd, &cr)) {
            w = static_cast<uint32_t>(std::max<LONG>(0, cr.right - cr.left));
            h = static_cast<uint32_t>(std::max<LONG>(0, cr.bottom - cr.top));
        }
        if (w == 0 || h == 0) {
            RECT wr{};
            if (GetWindowRect(hwnd, &wr)) {
                w = static_cast<uint32_t>(std::max<LONG>(0, wr.right - wr.left));
                h = static_cast<uint32_t>(std::max<LONG>(0, wr.bottom - wr.top));
            }
        }
    } else {
        WINDOWPLACEMENT wp{};
        wp.length = sizeof(wp);
        if (GetWindowPlacement(hwnd, &wp)) {
            w = static_cast<uint32_t>(std::max<LONG>(0, wp.rcNormalPosition.right - wp.rcNormalPosition.left));
            h = static_cast<uint32_t>(std::max<LONG>(0, wp.rcNormalPosition.bottom - wp.rcNormalPosition.top));
        }
    }
    if (w < 160 || h < 120) {
        return false;
    }

    std::wstring rawTitle;
    const int titleLen = GetWindowTextLengthW(hwnd);
    if (titleLen > 0) {
        rawTitle.resize(static_cast<size_t>(titleLen), L'\0');
        GetWindowTextW(hwnd, rawTitle.data(), titleLen + 1);
    }
    std::wstring cleanTitle = TrimWhitespaceW(rawTitle);
    const std::wstring procStem = QueryWindowProcessStem(hwnd);

    if (cleanTitle.empty()) {
        if (!procStem.empty() && w >= 640 && h >= 480) {
            cleanTitle = procStem;
        } else {
            return false;
        }
    }

    const bool fullscreen = !minimized && IsWindowBorderlessFullscreen(hwnd);
    const bool popupNoCaption = ((style & WS_POPUP) != 0) && ((style & WS_CAPTION) != WS_CAPTION);

    WindowCandidate cand{};
    cand.title = cleanTitle;
    cand.className = className;
    cand.processName = procStem;
    cand.width = w;
    cand.height = h;
    cand.isMinimized = minimized;
    cand.isFullscreen = fullscreen;
    cand.isPopupNoCaption = popupNoCaption;

    const int score = ScoreGameWindowCandidate(cand);
    const bool likelyGame = (score >= 40);

    // For minimized windows, only include likely games or large standard app windows so background clutter stays out.
    if (minimized && !likelyGame && (w < 640 || h < 480)) {
        return false;
    }

    outInfo.hwnd = hwnd;
    outInfo.title = std::move(cleanTitle);
    outInfo.processName = procStem;
    outInfo.className = className;
    outInfo.width = w;
    outInfo.height = h;
    outInfo.isMinimized = minimized;
    outInfo.isFullscreen = fullscreen;
    outInfo.isLikelyGame = likelyGame;
    outInfo.gameScore = score;
    return true;
}

}  // namespace

bool IsWindowBorderlessFullscreen(HWND hwnd) noexcept {
    if (!hwnd || !IsWindow(hwnd) || !IsWindowVisible(hwnd) || IsIconic(hwnd)) {
        return false;
    }
    const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    if (IsZoomed(hwnd) && (style & WS_CAPTION) == WS_CAPTION) {
        return false;
    }
    HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    if (!mon) return false;
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) return false;
    RECT wr{};
    if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &wr, sizeof(wr)))) {
        if (!GetWindowRect(hwnd, &wr)) return false;
    }
    return (wr.left <= mi.rcMonitor.left + 2) &&
           (wr.top <= mi.rcMonitor.top + 2) &&
           (wr.right >= mi.rcMonitor.right - 2) &&
           (wr.bottom >= mi.rcMonitor.bottom - 2);
}

std::vector<WindowInfo> ListCapturableWindows(bool includeMinimized) {
    struct EnumCtx {
        std::vector<WindowInfo>* list;
        bool includeMinimized;
    };
    std::vector<WindowInfo> results;
    EnumCtx ctx{&results, includeMinimized};

    EnumWindows(
        [](HWND hwnd, LPARAM lParam) -> BOOL {
            auto* c = reinterpret_cast<EnumCtx*>(lParam);
            WindowInfo info{};
            if (TryBuildWindowInfo(hwnd, c->includeMinimized, info)) {
                c->list->push_back(std::move(info));
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx));

    // Put detected games at the top of the Window picker for one-click selection.
    std::stable_sort(results.begin(), results.end(), [](const WindowInfo& a, const WindowInfo& b) {
        if (a.isLikelyGame != b.isLikelyGame) return a.isLikelyGame;
        if (a.isLikelyGame && a.gameScore != b.gameScore) return a.gameScore > b.gameScore;
        return false;
    });
    return results;
}

HWND FindWindowByTitleSubstring(const std::wstring& substring) {
    const std::wstring needle = ToLowerAsciiW(TrimWhitespaceW(substring));
    if (needle.empty()) {
        return nullptr;
    }
    const auto windows = ListCapturableWindows(true);
    for (const auto& w : windows) {
        if (ToLowerAsciiW(w.title).find(needle) != std::wstring::npos ||
            (!w.processName.empty() && ToLowerAsciiW(w.processName).find(needle) != std::wstring::npos)) {
            return w.hwnd;
        }
    }
    return nullptr;
}

bool FindBestGameWindow(WindowInfo& outInfo) {
    // 1. Check foreground window first if it's already a strong game match.
    HWND fg = GetForegroundWindow();
    if (fg) {
        WindowInfo fgInfo{};
        if (TryBuildWindowInfo(fg, false, fgInfo) && fgInfo.isLikelyGame) {
            outInfo = std::move(fgInfo);
            return true;
        }
    }

    // 2. Otherwise scan all top-level windows (including games behind RecBai or Alt-Tabbed/minimized).
    const auto windows = ListCapturableWindows(true);
    int bestScore = 39;
    bool found = false;
    for (const auto& w : windows) {
        if (w.isLikelyGame && w.gameScore > bestScore) {
            bestScore = w.gameScore;
            outInfo = w;
            found = true;
        }
    }
    return found;
}

void NotifyWindowStateChanged() noexcept {
    gWindowStateEpoch.fetch_add(1, std::memory_order_release);
}

uint64_t GetWindowStateEpoch() noexcept {
    return gWindowStateEpoch.load(std::memory_order_acquire);
}

}  // namespace fr
