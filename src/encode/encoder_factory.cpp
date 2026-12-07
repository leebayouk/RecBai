#include "encode/encoder_factory.h"
#include "encode/amf_encoder.h"
#include "encode/mf_hw_encoder.h"
#include "encode/nvenc_encoder.h"
#include "util/logger.h"

#include <memory>

namespace fr {
namespace {

std::unique_ptr<IVideoEncoder> TryCreateForConfig(D3DContext& gpu, const EncodeConfig& cfg) {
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
    } else {
        // Hybrid / Optimus laptop (e.g., Intel UHD display + NVIDIA GTX 1650 dGPU):
        // Utilize the dedicated NVIDIA NVENC silicon directly for sharp quality & tiny files!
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

std::unique_ptr<IVideoEncoder> CreateHardwareEncoder(D3DContext& gpu, EncodeConfig& config) {
    if (auto enc = TryCreateForConfig(gpu, config)) {
        return enc;
    }

    // Automatic fallback to H.264 if the GPU does not support HEVC or AV1 hardware encoding.
    if (config.codec != VideoCodec::H264) {
        LogLine("WARN", "EncoderFactory: Requested codec %d unavailable; falling back to H.264.",
                static_cast<int>(config.codec));
        config.codec = VideoCodec::H264;
        if (auto enc = TryCreateForConfig(gpu, config)) {
            return enc;
        }
    }

    LogLine("ERROR", "EncoderFactory: No hardware encoder could be initialized.");
    return nullptr;
}

}  // namespace fr
