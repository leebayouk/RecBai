#pragma once

#ifndef RECBAI_VERSION
#define RECBAI_VERSION "2.1.8"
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
    L"v2.1.8 (Latest)\n"
    L"\u2022 Fixed 0xC0000005 access violation crash in WgcCapture::AcquireFrame caused by reading SystemRelativeTime() from a moved-from frame handle (latest instead of currentFrame_), fixing instant auto-close in Window Mode recording and Live Preview.\n\n"
    L"v2.1.7\n"
    L"\u2022 Initialized WinRT on the UI thread, isolated WGC Live Preview onto its own D3D11 device with keyed-mutex transfer, switched D2dRenderer to multi-threaded D2D1, and added crash logging.\n\n"
    L"v2.1.6\n"
    L"\u2022 Fixed Window Mode capture for Discord, browsers, and maximized apps with WGC priority and live GPU window cropping on monitor fallback.\n\n"
    L"v2.1.5\n"
    L"\u2022 Fixed downscale vertex-shader constant buffer binding, muxer packet buffer ring safety, NVENC 30-60 FPS B-frame flush order, mic resampler startup race, and Active Game Live Preview tracking.\n\n"
    L"v2.1.4\n"
    L"\u2022 Added hardware presentation timestamps, NVENC 30-60 FPS B-frames, D3D11 sharpened downscale, hidden-tray VRAM trimming, event-driven game hooks, and MSVC Release LTO.";

}  // namespace fr
