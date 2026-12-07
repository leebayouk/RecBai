#pragma once

#ifndef RECBAI_VERSION
#define RECBAI_VERSION "1.0.47"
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
    L"v1.0.47 (Latest)\n"
    L"\u2022 Fixed async NVENC input resource lifetime and added a 2-slot Optimus upload texture ring.\n"
    L"\u2022 Fixed Replay clip saving shutdown safety, enabled Copy during Replay mode, and cleaned up stop status text.\n"
    L"\u2022 Fixed In-Game Status Overlay corner rendering, multi-monitor placement, and older Windows SDK build compatibility.\n\n"
    L"v1.0.46\n"
    L"\u2022 Added Instant Replay Buffer (15s/30s/60s), Dual-Monitor Display Picker, Per-App Game Audio Only, Status Overlay, and Async NVENC ring.";

}  // namespace fr
