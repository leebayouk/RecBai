#include "app/win32_ui.h"
#include "util/logger.h"

#include <Windows.h>
#include <winrt/base.h>
#include <cwchar>

namespace {

LONG WINAPI RecBaiUnhandledExceptionFilter(EXCEPTION_POINTERS* ep) noexcept {
    if (ep && ep->ExceptionRecord) {
        fr::LogLine("FATAL", "Unhandled exception 0x%08X at 0x%p.",
                    static_cast<unsigned>(ep->ExceptionRecord->ExceptionCode),
                    ep->ExceptionRecord->ExceptionAddress);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR lpCmdLine, int nCmdShow) {
    SetUnhandledExceptionFilter(RecBaiUnhandledExceptionFilter);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    HANDLE singleMutex = CreateMutexW(nullptr, FALSE, L"Local\\RecBai_SingleInstance_Mutex");
    if (singleMutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        if (HWND existing = FindWindowW(L"RecBaiMainWindow", nullptr)) {
            ShowWindow(existing, SW_RESTORE);
            SetForegroundWindow(existing);
        }
        CloseHandle(singleMutex);
        return 0;
    }

    const bool startMinimized = (lpCmdLine && std::wcsstr(lpCmdLine, L"--minimized") != nullptr);
    winrt::init_apartment(winrt::apartment_type::single_threaded);
    const int exitCode = fr::RunWin32Ui(hInstance, nCmdShow, startMinimized);
    winrt::uninit_apartment();
    if (singleMutex) {
        CloseHandle(singleMutex);
    }
    return exitCode;
}
