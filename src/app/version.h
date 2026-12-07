#pragma once

#ifndef RECBAI_VERSION
#define RECBAI_VERSION "1.0.52"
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
    L"v1.0.52 (Latest)\n"
    L"\u2022 Fixed auto-stop telemetry summary overwrite, owned window shutdown order, async NVENC Optimus surface reset race, and Quick-Trim error cleanup.\n"
    L"\u2022 Routed all capture and D3D11 errors to recbai.log, enabled mid-stream update abort, and removed unused dead code across encoders and muxer.\n\n"
    L"v1.0.51\n"
    L"\u2022 Added Auto-Naming by Active Game or Window, Lossless Quick-Trim (FFmpeg stream copy), and native Windows 11 WGC frame-rate pacing.\n\n"
    L"v1.0.50\n"
    L"\u2022 Removed the Replay and Clip Key controls from the More panel and expanded What's New to 5 updates.\n\n"
    L"v1.0.49\n"
    L"\u2022 Optimized audio latency and A/V sync for rhythm games like Geometry Dash (10 ms WASAPI + hardware QPC timestamps).\n\n"
    L"v1.0.48\n"
    L"\u2022 Removed the Windows yellow capture border during recording and shrunk the top-right Status Overlay to a compact 98\u00D722 px pill.";

}  // namespace fr
