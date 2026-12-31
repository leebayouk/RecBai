#include "app/settings.h"

#include <ShlObj.h>

#include <algorithm>
#include <string>

namespace fr {
namespace {

std::wstring GetExePath() {
    wchar_t exePath[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    return std::wstring(exePath);
}

std::wstring GetIniPath() {
    const std::wstring path = GetExePath();
    const size_t slash = path.find_last_of(L"\\/");
    const std::wstring dir = (slash != std::wstring::npos) ? path.substr(0, slash) : L".";
    return dir + L"\\recbai.ini";
}

void WriteInt(const wchar_t* section, const wchar_t* key, int value, const std::wstring& ini) {
    const std::wstring s = std::to_wstring(value);
    WritePrivateProfileStringW(section, key, s.c_str(), ini.c_str());
}

}  // namespace

std::wstring GetDefaultVideosDir() {
    PWSTR videosPath = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Videos, 0, nullptr, &videosPath)) && videosPath) {
        std::wstring dir = std::wstring(videosPath) + L"\\RecBai";
        CoTaskMemFree(videosPath);
        CreateDirectoryW(dir.c_str(), nullptr);
        return dir;
    }

    const std::wstring path = GetExePath();
    const size_t slash = path.find_last_of(L"\\/");
    return (slash != std::wstring::npos) ? path.substr(0, slash) : L".";
}

