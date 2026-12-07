#pragma once

#ifndef RECBAI_VERSION
#define RECBAI_VERSION "1.0.54"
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
    L"v1.0.54 (Latest)\n"
    L"\u2022 Added DXGI shared-handle Optimus GPU transfer, WGC dirty-region skipping, zero-allocation SPSC buffer recycling, cached D3D11 input views, and NVENC SDK 13.0 headers.\n"
    L"\u2022 Added Per-Game Auto-Profiles (save/auto-apply per-exe FPS, Quality, Codec, Size, and Auto-Stop) and removed Game Audio Only and Start with Windows.\n\n"
    L"v1.0.53\n"
    L"\u2022 Fixed In-Game Status Overlay capture exclusion by applying WDA_EXCLUDEFROMCAPTURE after window creation and re-verifying it when shown.\n\n"
    L"v1.0.52\n"
    L"\u2022 Fixed auto-stop telemetry summary overwrite, owned window shutdown order, async NVENC Optimus surface reset race, and Quick-Trim error cleanup.\n\n"
    L"v1.0.51\n"
    L"\u2022 Added Auto-Naming by Active Game or Window, Lossless Quick-Trim (FFmpeg stream copy), and native Windows 11 WGC frame-rate pacing.\n\n"
    L"v1.0.50\n"
    L"\u2022 Removed the Replay and Clip Key controls from the More panel and expanded What's New to 5 updates.";

}  // namespace fr
