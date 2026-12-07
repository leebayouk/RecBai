#pragma once

#ifndef RECBAI_VERSION
#define RECBAI_VERSION "1.0.49"
#endif

#ifndef RECBAI_GITHUB_REPO
#define RECBAI_GITHUB_REPO ""
#endif

namespace fr {

inline constexpr const char* kAppVersion = RECBAI_VERSION;
inline constexpr const char* kGithubRepo = RECBAI_GITHUB_REPO;

// Update this list on every patch/release (keep only the 2 most recent updates so it fits cleanly).
// Shown automatically once after updating and anytime via Logo -> About -> What's New.
inline constexpr const wchar_t* kWhatsNewNotes =
    L"v1.0.49 (Latest)\n"
    L"\u2022 Optimized audio latency and A/V sync for rhythm games like Geometry Dash (hardware QPC audio timestamps, 10 ms WASAPI buffer, sub-millisecond start alignment, and bidirectional drift lock).\n\n"
    L"v1.0.48\n"
    L"\u2022 Removed the Windows yellow capture border during recording and shrunk the top-right In-Game Status Overlay to a compact 98\u00D722 px pill.";

}  // namespace fr