AppSettings LoadAppSettings() {
    AppSettings s{};
    const std::wstring ini = GetIniPath();
    constexpr wchar_t kSec[] = L"RecBai";

    const int settingsVer = GetPrivateProfileIntW(kSec, L"SettingsVersion", 0, ini.c_str());

    s.captureMode = std::clamp<int>(GetPrivateProfileIntW(kSec, L"CaptureMode", s.captureMode, ini.c_str()), 0, 2);
    s.monitorIndex = std::clamp<int>(GetPrivateProfileIntW(kSec, L"MonitorIndex", 0, ini.c_str()), 0, 15);
    s.outputFormat = std::clamp<int>(GetPrivateProfileIntW(kSec, L"OutputFormat", s.outputFormat, ini.c_str()), 0, 1);
    s.outputMode = std::clamp<int>(GetPrivateProfileIntW(kSec, L"OutputMode", s.outputMode, ini.c_str()), 0, 2);
    s.streamService = std::clamp<int>(GetPrivateProfileIntW(kSec, L"StreamService", s.streamService, ini.c_str()), 0, 1);
    s.streamBitrateKbps = std::clamp<int>(GetPrivateProfileIntW(kSec, L"StreamBitrateKbps", s.streamBitrateKbps, ini.c_str()), 1500, 15000);
    s.streamResolution = std::clamp<int>(GetPrivateProfileIntW(kSec, L"StreamResolution", s.streamResolution, ini.c_str()), 0, 3);
    s.streamFps = (GetPrivateProfileIntW(kSec, L"StreamFps", s.streamFps, ini.c_str()) <= 30) ? 30 : 60;
    s.dynamicBitrate = GetPrivateProfileIntW(kSec, L"DynamicBitrate", s.dynamicBitrate ? 1 : 0, ini.c_str()) != 0;
    s.streamAudioDucking = GetPrivateProfileIntW(kSec, L"StreamAudioDucking", s.streamAudioDucking ? 1 : 0, ini.c_str()) != 0;
    s.replayBufferEnabled = GetPrivateProfileIntW(kSec, L"ReplayBufferEnabled", s.replayBufferEnabled ? 1 : 0, ini.c_str()) != 0;
    s.replayDurationSec = std::clamp<int>(GetPrivateProfileIntW(kSec, L"ReplayDurationSec", s.replayDurationSec, ini.c_str()), 15, 120);
    {
        wchar_t strBuf[512]{};
        GetPrivateProfileStringW(kSec, L"StreamServerUrl", s.streamServerUrl.c_str(), strBuf, 512, ini.c_str());
        if (strBuf[0] != L'\0') s.streamServerUrl = strBuf;
        strBuf[0] = L'\0';
        GetPrivateProfileStringW(kSec, L"StreamKey", L"", strBuf, 512, ini.c_str());
        s.streamKey = strBuf;
        strBuf[0] = L'\0';
        GetPrivateProfileStringW(kSec, L"BrbImagePath", L"", strBuf, 512, ini.c_str());
        s.brbImagePath = strBuf;
    }
    s.videoQualityPreset = std::clamp<int>(GetPrivateProfileIntW(kSec, L"VideoQualityPreset", s.videoQualityPreset, ini.c_str()), 0, 4);
    s.audioQualityPreset = std::clamp<int>(GetPrivateProfileIntW(kSec, L"AudioQualityPreset", s.audioQualityPreset, ini.c_str()), 0, 4);

    s.codec = std::clamp<int>(GetPrivateProfileIntW(kSec, L"Codec", s.codec, ini.c_str()), 0, 2);
    s.encoderPreset = std::clamp<int>(GetPrivateProfileIntW(kSec, L"EncoderPreset", s.encoderPreset, ini.c_str()), 0, 3);
    s.encoderBackend = std::clamp<int>(GetPrivateProfileIntW(kSec, L"EncoderBackend", s.encoderBackend, ini.c_str()), 0, 2);
    if (settingsVer > 0 && settingsVer < 2) {
        s.outputFormat = 0;
        s.codec = 0;
    }
    s.resolution = std::clamp<int>(GetPrivateProfileIntW(kSec, L"Resolution", s.resolution, ini.c_str()), 0, 4);
    s.fpsIndex = std::clamp<int>(GetPrivateProfileIntW(kSec, L"FpsIndex", s.fpsIndex, ini.c_str()), 0, 7);
    if (settingsVer > 0 && settingsVer < 4) {
        if (s.fpsIndex == 1) s.fpsIndex = 2;
        else if (s.fpsIndex == 2) s.fpsIndex = 5;
        if (s.resolution >= 2) s.resolution = std::min(4, s.resolution + 1);
    } else if (settingsVer == 4 && s.fpsIndex == 3) {
        s.fpsIndex = 5;
    }
    s.qp = std::clamp<uint32_t>(GetPrivateProfileIntW(kSec, L"QP", static_cast<int>(s.qp), ini.c_str()), 16u, 38u);
    s.qualityPercent = std::clamp<int>(GetPrivateProfileIntW(kSec, L"QualityPercent", 80, ini.c_str()), 10, 100);
    if (settingsVer > 0 && settingsVer < 3 && s.videoQualityPreset == 2) {
        s.qualityPercent = 80;
        s.qp = 21;
    }

    s.enableMic = GetPrivateProfileIntW(kSec, L"EnableMic", 0, ini.c_str()) != 0;
    s.separateAudioTracks = GetPrivateProfileIntW(kSec, L"SeparateAudioTracks", 0, ini.c_str()) != 0;
    s.pushToTalk = GetPrivateProfileIntW(kSec, L"PushToTalk", 0, ini.c_str()) != 0;
    const int legacyClean = GetPrivateProfileIntW(kSec, L"CleanMic", 1, ini.c_str());
    const int rawCleanMode = GetPrivateProfileIntW(kSec, L"CleanMicMode", -1, ini.c_str());
    s.cleanMicMode = (rawCleanMode >= 0) ? std::clamp(rawCleanMode, 0, 2) : (legacyClean != 0 ? 2 : 0);
    const int rawBoost = GetPrivateProfileIntW(kSec, L"MicBoostDb", 0, ini.c_str());
    s.micBoostDb = (rawBoost >= 12) ? 12 : (rawBoost >= 6 ? 6 : 0);
    s.systemVolumePct = std::clamp<int>(GetPrivateProfileIntW(kSec, L"SystemVolumePct", 100, ini.c_str()), 0, 150);
    s.micVolumePct = std::clamp<int>(GetPrivateProfileIntW(kSec, L"MicVolumePct", 100, ini.c_str()), 0, 150);
    s.audioSyncOffsetMs = std::clamp<int>(GetPrivateProfileIntW(kSec, L"AudioSyncOffsetMs", 0, ini.c_str()), -250, 250);

    s.captureCursor = GetPrivateProfileIntW(kSec, L"CaptureCursor", 1, ini.c_str()) != 0;
    s.audioCue = GetPrivateProfileIntW(kSec, L"AudioCue", 1, ini.c_str()) != 0;
    s.showOverlay = GetPrivateProfileIntW(kSec, L"ShowOverlay", 1, ini.c_str()) != 0;
    s.overlayCorner = std::clamp<int>(GetPrivateProfileIntW(kSec, L"OverlayCorner", 1, ini.c_str()), 0, 3);
    s.clipsSortMode = std::clamp<int>(GetPrivateProfileIntW(kSec, L"ClipsSortMode", 0, ini.c_str()), 0, 2);
    s.minimizeOnRecord = GetPrivateProfileIntW(kSec, L"MinimizeOnRecord", 0, ini.c_str()) != 0;
    s.postRecordPopup = GetPrivateProfileIntW(kSec, L"PostRecordPopup", 0, ini.c_str()) != 0;
    s.livePreview = GetPrivateProfileIntW(kSec, L"LivePreview", 0, ini.c_str()) != 0;
    s.winterTheme = GetPrivateProfileIntW(kSec, L"WinterTheme", 1, ini.c_str()) != 0;

    s.autoStopMode = std::clamp<int>(GetPrivateProfileIntW(kSec, L"AutoStopMode", 0, ini.c_str()), 0, 9);

    s.hotkeyRecord = std::clamp<UINT>(GetPrivateProfileIntW(kSec, L"HotkeyRecord", VK_F11, ini.c_str()), 0x08u, 0xFEu);
    s.hotkeyRecordMod = static_cast<UINT>(GetPrivateProfileIntW(kSec, L"HotkeyRecordMod", 0, ini.c_str())) & (MOD_ALT | MOD_CONTROL | MOD_SHIFT);
    s.hotkeyPause = std::clamp<UINT>(GetPrivateProfileIntW(kSec, L"HotkeyPause", VK_F12, ini.c_str()), 0x08u, 0xFEu);
    s.hotkeyPauseMod = static_cast<UINT>(GetPrivateProfileIntW(kSec, L"HotkeyPauseMod", 0, ini.c_str())) & (MOD_ALT | MOD_CONTROL | MOD_SHIFT);
    s.hotkeyMicMute = std::clamp<UINT>(GetPrivateProfileIntW(kSec, L"HotkeyMicMute", VK_F10, ini.c_str()), 0x08u, 0xFEu);
    s.hotkeyMicMuteMod = static_cast<UINT>(GetPrivateProfileIntW(kSec, L"HotkeyMicMuteMod", 0, ini.c_str())) & (MOD_ALT | MOD_CONTROL | MOD_SHIFT);
    s.hotkeySaveReplay = std::clamp<UINT>(GetPrivateProfileIntW(kSec, L"HotkeySaveReplay", VK_F9, ini.c_str()), 0x08u, 0xFEu);
    s.hotkeySaveReplayMod = static_cast<UINT>(GetPrivateProfileIntW(kSec, L"HotkeySaveReplayMod", 0, ini.c_str())) & (MOD_ALT | MOD_CONTROL | MOD_SHIFT);
    if (settingsVer > 0 && settingsVer < 6) {
        s.hotkeyRecord = VK_F11;
        s.hotkeyRecordMod = 0;
        s.hotkeyPause = VK_F12;
        s.hotkeyPauseMod = 0;
    }

    wchar_t devBuf[256]{};
    GetPrivateProfileStringW(kSec, L"SysAudioDeviceId", L"", devBuf, 256, ini.c_str());
    s.sysAudioDeviceId = devBuf;
    devBuf[0] = L'\0';
    GetPrivateProfileStringW(kSec, L"MicAudioDeviceId", L"", devBuf, 256, ini.c_str());
    s.micAudioDeviceId = devBuf;

    s.preferredGpuIndex = static_cast<int>(GetPrivateProfileIntW(kSec, L"PreferredGpuIndex", -1, ini.c_str()));
    if (settingsVer > 0 && settingsVer < 7) {
        s.windowWidth = 920;
        s.windowHeight = 612;
    } else {
        s.windowWidth = std::clamp<int>(GetPrivateProfileIntW(kSec, L"WindowWidth", 920, ini.c_str()), 840, 1440);
        s.windowHeight = std::clamp<int>(GetPrivateProfileIntW(kSec, L"WindowHeight", 612, ini.c_str()), 584, 960);
    }

    wchar_t dirBuf[MAX_PATH]{};
    GetPrivateProfileStringW(kSec, L"OutputDir", L"", dirBuf, MAX_PATH, ini.c_str());
    s.outputDir = dirBuf;
    if (s.outputDir.empty()) {
        s.outputDir = GetDefaultVideosDir();
    }

    wchar_t verBuf[64]{};
    GetPrivateProfileStringW(kSec, L"LastSeenVersion", L"", verBuf, 64, ini.c_str());
    s.lastSeenVersion = verBuf;
    return s;
}

