#pragma once

#ifndef RECBAI_VERSION
#define RECBAI_VERSION "2.1.0"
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
    L"v2.1.0 (Latest)\n"
    L"\u2022 Direct2D Review & Trim Studio: Dual-thumb Start/End range timeline, async audio amplitude waveform, 15 FPS in-window playback, and inline rename.\n"
    L"\u2022 Clips Library & Studio Upgrades: Async 16:9 clip thumbnails with duration badges, live search filter, cross-GPU multi-monitor Live Preview, native folder picker, tunable Clean Mic (Off/Light/Strong) + +6/+12 dB Boost, and full keyboard navigation (Ctrl+1/2/3, Tab, Space, Arrows).\n\n"
    L"v2.0.0\n"
    L"\u2022 Rebuilt the main interface in Pure Win32 + Direct2D 1.1 / Direct3D 11 + DirectWrite with Fluent Dark Mica Alt styling, Left Navigation Sidebar, and on-demand Live Confidence Preview.\n\n"
    L"v1.0.59\n"
    L"\u2022 Hardened Optimus shared-handle mutex sync, Unicode Quick-Trim paths, 165 FPS scrubbing, DXGI recovery, FFmpeg allocation guards, and a 2 MB recbai.log cap.\n\n"
    L"v1.0.58\n"
    L"\u2022 Streamlined the UI and settings by removing unused profile and clipboard controls.\n\n"
    L"v1.0.57\n"
    L"\u2022 Deferred the post-recording Review & Trim popup so it never interrupts active games.";

}  // namespace fr
