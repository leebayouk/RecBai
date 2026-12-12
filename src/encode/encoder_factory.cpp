#include "encode/encoder_factory.h"
#include "encode/amf_encoder.h"
#include "encode/mf_hw_encoder.h"
#include "encode/nvenc_encoder.h"
#include "util/logger.h"

#include <memory>

namespace fr {
namespace {

std::unique_ptr<IVideoEncoder> TryCreateForConfig(D3DContext& gpu,
                                                  const EncodeConfig& cfg,
                                                  int preferredEncodeAdapter) {
    const uint32_t captureIdx = gpu.Info().adapterIndex;

    // 1. User explicitly selected a GPU via the header GPU toggle pill.
    if (preferredEncodeAdapter >= 0) {
        const auto adapters = D3DContext::ListHardwareAdapters();
        for (const auto& ad : adapters) {
            if (static_cast<int>(ad.adapterIndex) == preferredEncodeAdapter) {
                if (ad.adapterIndex == captureIdx) {
                    // Same GPU as capture: zero-copy native path
                    if (ad.vendor == GpuVendor::Nvidia) {
                        auto nvenc = std::make_unique<NvencEncoder>();
                        if (nvenc->Initialize(gpu.Device(), cfg)) return nvenc;
                    } else if (ad.vendor == GpuVendor::Amd) {
                        auto amf = std::make_unique<AmfEncoder>();
                        if (amf->Initialize(gpu.Device(), cfg)) return amf;
                    }
                    auto mf = std::make_unique<MfHwEncoder>();
                    if (mf->Initialize(gpu.Device(), cfg)) return mf;
                    return nullptr;
                } else {
                    // Different GPU from display capture (e.g., Optimus Intel UHD -> NVIDIA GTX 1650)
                    if (ad.vendor == GpuVendor::Nvidia) {
                        auto nvenc = std::make_unique<NvencEncoder>();
                        if (nvenc->InitializeCrossGpu(gpu.Device(), ad.adapterIndex, cfg)) {
                            return nvenc;
                        }
                    }
                    break;
                }
            }
        }
    }

    // 2. Auto mode (or fallback if preferred GPU failed).
    if (gpu.Info().vendor == GpuVendor::Nvidia) {
        auto nvenc = std::make_unique<NvencEncoder>();
        if (nvenc->Initialize(gpu.Device(), cfg)) {
            return nvenc;
        }
    } else if (gpu.Info().vendor == GpuVendor::Amd) {
        auto amf = std::make_unique<AmfEncoder>();
        if (amf->Initialize(gpu.Device(), cfg)) {
            return amf;
        }
    } else if (preferredEncodeAdapter < 0) {
        // Hybrid / Optimus laptop in Auto mode: prefer dedicated NVIDIA NVENC silicon.
        const int nvIdx = D3DContext::FindVendorAdapterIndex(GpuVendor::Nvidia);
        if (nvIdx >= 0) {
            auto nvenc = std::make_unique<NvencEncoder>();
            if (nvenc->InitializeCrossGpu(gpu.Device(), static_cast<uint32_t>(nvIdx), cfg)) {
                return nvenc;
            }
        }
    }

    auto mf = std::make_unique<MfHwEncoder>();
    if (mf->Initialize(gpu.Device(), cfg)) {
        return mf;
    }
    return nullptr;
}

}  // namespace

std::unique_ptr<IVideoEncoder> CreateHardwareEncoder(D3DContext& gpu,
                                                     EncodeConfig& config,
                                                     int preferredEncodeAdapter) {
    if (auto enc = TryCreateForConfig(gpu, config, preferredEncodeAdapter)) {
        return enc;
    }

    // Automatic fallback to H.264 if the GPU does not support HEVC or AV1 hardware encoding.
    if (config.codec != VideoCodec::H264) {
        LogLine("WARN", "EncoderFactory: Requested codec %d unavailable; falling back to H.264.",
                static_cast<int>(config.codec));
        config.codec = VideoCodec::H264;
        if (auto enc = TryCreateForConfig(gpu, config, preferredEncodeAdapter)) {
            return enc;
        }
    }

    LogLine("ERROR", "EncoderFactory: No hardware encoder could be initialized.");
    return nullptr;
}


bool IsHardwareCodecSupported(D3DContext& gpu,
                              VideoCodec codec,
                              int preferredEncodeAdapter) {
    if (!gpu.Device()) {
        return false;
    }

    EncodeConfig probeCfg{};
    probeCfg.width = 1280;
    probeCfg.height = 720;
    probeCfg.fpsNum = 30;
    probeCfg.fpsDen = 1;
    probeCfg.gopSeconds = 2;
    probeCfg.rateControl = RateControlMode::CQP;
    probeCfg.qp = 26;
    probeCfg.bitrateKbps = 8000;
    probeCfg.codec = codec;
    probeCfg.lowLatency = false;

    if (preferredEncodeAdapter >= 0 &&
        static_cast<uint32_t>(preferredEncodeAdapter) != gpu.Info().adapterIndex) {
        if (TryCreateForConfig(gpu, probeCfg, preferredEncodeAdapter) != nullptr) {
            return true;
        }
        D3DContext altGpu;
        if (altGpu.Initialize(static_cast<uint32_t>(preferredEncodeAdapter))) {
            return TryCreateForConfig(altGpu, probeCfg, preferredEncodeAdapter) != nullptr;
        }
        return false;
    }

    return TryCreateForConfig(gpu, probeCfg, preferredEncodeAdapter) != nullptr;
}

}  // namespace fr
