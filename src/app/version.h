#pragma once

#ifndef RECBAI_VERSION
#define RECBAI_VERSION "2.1.5"
#endif

#ifndef RECBAI_GITHUB_REPO
#define RECBAI_GITHUB_REPO ""
#endif

namespace fr {

inline constexpr const char* kAppVersion = RECBAI_VERSION;
inline constexpr const char* kGithubRepo = RECBAI_GITHUB_REPO;

// Update this list on every patch/release (keep the 5 most recent updates).
// Shown automatically once after updating and anytime via Version Pill or Settings.
inline constexpr const wchar_t* kWhatsNewNotes =
    L"v2.1.5 (Latest)\n"
    L"\u2022 Critical Capture & Encoding Fixes: Fixed vertex-shader constant buffer binding on sharpened downscale, replaced single reusable FFmpeg buffer with a writable 8-slot pool, and fixed NVENC 30-60 FPS B-frame reordering, 4-slot ring, and EOS flush order.\n"
    L"\u2022 Stability & UI Polish: Fixed mic resampler startup race, Active Game Live Preview game-switch/close tracking, hidden-tray timer CPU work, Trim Studio device-loss redraw, cancellable waveform loading, and popup hover-leave states.\n\n"
    L"v2.1.4\n"
    L"\u2022 Added hardware presentation timestamps, NVENC 30-60 FPS B-frames, D3D11 sharpened downscale, hidden-tray VRAM trimming, event-driven game hooks, and MSVC Release LTO.\n\n"
    L"v2.1.3\n"
    L"\u2022 Hid RecBai's UI from Active Game & Window capture and Live Preview using WDA_EXCLUDEFROMCAPTURE across the main window and owned popups.\n\n"
    L"v2.1.2\n"
    L"\u2022 Fixed Window Mode recording & Live Preview failing with CreateForWindow 0x80070057 on Valorant and anti-cheat games via automatic DXGI/WGC monitor fallback.\n\n"
    L"v2.1.1\n"
    L"\u2022 Fixed Game & Window detection for Valorant and fullscreen/minimized games, added per-monitor DXGI output routing, and live detected-game status.";

}  // namespace fr
