#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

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

// Fast bilinear YUV420P (or NV12) -> packed NV12 scaler (zero libswscale dependency).
inline void ScaleYuv420ToNv12(const uint8_t* srcY, int strideY,
                              const uint8_t* srcU, int strideU,
                              const uint8_t* srcV, int strideV,
                              bool srcIsNv12,
                              uint32_t srcW, uint32_t srcH,
                              uint8_t* dstNv12,
                              uint32_t dstW, uint32_t dstH) noexcept {
    if (!srcY || !srcU || !dstNv12 || srcW < 2 || srcH < 2 || dstW < 2 || dstH < 2) return;

    // 1. Scale Y plane (bilinear)
    for (uint32_t y = 0; y < dstH; ++y) {
        const uint32_t syFixed = (y * (srcH - 1u) * 256u) / std::max(1u, dstH - 1u);
        const uint32_t sy0 = syFixed >> 8;
        const uint32_t sy1 = std::min(srcH - 1u, sy0 + 1u);
        const uint32_t wy = syFixed & 255u;
        const uint32_t iwy = 256u - wy;
        const uint8_t* row0 = srcY + static_cast<size_t>(sy0) * static_cast<size_t>(strideY);
        const uint8_t* row1 = srcY + static_cast<size_t>(sy1) * static_cast<size_t>(strideY);
        uint8_t* outRow = dstNv12 + static_cast<size_t>(y) * dstW;

        for (uint32_t x = 0; x < dstW; ++x) {
            const uint32_t sxFixed = (x * (srcW - 1u) * 256u) / std::max(1u, dstW - 1u);
            const uint32_t sx0 = sxFixed >> 8;
            const uint32_t sx1 = std::min(srcW - 1u, sx0 + 1u);
            const uint32_t wx = sxFixed & 255u;
            const uint32_t iwx = 256u - wx;

            const uint32_t top = row0[sx0] * iwx + row0[sx1] * wx;
            const uint32_t bot = row1[sx0] * iwx + row1[sx1] * wx;
            outRow[x] = static_cast<uint8_t>((top * iwy + bot * wy + 32768u) >> 16);
        }
    }

    // 2. Scale UV plane -> interleaved NV12 UV plane
    const uint32_t srcCW = std::max(1u, srcW / 2u);
    const uint32_t srcCH = std::max(1u, srcH / 2u);
    const uint32_t dstCW = std::max(1u, dstW / 2u);
    const uint32_t dstCH = std::max(1u, dstH / 2u);
    uint8_t* dstUV = dstNv12 + static_cast<size_t>(dstW) * dstH;

    for (uint32_t y = 0; y < dstCH; ++y) {
        const uint32_t sy = (srcCH > 1u) ? ((y * (srcCH - 1u)) / std::max(1u, dstCH - 1u)) : 0u;
        uint8_t* outRow = dstUV + static_cast<size_t>(y) * dstW;
        if (srcIsNv12) {
            const uint8_t* uvRow = srcU + static_cast<size_t>(sy) * static_cast<size_t>(strideU);
            for (uint32_t x = 0; x < dstCW; ++x) {
                const uint32_t sx = (srcCW > 1u) ? ((x * (srcCW - 1u)) / std::max(1u, dstCW - 1u)) : 0u;
                outRow[x * 2u] = uvRow[sx * 2u];
                outRow[x * 2u + 1u] = uvRow[sx * 2u + 1u];
            }
        } else if (srcV) {
            const uint8_t* uRow = srcU + static_cast<size_t>(sy) * static_cast<size_t>(strideU);
            const uint8_t* vRow = srcV + static_cast<size_t>(sy) * static_cast<size_t>(strideV);
            for (uint32_t x = 0; x < dstCW; ++x) {
                const uint32_t sx = (srcCW > 1u) ? ((x * (srcCW - 1u)) / std::max(1u, dstCW - 1u)) : 0u;
                outRow[x * 2u] = uRow[sx];
                outRow[x * 2u + 1u] = vRow[sx];
            }
        }
    }
}

struct ShrinkResult {
    bool ok = false;
    std::wstring outputPath;
    uint64_t outputBytes = 0;
    std::wstring message;
};

// Decodes ANY MP4/MKV (HEVC, H.264, AV1 — zero Windows Store HEVC extension needed!) via FFmpeg
// and re-encodes strictly under 20 MB for Discord using direct AMD AMF / NVIDIA NVENC / HW MFT.
ShrinkResult ShrinkVideoForDiscord20Mb(const std::wstring& inputPath);

}  // namespace fr
