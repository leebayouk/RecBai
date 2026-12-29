#pragma once

#include <Windows.h>
#include <dwmapi.h>
#include <mmsystem.h>
#include <winhttp.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <cwchar>
#include <string>
#include <thread>
#include <vector>

namespace fr::ui {

constexpr int kWindowRadiusDip = 14;
constexpr COLORREF kColCardBorder = RGB(38, 41, 48);

inline int S(int px, UINT dpi) noexcept {
    return MulDiv(px, static_cast<int>(dpi > 0 ? dpi : 96u), 96);
}

inline int DipToPx(float dip, UINT dpi) noexcept {
    return static_cast<int>(std::lround(dip * static_cast<float>(dpi > 0 ? dpi : 96u) / 96.0f));
}

inline float PxToDip(int px, UINT dpi) noexcept {
    return static_cast<float>(px) * 96.0f / static_cast<float>(dpi > 0 ? dpi : 96u);
}

inline std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int needed = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                                           nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                        out.data(), needed, nullptr, nullptr);
    return out;
}

inline std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    const int needed = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), needed);
    return out;
}

inline bool EndsWithInsensitiveW(const std::wstring& s, const wchar_t* suffix) {
    const size_t len = std::wcslen(suffix);
    if (s.size() < len) return false;
    return _wcsicmp(s.c_str() + (s.size() - len), suffix) == 0;
}

inline void SetWindowCaptureExcluded(HWND hwnd, bool exclude) noexcept {
    if (!hwnd || !IsWindow(hwnd)) return;
    constexpr DWORD kWdaNone = 0x00000000u;
    constexpr DWORD kWdaMonitor = 0x00000001u;
    constexpr DWORD kWdaExcludeFromCapture = 0x00000011u;
    const DWORD desired = exclude ? kWdaExcludeFromCapture : kWdaNone;
    DWORD cur = 0;
    if (GetWindowDisplayAffinity(hwnd, &cur) && cur == desired) {
        return;
    }
    if (!SetWindowDisplayAffinity(hwnd, desired) && exclude) {
        SetWindowDisplayAffinity(hwnd, kWdaMonitor);
    }
}

inline void SyncOwnedPopupCaptureExclusion(HWND popupHwnd, HWND ownerHwnd) noexcept {
    if (!popupHwnd || !IsWindow(popupHwnd) || !ownerHwnd || !IsWindow(ownerHwnd)) return;
    DWORD ownerAffinity = 0;
    if (GetWindowDisplayAffinity(ownerHwnd, &ownerAffinity) && ownerAffinity != 0) {
        SetWindowCaptureExcluded(popupHwnd, true);
    }
}

inline bool ApplyWindowRounding(HWND hwnd, int width, int height, UINT dpi = 96) {
    constexpr DWORD kDwmwaWindowCornerPreference = 33;
    constexpr DWORD kDwmwaBorderColor = 34;
    constexpr int kDwmwcpRound = 2;
    if (SUCCEEDED(DwmSetWindowAttribute(hwnd, kDwmwaWindowCornerPreference, &kDwmwcpRound, sizeof(kDwmwcpRound)))) {
        // Clear any legacy GDI region and extend a 1px DWM frame so Windows 11 composites
        // all 4 rounded corners + native drop shadow cleanly around DXGI flip-model surfaces.
        SetWindowRgn(hwnd, nullptr, FALSE);
        const MARGINS margins{1, 1, 1, 1};
        DwmExtendFrameIntoClientArea(hwnd, &margins);
        const COLORREF borderCol = kColCardBorder;
        DwmSetWindowAttribute(hwnd, kDwmwaBorderColor, &borderCol, sizeof(borderCol));
        return true;
    }
    // Windows 10 fallback: CreateRoundRectRgn takes ellipse diameter (2 * radius).
    const int diam = S(kWindowRadiusDip * 2, dpi);
    HRGN rgn = CreateRoundRectRgn(0, 0, width + 1, height + 1, diam, diam);
    if (rgn) SetWindowRgn(hwnd, rgn, TRUE);
    return false;
}

