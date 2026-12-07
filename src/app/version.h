#pragma once

#ifndef RECBAI_VERSION
#define RECBAI_VERSION "1.0.45"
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
    L"v1.0.45 (Latest)\n"
    L"\u2022 Auto-sized the What's New window height to fit the patch notes cleanly with no wasted empty space.\n\n"
    L"v1.0.44\n"
    L"\u2022 Removed the unused 10-Bit HEVC and Split Audio (MKV) checkboxes from the More panel for a cleaner, more compact layout.";

}  // namespace fr
