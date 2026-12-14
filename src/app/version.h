#pragma once

#ifndef RECBAI_VERSION
#define RECBAI_VERSION "2.2.1"
#endif

#ifndef RECBAI_GITHUB_REPO
#define RECBAI_GITHUB_REPO ""
#endif

namespace fr {

inline constexpr const char* kAppVersion = RECBAI_VERSION;
inline constexpr const char* kGithubRepo = RECBAI_GITHUB_REPO;

// Update this list on every patch/release (keep the 5 most recent updates).
// Shown automatically once after updating and anytime via Version Pill or Settings.
inline constexpr const wchar_t* kWhatsNewNotes =
    L"v2.2.1 (Latest)\n"
    L"\u2022 Hardened v2.2.0 build & runtime stability: added missing theme::LerpColor and WASAPI <mmreg.h> float GUID support, made Trim Studio audio playback/playhead fully thread-safe with early end-of-range demux stop and surround-safe channel mapping.\n"
    L"\u2022 Eliminated Clips smooth-scroll overflow & hit-test bleed via Direct2D axis-aligned clipping, cached rounded thumbnail geometry (zero per-frame COM allocations), synced smooth scrollbar motion, and tightened the 840px Clips toolbar layout.\n\n"
    L"v2.2.0\n"
    L"\u2022 Direct2D Status Overlay & 4-corner picker, Trim Studio sequential ~30 FPS video + WASAPI audio playback, persistent Clips thumbnail cache, sorting, bulk delete, and 60 FPS UI animations.\n\n"
    L"v2.1.9\n"
    L"\u2022 Auto-disabled the AV1 codec button when the active GPU does not support hardware AV1 encoding.\n\n"
    L"v2.1.8\n"
    L"\u2022 Fixed 0xC0000005 access violation crash in WgcCapture::AcquireFrame caused by reading SystemRelativeTime() from a moved-from frame handle.\n\n"
    L"v2.1.7\n"
    L"\u2022 Initialized WinRT on the UI thread, isolated WGC Live Preview onto its own D3D11 device, switched D2dRenderer to multi-threaded D2D1, and added crash logging.";

}  // namespace fr
