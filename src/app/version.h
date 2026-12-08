#pragma once

#ifndef RECBAI_VERSION
#define RECBAI_VERSION "1.0.58"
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
    L"v1.0.58 (Latest)\n"
    L"\u2022 Removed the Copy button, Per-Game Auto-Profiles, and Save Game Profile controls along with their related backend code and tightened the More panel height.\n\n"
    L"v1.0.57\n"
    L"\u2022 Deferred the post-recording Review & Trim popup so it never interrupts active games and automatically opens as soon as you switch back to RecBai.\n\n"
    L"v1.0.56\n"
    L"\u2022 Added short duration-probe retries when opening Review & Trim immediately after stopping a recording.\n\n"
    L"v1.0.55\n"
    L"\u2022 Added Post-Recording Review & Trim Studio (toggleable in More) with live frame-scrubbing preview, inline file rename, custom Start/End timestamp inputs, replace-original lossless trim, and Delete.\n\n"
    L"v1.0.54\n"
    L"\u2022 Added DXGI shared-handle Optimus GPU transfer, WGC dirty-region skipping, zero-allocation SPSC buffer recycling, cached D3D11 input views, and NVENC SDK 13.0 headers.";

}  // namespace fr
