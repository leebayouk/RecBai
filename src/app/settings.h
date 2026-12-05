#pragma once

#include <Windows.h>
#include <cstdint>
#include <string>

namespace fr {

struct AppSettings {
    int captureMode = 1;      // 0 = Fullscreen, 1 = Game, 2 = Window
    int codec = 0;            // 0 = H.264, 1 = HEVC, 2 = AV1
    int resolution = 0;       // 0 = Native, 1 = 1080p, 2 = 720p
    int fpsIndex = 1;         // 0 = 30, 1 = 60, 2 = 120
    int rateControl = 0;      // 0 = VBR, 1 = CQP
    uint32_t bitrateKbps = 15000;
    uint32_t qp = 22;

    bool enableAudio = true;
    bool captureCursor = true;
    bool audioCue = true;
    bool replayEnabled = false;
    bool replayOnlyMode = false;  // Zero continuous SSD writes; saves only on Replay hotkey
    int replaySecondsIndex = 1;   // 0 = 30s, 1 = 60s, 2 = 120s

    UINT hotkeyRecord = VK_F9;
    UINT hotkeyPause = VK_F10;
    UINT hotkeyReplay = VK_F8;

    std::wstring outputDir;
};

// Returns the default Videos\RecBai directory (creating it if needed).
std::wstring GetDefaultVideosDir();

// Loads and saves RecBai settings from recbai.ini next to RecBai.exe.
AppSettings LoadAppSettings();
void SaveAppSettings(const AppSettings& settings);

}  // namespace fr
