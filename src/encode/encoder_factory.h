#pragma once

#include "encode/video_encoder.h"
#include "gpu/d3d_context.h"

#include <memory>

namespace fr {

// Selects the best zero-copy hardware encoder for the active GPU:
// - NVIDIA: NvencEncoder (if NVENC_SDK_DIR enabled), else MfHwEncoder (NVENC MFT)
// - AMD:    AmfEncoder   (if AMF_SDK_DIR enabled),   else MfHwEncoder (AMF MFT)
std::unique_ptr<IVideoEncoder> CreateHardwareEncoder(D3DContext& gpu, const EncodeConfig& config);

}  // namespace fr
