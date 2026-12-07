#pragma once

#ifndef RECBAI_VERSION
#define RECBAI_VERSION "1.0.50"
#endif

#ifndef RECBAI_GITHUB_REPO
#define RECBAI_GITHUB_REPO ""
#endif

namespace fr {

inline constexpr const char* kAppVersion = RECBAI_VERSION;
inline constexpr const char* kGithubRepo = RECBAI_GITHUB_REPO;

// Update this list on every patch/release (keep the 5 most recent updates).
// Shown automatically once after updating and anytime via Logo -> About -> What's New.
inline constexpr const wchar_t* kWhatsNewNotes =
    L"v1.0.50 (Latest)\n"
    L"\u2022 Removed the Replay and Clip Key controls from the More panel for a cleaner layout.\n"
    L"\u2022 Expanded What's New to show the 5 most recent updates.\n\n"
    L"v1.0.49\n"
    L"\u2022 Optimized audio latency and A/V sync for rhythm games like Geometry Dash (10 ms WASAPI, hardware QPC timestamps, and tight drift lock).\n\n"
    L"v1.0.48\n"
    L"\u2022 Removed the Windows yellow capture border during recording and shrunk the top-right Status Overlay to a compact 98\u00D722 px pill.\n\n"
    L"v1.0.47\n"
    L"\u2022 Fixed async NVENC input resource lifetime, added a 2-slot Optimus upload ring, and improved multi-monitor overlay placement.\n\n"
    L"v1.0.46\n"
    L"\u2022 Added Dual-Monitor Display Picker, Per-App Game Audio Only (WASAPI Process Loopback), In-Game Status Overlay, and 2-slot Async NVENC ring.";

}  // namespace fr
