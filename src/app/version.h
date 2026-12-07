#pragma once

#ifndef RECBAI_VERSION
#define RECBAI_VERSION "1.0.43"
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
    L"v1.0.43 (Latest)\n"
    L"\u2022 Added a mini download progress bar beside the Update button in the header while updating.\n"
    L"\u2022 Updated What's New to show only the 2 most recent updates so text never clips.\n"
    L"\u2022 Restored the app preview screenshot in README.md.\n\n"
    L"v1.0.42\n"
    L"\u2022 Added the built-in What's New popup that opens once after each update (reopen via Logo \u2192 What's New).\n"
    L"\u2022 Updated in-app About descriptions, README, CHANGELOG, and GitHub release metadata.";

}  // namespace fr
