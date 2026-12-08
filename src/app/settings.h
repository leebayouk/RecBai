#pragma once

#include <Windows.h>
#include <cstdint>
#include <string>

namespace fr {

struct AppSettings {
    int captureMode = 1;         // 0 = Fullscreen, 1 = Game, 2 = Window
    int monitorIndex = 0;        // Selected display index in Entire Screen mode
    int outputFormat = 0;        // 0 = MP4 (Default), 1 = MKV (Crash-Safe)
    int videoQualityPreset = 2;  // 0 = Low, 1 = Medium, 2 = High, 3 = Ultra, 4 = Custom
    int audioQualityPreset = 2;  // 0 = Off, 1 = Low (64k), 2 = Med (96k Default), 3 = High (192k), 4 = Ultra (256k)
    bool showAdvanced = false;

    int codec = 0;               // 0 = HEVC (Default), 1 = H.264, 2 = AV1
    int resolution = 0;          // 0 = Native, 1 = 1080p, 2 = 900p Tiny, 3 = 720p, 4 = 480p
    int fpsIndex = 2;            // 0 = 30, 1 = 48, 2 = 60, 3 = 75, 4 = 90, 5 = 120, 6 = 144, 7 = 165
    int rateControl = 1;         // 0 = VBR, 1 = CQP (Default)
    uint32_t bitrateKbps = 15000;
    uint32_t qp = 21;
    int qualityPercent = 80;     // 10..100% quality slider (80% = Bandicam sharp & small sweet spot)

    bool enableMic = false;
    bool cleanMic = true;        // Built-in noise gate + gentle auto-leveler
    int systemVolumePct = 100;   // 0..150%
    int micVolumePct = 100;      // 0..150%

    bool captureCursor = true;
    bool audioCue = true;
    bool showOverlay = true;     // Click-through WDA_EXCLUDEFROMCAPTURE status badge
    bool minimizeOnRecord = false;
    bool autoProfiles = true;    // Automatically load/apply per-game overrides from recbai.ini
    bool postRecordPopup = false; // Auto-open Review & Trim popup after recording stops

    int autoStopMode = 0;        // 0=Off, 1=30s, 2=60s, 3=90s, 4=120s, 5=20MB, 6=25MB, 7=50MB, 8=100MB, 9=1GB

    UINT hotkeyRecord = VK_F11;
    UINT hotkeyRecordMod = 0;
    UINT hotkeyPause = VK_F12;
    UINT hotkeyPauseMod = 0;

    std::wstring sysAudioDeviceId;
    std::wstring micAudioDeviceId;
    int preferredGpuIndex = -1;  // -1 = Auto (prefer dedicated GPU), >=0 = explicit DXGI adapter
    int windowWidth = 528;       // Persisted resizable window width (520..1200)

    std::wstring outputDir;
    std::wstring lastSeenVersion;
};

struct GameProfile {
    int codec = 0;
    int resolution = 0;
    int fpsIndex = 2;
    int qualityPercent = 80;
    int autoStopMode = 0;
};

std::wstring GetDefaultVideosDir();
AppSettings LoadAppSettings();
void SaveAppSettings(const AppSettings& settings);
bool LoadGameProfile(const std::wstring& exeName, GameProfile& outProfile);
void SaveGameProfile(const std::wstring& exeName, const GameProfile& profile);

}  // namespace fr
