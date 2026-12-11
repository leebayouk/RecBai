#pragma once

#ifndef RECBAI_VERSION
#define RECBAI_VERSION "2.1.6"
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
    L"v2.1.6 (Latest)\n"
    L"\u2022 Fixed Window Mode capture for Discord, browsers, and maximized/fullscreen apps by always attempting WGC window capture first and using DWMWA_EXTENDED_FRAME_BOUNDS to avoid misclassifying maximized windows as borderless fullscreen.\n"
    L"\u2022 Added live GPU window cropping in ColorConverter when Window Mode falls back to monitor capture (e.g. elevated Discord or anti-cheat windows), plus non-blocking ShowWindowAsync restore for minimized windows.\n\n"
    L"v2.1.5\n"
    L"\u2022 Fixed downscale vertex-shader constant buffer binding, muxer packet buffer ring safety, NVENC 30-60 FPS B-frame flush order, mic resampler startup race, and Active Game Live Preview tracking.\n\n"
    L"v2.1.4\n"
    L"\u2022 Added hardware presentation timestamps, NVENC 30-60 FPS B-frames, D3D11 sharpened downscale, hidden-tray VRAM trimming, event-driven game hooks, and MSVC Release LTO.\n\n"
    L"v2.1.3\n"
    L"\u2022 Hid RecBai's UI from Active Game & Window capture and Live Preview using WDA_EXCLUDEFROMCAPTURE across the main window and owned popups.\n\n"
    L"v2.1.2\n"
    L"\u2022 Fixed Window Mode recording & Live Preview failing with CreateForWindow 0x80070057 on Valorant and anti-cheat games via automatic DXGI/WGC monitor fallback.";

}  // namespace fr
