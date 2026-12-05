#pragma once

#include "encode/video_encoder.h"
#include "gpu/d3d_context.h"

#include <memory>

namespace fr {

// Selects the best zero-copy hardware encoder for the active GPU.
// If HEVC or AV1 is unsupported on the user's GPU, automatically falls back to H.264
// and updates `config.codec` so the container muxer matches the actual bitstream.
std::unique_ptr<IVideoEncoder> CreateHardwareEncoder(D3DContext& gpu, EncodeConfig& config);

}  // namespace fr
