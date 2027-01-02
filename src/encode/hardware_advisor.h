#pragma once

#include "encode/video_encoder.h"

#include <algorithm>
#include <cmath>
#include <cwctype>
#include <string>

namespace fr {

struct HardwareProfile {
    GpuVendor gpuVendor = GpuVendor::Unknown;
    std::wstring gpuName;
    uint32_t cpuThreads = 4;
    bool hasHardwareEncoder = true;
    bool hasCpuX264 = true;
};

struct HardwareEncoderDecision {
    EncoderBackend backend = EncoderBackend::GpuHardware;
    EncoderPreset suggestedPreset = EncoderPreset::Auto;
    const wchar_t* shortLabel = L"GPU Hardware";
    const wchar_t* reason = L"Dedicated GPU encoder selected for minimal CPU load.";
};

inline bool ContainsTokenInsensitive(const std::wstring& haystack, const wchar_t* needle) noexcept {
    if (!needle || !needle[0]) return false;
    std::wstring h = haystack;
    std::wstring n = needle;
    for (wchar_t& c : h) c = static_cast<wchar_t>(std::towlower(c));
    for (wchar_t& c : n) c = static_cast<wchar_t>(std::towlower(c));
    return h.find(n) != std::wstring::npos;
}

// Identifies older AMD Polaris / Vega GPUs (VCE 3.4 / VCN 1.0) whose H.264 CBR streaming quality
// at 4,500-6,000 Kbps is noticeably softer than x264 on a strong multi-core CPU.
inline bool IsOlderAmdPolarisOrVega(const std::wstring& gpuName) noexcept {
    return ContainsTokenInsensitive(gpuName, L"rx 460") ||
           ContainsTokenInsensitive(gpuName, L"rx 470") ||
           ContainsTokenInsensitive(gpuName, L"rx 480") ||
           ContainsTokenInsensitive(gpuName, L"rx 550") ||
           ContainsTokenInsensitive(gpuName, L"rx 560") ||
           ContainsTokenInsensitive(gpuName, L"rx 570") ||
           ContainsTokenInsensitive(gpuName, L"rx 580") ||
           ContainsTokenInsensitive(gpuName, L"rx 590") ||
           ContainsTokenInsensitive(gpuName, L"r9 ") ||
           ContainsTokenInsensitive(gpuName, L"r7 ") ||
           ContainsTokenInsensitive(gpuName, L"vega 56") ||
           ContainsTokenInsensitive(gpuName, L"vega 64");
}

// Recommends the best encoder backend (GPU Hardware vs CPU x264) based on actual CPU + GPU hardware
// and whether the session is Live Streaming (H.264 CBR) or Local Recording (HEVC/H.264 QVBR).
inline HardwareEncoderDecision RecommendBestEncoder(const HardwareProfile& hw,
                                                    bool isLiveStream,
                                                    uint32_t streamBitrateKbps = 6000) noexcept {
    HardwareEncoderDecision d{};

    // 1. No hardware encoder present -> CPU software encoder fallback
    if (!hw.hasHardwareEncoder) {
        d.backend = EncoderBackend::CpuSoftware;
        d.suggestedPreset = (hw.cpuThreads >= 12) ? EncoderPreset::Balanced : EncoderPreset::Speed;
        d.shortLabel = L"CPU (x264)";
        d.reason = L"No GPU encoder detected; using CPU x264 software encoder.";
        return d;
    }

    // 2. NVIDIA NVENC: dedicated high-efficiency ASIC, always best for both Live & Record
    if (hw.gpuVendor == GpuVendor::Nvidia) {
        d.backend = EncoderBackend::GpuHardware;
        d.suggestedPreset = isLiveStream ? EncoderPreset::Quality : EncoderPreset::Auto;
        d.shortLabel = L"GPU (NVENC)";
        d.reason = L"NVIDIA NVENC delivers sharp quality at near-zero CPU usage.";
        return d;
    }

    // 3. AMD GPUs: always prefer dedicated AMD AMF hardware silicon in Auto mode (~0.25 ms/frame,
    // 0% CPU hit) so CPU-heavy games never freeze. Users can still manually select CPU x264.
    if (hw.gpuVendor == GpuVendor::Amd) {
        (void)streamBitrateKbps;
        d.backend = EncoderBackend::GpuHardware;
        d.suggestedPreset = isLiveStream ? EncoderPreset::Speed : EncoderPreset::Auto;
        d.shortLabel = L"GPU (AMD AMF)";
        d.reason = isLiveStream
                       ? L"AMD AMF hardware encoder keeps gameplay smooth (~0.3 ms) with 0% CPU load."
                       : L"AMD AMF HEVC/H.264 hardware encoder is fast with zero CPU hit.";
        return d;
    }

    // 4. Intel QuickSync / Arc
    if (hw.gpuVendor == GpuVendor::Intel) {
        d.backend = EncoderBackend::GpuHardware;
        d.suggestedPreset = EncoderPreset::Balanced;
        d.shortLabel = L"GPU (Intel QSV)";
        d.reason = L"Intel QuickSync hardware encoder offloads video from your CPU.";
        return d;
    }

    d.backend = EncoderBackend::GpuHardware;
    d.suggestedPreset = EncoderPreset::Auto;
    d.shortLabel = L"GPU Hardware";
    d.reason = L"Hardware encoder selected automatically.";
    return d;
}

struct RecordingSizeEstimate {
    double videoKbps = 0.0;
    double audioKbps = 0.0;
    double totalKbps = 0.0;
    double mbPerMin = 0.0;
    double gbPerHour = 0.0;
};

// Estimates real-world CQP/QVBR local recording size per minute & hour based on
// codec (0=HEVC, 1=H.264, 2=AV1), resolution, framerate, QP (16..38), and audio bitrate.
inline RecordingSizeEstimate EstimateRecordingSize(int codecIdx,
                                                   uint32_t width,
                                                   uint32_t height,
                                                   uint32_t fps,
                                                   uint32_t qp,
                                                   uint32_t audioBitrateKbps,
                                                   int audioTrackCount = 1) noexcept {
    RecordingSizeEstimate est{};
    const uint32_t safeW = std::max<uint32_t>(320u, width);
    const uint32_t safeH = std::max<uint32_t>(240u, height);
    const uint32_t safeFps = std::clamp<uint32_t>(fps, 15u, 240u);
    const uint32_t safeQp = std::clamp<uint32_t>(qp, 16u, 38u);

    const double pixelScale = (static_cast<double>(safeW) * static_cast<double>(safeH)) / (1920.0 * 1080.0);
    // Calibrated against real hardware CQP gameplay captures (AMD AMF / NVENC, 30-165 FPS):
    // hardware encoders without software lookahead scale ~fps^0.78 and ~2^((21 - qp) / 8.5).
    const double fpsScale = std::pow(static_cast<double>(safeFps) / 60.0, 0.78);
    const double qualScale = std::pow(2.0, (21.0 - static_cast<double>(safeQp)) / 8.5);
    const double codecBaseKbps = (codecIdx == 1) ? 15200.0
                               : (codecIdx == 2) ? 8800.0
                                                 : 11200.0;  // 0 = HEVC default

    est.videoKbps = std::clamp(codecBaseKbps * std::max(0.20, pixelScale) * std::max(0.45, fpsScale) * qualScale,
                               400.0, 90000.0);
    est.audioKbps = static_cast<double>(audioBitrateKbps) * static_cast<double>(std::max(0, audioTrackCount));
    est.totalKbps = est.videoKbps + est.audioKbps;
    // Exact MiB per minute: (kbps * 1000 bits/s * 60 s) / (8 bits/B * 1024 * 1024 B/MiB)
    est.mbPerMin = (est.totalKbps * 1000.0 * 60.0) / (8.0 * 1024.0 * 1024.0);
    est.gbPerHour = (est.mbPerMin * 60.0) / 1024.0;
    return est;
}

}  // namespace fr
