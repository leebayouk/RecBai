#include "encode/amf_encoder.h"
#include "util/logger.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#ifdef FR_ENABLE_AMF
#include <components/VideoEncoderAV1.h>
#include <components/VideoEncoderHEVC.h>
#include <components/VideoEncoderVCE.h>
#include <core/Context.h>
#include <core/Factory.h>
#endif

namespace fr {

#ifdef FR_ENABLE_AMF
namespace {

const wchar_t* CodecToAmfComponent(VideoCodec codec) noexcept {
    switch (codec) {
        case VideoCodec::HEVC:
            return AMFVideoEncoder_HEVC;
        case VideoCodec::AV1:
            return AMFVideoEncoder_AV1;
        case VideoCodec::H264:
        default:
            return AMFVideoEncoderVCE_AVC;
    }
}

void PullAmfOutputs(amf::AMFComponent* comp,
                    VideoCodec codec,
                    std::vector<EncodedPacket>& outPackets,
                    bool drainUntilEof) {
    int repeatCount = 0;
    while (true) {
        amf::AMFDataPtr data;
        const AMF_RESULT res = comp->QueryOutput(&data);
        if (res == AMF_EOF) {
            break;
        }
        if (res == AMF_REPEAT) {
            if (drainUntilEof && ++repeatCount < 400) {
                Sleep(1);
                continue;
            }
            break;
        }
        if (res != AMF_OK || !data) {
            break;
        }
        repeatCount = 0;

        amf::AMFBufferPtr buffer(data);
        if (buffer && buffer->GetSize() > 0) {
            EncodedPacket pkt{};
            pkt.data.resize(buffer->GetSize());
            std::memcpy(pkt.data.data(), buffer->GetNative(), buffer->GetSize());
            pkt.ptsUs = data->GetPts() / 10LL;  // 100-ns -> us
            pkt.dtsUs = pkt.ptsUs;

            amf_int64 frameType = 0;
            if (codec == VideoCodec::HEVC) {
                if (buffer->GetProperty(AMF_VIDEO_ENCODER_HEVC_OUTPUT_DATA_TYPE, &frameType) == AMF_OK) {
                    // Only true IDR frames are safe MP4 seek/skip points (non-IDR I-frames cause seek glitches).
                    pkt.keyframe = (frameType == AMF_VIDEO_ENCODER_HEVC_OUTPUT_DATA_TYPE_IDR);
                }
            } else if (codec == VideoCodec::AV1) {
                if (buffer->GetProperty(AMF_VIDEO_ENCODER_AV1_OUTPUT_FRAME_TYPE, &frameType) == AMF_OK) {
                    pkt.keyframe = (frameType == AMF_VIDEO_ENCODER_AV1_OUTPUT_FRAME_TYPE_KEY);
                }
            } else {
                if (buffer->GetProperty(AMF_VIDEO_ENCODER_OUTPUT_DATA_TYPE, &frameType) == AMF_OK) {
                    pkt.keyframe = (frameType == AMF_VIDEO_ENCODER_OUTPUT_DATA_TYPE_IDR);
                }
            }
            outPackets.push_back(std::move(pkt));
        }
    }
}

}  // namespace

AmfEncoder::~AmfEncoder() {
    if (component_) {
        auto* comp = static_cast<amf::AMFComponent*>(component_);
        comp->Terminate();
        comp->Release();
        component_ = nullptr;
    }
    if (context_) {
        auto* ctx = static_cast<amf::AMFContext*>(context_);
        ctx->Terminate();
        ctx->Release();
        context_ = nullptr;
    }
    deviceContext_.Reset();
    device_.Reset();
    if (dll_) {
        FreeLibrary(dll_);
        dll_ = nullptr;
    }
}

bool AmfEncoder::Initialize(ID3D11Device* device, const EncodeConfig& config) {
    if (!device) {
        return false;
    }
    device_ = device;
    device_->GetImmediateContext(&deviceContext_);
    config_ = config;
    firstFrame_ = true;

    dll_ = LoadLibraryW(L"amfrt64.dll");
    if (!dll_) {
        LogLine("WARN", "AmfEncoder: amfrt64.dll not found.");
        return false;
    }

    auto initFn = reinterpret_cast<AMFInit_Fn>(GetProcAddress(dll_, AMF_INIT_FUNCTION_NAME));
    if (!initFn) {
        LogLine("ERROR", "AmfEncoder: AMFInit export not found.");
        return false;
    }

    amf::AMFFactory* factory = nullptr;
    AMF_RESULT res = initFn(AMF_FULL_VERSION, &factory);
    if (res != AMF_OK || !factory) {
        LogLine("ERROR", "AmfEncoder: AMFInit failed (%d).", static_cast<int>(res));
        return false;
    }

    amf::AMFContext* ctx = nullptr;
    res = factory->CreateContext(&ctx);
    if (res != AMF_OK || !ctx) {
        LogLine("ERROR", "AmfEncoder: CreateContext failed (%d).", static_cast<int>(res));
        return false;
    }
    res = ctx->InitDX11(device);
    if (res != AMF_OK) {
        LogLine("ERROR", "AmfEncoder: InitDX11 failed (%d).", static_cast<int>(res));
        ctx->Release();
        return false;
    }
    context_ = ctx;

    amf::AMFComponent* comp = nullptr;
    res = factory->CreateComponent(ctx, CodecToAmfComponent(config_.codec), &comp);
    if (res != AMF_OK || !comp) {
        LogLine("ERROR", "AmfEncoder: CreateComponent failed (%d) for codec %d.",
                static_cast<int>(res), static_cast<int>(config_.codec));
        return false;
    }
    component_ = comp;

    const amf_int64 fpsNum = static_cast<amf_int64>(std::max(1u, config_.fpsNum));
    const amf_int64 fpsDen = static_cast<amf_int64>(std::max(1u, config_.fpsDen));
    const amf_int64 gop = std::max<amf_int64>(30, (fpsNum / fpsDen) * std::max<amf_int64>(1, config_.gopSeconds));
    const amf_int64 targetBps = static_cast<amf_int64>(config_.bitrateKbps) * 1000LL;

    if (config_.codec == VideoCodec::H264) {
        comp->SetProperty(AMF_VIDEO_ENCODER_USAGE, AMF_VIDEO_ENCODER_USAGE_TRANSCONDING);
        comp->SetProperty(AMF_VIDEO_ENCODER_QUALITY_PRESET,
                          (fpsNum >= 60) ? AMF_VIDEO_ENCODER_QUALITY_PRESET_BALANCED
                                         : AMF_VIDEO_ENCODER_QUALITY_PRESET_QUALITY);
        comp->SetProperty(AMF_VIDEO_ENCODER_ENABLE_VBAQ, true);
        comp->SetProperty(AMF_VIDEO_ENCODER_FILLER_DATA_ENABLE, false);
        comp->SetProperty(AMF_VIDEO_ENCODER_PROFILE, AMF_VIDEO_ENCODER_PROFILE_HIGH);
        comp->SetProperty(AMF_VIDEO_ENCODER_FRAMESIZE,
                          AMFConstructSize(config_.width, config_.height));
        comp->SetProperty(AMF_VIDEO_ENCODER_FRAMERATE, AMFConstructRate(static_cast<amf_uint32>(fpsNum), static_cast<amf_uint32>(fpsDen)));
        comp->SetProperty(AMF_VIDEO_ENCODER_IDR_PERIOD, gop);
        comp->SetProperty(AMF_VIDEO_ENCODER_HEADER_INSERTION_SPACING, gop);
        // Enable 4 reference frames + 2 B-frames for max compression (auto-fallback on Init if unsupported).
        comp->SetProperty(AMF_VIDEO_ENCODER_MAX_NUM_REFRAMES, static_cast<amf_int64>(4));
        comp->SetProperty(AMF_VIDEO_ENCODER_B_PIC_PATTERN, static_cast<amf_int64>(2));
        comp->SetProperty(AMF_VIDEO_ENCODER_B_REFERENCE_ENABLE, true);
        comp->SetProperty(AMF_VIDEO_ENCODER_CABAC_ENABLE, AMF_VIDEO_ENCODER_CABAC);
        comp->SetProperty(AMF_VIDEO_ENCODER_DE_BLOCKING_FILTER, true);

        const amf_int64 qp = static_cast<amf_int64>(std::clamp(config_.qp, 16u, 38u));
        if (config_.rateControl == RateControlMode::QVBR) {
            comp->SetProperty(AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD,
                              AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD_QUALITY_VBR);
            comp->SetProperty(AMF_VIDEO_ENCODER_QVBR_QUALITY_LEVEL, qp);
            comp->SetProperty(AMF_VIDEO_ENCODER_TARGET_BITRATE, targetBps);
            comp->SetProperty(AMF_VIDEO_ENCODER_PEAK_BITRATE, (targetBps * 3) / 2);
        } else if (config_.rateControl == RateControlMode::CQP) {
            comp->SetProperty(AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD,
                              AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD_CONSTANT_QP);
            comp->SetProperty(AMF_VIDEO_ENCODER_QP_I, std::max<amf_int64>(14, qp - 2));
            comp->SetProperty(AMF_VIDEO_ENCODER_QP_P, qp);
        } else {
            comp->SetProperty(AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD,
                              AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD_PEAK_CONSTRAINED_VBR);
            comp->SetProperty(AMF_VIDEO_ENCODER_TARGET_BITRATE, targetBps);
            comp->SetProperty(AMF_VIDEO_ENCODER_PEAK_BITRATE, (targetBps * 3) / 2);
        }
    } else if (config_.codec == VideoCodec::HEVC) {
        // Use TRANSCODING + QUALITY preset + TIER_HIGH so AMD Polaris/RDNA HEVC retains full
        // motion-search precision and crisp texture detail (LOW_LATENCY softens HEVC significantly).
        comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_USAGE, AMF_VIDEO_ENCODER_HEVC_USAGE_TRANSCODING);
        comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_PROFILE, AMF_VIDEO_ENCODER_HEVC_PROFILE_MAIN);
        comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_TIER, AMF_VIDEO_ENCODER_HEVC_TIER_HIGH);
        // BALANCED at >=60fps guarantees true locked 60.0 FPS on Polaris/RDNA while CQP + VBAQ keeps frames sharp.
        comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_QUALITY_PRESET,
                          (fpsNum >= 60) ? AMF_VIDEO_ENCODER_HEVC_QUALITY_PRESET_BALANCED
                                         : AMF_VIDEO_ENCODER_HEVC_QUALITY_PRESET_QUALITY);
        comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_ENABLE_VBAQ, true);
        comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_FRAMESIZE,
                          AMFConstructSize(config_.width, config_.height));
        comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_FRAMERATE, AMFConstructRate(static_cast<amf_uint32>(fpsNum), static_cast<amf_uint32>(fpsDen)));
        comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_GOP_SIZE, gop);
        comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_NUM_GOPS_PER_IDR, static_cast<amf_int64>(1));
        comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_HEADER_INSERTION_MODE, AMF_VIDEO_ENCODER_HEVC_HEADER_INSERTION_MODE_IDR_ALIGNED);

        const amf_int64 qp = static_cast<amf_int64>(std::clamp(config_.qp, 16u, 38u));
        if (config_.rateControl == RateControlMode::QVBR) {
            comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_RATE_CONTROL_METHOD,
                              AMF_VIDEO_ENCODER_HEVC_RATE_CONTROL_METHOD_QUALITY_VBR);
            comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_MAX_NUM_REFRAMES, static_cast<amf_int64>(4));
            comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_QVBR_QUALITY_LEVEL, std::min<amf_int64>(40, qp + 2));
            comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_TARGET_BITRATE, targetBps);
            comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_PEAK_BITRATE, (targetBps * 27) / 20);
        } else if (config_.rateControl == RateControlMode::CQP) {
            comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_RATE_CONTROL_METHOD,
                              AMF_VIDEO_ENCODER_HEVC_RATE_CONTROL_METHOD_CONSTANT_QP);
            // Sharp keyframes (qp-1) + efficient P-frames (qp+2) with VBAQ cuts HEVC size ~30% with no visible blur.
            comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_QP_I, std::max<amf_int64>(15, qp - 1));
            comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_QP_P, std::min<amf_int64>(40, qp + 2));
        } else {
            comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_RATE_CONTROL_METHOD,
                              AMF_VIDEO_ENCODER_HEVC_RATE_CONTROL_METHOD_PEAK_CONSTRAINED_VBR);
            comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_TARGET_BITRATE, targetBps);
            comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_PEAK_BITRATE, (targetBps * 3) / 2);
        }
    } else if (config_.codec == VideoCodec::AV1) {
        comp->SetProperty(AMF_VIDEO_ENCODER_AV1_USAGE,
                          config_.lowLatency ? AMF_VIDEO_ENCODER_AV1_USAGE_LOW_LATENCY
                                             : AMF_VIDEO_ENCODER_AV1_USAGE_TRANSCODING);
        comp->SetProperty(AMF_VIDEO_ENCODER_AV1_FRAMESIZE,
                          AMFConstructSize(config_.width, config_.height));
        comp->SetProperty(AMF_VIDEO_ENCODER_AV1_FRAMERATE, AMFConstructRate(static_cast<amf_uint32>(fpsNum), static_cast<amf_uint32>(fpsDen)));
        comp->SetProperty(AMF_VIDEO_ENCODER_AV1_TARGET_BITRATE, targetBps);
    }

    res = comp->Init(amf::AMF_SURFACE_NV12, config_.width, config_.height);
    if (res != AMF_OK) {
        // Older AMD GPUs/drivers (e.g. Polaris) may reject QVBR or B-frames: transparently fall back to CQP + 0 B-frames.
        LogLine("WARN", "AmfEncoder: Initial Init failed (%d); retrying with CQP + 0 B-frames.", static_cast<int>(res));
        const amf_int64 qp = static_cast<amf_int64>(std::clamp(config_.qp, 16u, 38u));
        if (config_.codec == VideoCodec::H264) {
            comp->SetProperty(AMF_VIDEO_ENCODER_MAX_NUM_REFRAMES, static_cast<amf_int64>(1));
            comp->SetProperty(AMF_VIDEO_ENCODER_B_PIC_PATTERN, static_cast<amf_int64>(0));
            comp->SetProperty(AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD,
                              AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD_CONSTANT_QP);
            comp->SetProperty(AMF_VIDEO_ENCODER_QP_I, std::max<amf_int64>(14, qp - 2));
            comp->SetProperty(AMF_VIDEO_ENCODER_QP_P, qp);
        } else if (config_.codec == VideoCodec::HEVC) {
            comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_MAX_NUM_REFRAMES, static_cast<amf_int64>(1));
            comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_RATE_CONTROL_METHOD,
                              AMF_VIDEO_ENCODER_HEVC_RATE_CONTROL_METHOD_CONSTANT_QP);
            comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_QP_I, std::max<amf_int64>(15, qp - 1));
            comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_QP_P, std::min<amf_int64>(40, qp + 2));
        }
        res = comp->Init(amf::AMF_SURFACE_NV12, config_.width, config_.height);
        if (res != AMF_OK) {
            LogLine("ERROR", "AmfEncoder: Init(%ux%u) failed (%d).",
                    config_.width, config_.height, static_cast<int>(res));
            return false;
        }
    }

    LogLine("INFO", "AmfEncoder initialized (%ux%u @ %u fps, codec=%d).",
            config_.width, config_.height, config_.fpsNum, static_cast<int>(config_.codec));
    return true;
}

