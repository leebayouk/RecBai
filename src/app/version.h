#pragma once

#ifndef RECBAI_VERSION
#define RECBAI_VERSION "2.1.1"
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
    L"v2.1.1 (Latest)\n"
    L"\u2022 Fixed Game & Window detection for anti-cheat and fullscreen games (including Valorant): detects Alt-Tabbed/minimized games, trailing-space titles, hidden-owner windows, and Vanguard-protected processes.\n"
    L"\u2022 Added multi-monitor DXGI output switching, WGC anti-cheat fallback with cooldown, live detected-game status in Active Game mode, and accurate auto-naming when clicking Start Recording.\n\n"
    L"v2.1.0\n"
    L"\u2022 Rebuilt Review & Trim Studio, About, and What's New in Direct2D with a dual-thumb timeline, audio waveform, 15 FPS playback, Clips thumbnails/search, cross-GPU preview, folder picker, tunable Clean Mic + Boost, and keyboard nav.\n\n"
    L"v2.0.0\n"
    L"\u2022 Rebuilt the main interface in Pure Win32 + Direct2D 1.1 / Direct3D 11 + DirectWrite with Fluent Dark Mica Alt styling and Left Navigation Sidebar.\n\n"
    L"v1.0.59\n"
    L"\u2022 Hardened Optimus shared-handle mutex sync, Unicode Quick-Trim paths, 165 FPS scrubbing, DXGI recovery, FFmpeg allocation guards, and a 2 MB recbai.log cap.\n\n"
    L"v1.0.58\n"
    L"\u2022 Streamlined the UI and settings by removing unused profile and clipboard controls.";

}  // namespace fr
