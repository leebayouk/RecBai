#pragma once

#ifndef RECBAI_VERSION
#define RECBAI_VERSION "2.1.2"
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
    L"v2.1.2 (Latest)\n"
    L"\u2022 Fixed Window Mode recording & Live Preview failing with CreateForWindow 0x80070057 on anti-cheat/protected games like Valorant: automatically falls back to DXGI Desktop Duplication (or WGC Monitor Capture) on the target game's display adapter and monitor.\n"
    L"\u2022 Removed the UIPI restore abort for minimized elevated games in Window Mode and canonicalized root HWNDs via GetAncestor(GA_ROOT).\n\n"
    L"v2.1.1\n"
    L"\u2022 Fixed Game & Window detection for Valorant and fullscreen/minimized games, added per-monitor DXGI output routing, WGC anti-cheat cooldown, and live detected-game status.\n\n"
    L"v2.1.0\n"
    L"\u2022 Rebuilt Review & Trim Studio, About, and What's New in Direct2D with dual-thumb timeline, audio waveform, 15 FPS playback, Clips thumbnails/search, cross-GPU preview, folder picker, tunable Clean Mic + Boost, and keyboard nav.\n\n"
    L"v2.0.0\n"
    L"\u2022 Rebuilt the main interface in Pure Win32 + Direct2D 1.1 / Direct3D 11 + DirectWrite with Fluent Dark Mica Alt styling and Left Navigation Sidebar.\n\n"
    L"v1.0.59\n"
    L"\u2022 Hardened Optimus shared-handle mutex sync, Unicode Quick-Trim paths, 165 FPS scrubbing, DXGI recovery, FFmpeg allocation guards, and a 2 MB recbai.log cap.";

}  // namespace fr
