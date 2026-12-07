#pragma once

#ifndef RECBAI_VERSION
#define RECBAI_VERSION "1.0.42"
#endif

#ifndef RECBAI_GITHUB_REPO
#define RECBAI_GITHUB_REPO ""
#endif

namespace fr {

inline constexpr const char* kAppVersion = RECBAI_VERSION;
inline constexpr const char* kGithubRepo = RECBAI_GITHUB_REPO;

// Update this list on every patch/release. Shown automatically once after updating
// and anytime via Logo -> About -> What's New.
inline constexpr const wchar_t* kWhatsNewNotes =
    L"v1.0.42 (Latest)\n"
    L"\u2022 Added built-in What's New popup that shows automatically after each update (also available via Logo \u2192 What's New).\n"
    L"\u2022 Updated in-app descriptions, README, CHANGELOG, and GitHub release metadata.\n\n"
    L"v1.0.40 \u2013 v1.0.41 (NVIDIA & AMD High-FPS Upgrade)\n"
    L"\u2022 Added 144 FPS and 165 FPS recording options with adaptive low-latency encoder tuning.\n"
    L"\u2022 Upgraded NVIDIA NVENC: full AV1 support (RTX 40/50), pipelined 2-slot Optimus cross-GPU staging, single-pass CQP, and zero CUDA lookahead overhead.\n"
    L"\u2022 Upgraded AMD AMF: adaptive 120\u2013165 FPS speed presets, full AV1 support (RX 7000/9000), and 8-surface DX11 ring pool.\n\n"
    L"v1.0.36 \u2013 v1.0.39 (Stability, Dual-Monitor & UI Polish)\n"
    L"\u2022 Fixed F12 Pause hotkey reliability using MOD_NOREPEAT and a low-level keyboard hook fallback.\n"
    L"\u2022 Fixed Windows 11 rounded-corner border artifacts using native DWM borders and added a header Update button.\n"
    L"\u2022 Fixed NVIDIA Optimus cross-GPU crash on Stop and added full Per-Monitor DPI v2 scaling for dual-monitor dragging.";

}  // namespace fr