inline void ApplyDarkTitleBarAndMica(HWND hwnd) {
    constexpr DWORD kDwmwaUseImmersiveDarkMode = 20;
    constexpr DWORD kDwmwaUseImmersiveDarkModeLegacy = 19;
    const BOOL dark = TRUE;
    if (FAILED(DwmSetWindowAttribute(hwnd, kDwmwaUseImmersiveDarkMode, &dark, sizeof(dark)))) {
        DwmSetWindowAttribute(hwnd, kDwmwaUseImmersiveDarkModeLegacy, &dark, sizeof(dark));
    }
    constexpr DWORD kDwmwaBorderColor = 34;
    const COLORREF borderCol = kColCardBorder;
    DwmSetWindowAttribute(hwnd, kDwmwaBorderColor, &borderCol, sizeof(borderCol));
    constexpr DWORD kDwmwaSystemBackdropType = 38;
    constexpr int kDwmSbtTabbed = 4;
    constexpr int kDwmSbtMainWindowMica = 2;
    if (FAILED(DwmSetWindowAttribute(hwnd, kDwmwaSystemBackdropType, &kDwmSbtTabbed, sizeof(kDwmSbtTabbed)))) {
        DwmSetWindowAttribute(hwnd, kDwmwaSystemBackdropType, &kDwmSbtMainWindowMica, sizeof(kDwmSbtMainWindowMica));
    }
}

