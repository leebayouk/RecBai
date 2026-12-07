#include "util/window_finder.h"

#include <dwmapi.h>
#include <algorithm>
#include <cwctype>
#include <string>
#include <vector>

namespace fr {
namespace {

bool IsWindowCloaked(HWND hwnd) {
    BOOL cloaked = FALSE;
    const HRESULT hr = DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
    return SUCCEEDED(hr) && cloaked != FALSE;
}

bool IsCapturableTopLevelWindow(HWND hwnd) {
    if (!IsWindowVisible(hwnd) || IsIconic(hwnd)) {
        return false;
    }
    if (GetWindow(hwnd, GW_OWNER) != nullptr) {
        return false;
    }
    const LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if ((exStyle & WS_EX_TOOLWINDOW) != 0) {
        return false;
    }
    if (IsWindowCloaked(hwnd)) {
        return false;
    }
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == GetCurrentProcessId()) {
        return false;
    }

    RECT rect{};
    if (!GetClientRect(hwnd, &rect)) {
        return false;
    }
    if ((rect.right - rect.left) <= 0 || (rect.bottom - rect.top) <= 0) {
        return false;
    }

    return GetWindowTextLengthW(hwnd) > 0;
}

std::wstring ToLower(std::wstring s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return s;
}

}  // namespace

std::vector<WindowInfo> ListCapturableWindows() {
    std::vector<WindowInfo> results;

    EnumWindows(
        [](HWND hwnd, LPARAM lParam) -> BOOL {
            auto* list = reinterpret_cast<std::vector<WindowInfo>*>(lParam);
            if (!IsCapturableTopLevelWindow(hwnd)) {
                return TRUE;
            }

            const int len = GetWindowTextLengthW(hwnd);
            if (len <= 0) {
                return TRUE;
            }

            std::wstring title(static_cast<size_t>(len), L'\0');
            GetWindowTextW(hwnd, title.data(), len + 1);

            RECT rect{};
            GetClientRect(hwnd, &rect);

            WindowInfo info{};
            info.hwnd = hwnd;
            info.title = std::move(title);
            info.width = static_cast<uint32_t>(rect.right - rect.left);
            info.height = static_cast<uint32_t>(rect.bottom - rect.top);
            list->push_back(std::move(info));
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&results));

    return results;
}

HWND FindWindowByTitleSubstring(const std::wstring& substring) {
    if (substring.empty()) {
        return nullptr;
    }
    const std::wstring needle = ToLower(substring);
    const auto windows = ListCapturableWindows();
    for (const auto& w : windows) {
        if (ToLower(w.title).find(needle) != std::wstring::npos) {
            return w.hwnd;
        }
    }
    return nullptr;
}

}  // namespace fr
