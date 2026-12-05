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

bool SetLaunchWithWindows(bool enable) {
    HKEY hKey = nullptr;
    const LONG openRes = RegOpenKeyExW(
        HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
        0, KEY_SET_VALUE, &hKey);
    if (openRes != ERROR_SUCCESS || !hKey) {
        return false;
    }

    LONG res = ERROR_SUCCESS;
    if (enable) {
        const std::wstring cmd = L"\"" + GetExePath() + L"\" --minimized";
        res = RegSetValueExW(
            hKey, L"RecBai", 0, REG_SZ,
            reinterpret_cast<const BYTE*>(cmd.c_str()),
            static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t)));
    } else {
        res = RegDeleteValueW(hKey, L"RecBai");
        if (res == ERROR_FILE_NOT_FOUND) res = ERROR_SUCCESS;
    }

    RegCloseKey(hKey);
    return res == ERROR_SUCCESS;
}

AppSettings LoadAppSettings() {
    AppSettings s{};
    const std::wstring ini = GetIniPath();
    constexpr wchar_t kSec[] = L"RecBai";

    const int settingsVer = GetPrivateProfileIntW(kSec, L"SettingsVersion", 1, ini.c_str());

    s.captureMode = std::clamp<int>(GetPrivateProfileIntW(kSec, L"CaptureMode", s.captureMode, ini.c_str()), 0, 2);
    s.outputFormat = std::clamp<int>(GetPrivateProfileIntW(kSec, L"OutputFormat", s.outputFormat, ini.c_str()), 0, 1);
    s.videoQualityPreset = std::clamp<int>(GetPrivateProfileIntW(kSec, L"VideoQualityPreset", s.videoQualityPreset, ini.c_str()), 0, 4);
    s.audioQualityPreset = std::clamp<int>(GetPrivateProfileIntW(kSec, L"AudioQualityPreset", s.audioQualityPreset, ini.c_str()), 0, 4);
    s.showAdvanced = GetPrivateProfileIntW(kSec, L"ShowAdvanced", 0, ini.c_str()) != 0;

    s.codec = std::clamp<int>(GetPrivateProfileIntW(kSec, L"Codec", s.codec, ini.c_str()), 0, 2);
    if (settingsVer < 2) {
        // Migrate pre-v1.0.10 INI files to MP4 (0) + HEVC (0) defaults once.
        s.outputFormat = 0;
        s.codec = 0;
    }
    s.resolution = std::clamp<int>(GetPrivateProfileIntW(kSec, L"Resolution", s.resolution, ini.c_str()), 0, 3);
    s.fpsIndex = std::clamp<int>(GetPrivateProfileIntW(kSec, L"FpsIndex", s.fpsIndex, ini.c_str()), 0, 2);
    s.rateControl = std::clamp<int>(GetPrivateProfileIntW(kSec, L"RateControl", s.rateControl, ini.c_str()), 0, 1);
    s.bitrateKbps = std::clamp<uint32_t>(GetPrivateProfileIntW(kSec, L"BitrateKbps", static_cast<int>(s.bitrateKbps), ini.c_str()), 500u, 200000u);
    s.qp = std::clamp<uint32_t>(GetPrivateProfileIntW(kSec, L"QP", static_cast<int>(s.qp), ini.c_str()), 12u, 38u);
    s.qualityPercent = std::clamp<int>(GetPrivateProfileIntW(kSec, L"QualityPercent", 80, ini.c_str()), 10, 100);
    if (settingsVer < 3 && s.videoQualityPreset == 2) {
        // Migrate High preset to v1.0.11 sharp & small 80% sweet spot once.
        s.qualityPercent = 80;
        s.qp = 21;
    }

    s.enableMic = GetPrivateProfileIntW(kSec, L"EnableMic", 0, ini.c_str()) != 0;
    s.systemVolumePct = std::clamp<int>(GetPrivateProfileIntW(kSec, L"SystemVolumePct", 100, ini.c_str()), 0, 150);
    s.micVolumePct = std::clamp<int>(GetPrivateProfileIntW(kSec, L"MicVolumePct", 100, ini.c_str()), 0, 150);

    s.captureCursor = GetPrivateProfileIntW(kSec, L"CaptureCursor", 1, ini.c_str()) != 0;
    s.audioCue = GetPrivateProfileIntW(kSec, L"AudioCue", 1, ini.c_str()) != 0;
    s.minimizeOnRecord = GetPrivateProfileIntW(kSec, L"MinimizeOnRecord", 0, ini.c_str()) != 0;
    s.launchWithWindows = GetPrivateProfileIntW(kSec, L"LaunchWithWindows", 0, ini.c_str()) != 0;

    s.replayEnabled = GetPrivateProfileIntW(kSec, L"ReplayEnabled", 0, ini.c_str()) != 0;
    s.replayOnlyMode = GetPrivateProfileIntW(kSec, L"ReplayOnlyMode", 0, ini.c_str()) != 0;
    s.replaySecondsIndex = std::clamp<int>(GetPrivateProfileIntW(kSec, L"ReplaySecondsIndex", s.replaySecondsIndex, ini.c_str()), 0, 2);

    s.hotkeyRecord = std::clamp<UINT>(GetPrivateProfileIntW(kSec, L"HotkeyRecord", VK_F9, ini.c_str()), VK_F6, VK_F12);
    s.hotkeyPause = std::clamp<UINT>(GetPrivateProfileIntW(kSec, L"HotkeyPause", VK_F10, ini.c_str()), VK_F6, VK_F12);
    s.hotkeyReplay = std::clamp<UINT>(GetPrivateProfileIntW(kSec, L"HotkeyReplay", VK_F8, ini.c_str()), VK_F6, VK_F12);

    wchar_t dirBuf[MAX_PATH]{};
    GetPrivateProfileStringW(kSec, L"OutputDir", L"", dirBuf, MAX_PATH, ini.c_str());
    s.outputDir = dirBuf;
    if (s.outputDir.empty()) {
        s.outputDir = GetDefaultVideosDir();
    }
    return s;
}