inline void ClampPopupToWorkArea(int& x, int& y, int w, int h, HWND refHwnd) noexcept {
    HMONITOR hMon = refHwnd ? MonitorFromWindow(refHwnd, MONITOR_DEFAULTTONEAREST)
                            : MonitorFromPoint(POINT{x + w / 2, y + h / 2}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    RECT work{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    if (hMon && GetMonitorInfoW(hMon, &mi)) {
        work = mi.rcWork;
    }
    const int maxX = std::max<int>(work.left, work.right - w);
    const int maxY = std::max<int>(work.top, work.bottom - h);
    x = std::clamp<int>(x, work.left, maxX);
    y = std::clamp<int>(y, work.top, maxY);
}

inline std::wstring FormatSecondsTenth(double sec) {
    if (sec < 0.0) sec = 0.0;
    const int totalTenths = static_cast<int>(std::lround(sec * 10.0));
    const int hrs = totalTenths / 36000;
    const int mins = (totalTenths % 36000) / 600;
    const int secs = (totalTenths % 600) / 10;
    const int tenths = totalTenths % 10;
    wchar_t buf[32]{};
    if (hrs > 0) std::swprintf(buf, 32, L"%d:%02d:%02d.%d", hrs, mins, secs, tenths);
    else std::swprintf(buf, 32, L"%02d:%02d.%d", mins, secs, tenths);
    return buf;
}

inline std::wstring FormatDurationBadge(double sec) {
    if (sec <= 0.0) return L"";
    const int total = static_cast<int>(std::lround(sec));
    const int hrs = total / 3600;
    const int mins = (total % 3600) / 60;
    const int secs = total % 60;
    wchar_t buf[32]{};
    if (hrs > 0) std::swprintf(buf, 32, L"%d:%02d:%02d", hrs, mins, secs);
    else std::swprintf(buf, 32, L"%02d:%02d", mins, secs);
    return buf;
}

inline bool ParseTimestampSec(const std::wstring& raw, double& outSec) {
    std::wstring s;
    for (wchar_t ch : raw) {
        if (ch != L' ' && ch != L'\t') s.push_back(ch);
    }
    if (s.empty()) return false;

    std::vector<std::wstring> parts;
    size_t pos = 0;
    while (pos <= s.size()) {
        const size_t colon = s.find(L':', pos);
        if (colon == std::wstring::npos) {
            parts.push_back(s.substr(pos));
            break;
        }
        parts.push_back(s.substr(pos, colon - pos));
        pos = colon + 1;
    }
    if (parts.empty() || parts.size() > 3) return false;

    auto parsePart = [](const std::wstring& tok, double& val) -> bool {
        if (tok.empty()) return false;
        wchar_t* endPtr = nullptr;
        val = std::wcstod(tok.c_str(), &endPtr);
        return endPtr && *endPtr == L'\0' && std::isfinite(val) && val >= 0.0;
    };

    double v0 = 0.0, v1 = 0.0, v2 = 0.0;
    if (parts.size() == 1) {
        if (!parsePart(parts[0], v0)) return false;
        outSec = v0;
        return true;
    }
    if (parts.size() == 2) {
        if (!parsePart(parts[0], v0) || !parsePart(parts[1], v1)) return false;
        outSec = v0 * 60.0 + v1;
        return true;
    }
    if (!parsePart(parts[0], v0) || !parsePart(parts[1], v1) || !parsePart(parts[2], v2)) return false;
    outSec = v0 * 3600.0 + v1 * 60.0 + v2;
    return true;
}

inline std::wstring SanitizeRenameStem(const std::wstring& raw) {
    std::wstring out;
    out.reserve(raw.size());
    for (wchar_t ch : raw) {
        if (ch < 32 || ch == L'\\' || ch == L'/' || ch == L':' || ch == L'*' ||
            ch == L'?' || ch == L'"' || ch == L'<' || ch == L'>' || ch == L'|') {
            continue;
        }
        out.push_back(ch);
    }
    while (!out.empty() && (out.front() == L' ' || out.front() == L'.')) out.erase(out.begin());
    while (!out.empty() && (out.back() == L' ' || out.back() == L'.')) out.pop_back();
    if (out.size() > 120) out.resize(120);
    return out;
}

inline void SplitFilePath(const std::wstring& fullPath,
                          std::wstring& outDir,
                          std::wstring& outStem,
                          std::wstring& outExt) {
    const size_t slash = fullPath.find_last_of(L"\\/");
    std::wstring fileName;
    if (slash != std::wstring::npos) {
        outDir = fullPath.substr(0, slash);
        fileName = fullPath.substr(slash + 1);
    } else {
        outDir.clear();
        fileName = fullPath;
    }
    const size_t dot = fileName.find_last_of(L'.');
    if (dot != std::wstring::npos && dot > 0) {
        outStem = fileName.substr(0, dot);
        outExt = fileName.substr(dot);
    } else {
        outStem = fileName;
        outExt = L".mp4";
    }
}

inline bool PickOutputFolderDialog(HWND owner, const std::wstring& initialDir, std::wstring& outFolder) {
    Microsoft::WRL::ComPtr<IFileOpenDialog> dlg;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg))) || !dlg) {
        return false;
    }
    DWORD opts = 0;
    if (SUCCEEDED(dlg->GetOptions(&opts))) {
        dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    }
    dlg->SetTitle(L"Select Recording Output Folder");
    if (!initialDir.empty()) {
        Microsoft::WRL::ComPtr<IShellItem> initItem;
        if (SUCCEEDED(SHCreateItemFromParsingName(initialDir.c_str(), nullptr, IID_PPV_ARGS(&initItem))) && initItem) {
            dlg->SetFolder(initItem.Get());
        }
    }
    if (FAILED(dlg->Show(owner))) {
        return false;
    }
    Microsoft::WRL::ComPtr<IShellItem> resItem;
    if (FAILED(dlg->GetResult(&resItem)) || !resItem) {
        return false;
    }
    PWSTR rawPath = nullptr;
    if (FAILED(resItem->GetDisplayName(SIGDN_FILESYSPATH, &rawPath)) || !rawPath) {
        return false;
    }
    outFolder = rawPath;
    CoTaskMemFree(rawPath);
    return !outFolder.empty();
}

enum class UiSoundCue : uint8_t {
    StartRec = 0,
    StopRec,
    Pause,
    Resume,
    MicMute,
    MicUnmute,
    TrimSaved,
};

