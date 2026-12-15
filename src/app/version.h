#pragma once

#ifndef RECBAI_VERSION
#define RECBAI_VERSION "2.2.2"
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
    L"v2.2.2 (Latest)\n"
    L"\u2022 Fixed headphone microphone buzzing/hum in recordings: added an 85 Hz Butterworth high-pass filter, 60 Hz & 120 Hz mains hum notch filters, always-on DC offset removal, per-sample smoothed noise gate/AGC, underrun-safe mic FIFO decay, and a 20 ms device-aligned WASAPI mic buffer.\n\n"
    L"v2.2.1\n"
    L"\u2022 Hardened v2.2.0 build & runtime stability, Trim Studio audio/playhead thread safety, Clips smooth-scroll clipping, and cached thumbnail geometry.\n\n"
    L"v2.2.0\n"
    L"\u2022 Direct2D Status Overlay & 4-corner picker, Trim Studio sequential ~30 FPS video + WASAPI audio playback, persistent Clips thumbnail cache, sorting, bulk delete, and 60 FPS UI animations.\n\n"
    L"v2.1.9\n"
    L"\u2022 Auto-disabled the AV1 codec button when the active GPU does not support hardware AV1 encoding.\n\n"
    L"v2.1.8\n"
    L"\u2022 Fixed 0xC0000005 access violation crash in WgcCapture::AcquireFrame caused by reading SystemRelativeTime() from a moved-from frame handle.";

}  // namespace fr
