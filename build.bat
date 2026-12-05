@echo off
setlocal enabledelayedexpansion

echo === RecBai One-Click Release Builder (x64) ===

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
set "CMAKE_EXE=cmake"

if exist "%VSWHERE%" (
    for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do (
        set "VS_DIR=%%i"
    )
    if defined VS_DIR (
        if exist "!VS_DIR!\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe" (
            set "CMAKE_EXE=!VS_DIR!\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
        )
    )
)

echo Using CMake: "%CMAKE_EXE%"
"%CMAKE_EXE%" -S "%~dp0." -B "%~dp0build" -A x64 %*
if errorlevel 1 (
    echo [ERROR] CMake configure failed. Ensure Visual Studio with C++ Desktop workload and CMake are installed.
    pause
    exit /b 1
)

"%CMAKE_EXE%" --build "%~dp0build" --config Release --parallel
if errorlevel 1 (
    echo [ERROR] Build failed.
    pause
    exit /b 1
)

copy /Y "%~dp0build\Release\RecBai.exe" "%~dp0RecBai.exe" >nul
copy /Y "%~dp0build\Release\*.dll" "%~dp0" >nul 2>&1
echo.
echo [SUCCESS] Built: %~dp0RecBai.exe
echo Double-click RecBai.exe to launch. Press F9 anytime to Start/Stop recording.
pause
