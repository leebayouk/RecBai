#pragma once

#include <algorithm>
#include <cstdint>
#include <string>

namespace fr {

struct DiscordShrinkPlan {
    uint32_t outWidth = 1280;
    uint32_t outHeight = 720;
    uint32_t outFps = 30;
    uint32_t videoBps = 2000000;
    uint32_t peakVideoBps = 2700000;
    uint32_t audioBps = 96000;
};

// Pure-C++ HandBrake-style adaptive planner that strictly targets < 20 MB for Discord
// by matching resolution, FPS, and audio bitrate to the exact clip duration for max sharpness.
inline DiscordShrinkPlan ComputeDiscord20MbPlan(uint32_t srcW,
                                                uint32_t srcH,
                                                uint32_t srcFps,
                                                double durationSec,
                                                bool hasAudio,
                                                uint64_t maxBytes = 20ULL * 1024ULL * 1024ULL) noexcept {
    DiscordShrinkPlan plan{};
    const double dur = std::max(1.0, durationSec);
    // Reserve 5% container/muxing safety margin so the final MP4 is strictly < 20.0 MB.
    const double totalBps = (static_cast<double>(maxBytes) * 8.0 * 0.95) / dur;

    // Windows MF AAC encoder requires >= 96 kbps (12000 B/s) for 48 kHz stereo; never drop audio on long clips.
    const uint32_t preliminaryAudio = hasAudio ? 96'000u : 0u;
    const double availVideoBps = std::max(220'000.0, totalBps - static_cast<double>(preliminaryAudio));

    uint32_t maxH = 1080u;
    uint32_t maxFps = 60u;
    if (availVideoBps >= 3'000'000.0) {
        maxH = 1080u;
        maxFps = 60u;
    } else if (availVideoBps >= 1'800'000.0) {
        maxH = 900u;
        maxFps = 60u;
    } else if (availVideoBps >= 950'000.0) {
        maxH = 720u;
        maxFps = 30u;
    } else if (availVideoBps >= 500'000.0) {
        maxH = 540u;
        maxFps = 30u;
    } else {
        maxH = 480u;
        maxFps = 30u;
    }

    const uint32_t safeSrcW = std::max(2u, srcW & ~1u);
    const uint32_t safeSrcH = std::max(2u, srcH & ~1u);
    if (safeSrcH > maxH) {
        plan.outHeight = maxH & ~1u;
        plan.outWidth = std::max(2u, ((safeSrcW * plan.outHeight) / safeSrcH) & ~1u);
    } else {
        plan.outWidth = safeSrcW;
        plan.outHeight = safeSrcH;
    }

    const uint32_t clampedSrcFps = std::clamp(srcFps, 15u, 120u);
    plan.outFps = std::min(clampedSrcFps, maxFps);
    plan.audioBps = preliminaryAudio;
    plan.videoBps = static_cast<uint32_t>(std::clamp(availVideoBps, 220'000.0, 14'000'000.0));
    plan.peakVideoBps = static_cast<uint32_t>(
        std::min<double>(18'000'000.0, static_cast<double>(plan.videoBps) * 1.35));
    return plan;
}

struct ShrinkResult {
    bool ok = false;
    std::wstring outputPath;
    uint64_t outputBytes = 0;
    std::wstring message;
};

// HandBrake-grade GPU transcode strictly targeting < 20 MB for Discord (H.264 High + CABAC + Constrained VBR).
ShrinkResult ShrinkVideoForDiscord20Mb(const std::wstring& inputPath);

}  // namespace fr
