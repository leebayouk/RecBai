#pragma once

#ifndef RECBAI_VERSION
#define RECBAI_VERSION "1.0.44"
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
    L"v1.0.44 (Latest)\n"
    L"\u2022 Removed the unused 10-Bit HEVC and Split Audio (MKV) checkboxes from the More panel for a cleaner, more compact layout.\n\n"
    L"v1.0.43\n"
    L"\u2022 Added a mini download progress bar beside the Update button in the header while updating.\n"
    L"\u2022 Updated What's New to show only the 2 most recent updates so text never clips.\n"
    L"\u2022 Restored the app preview screenshot in README.md.";

}  // namespace fr