struct BubbleNoteSpec {
    double fStartHz = 440.0;
    double fEndHz = 960.0;
    double durationSec = 0.082;
    double offsetSec = 0.0;
    double amp = 1.0;
    double attackSec = 0.0035;
    double harm2 = 0.18;
    double harm3 = 0.06;
    double curve = 0.75;
};

// Synthesizes a smooth, crisp water-drop bubble WAV (16-bit mono 44.1 kHz PCM) with
// raised-cosine attack, curved pitch glide, decaying upper harmonics, and click-free tail.
inline std::vector<uint8_t> BuildBubbleCueWav(const std::vector<BubbleNoteSpec>& notes) {
    constexpr uint32_t kSampleRate = 44100;
    constexpr double kPi = 3.14159265358979323846;
    constexpr double kTwoPi = 6.28318530717958647692;

    double totalSec = 0.05;
    for (const auto& n : notes) {
        totalSec = std::max(totalSec, n.offsetSec + n.durationSec);
    }
    const uint32_t totalSamples = std::max<uint32_t>(1, static_cast<uint32_t>(std::ceil(totalSec * kSampleRate)));
    std::vector<double> mix(totalSamples, 0.0);

    for (const auto& note : notes) {
        const uint32_t startIdx = static_cast<uint32_t>(std::max(0.0, note.offsetSec) * kSampleRate);
        const uint32_t noteSamples = std::max<uint32_t>(1, static_cast<uint32_t>(note.durationSec * kSampleRate));
        double phase1 = 0.0;
        double phase2 = 0.0;
        double phase3 = 0.0;

        for (uint32_t i = 0; i < noteSamples && (startIdx + i) < totalSamples; ++i) {
            const double t = static_cast<double>(i) / static_cast<double>(kSampleRate);
            const double u = t / note.durationSec;
            const double glide = std::pow(u, note.curve);
            const double freq = note.fStartHz + (note.fEndHz - note.fStartHz) * glide;

            phase1 += kTwoPi * freq / static_cast<double>(kSampleRate);
            phase2 += kTwoPi * (freq * 2.0) / static_cast<double>(kSampleRate);
            phase3 += kTwoPi * (freq * 3.0) / static_cast<double>(kSampleRate);

            const double envA = (t < note.attackSec && note.attackSec > 1e-6)
                                    ? (0.5 - 0.5 * std::cos(kPi * (t / note.attackSec)))
                                    : 1.0;
            const double decayDen = std::max(1e-4, note.durationSec - note.attackSec);
            const double envD = std::exp(-5.2 * std::max(0.0, (t - note.attackSec) / decayDen));
            const double tailFade = (u < 0.85) ? 1.0 : (0.5 * (1.0 + std::cos(kPi * ((u - 0.85) / 0.15))));
            const double env = envA * envD * tailFade;

            const double hDecay = std::exp(-10.0 * u);
            const double val = std::sin(phase1) +
                               note.harm2 * hDecay * std::sin(phase2) +
                               note.harm3 * hDecay * std::sin(phase3);
            mix[startIdx + i] += val * env * note.amp;
        }
    }

    double peak = 0.0;
    for (double s : mix) peak = std::max(peak, std::fabs(s));
    const double norm = (peak > 1e-6) ? (0.76 / peak) : 1.0;

    const uint32_t dataBytes = totalSamples * sizeof(int16_t);
    const uint32_t riffSize = 36u + dataBytes;
    std::vector<uint8_t> wav(44u + dataBytes, 0);
    auto writeU32 = [&](size_t off, uint32_t v) {
        wav[off] = static_cast<uint8_t>(v & 0xFFu);
        wav[off + 1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
        wav[off + 2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
        wav[off + 3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
    };
    auto writeU16 = [&](size_t off, uint16_t v) {
        wav[off] = static_cast<uint8_t>(v & 0xFFu);
        wav[off + 1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    };

    wav[0] = 'R'; wav[1] = 'I'; wav[2] = 'F'; wav[3] = 'F';
    writeU32(4, riffSize);
    wav[8] = 'W'; wav[9] = 'A'; wav[10] = 'V'; wav[11] = 'E';
    wav[12] = 'f'; wav[13] = 'm'; wav[14] = 't'; wav[15] = ' ';
    writeU32(16, 16u);
    writeU16(20, 1u);
    writeU16(22, 1u);
    writeU32(24, kSampleRate);
    writeU32(28, kSampleRate * 2u);
    writeU16(32, 2u);
    writeU16(34, 16u);
    wav[36] = 'd'; wav[37] = 'a'; wav[38] = 't'; wav[39] = 'a';
    writeU32(40, dataBytes);

    auto* pcm = reinterpret_cast<int16_t*>(wav.data() + 44u);
    for (uint32_t i = 0; i < totalSamples; ++i) {
        const double clamped = std::clamp(mix[i] * norm, -1.0, 1.0);
        pcm[i] = static_cast<int16_t>(std::lround(clamped * 32767.0));
    }
    return wav;
}

inline const std::vector<uint8_t>& GetCachedBubbleCueWav(UiSoundCue cue) {
    // Pre-synthesized Option 1 Crisp Water-Drop Bubble cues (zero per-click allocation or trig math).
    static const std::vector<uint8_t> kStartWav = BuildBubbleCueWav({
        {440.0, 960.0, 0.082, 0.0, 1.0, 0.0035, 0.18, 0.06, 0.75}
    });
    static const std::vector<uint8_t> kStopWav = BuildBubbleCueWav({
        {820.0, 400.0, 0.090, 0.0, 0.92, 0.0040, 0.12, 0.03, 0.85}
    });
    static const std::vector<uint8_t> kPauseWav = BuildBubbleCueWav({
        {680.0, 480.0, 0.068, 0.0, 0.88, 0.0035, 0.12, 0.03, 0.85}
    });
    static const std::vector<uint8_t> kResumeWav = BuildBubbleCueWav({
        {520.0, 820.0, 0.068, 0.0, 0.92, 0.0035, 0.16, 0.05, 0.75}
    });
    static const std::vector<uint8_t> kMicMuteWav = BuildBubbleCueWav({
        {580.0, 390.0, 0.052, 0.0, 0.82, 0.0030, 0.10, 0.02, 0.85}
    });
    static const std::vector<uint8_t> kMicUnmuteWav = BuildBubbleCueWav({
        {420.0, 720.0, 0.052, 0.0, 0.86, 0.0030, 0.14, 0.04, 0.75}
    });
    static const std::vector<uint8_t> kTrimSavedWav = BuildBubbleCueWav({
        {500.0, 820.0, 0.066, 0.000, 0.86, 0.0035, 0.16, 0.04, 0.78},
        {740.0, 1180.0, 0.084, 0.050, 0.96, 0.0035, 0.20, 0.06, 0.74}
    });

    switch (cue) {
        case UiSoundCue::StartRec:  return kStartWav;
        case UiSoundCue::StopRec:   return kStopWav;
        case UiSoundCue::Pause:     return kPauseWav;
        case UiSoundCue::Resume:    return kResumeWav;
        case UiSoundCue::MicMute:   return kMicMuteWav;
        case UiSoundCue::MicUnmute: return kMicUnmuteWav;
        case UiSoundCue::TrimSaved: return kTrimSavedWav;
    }
    return kStartWav;
}

inline void PlayUiSoundCue(bool enabled, UiSoundCue cue, bool sync = false) noexcept {
    if (!enabled) return;
    const auto& wav = GetCachedBubbleCueWav(cue);
    if (wav.size() <= 44u) return;
    const DWORD flags = SND_MEMORY | SND_NODEFAULT | (sync ? SND_SYNC : SND_ASYNC);
    PlaySoundW(reinterpret_cast<LPCWSTR>(wav.data()), nullptr, flags);
}

inline bool CopyTextToClipboard(HWND hwnd, const std::wstring& text) noexcept {
    if (text.empty() || !OpenClipboard(hwnd)) return false;
    EmptyClipboard();
    const size_t bytes = (text.size() + 1u) * sizeof(wchar_t);
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!hMem) {
        CloseClipboard();
        return false;
    }
    if (void* ptr = GlobalLock(hMem)) {
        std::memcpy(ptr, text.c_str(), bytes);
        GlobalUnlock(hMem);
    }
    if (!SetClipboardData(CF_UNICODETEXT, hMem)) {
        GlobalFree(hMem);
        CloseClipboard();
        return false;
    }
    CloseClipboard();
    return true;
}

inline bool CopyFileToClipboard(HWND hwnd, const std::wstring& filePath) noexcept {
    if (filePath.empty() || !OpenClipboard(hwnd)) return false;
    EmptyClipboard();
    const size_t pathBytes = (filePath.size() + 2u) * sizeof(wchar_t);  // Double null-terminated
    const size_t totalBytes = sizeof(DROPFILES) + pathBytes;
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, totalBytes);
    if (!hMem) {
        CloseClipboard();
        return false;
    }
    if (auto* df = static_cast<DROPFILES*>(GlobalLock(hMem))) {
        df->pFiles = sizeof(DROPFILES);
        df->fWide = TRUE;
        auto* dst = reinterpret_cast<wchar_t*>(reinterpret_cast<uint8_t*>(df) + sizeof(DROPFILES));
        std::memcpy(dst, filePath.c_str(), filePath.size() * sizeof(wchar_t));
        GlobalUnlock(hMem);
    }
    if (!SetClipboardData(CF_HDROP, hMem)) {
        GlobalFree(hMem);
        CloseClipboard();
        return false;
    }
    CloseClipboard();
    return true;
}

inline void RevealFileInExplorer(const std::wstring& filePath) noexcept {
    if (filePath.empty()) return;
    const std::wstring args = L"/select,"" + filePath + L""";
    ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
}


inline void SetProcessEcoQos(bool enable) noexcept {
    // Windows 10 1709+ / Windows 11 EcoQoS: shifts idle tray process to efficiency cores & lower clock,
    // and restores full Normal QoS immediately on window restore or recording start.
    struct LocalPowerThrottlingState {
        ULONG Version;
        ULONG ControlMask;
        ULONG StateMask;
    };
    constexpr ULONG kVersion = 1;
    constexpr ULONG kExecSpeed = 0x1;
    LocalPowerThrottlingState state{};
    state.Version = kVersion;
    state.ControlMask = kExecSpeed;
    state.StateMask = enable ? kExecSpeed : 0u;
    using SetProcInfoFn = BOOL(WINAPI*)(HANDLE, PROCESS_INFORMATION_CLASS, LPVOID, DWORD);
    HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    if (k32) {
        if (auto fn = reinterpret_cast<SetProcInfoFn>(GetProcAddress(k32, "SetProcessInformation"))) {
            fn(GetCurrentProcess(), ProcessPowerThrottling, &state, sizeof(state));
        }
    }
    SetPriorityClass(GetCurrentProcess(), enable ? BELOW_NORMAL_PRIORITY_CLASS : NORMAL_PRIORITY_CLASS);
}

inline void TrimIdleWorkingSet() noexcept {
    SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));
}