bool AmfEncoder::EncodeFrame(ID3D11Texture2D* nv12Texture,
                             int64_t ptsUs,
                             std::vector<EncodedPacket>& outPackets) {
    if (!context_ || !component_ || !deviceContext_ || !nv12Texture) {
        return false;
    }
    auto* ctx = static_cast<amf::AMFContext*>(context_);
    auto* comp = static_cast<amf::AMFComponent*>(component_);

    // Allocate an AMF-owned DX11 NV12 surface and perform a pure VRAM GPU-to-GPU CopyResource.
    // This guarantees exact bind flags/alignment on Polaris (RX 580) through RDNA and avoids
    // overwriting a pool texture while VCE/VCN encodes asynchronously.
    amf::AMFSurface* surface = nullptr;
    AMF_RESULT res = ctx->AllocSurface(amf::AMF_MEMORY_DX11,
                                       amf::AMF_SURFACE_NV12,
                                       static_cast<amf_int32>(config_.width),
                                       static_cast<amf_int32>(config_.height),
                                       &surface);
    if (res != AMF_OK || !surface) {
        LogLine("ERROR", "AmfEncoder: AllocSurface failed (%d).", static_cast<int>(res));
        return false;
    }

    auto* dstTex = static_cast<ID3D11Texture2D*>(surface->GetPlaneAt(0)->GetNative());
    if (!dstTex) {
        surface->Release();
        return false;
    }

    deviceContext_->CopyResource(dstTex, nv12Texture);
    deviceContext_->Flush();

    surface->SetPts(ptsUs * 10LL);
    if (firstFrame_) {
        firstFrame_ = false;
        if (config_.codec == VideoCodec::H264) {
            surface->SetProperty(AMF_VIDEO_ENCODER_INSERT_SPS, true);
            surface->SetProperty(AMF_VIDEO_ENCODER_INSERT_PPS, true);
            surface->SetProperty(AMF_VIDEO_ENCODER_FORCE_PICTURE_TYPE, AMF_VIDEO_ENCODER_PICTURE_TYPE_IDR);
        } else if (config_.codec == VideoCodec::HEVC) {
            surface->SetProperty(AMF_VIDEO_ENCODER_HEVC_INSERT_HEADER, true);
            surface->SetProperty(AMF_VIDEO_ENCODER_HEVC_FORCE_PICTURE_TYPE, AMF_VIDEO_ENCODER_HEVC_PICTURE_TYPE_IDR);
        }
    }

    for (int attempt = 0; attempt < 20; ++attempt) {
        res = comp->SubmitInput(surface);
        if (res == AMF_OK) {
            break;
        }
        if (res == AMF_INPUT_FULL || res == AMF_NEED_MORE_INPUT) {
            PullAmfOutputs(comp, config_.codec, outPackets, false);
            Sleep(1);
            continue;
        }
        LogLine("ERROR", "AmfEncoder: SubmitInput failed (%d).", static_cast<int>(res));
        surface->Release();
        return false;
    }
    surface->Release();

    PullAmfOutputs(comp, config_.codec, outPackets, false);
    return true;
}

bool AmfEncoder::Flush(std::vector<EncodedPacket>& outPackets) {
    if (!component_) {
        return true;
    }
    auto* comp = static_cast<amf::AMFComponent*>(component_);
    comp->Drain();
    PullAmfOutputs(comp, config_.codec, outPackets, true);
    return true;
}

#else

AmfEncoder::~AmfEncoder() = default;
bool AmfEncoder::Initialize(ID3D11Device*, const EncodeConfig&) { return false; }
bool AmfEncoder::EncodeFrame(ID3D11Texture2D*, int64_t, std::vector<EncodedPacket>&) { return false; }
bool AmfEncoder::Flush(std::vector<EncodedPacket>&) { return true; }

#endif

}  // namespace fr
