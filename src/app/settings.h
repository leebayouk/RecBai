#pragma once

#include <Windows.h>
#include <cstdint>
#include <string>

namespace fr {

struct AppSettings {
    int captureMode = 1;          // 0 = Fullscreen, 1 = Game, 2 = Window
    int monitorIndex = 0;         // Selected display index in Entire Screen mode
    int outputFormat = 0;         // 0 = MP4 (Default), 1 = MKV (Crash-Safe)
    int outputMode = 0;           // 0 = Record Local, 1 = Go Live (FB/RTMP), 2 = Live + Record
    int streamService = 0;        // 0 = Facebook Live (RTMPS), 1 = Custom RTMP/RTMPS
    int streamBitrateKbps = 6000; // 2500, 3500, 4500, 6000, 8000, 9000 Kbps CBR
    int streamResolution = 1;     // 0 = Match Recording, 1 = 1080p (FB Live), 2 = 936p (Twitch/Kick), 3 = 720p
    int streamFps = 60;           // Dedicated Live Stream FPS (30 or 60) independent of local recording FPS
    bool dynamicBitrate = true;   // OBS-style dynamic CBR adaptation on congestion
    bool streamAudioDucking = true; // Gentle -5 dB game audio ducking while speaking on stream
    bool replayBufferEnabled = false; // Keep last N seconds in RAM for Instant Replay (F9)
    int replayDurationSec = 30;       // 15, 30, 60, or 90 seconds
    std::wstring brbImagePath;        // Optional custom PNG/JPG/BMP image for Live BRB privacy screen
    std::wstring streamServerUrl = L"rtmps://live-api-s.facebook.com:443/rtmp/";
    std::wstring streamKey;
    int videoQualityPreset = 2;   // 0 = Low, 1 = Medium, 2 = High, 3 = Ultra, 4 = Custom
    int audioQualityPreset = 2;   // 0 = Off, 1 = Low (64k), 2 = Med (96k Default), 3 = High (192k), 4 = Ultra (256k)

    int codec = 0;                // 0 = HEVC (Default), 1 = H.264, 2 = AV1
    int encoderPreset = 0;        // 0 = Auto, 1 = Quality, 2 = Balanced, 3 = Speed
    int encoderBackend = 0;       // 0 = Auto (Smart CPU/GPU), 1 = GPU Hardware, 2 = CPU x264
    int resolution = 0;           // 0 = Native, 1 = 1080p, 2 = 900p Tiny, 3 = 720p, 4 = 480p
    int fpsIndex = 2;             // 0 = 30, 1 = 48, 2 = 60, 3 = 75, 4 = 90, 5 = 120, 6 = 144, 7 = 165
    uint32_t qp = 21;
    int qualityPercent = 80;      // 10..100% quality slider (80% = sharp & small sweet spot)

    bool enableMic = false;
    bool separateAudioTracks = false;  // Record Track 1 Mixed + Track 2 Game + Track 3 Mic
    bool pushToTalk = false;           // Hold Mic Mute hotkey to speak when true
    int cleanMicMode = 2;              // 0 = Off, 1 = Light, 2 = Strong
    int micBoostDb = 0;                // 0, 6, or 12 dB pre-boost
    int systemVolumePct = 100;    // 0..150%
    int micVolumePct = 100;       // 0..150%
    int audioSyncOffsetMs = 0;    // -250..+250 ms (negative = earlier audio for rhythm games)

    bool captureCursor = true;
    bool audioCue = true;
    bool showOverlay = true;      // Click-through WDA_EXCLUDEFROMCAPTURE status badge
    int overlayCorner = 1;        // 0 = Top-Left, 1 = Top-Right, 2 = Bottom-Left, 3 = Bottom-Right
    int clipsSortMode = 0;        // 0 = Newest, 1 = Largest, 2 = Longest
    bool minimizeOnRecord = false;
    bool postRecordPopup = false; // Auto-open Review & Trim popup when returning to RecBai
    bool livePreview = false;     // On-demand zero-copy D3D11 Live Confidence Preview (off by default)
    bool winterTheme = true;      // Subtle frosted winter accents & 60 FPS falling snow overlay

    int autoStopMode = 0;         // 0=Off, 1=30s, 2=60s, 3=90s, 4=120s, 5=20MB, 6=25MB, 7=50MB, 8=100MB, 9=1GB

    UINT hotkeyRecord = VK_F11;
    UINT hotkeyRecordMod = 0;
    UINT hotkeyPause = VK_F12;
    UINT hotkeyPauseMod = 0;
    UINT hotkeyMicMute = VK_F10;
    UINT hotkeyMicMuteMod = 0;
    UINT hotkeySaveReplay = VK_F9;
    UINT hotkeySaveReplayMod = 0;

    std::wstring sysAudioDeviceId;
    std::wstring micAudioDeviceId;
    int preferredGpuIndex = -1;   // -1 = Auto (prefer dedicated GPU), >=0 = explicit DXGI adapter
    int windowWidth = 920;        // Persisted resizable window width (840..1440 DIPs)
    int windowHeight = 612;       // Persisted resizable window height (584..960 DIPs)

    std::wstring outputDir;
    std::wstring lastSeenVersion;
};

std::wstring GetDefaultVideosDir();
AppSettings LoadAppSettings();
void SaveAppSettings(const AppSettings& settings);

}  // namespace fr
