#pragma once

#include "encode/video_encoder.h"
#include "gpu/d3d_context.h"

#include <memory>

namespace fr {

// Selects the best hardware encoder for the active capture GPU and optional user-selected
// encode GPU adapter index (`preferredEncodeAdapter`, -1 = Auto/dedicated GPU).
// If HEVC or AV1 is unsupported, automatically falls back to H.264 and updates `config.codec`.
std::unique_ptr<IVideoEncoder> CreateHardwareEncoder(D3DContext& gpu,
                                                     EncodeConfig& config,
                                                     int preferredEncodeAdapter = -1);

// Probes whether the target GPU supports hardware encoding for `codec`
// (used by the UI to disable unsupported codecs such as AV1 on older GPUs).
bool IsHardwareCodecSupported(D3DContext& gpu,
                              VideoCodec codec,
                              int preferredEncodeAdapter = -1);

// Returns true if FFmpeg libx264 or libopenh264 CPU encoding is available.
bool IsCpuSoftwareEncoderAvailable() noexcept;

}  // namespace fr
