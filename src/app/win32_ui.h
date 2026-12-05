#pragma once

#include <Windows.h>

namespace fr {

// Launches the ultra-lightweight native Win32 UI window (with F9 global hotkey & tray support).
int RunWin32Ui(HINSTANCE hInstance, int nCmdShow);

}  // namespace fr