inline std::wstring ReadTextFromClipboard(HWND hwnd) noexcept {
    if (!IsClipboardFormatAvailable(CF_UNICODETEXT) || !OpenClipboard(hwnd)) return {};
    std::wstring result;
    if (HANDLE hData = GetClipboardData(CF_UNICODETEXT)) {
        if (const auto* ptr = static_cast<const wchar_t*>(GlobalLock(hData))) {
            result = ptr;
            GlobalUnlock(hData);
        }
    }
    CloseClipboard();
    while (!result.empty() && (result.front() == L' ' || result.front() == L'\t' || result.front() == L'\r' || result.front() == L'\n')) {
        result.erase(result.begin());
    }
    while (!result.empty() && (result.back() == L' ' || result.back() == L'\t' || result.back() == L'\r' || result.back() == L'\n')) {
        result.pop_back();
    }
    return result;
}


struct StreamTestResult {
    bool reachable = false;
    bool speedTested = false;
    int latencyMs = 0;
    int uploadKbps = 0;
    std::wstring message;
};

inline StreamTestResult TestRtmpEndpointWinHttp(const std::wstring& host, uint16_t port, bool tls) noexcept {
    StreamTestResult res{};
    if (host.empty()) {
        res.message = L"Invalid server host.";
        return res;
    }
    const ULONGLONG t0 = GetTickCount64();
    HINTERNET hSession = WinHttpOpen(L"RecBai/2.8", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                     WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) {
        res.message = L"WinHTTP init failed.";
        return res;
    }
    WinHttpSetTimeouts(hSession, 3500, 3500, 3500, 3500);
    HINTERNET hConn = WinHttpConnect(hSession, host.c_str(), port, 0);
    if (!hConn) {
        WinHttpCloseHandle(hSession);
        res.message = L"Could not resolve server host.";
        return res;
    }
    HINTERNET hReq = WinHttpOpenRequest(hConn, L"HEAD", L"/", nullptr, WINHTTP_NO_REFERER,
                                        WINHTTP_DEFAULT_ACCEPT_TYPES,
                                        tls ? WINHTTP_FLAG_SECURE : 0u);
    if (hReq) {
        const BOOL ok = WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                           WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
        const DWORD err = ok ? ERROR_SUCCESS : GetLastError();
        res.latencyMs = static_cast<int>(std::max<ULONGLONG>(1, GetTickCount64() - t0));
        if (ok || err == ERROR_WINHTTP_INVALID_SERVER_RESPONSE || err == ERROR_WINHTTP_CONNECTION_ERROR) {
            res.reachable = true;
            wchar_t buf[96]{};
            std::swprintf(buf, 96, L"Server reachable (%d ms, %ls:%u)", res.latencyMs, tls ? L"TLS" : L"TCP", port);
            res.message = buf;
        } else {
            wchar_t buf[96]{};
            std::swprintf(buf, 96, L"Connection failed (WinHTTP %lu)", static_cast<unsigned long>(err));
            res.message = buf;
        }
        WinHttpCloseHandle(hReq);
    } else {
        res.message = L"Could not create test request.";
    }
    WinHttpCloseHandle(hConn);
    WinHttpCloseHandle(hSession);
    return res;
}


