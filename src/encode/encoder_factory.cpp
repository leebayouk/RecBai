#include "encode/encoder_factory.h"
#include "encode/amf_encoder.h"
#include "encode/mf_hw_encoder.h"
#include "encode/nvenc_encoder.h"

#include <cstdio>

namespace fr {

std::unique_ptr<IVideoEncoder> CreateHardwareEncoder(D3DContext& gpu, const EncodeConfig& config) {
    if (gpu.Info().vendor == GpuVendor::Nvidia) {
        auto nvenc = std::make_unique<NvencEncoder>();
        if (nvenc->Initialize(gpu.Device(), config)) {
            return nvenc;
        }
    } else if (gpu.Info().vendor == GpuVendor::Amd) {
        auto amf = std::make_unique<AmfEncoder>();
        if (amf->Initialize(gpu.Device(), config)) {
            return amf;
        }
    }

    auto mf = std::make_unique<MfHwEncoder>();
    if (mf->Initialize(gpu.Device(), config)) {
        return mf;
    }

    std::fprintf(stderr, "[EncoderFactory] No hardware encoder could be initialized.\n");
    return nullptr;
}

}  // namespace fr