void SaveAppSettings(const AppSettings& s) {
    const std::wstring ini = GetIniPath();
    constexpr wchar_t kSec[] = L"RecBai";

    WriteInt(kSec, L"SettingsVersion", 7, ini);
    WriteInt(kSec, L"CaptureMode", s.captureMode, ini);
    WriteInt(kSec, L"MonitorIndex", s.monitorIndex, ini);
    WriteInt(kSec, L"OutputFormat", s.outputFormat, ini);
    WriteInt(kSec, L"OutputMode", s.outputMode, ini);
    WriteInt(kSec, L"StreamService", s.streamService, ini);
    WriteInt(kSec, L"StreamBitrateKbps", s.streamBitrateKbps, ini);
    WriteInt(kSec, L"StreamResolution", s.streamResolution, ini);
    WriteInt(kSec, L"StreamFps", (s.streamFps <= 30) ? 30 : 60, ini);
    WriteInt(kSec, L"DynamicBitrate", s.dynamicBitrate ? 1 : 0, ini);
    WriteInt(kSec, L"StreamAudioDucking", s.streamAudioDucking ? 1 : 0, ini);
    WriteInt(kSec, L"ReplayBufferEnabled", s.replayBufferEnabled ? 1 : 0, ini);
    WriteInt(kSec, L"ReplayDurationSec", s.replayDurationSec, ini);
    WritePrivateProfileStringW(kSec, L"StreamServerUrl", s.streamServerUrl.c_str(), ini.c_str());
    WritePrivateProfileStringW(kSec, L"StreamKey", s.streamKey.c_str(), ini.c_str());
    WritePrivateProfileStringW(kSec, L"BrbImagePath", s.brbImagePath.c_str(), ini.c_str());
    WriteInt(kSec, L"VideoQualityPreset", s.videoQualityPreset, ini);
    WriteInt(kSec, L"AudioQualityPreset", s.audioQualityPreset, ini);

    WriteInt(kSec, L"Codec", s.codec, ini);
    WriteInt(kSec, L"EncoderPreset", s.encoderPreset, ini);
    WriteInt(kSec, L"EncoderBackend", s.encoderBackend, ini);
    WriteInt(kSec, L"Resolution", s.resolution, ini);
    WriteInt(kSec, L"FpsIndex", s.fpsIndex, ini);
    WriteInt(kSec, L"QP", static_cast<int>(s.qp), ini);
    WriteInt(kSec, L"QualityPercent", s.qualityPercent, ini);

    WriteInt(kSec, L"EnableMic", s.enableMic ? 1 : 0, ini);
    WriteInt(kSec, L"SeparateAudioTracks", s.separateAudioTracks ? 1 : 0, ini);
    WriteInt(kSec, L"PushToTalk", s.pushToTalk ? 1 : 0, ini);
    WriteInt(kSec, L"CleanMic", s.cleanMicMode > 0 ? 1 : 0, ini);
    WriteInt(kSec, L"CleanMicMode", s.cleanMicMode, ini);
    WriteInt(kSec, L"MicBoostDb", s.micBoostDb, ini);
    WriteInt(kSec, L"SystemVolumePct", s.systemVolumePct, ini);
    WriteInt(kSec, L"MicVolumePct", s.micVolumePct, ini);
    WriteInt(kSec, L"AudioSyncOffsetMs", s.audioSyncOffsetMs, ini);

    WriteInt(kSec, L"CaptureCursor", s.captureCursor ? 1 : 0, ini);
    WriteInt(kSec, L"AudioCue", s.audioCue ? 1 : 0, ini);
    WriteInt(kSec, L"ShowOverlay", s.showOverlay ? 1 : 0, ini);
    WriteInt(kSec, L"OverlayCorner", s.overlayCorner, ini);
    WriteInt(kSec, L"ClipsSortMode", s.clipsSortMode, ini);
    WriteInt(kSec, L"MinimizeOnRecord", s.minimizeOnRecord ? 1 : 0, ini);
    WriteInt(kSec, L"PostRecordPopup", s.postRecordPopup ? 1 : 0, ini);
    WriteInt(kSec, L"LivePreview", s.livePreview ? 1 : 0, ini);
    WriteInt(kSec, L"WinterTheme", s.winterTheme ? 1 : 0, ini);

    WriteInt(kSec, L"AutoStopMode", s.autoStopMode, ini);

    WriteInt(kSec, L"HotkeyRecord", static_cast<int>(s.hotkeyRecord), ini);
    WriteInt(kSec, L"HotkeyRecordMod", static_cast<int>(s.hotkeyRecordMod), ini);
    WriteInt(kSec, L"HotkeyPause", static_cast<int>(s.hotkeyPause), ini);
    WriteInt(kSec, L"HotkeyPauseMod", static_cast<int>(s.hotkeyPauseMod), ini);
    WriteInt(kSec, L"HotkeyMicMute", static_cast<int>(s.hotkeyMicMute), ini);
    WriteInt(kSec, L"HotkeyMicMuteMod", static_cast<int>(s.hotkeyMicMuteMod), ini);
    WriteInt(kSec, L"HotkeySaveReplay", static_cast<int>(s.hotkeySaveReplay), ini);
    WriteInt(kSec, L"HotkeySaveReplayMod", static_cast<int>(s.hotkeySaveReplayMod), ini);

    WritePrivateProfileStringW(kSec, L"SysAudioDeviceId", s.sysAudioDeviceId.c_str(), ini.c_str());
    WritePrivateProfileStringW(kSec, L"MicAudioDeviceId", s.micAudioDeviceId.c_str(), ini.c_str());
    WriteInt(kSec, L"PreferredGpuIndex", s.preferredGpuIndex, ini);
    WriteInt(kSec, L"WindowWidth", s.windowWidth, ini);
    WriteInt(kSec, L"WindowHeight", s.windowHeight, ini);
    WritePrivateProfileStringW(kSec, L"OutputDir", s.outputDir.c_str(), ini.c_str());
    WritePrivateProfileStringW(kSec, L"LastSeenVersion", s.lastSeenVersion.c_str(), ini.c_str());
}

}  // namespace fr
