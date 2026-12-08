#pragma once

#ifndef RECBAI_VERSION
#define RECBAI_VERSION "2.0.0"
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
    L"v2.0.0 (Latest)\n"
    L"\u2022 Rebuilt the main UI in Pure Win32 + Direct2D 1.1 / Direct3D 11 + DirectWrite with Fluent Dark Mica Alt styling, custom vector icons, smooth sliders, segmented LED VU meters, and borderless Direct2D dropdown menus.\n"
    L"\u2022 Added Left Navigation Sidebar (Record, Clips Library, Settings), on-demand zero-copy 15 FPS Live Confidence Preview (off by default, auto-pauses during recording), and resizable 920x612 studio layout.\n\n"
    L"v1.0.59\n"
    L"\u2022 Hardened Optimus shared-handle mutex synchronization, Unicode path handling in Quick-Trim, high-FPS (165 FPS) preview scrubbing, DXGI capture recreation, FFmpeg allocation guards, and a 2 MB recbai.log cap.\n\n"
    L"v1.0.58\n"
    L"\u2022 Removed the Copy button, Per-Game Auto-Profiles, and Save Game Profile controls along with their related backend code.\n\n"
    L"v1.0.57\n"
    L"\u2022 Deferred the post-recording Review & Trim popup so it never interrupts active games and opens automatically when you switch back to RecBai.\n\n"
    L"v1.0.55\n"
    L"\u2022 Added Post-Recording Review & Trim Studio with live frame-scrubbing preview, inline file rename, custom Start/End timestamp inputs, replace-original lossless trim, and Delete.";

}  // namespace fr
