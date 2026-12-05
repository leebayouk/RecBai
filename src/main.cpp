#include "app/win32_ui.h"

#include <Windows.h>
#include <objbase.h>
#include <cwchar>

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR lpCmdLine, int nCmdShow) {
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
    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const int exitCode = fr::RunWin32Ui(hInstance, nCmdShow, startMinimized);
    if (SUCCEEDED(comHr)) {
        CoUninitialize();
    }
    if (singleMutex) {
        CloseHandle(singleMutex);
    }
    return exitCode;
}
