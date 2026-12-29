#pragma once

#include "encode/video_encoder.h"

#include <algorithm>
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

    // 3. AMD GPUs: RDNA2+ uses AMF GPU; older Polaris/Vega (RX 400/500) + strong 12+ thread CPU
    // gets sharper H.264 Live CBR quality on CPU x264, while Local Recording stays on GPU HEVC AMF.
    if (hw.gpuVendor == GpuVendor::Amd) {
        if (isLiveStream && hw.hasCpuX264 && hw.cpuThreads >= 12 &&
            IsOlderAmdPolarisOrVega(hw.gpuName) && streamBitrateKbps <= 7000) {
            d.backend = EncoderBackend::CpuSoftware;
            d.suggestedPreset = (hw.cpuThreads >= 16) ? EncoderPreset::Balanced : EncoderPreset::Speed;
            d.shortLabel = L"CPU (x264)";
            d.reason = L"Strong multi-core CPU + Polaris GPU: x264 gives sharper H.264 Live quality.";
            return d;
        }
        d.backend = EncoderBackend::GpuHardware;
        d.suggestedPreset = isLiveStream ? EncoderPreset::Speed : EncoderPreset::Auto;
        d.shortLabel = L"GPU (AMD AMF)";
        d.reason = isLiveStream
                       ? L"AMD AMF hardware encoder keeps gameplay smooth with minimal CPU load."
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

}  // namespace fr
