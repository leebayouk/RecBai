#include "app/win32_ui.h"

#include <Windows.h>
#include <objbase.h>
#include <cwchar>

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR lpCmdLine, int nCmdShow) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const bool startMinimized = (lpCmdLine && std::wcsstr(lpCmdLine, L"--minimized") != nullptr);
    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const int exitCode = fr::RunWin32Ui(hInstance, nCmdShow, startMinimized);
    if (SUCCEEDED(comHr)) {
        CoUninitialize();
    }
    return exitCode;
}