void SaveAppSettings(const AppSettings& s) {
    const std::wstring ini = GetIniPath();
    constexpr wchar_t kSec[] = L"RecBai";

    WriteInt(kSec, L"SettingsVersion", 3, ini);
    WriteInt(kSec, L"CaptureMode", s.captureMode, ini);
    WriteInt(kSec, L"OutputFormat", s.outputFormat, ini);
    WriteInt(kSec, L"VideoQualityPreset", s.videoQualityPreset, ini);
    WriteInt(kSec, L"AudioQualityPreset", s.audioQualityPreset, ini);
    WriteInt(kSec, L"ShowAdvanced", s.showAdvanced ? 1 : 0, ini);

    WriteInt(kSec, L"Codec", s.codec, ini);
    WriteInt(kSec, L"Resolution", s.resolution, ini);
    WriteInt(kSec, L"FpsIndex", s.fpsIndex, ini);
    WriteInt(kSec, L"RateControl", s.rateControl, ini);
    WriteInt(kSec, L"BitrateKbps", static_cast<int>(s.bitrateKbps), ini);
    WriteInt(kSec, L"QP", static_cast<int>(s.qp), ini);
    WriteInt(kSec, L"QualityPercent", s.qualityPercent, ini);

    WriteInt(kSec, L"EnableMic", s.enableMic ? 1 : 0, ini);
    WriteInt(kSec, L"SystemVolumePct", s.systemVolumePct, ini);
    WriteInt(kSec, L"MicVolumePct", s.micVolumePct, ini);

    WriteInt(kSec, L"CaptureCursor", s.captureCursor ? 1 : 0, ini);
    WriteInt(kSec, L"AudioCue", s.audioCue ? 1 : 0, ini);
    WriteInt(kSec, L"MinimizeOnRecord", s.minimizeOnRecord ? 1 : 0, ini);
    WriteInt(kSec, L"LaunchWithWindows", s.launchWithWindows ? 1 : 0, ini);

    WriteInt(kSec, L"ReplayEnabled", s.replayEnabled ? 1 : 0, ini);
    WriteInt(kSec, L"ReplayOnlyMode", s.replayOnlyMode ? 1 : 0, ini);
    WriteInt(kSec, L"ReplaySecondsIndex", s.replaySecondsIndex, ini);

    WriteInt(kSec, L"HotkeyRecord", static_cast<int>(s.hotkeyRecord), ini);
    WriteInt(kSec, L"HotkeyPause", static_cast<int>(s.hotkeyPause), ini);
    WriteInt(kSec, L"HotkeyReplay", static_cast<int>(s.hotkeyReplay), ini);

    WritePrivateProfileStringW(kSec, L"OutputDir", s.outputDir.c_str(), ini.c_str());
}

}  // namespace fr
