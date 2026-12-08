#pragma once

#ifndef RECBAI_VERSION
#define RECBAI_VERSION "1.0.57"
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
    L"v1.0.57 (Latest)\n"
    L"\u2022 Deferred the post-recording Review & Trim popup so it never interrupts active games and automatically opens as soon as you switch back to RecBai.\n\n"
    L"v1.0.56\n"
    L"\u2022 Added short duration-probe retries when opening Review & Trim immediately after stopping a recording.\n\n"
    L"v1.0.55\n"
    L"\u2022 Added Post-Recording Review & Trim Studio (toggleable in More) with live frame-scrubbing preview, inline file rename, custom Start/End timestamp inputs, replace-original lossless trim, and quick Copy/Delete buttons.\n\n"
    L"v1.0.54\n"
    L"\u2022 Added DXGI shared-handle Optimus GPU transfer, WGC dirty-region skipping, zero-allocation SPSC buffer recycling, cached D3D11 input views, NVENC SDK 13.0 headers, and Per-Game Auto-Profiles.\n\n"
    L"v1.0.53\n"
    L"\u2022 Fixed In-Game Status Overlay capture exclusion by applying WDA_EXCLUDEFROMCAPTURE after window creation and re-verifying it when shown.";

}  // namespace fr