inline bool PickImageFileDialog(HWND owner, std::wstring& outPath) {
    Microsoft::WRL::ComPtr<IFileOpenDialog> dlg;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg))) || !dlg) {
        return false;
    }
    DWORD opts = 0;
    if (SUCCEEDED(dlg->GetOptions(&opts))) {
        dlg->SetOptions(opts | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST);
    }
    constexpr COMDLG_FILTERSPEC kFilters[] = {
        {L"Image Files (*.png;*.jpg;*.jpeg;*.bmp)", L"*.png;*.jpg;*.jpeg;*.bmp"},
        {L"All Files (*.*)", L"*.*"},
    };
    dlg->SetFileTypes(2, kFilters);
    dlg->SetFileTypeIndex(1);
    dlg->SetTitle(L"Select Custom BRB Privacy Image");
    if (FAILED(dlg->Show(owner))) {
        return false;
    }
    Microsoft::WRL::ComPtr<IShellItem> resItem;
    if (FAILED(dlg->GetResult(&resItem)) || !resItem) {
        return false;
    }
    PWSTR rawPath = nullptr;
    if (FAILED(resItem->GetDisplayName(SIGDN_FILESYSPATH, &rawPath)) || !rawPath) {
        return false;
    }
    outPath = rawPath;
    CoTaskMemFree(rawPath);
    return !outPath.empty();
}


