#pragma once

#ifndef RECBAI_VERSION
#define RECBAI_VERSION "2.1.3"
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
    L"v2.1.3 (Latest)\n"
    L"\u2022 Hid RecBai's UI from Active Game & Window capture and Live Preview using WDA_EXCLUDEFROMCAPTURE across the main window and owned popups, eliminating the hall-of-mirrors overlay over games.\n"
    L"\u2022 Upgraded Active Game Live Preview to capture windowed games directly via WGC (with automatic monitor fallback and 1-second live game tracking).\n\n"
    L"v2.1.2\n"
    L"\u2022 Fixed Window Mode recording & Live Preview failing with CreateForWindow 0x80070057 on Valorant and anti-cheat games via automatic DXGI/WGC monitor fallback.\n\n"
    L"v2.1.1\n"
    L"\u2022 Fixed Game & Window detection for Valorant and fullscreen/minimized games, added per-monitor DXGI output routing, and live detected-game status.\n\n"
    L"v2.1.0\n"
    L"\u2022 Rebuilt Review & Trim Studio, About, and What's New in Direct2D with dual-thumb timeline, audio waveform, 15 FPS playback, Clips thumbnails/search, cross-GPU preview, folder picker, tunable Clean Mic + Boost, and keyboard nav.\n\n"
    L"v2.0.0\n"
    L"\u2022 Rebuilt the main interface in Pure Win32 + Direct2D 1.1 / Direct3D 11 + DirectWrite with Fluent Dark Mica Alt styling and Left Navigation Sidebar.";

}  // namespace fr
