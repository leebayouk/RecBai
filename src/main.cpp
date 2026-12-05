#include "app/win32_ui.h"

#include <Windows.h>
#include <objbase.h>

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int nCmdShow) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const int exitCode = fr::RunWin32Ui(hInstance, nCmdShow);
    if (SUCCEEDED(comHr)) {
        CoUninitialize();
    }
    return exitCode;
}