// Measures sustained real-world upload bandwidth (in Kbps) using keep-alive HTTPS POSTs
// to Cloudflare's public speed-test endpoint, waiting for server acknowledgment on each chunk
// so local OS TCP send buffers never inflate the measurement.
inline bool MeasureUploadBandwidthKbps(const std::atomic<bool>& aliveFlag,
                                       int& outUploadKbps) noexcept {
    outUploadKbps = 0;
    HINTERNET hSession = WinHttpOpen(L"RecBai/2.13", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                     WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) return false;
    WinHttpSetTimeouts(hSession, 4000, 4000, 6000, 6000);

    HINTERNET hConn = WinHttpConnect(hSession, L"speed.cloudflare.com", INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!hConn) {
        WinHttpCloseHandle(hSession);
        return false;
    }

    // Incompressible pseudo-random payload so transparent proxy/ISP compression cannot skew results.
    constexpr DWORD kWarmupBytes = 128u * 1024u;
    constexpr DWORD kProbeBytes = 512u * 1024u;
    constexpr DWORD kChunkBytes = 64u * 1024u;
    std::vector<uint8_t> payload(kProbeBytes);
    uint32_t rng = 0x51A7C3E9u;
    for (size_t i = 0; i < payload.size(); ++i) {
        rng = rng * 1664525u + 1013904223u;
        payload[i] = static_cast<uint8_t>(rng >> 24);
    }

    auto sendPost = [&](DWORD totalBytes) -> bool {
        HINTERNET hReq = WinHttpOpenRequest(hConn, L"POST", L"/__up", nullptr,
                                            WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                            WINHTTP_FLAG_SECURE);
        if (!hReq) return false;
        const wchar_t* hdr = L"Content-Type: application/octet-stream\r\n";
        bool ok = WinHttpSendRequest(hReq, hdr, static_cast<DWORD>(-1),
                                     WINHTTP_NO_REQUEST_DATA, 0, totalBytes, 0) != FALSE;
        DWORD sent = 0;
        while (ok && sent < totalBytes) {
            if (!aliveFlag.load(std::memory_order_acquire)) {
                ok = false;
                break;
            }
            const DWORD toWrite = std::min(kChunkBytes, totalBytes - sent);
            DWORD written = 0;
            if (!WinHttpWriteData(hReq, payload.data() + sent, toWrite, &written) || written == 0) {
                ok = false;
                break;
            }
            sent += written;
        }
        if (ok) {
            ok = (WinHttpReceiveResponse(hReq, nullptr) != FALSE);
            if (ok) {
                DWORD status = 0;
                DWORD statusSz = sizeof(status);
                if (WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSz, WINHTTP_NO_HEADER_INDEX)) {
                    ok = (status >= 200 && status < 300);
                }
            }
        }
        WinHttpCloseHandle(hReq);
        return ok;
    };

    // 1. Warm-up POST (primes TLS session & TCP congestion window, discarded from speed average)
    if (!aliveFlag.load(std::memory_order_acquire) || !sendPost(kWarmupBytes)) {
        WinHttpCloseHandle(hConn);
        WinHttpCloseHandle(hSession);
        return false;
    }

    // 2. Sustained measurement window (~4.0 seconds or up to 16 MB uploaded)
    const ULONGLONG tStart = GetTickCount64();
    uint64_t totalSentBytes = 0;
    constexpr int kMaxProbes = 32;
    for (int i = 0; i < kMaxProbes; ++i) {
        if (!aliveFlag.load(std::memory_order_acquire)) break;
        if (!sendPost(kProbeBytes)) break;
        totalSentBytes += kProbeBytes;
        const ULONGLONG elapsedMs = GetTickCount64() - tStart;
        if (elapsedMs >= 4000ULL) break;
    }
    const ULONGLONG totalMs = std::max<ULONGLONG>(1ULL, GetTickCount64() - tStart);

    WinHttpCloseHandle(hConn);
    WinHttpCloseHandle(hSession);

    if (totalSentBytes == 0) return false;
    // bytes * 8 bits / ms == Kbps
    const double kbps = (static_cast<double>(totalSentBytes) * 8.0) / static_cast<double>(totalMs);
    outUploadKbps = static_cast<int>(std::clamp(kbps, 250.0, 200000.0));
    return true;
}

}  // namespace fr::ui
