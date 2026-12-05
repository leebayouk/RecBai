#pragma once

#include <Windows.h>
#include <cstdint>
#include <string>

namespace fr {

struct AppSettings {
    int captureMode = 1;         // 0 = Fullscreen, 1 = Game, 2 = Window
    int outputFormat = 0;        // 0 = MP4 (Default), 1 = MKV (Crash-Safe)
    int videoQualityPreset = 2;  // 0 = Low, 1 = Medium, 2 = High, 3 = Ultra, 4 = Custom
    int audioQualityPreset = 3;  // 0 = Off, 1 = Low (64k), 2 = Med (128k), 3 = High (192k), 4 = Ultra (256k)
    bool showAdvanced = false;

    int codec = 0;               // 0 = HEVC (Default), 1 = H.264, 2 = AV1
    int resolution = 0;          // 0 = Native, 1 = 1080p, 2 = 720p, 3 = 480p
    int fpsIndex = 1;            // 0 = 30, 1 = 60, 2 = 120
    int rateControl = 1;         // 0 = VBR, 1 = CQP (Default)
    uint32_t bitrateKbps = 15000;
    uint32_t qp = 21;
    int qualityPercent = 80;     // 10..100% quality slider (80% = Bandicam sharp & small sweet spot)

    bool enableMic = false;
    int systemVolumePct = 100;   // 0..150%
    int micVolumePct = 100;      // 0..150%

    bool captureCursor = true;
    bool audioCue = true;
    bool minimizeOnRecord = false;
    bool launchWithWindows = false;

    bool replayEnabled = false;
    bool replayOnlyMode = false;
    int replaySecondsIndex = 1;  // 0 = 30s, 1 = 60s, 2 = 120s

    UINT hotkeyRecord = VK_F9;
    UINT hotkeyPause = VK_F10;
    UINT hotkeyReplay = VK_F8;

    std::wstring outputDir;
};

std::wstring GetDefaultVideosDir();
AppSettings LoadAppSettings();
void SaveAppSettings(const AppSettings& settings);
bool SetLaunchWithWindows(bool enable);

}  // namespace fr
