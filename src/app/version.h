#pragma once

#ifndef RECBAI_VERSION
#define RECBAI_VERSION "1.0.48"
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
    L"v1.0.48 (Latest)\n"
    L"\u2022 Removed the Windows yellow capture border during recording (uses borderless DXGI for fullscreen/borderless games and Windows 10, and requests Borderless WGC access on Windows 11).\n"
    L"\u2022 Made the top-right In-Game Status Overlay smaller and more compact (98\u00D722 px).\n\n"
    L"v1.0.47\n"
    L"\u2022 Fixed async NVENC input resource lifetime, added 2-slot Optimus upload ring, and fixed Replay clip shutdown safety.";

}  // namespace fr
