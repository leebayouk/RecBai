#include "encode/amf_encoder.h"
#include "util/logger.h"

#include <algorithm>
#include <cstring>
#include <vector>

#ifdef FR_ENABLE_AMF
#include <components/VideoEncoderAV1.h>
#include <components/VideoEncoderHEVC.h>
#include <components/VideoEncoderVCE.h>
#include <core/Context.h>
#include <core/Factory.h>
#include <components/ColorSpace.h>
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
                    bool bFramesActive,
                    int64_t frameDurUs,
                    std::deque<int64_t>& dtsQueue,
                    std::vector<EncodedPacket>& outPackets,
                    bool drainUntilEof,
                    const std::function<void(std::vector<uint8_t>&)>& prepBuf) {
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
            if (prepBuf) prepBuf(pkt.data);
            pkt.data.resize(buffer->GetSize());
            std::memcpy(pkt.data.data(), buffer->GetNative(), buffer->GetSize());
            pkt.ptsUs = data->GetPts() / 10LL;  // 100-ns -> us
            if (bFramesActive && !dtsQueue.empty()) {
                const int64_t rawDts = std::min(dtsQueue.front(), pkt.ptsUs);
                dtsQueue.pop_front();
                // Clamp PTS-DTS spread on VFR idle gaps so MP4 players never see multi-second negative CTS.
                pkt.dtsUs = std::max(rawDts, pkt.ptsUs - 2 * frameDurUs);
            } else {
                pkt.dtsUs = pkt.ptsUs;
                if (!dtsQueue.empty()) dtsQueue.pop_front();
            }

            amf_int64 frameType = 0;
            if (codec == VideoCodec::HEVC) {
                if (buffer->GetProperty(AMF_VIDEO_ENCODER_HEVC_OUTPUT_DATA_TYPE, &frameType) == AMF_OK) {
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
    Cleanup();
}

void AmfEncoder::Cleanup() noexcept {
    for (void* p : surfacePool_) {
        if (p) {
            static_cast<amf::AMFSurface*>(p)->Release();
        }
    }
    surfacePool_.clear();
    surfaceTexes_.clear();
    surfacePoolIdx_ = 0;
    dtsQueue_.clear();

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
    Cleanup();
    if (!device) {
        return false;
    }
    device_ = device;
    device_->GetImmediateContext(&deviceContext_);
    config_ = config;
    firstFrame_ = true;
    forceKeyframe_ = false;
    bFramesActive_ = false;

    dll_ = LoadLibraryW(L"amfrt64.dll");
    if (!dll_) {
        LogLine("WARN", "AmfEncoder: amfrt64.dll not found.");
        Cleanup();
        return false;
    }

    auto initFn = reinterpret_cast<AMFInit_Fn>(GetProcAddress(dll_, AMF_INIT_FUNCTION_NAME));
    if (!initFn) {
        LogLine("ERROR", "AmfEncoder: AMFInit export not found.");
        Cleanup();
        return false;
    }

    amf::AMFFactory* factory = nullptr;
    AMF_RESULT res = initFn(AMF_FULL_VERSION, &factory);
    if (res != AMF_OK || !factory) {
        LogLine("ERROR", "AmfEncoder: AMFInit failed (%d).", static_cast<int>(res));
        Cleanup();
        return false;
    }

    amf::AMFContext* ctx = nullptr;
    res = factory->CreateContext(&ctx);
    if (res != AMF_OK || !ctx) {
        LogLine("ERROR", "AmfEncoder: CreateContext failed (%d).", static_cast<int>(res));
        Cleanup();
        return false;
    }
    res = ctx->InitDX11(device);
    if (res != AMF_OK) {
        LogLine("ERROR", "AmfEncoder: InitDX11 failed (%d).", static_cast<int>(res));
        ctx->Release();
        Cleanup();
        return false;
    }
    context_ = ctx;

    amf::AMFComponent* comp = nullptr;
    res = factory->CreateComponent(ctx, CodecToAmfComponent(config_.codec), &comp);
    if (res != AMF_OK || !comp) {
        LogLine("WARN", "AmfEncoder: CreateComponent failed (%d) for codec %d.",
                static_cast<int>(res), static_cast<int>(config_.codec));
        Cleanup();
        return false;
    }
    component_ = comp;

    const amf_int64 fpsNum = static_cast<amf_int64>(std::max(1u, config_.fpsNum));
    const amf_int64 fpsDen = static_cast<amf_int64>(std::max(1u, config_.fpsDen));
    const bool ultraHighFps = (fpsNum >= 144);
    const bool highFps = (fpsNum >= 100);
    const amf_int64 targetRefs = (ultraHighFps || (config_.lowLatency && fpsNum >= 60)) ? 1 : (highFps ? 2 : 4);
    const amf_int64 gop = std::max<amf_int64>(30, (fpsNum / fpsDen) * std::max<amf_int64>(1, config_.gopSeconds));
    const amf_int64 targetBps = static_cast<amf_int64>(config_.bitrateKbps) * 1000LL;
    const amf_int64 qp = static_cast<amf_int64>(std::clamp(config_.qp, 16u, 38u));

    if (config_.codec == VideoCodec::H264) {
        // Use LOW_LATENCY usage for live streaming & high-FPS capture so Polaris/VCE 3.4 and VCN
        // output frames immediately without multi-frame queue stalls or A/V sync drift.
        const bool isLive60 = config_.lowLatency && fpsNum >= 60;
        comp->SetProperty(AMF_VIDEO_ENCODER_USAGE,
                          (highFps || config_.lowLatency) ? AMF_VIDEO_ENCODER_USAGE_LOW_LATENCY
                                                          : AMF_VIDEO_ENCODER_USAGE_TRANSCONDING);
        const auto h264Preset =
            (config_.preset == EncoderPreset::Quality)  ? AMF_VIDEO_ENCODER_QUALITY_PRESET_QUALITY
          : (config_.preset == EncoderPreset::Balanced) ? AMF_VIDEO_ENCODER_QUALITY_PRESET_BALANCED
          : (config_.preset == EncoderPreset::Speed)    ? AMF_VIDEO_ENCODER_QUALITY_PRESET_SPEED
          : ((highFps || isLive60) ? AMF_VIDEO_ENCODER_QUALITY_PRESET_SPEED
                                        : (fpsNum >= 60 ? AMF_VIDEO_ENCODER_QUALITY_PRESET_BALANCED
                                                        : AMF_VIDEO_ENCODER_QUALITY_PRESET_QUALITY));
        comp->SetProperty(AMF_VIDEO_ENCODER_QUALITY_PRESET, h264Preset);
#ifdef AMF_VIDEO_ENCODER_INPUT_COLOR_PROFILE
        comp->SetProperty(AMF_VIDEO_ENCODER_INPUT_COLOR_PROFILE, AMF_VIDEO_CONVERTER_COLOR_PROFILE_709);
        comp->SetProperty(AMF_VIDEO_ENCODER_OUTPUT_COLOR_PROFILE, AMF_VIDEO_CONVERTER_COLOR_PROFILE_709);
#endif
        comp->SetProperty(AMF_VIDEO_ENCODER_ENABLE_VBAQ, !ultraHighFps && !isLive60 && config_.rateControl != RateControlMode::CQP);
        comp->SetProperty(AMF_VIDEO_ENCODER_FILLER_DATA_ENABLE, false);
        comp->SetProperty(AMF_VIDEO_ENCODER_ENFORCE_HRD, false);
        comp->SetProperty(AMF_VIDEO_ENCODER_MOTION_HALF_PIXEL, true);
        comp->SetProperty(AMF_VIDEO_ENCODER_MOTION_QUARTERPIXEL, !ultraHighFps);
        comp->SetProperty(AMF_VIDEO_ENCODER_PROFILE, AMF_VIDEO_ENCODER_PROFILE_HIGH);
        if (config_.rateControl == RateControlMode::CBR) {
            const amf_int64 h264Level = (config_.width >= 1920 && fpsNum > 30) ? 42 : 41;
            comp->SetProperty(AMF_VIDEO_ENCODER_PROFILE_LEVEL, h264Level);
        }
        comp->SetProperty(AMF_VIDEO_ENCODER_FRAMESIZE,
                          AMFConstructSize(config_.width, config_.height));
        comp->SetProperty(AMF_VIDEO_ENCODER_FRAMERATE, AMFConstructRate(static_cast<amf_uint32>(fpsNum), static_cast<amf_uint32>(fpsDen)));
        comp->SetProperty(AMF_VIDEO_ENCODER_IDR_PERIOD, gop);
        comp->SetProperty(AMF_VIDEO_ENCODER_HEADER_INSERTION_SPACING, gop);
        comp->SetProperty(AMF_VIDEO_ENCODER_MAX_NUM_REFRAMES, targetRefs);
        if (highFps || config_.lowLatency) {
            comp->SetProperty(AMF_VIDEO_ENCODER_B_PIC_PATTERN, static_cast<amf_int64>(0));
            bFramesActive_ = false;
        } else {
            comp->SetProperty(AMF_VIDEO_ENCODER_B_PIC_PATTERN, static_cast<amf_int64>(2));
            comp->SetProperty(AMF_VIDEO_ENCODER_B_REFERENCE_ENABLE, true);
            bFramesActive_ = true;
        }
        comp->SetProperty(AMF_VIDEO_ENCODER_CABAC_ENABLE, AMF_VIDEO_ENCODER_CABAC);
        comp->SetProperty(AMF_VIDEO_ENCODER_DE_BLOCKING_FILTER, true);
        comp->SetProperty(AMF_VIDEO_ENCODER_B_PIC_DELTA_QP, static_cast<amf_int64>(2));
        // Embed exact BT.709 studio-range VUI into SPS so Discord/browsers/players never shift colors or crush blacks.
        comp->SetProperty(AMF_VIDEO_ENCODER_OUTPUT_COLOR_PROFILE, AMF_VIDEO_CONVERTER_COLOR_PROFILE_709);
        comp->SetProperty(AMF_VIDEO_ENCODER_OUTPUT_COLOR_PRIMARIES, AMF_COLOR_PRIMARIES_BT709);
        comp->SetProperty(AMF_VIDEO_ENCODER_OUTPUT_TRANSFER_CHARACTERISTIC, AMF_COLOR_TRANSFER_CHARACTERISTIC_BT709);
        comp->SetProperty(AMF_VIDEO_ENCODER_FULL_RANGE_COLOR, false);

        if (config_.rateControl == RateControlMode::QVBR) {
            comp->SetProperty(AMF_VIDEO_ENCODER_PRE_ANALYSIS_ENABLE, true);
            comp->SetProperty(AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD,
                              AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD_QUALITY_VBR);
            comp->SetProperty(AMF_VIDEO_ENCODER_QVBR_QUALITY_LEVEL, qp);
            comp->SetProperty(AMF_VIDEO_ENCODER_TARGET_BITRATE, targetBps);
            comp->SetProperty(AMF_VIDEO_ENCODER_PEAK_BITRATE, (targetBps * 3) / 2);
        } else if (config_.rateControl == RateControlMode::CQP) {
            comp->SetProperty(AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD,
                              AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD_CONSTANT_QP);
            comp->SetProperty(AMF_VIDEO_ENCODER_QP_I, std::max<amf_int64>(15, qp - 1));
            comp->SetProperty(AMF_VIDEO_ENCODER_QP_P, std::min<amf_int64>(40, qp + 1));
            comp->SetProperty(AMF_VIDEO_ENCODER_QP_B, std::min<amf_int64>(42, qp + 3));
        } else if (config_.rateControl == RateControlMode::CBR) {
            comp->SetProperty(AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD,
                              AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD_CBR);
            comp->SetProperty(AMF_VIDEO_ENCODER_TARGET_BITRATE, targetBps);
            comp->SetProperty(AMF_VIDEO_ENCODER_PEAK_BITRATE, targetBps);
            // Strict HRD + 1.0s VBV (OBS-style) prevents AMD Polaris VCE from bursting 14-27 Mbps
            // on 9 Mbps 1080p60 streams, eliminating RTMPS TCP bufferbloat and viewer stuttering.
            // Tight 0.5s VBV + 3x Max AU cap prevents Polaris VCE from stockpiling unused bits
            // during static/Alt+Tab screens and dumping 20-29 Mbps bursts when motion resumes.
            comp->SetProperty(AMF_VIDEO_ENCODER_VBV_BUFFER_SIZE, std::max<amf_int64>(500000, targetBps / 2));
#ifdef AMF_VIDEO_ENCODER_INITIAL_VBV_BUFFER_FULLNESS
            comp->SetProperty(AMF_VIDEO_ENCODER_INITIAL_VBV_BUFFER_FULLNESS, static_cast<amf_int64>(64));
#endif
#ifdef AMF_VIDEO_ENCODER_MAX_AU_SIZE
            const amf_int64 maxAuBits = std::max<amf_int64>(160000, (targetBps / std::max<amf_int64>(1, fpsNum)) * 3);
            comp->SetProperty(AMF_VIDEO_ENCODER_MAX_AU_SIZE, maxAuBits);
#endif
            comp->SetProperty(AMF_VIDEO_ENCODER_FILLER_DATA_ENABLE, false);
            comp->SetProperty(AMF_VIDEO_ENCODER_ENFORCE_HRD, true);
            comp->SetProperty(AMF_VIDEO_ENCODER_HEADER_INSERTION_SPACING, gop);
#ifdef AMF_VIDEO_ENCODER_RATE_CONTROL_SKIP_FRAME_ENABLE
            comp->SetProperty(AMF_VIDEO_ENCODER_RATE_CONTROL_SKIP_FRAME_ENABLE, false);
#endif
        } else {
            comp->SetProperty(AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD,
                              AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD_PEAK_CONSTRAINED_VBR);
            comp->SetProperty(AMF_VIDEO_ENCODER_TARGET_BITRATE, targetBps);
            comp->SetProperty(AMF_VIDEO_ENCODER_PEAK_BITRATE, (targetBps * 3) / 2);
        }
    } else if (config_.codec == VideoCodec::HEVC) {
        comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_USAGE,
                          highFps ? AMF_VIDEO_ENCODER_HEVC_USAGE_LOW_LATENCY
                                  : AMF_VIDEO_ENCODER_HEVC_USAGE_TRANSCODING);
        comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_PROFILE, AMF_VIDEO_ENCODER_HEVC_PROFILE_MAIN);
        comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_COLOR_BIT_DEPTH, static_cast<amf_int64>(AMF_COLOR_BIT_DEPTH_8));
        comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_TIER, AMF_VIDEO_ENCODER_HEVC_TIER_HIGH);
        const auto hevcPreset =
            (config_.preset == EncoderPreset::Quality)  ? AMF_VIDEO_ENCODER_HEVC_QUALITY_PRESET_QUALITY
          : (config_.preset == EncoderPreset::Balanced) ? AMF_VIDEO_ENCODER_HEVC_QUALITY_PRESET_BALANCED
          : (config_.preset == EncoderPreset::Speed)    ? AMF_VIDEO_ENCODER_HEVC_QUALITY_PRESET_SPEED
          : (highFps ? AMF_VIDEO_ENCODER_HEVC_QUALITY_PRESET_SPEED
                     : (fpsNum >= 60 ? AMF_VIDEO_ENCODER_HEVC_QUALITY_PRESET_BALANCED
                                     : AMF_VIDEO_ENCODER_HEVC_QUALITY_PRESET_QUALITY));
        comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_QUALITY_PRESET, hevcPreset);
#ifdef AMF_VIDEO_ENCODER_HEVC_INPUT_COLOR_PROFILE
        comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_INPUT_COLOR_PROFILE, AMF_VIDEO_CONVERTER_COLOR_PROFILE_709);
        comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_OUTPUT_COLOR_PROFILE, AMF_VIDEO_CONVERTER_COLOR_PROFILE_709);
#endif
        comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_ENABLE_VBAQ, !ultraHighFps && config_.rateControl != RateControlMode::CQP);
        comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_FILLER_DATA_ENABLE, false);
        comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_ENFORCE_HRD, false);
        comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_MOTION_HALF_PIXEL, true);
        comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_MOTION_QUARTERPIXEL, !ultraHighFps);
        comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_FRAMESIZE,
                          AMFConstructSize(config_.width, config_.height));
        comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_FRAMERATE, AMFConstructRate(static_cast<amf_uint32>(fpsNum), static_cast<amf_uint32>(fpsDen)));
        comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_GOP_SIZE, gop);
        comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_NUM_GOPS_PER_IDR, static_cast<amf_int64>(1));
        comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_HEADER_INSERTION_MODE, AMF_VIDEO_ENCODER_HEVC_HEADER_INSERTION_MODE_IDR_ALIGNED);
        comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_MAX_NUM_REFRAMES, targetRefs);
        comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_DE_BLOCKING_FILTER_DISABLE, false);
        // Embed exact BT.709 studio-range VUI into HEVC SPS for accurate colors in every player.
        comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_OUTPUT_COLOR_PROFILE, AMF_VIDEO_CONVERTER_COLOR_PROFILE_709);
        comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_OUTPUT_COLOR_PRIMARIES, AMF_COLOR_PRIMARIES_BT709);
        comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_OUTPUT_TRANSFER_CHARACTERISTIC, AMF_COLOR_TRANSFER_CHARACTERISTIC_BT709);
        comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_NOMINAL_RANGE, AMF_VIDEO_ENCODER_HEVC_NOMINAL_RANGE_STUDIO);

        if (config_.rateControl == RateControlMode::QVBR) {
            comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_PRE_ANALYSIS_ENABLE, true);
            comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_RATE_CONTROL_METHOD,
                              AMF_VIDEO_ENCODER_HEVC_RATE_CONTROL_METHOD_QUALITY_VBR);
            comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_QVBR_QUALITY_LEVEL, std::min<amf_int64>(40, qp + 2));
            comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_TARGET_BITRATE, targetBps);
            comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_PEAK_BITRATE, (targetBps * 27) / 20);
        } else if (config_.rateControl == RateControlMode::CQP) {
            comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_RATE_CONTROL_METHOD,
                              AMF_VIDEO_ENCODER_HEVC_RATE_CONTROL_METHOD_CONSTANT_QP);
            // Sharp keyframe anchors (QP_I) + slightly higher P-frame QP cuts file size ~18-25% without visible softness.
            const amf_int64 qpI = (qp <= 17) ? qp : std::max<amf_int64>(16, qp);
            const amf_int64 qpP = (qp <= 17) ? std::min<amf_int64>(40, qp + 2) : std::min<amf_int64>(42, qp + 3);
            comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_QP_I, qpI);
            comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_QP_P, qpP);
        } else {
            comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_RATE_CONTROL_METHOD,
                              AMF_VIDEO_ENCODER_HEVC_RATE_CONTROL_METHOD_PEAK_CONSTRAINED_VBR);
            comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_TARGET_BITRATE, targetBps);
            comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_PEAK_BITRATE, (targetBps * 3) / 2);
        }
    } else if (config_.codec == VideoCodec::AV1) {
        comp->SetProperty(AMF_VIDEO_ENCODER_AV1_USAGE,
                          (config_.lowLatency || highFps) ? AMF_VIDEO_ENCODER_AV1_USAGE_LOW_LATENCY
                                                          : AMF_VIDEO_ENCODER_AV1_USAGE_TRANSCODING);
#ifdef AMF_VIDEO_ENCODER_AV1_QUALITY_PRESET
        const auto av1Preset =
            (config_.preset == EncoderPreset::Quality)  ? AMF_VIDEO_ENCODER_AV1_QUALITY_PRESET_QUALITY
          : (config_.preset == EncoderPreset::Balanced) ? AMF_VIDEO_ENCODER_AV1_QUALITY_PRESET_BALANCED
          : (config_.preset == EncoderPreset::Speed)    ? AMF_VIDEO_ENCODER_AV1_QUALITY_PRESET_SPEED
          : (highFps ? AMF_VIDEO_ENCODER_AV1_QUALITY_PRESET_SPEED
                     : (fpsNum >= 60 ? AMF_VIDEO_ENCODER_AV1_QUALITY_PRESET_BALANCED
                                     : AMF_VIDEO_ENCODER_AV1_QUALITY_PRESET_QUALITY));
        comp->SetProperty(AMF_VIDEO_ENCODER_AV1_QUALITY_PRESET, av1Preset);
#endif
#ifdef AMF_VIDEO_ENCODER_AV1_FILLER_DATA
        comp->SetProperty(AMF_VIDEO_ENCODER_AV1_FILLER_DATA, false);
#endif
#ifdef AMF_VIDEO_ENCODER_AV1_ENFORCE_HRD
        comp->SetProperty(AMF_VIDEO_ENCODER_AV1_ENFORCE_HRD, false);
#endif
#ifdef AMF_VIDEO_ENCODER_AV1_HEADER_INSERTION_MODE
        comp->SetProperty(AMF_VIDEO_ENCODER_AV1_HEADER_INSERTION_MODE,
                          AMF_VIDEO_ENCODER_AV1_HEADER_INSERTION_MODE_KEY_FRAME_ALIGNED);
#endif
#ifdef AMF_VIDEO_ENCODER_AV1_OUTPUT_COLOR_PROFILE
        comp->SetProperty(AMF_VIDEO_ENCODER_AV1_OUTPUT_COLOR_PROFILE, AMF_VIDEO_CONVERTER_COLOR_PROFILE_709);
#endif
#ifdef AMF_VIDEO_ENCODER_AV1_OUTPUT_COLOR_PRIMARIES
        comp->SetProperty(AMF_VIDEO_ENCODER_AV1_OUTPUT_COLOR_PRIMARIES, AMF_COLOR_PRIMARIES_BT709);
#endif
#ifdef AMF_VIDEO_ENCODER_AV1_OUTPUT_TRANSFER_CHARACTERISTIC
        comp->SetProperty(AMF_VIDEO_ENCODER_AV1_OUTPUT_TRANSFER_CHARACTERISTIC, AMF_COLOR_TRANSFER_CHARACTERISTIC_BT709);
#endif
        comp->SetProperty(AMF_VIDEO_ENCODER_AV1_FRAMESIZE,
                          AMFConstructSize(config_.width, config_.height));
        comp->SetProperty(AMF_VIDEO_ENCODER_AV1_FRAMERATE, AMFConstructRate(static_cast<amf_uint32>(fpsNum), static_cast<amf_uint32>(fpsDen)));
        comp->SetProperty(AMF_VIDEO_ENCODER_AV1_GOP_SIZE, gop);
        if (config_.rateControl == RateControlMode::CQP) {
            comp->SetProperty(AMF_VIDEO_ENCODER_AV1_RATE_CONTROL_METHOD,
                              AMF_VIDEO_ENCODER_AV1_RATE_CONTROL_METHOD_CONSTANT_QP);
            comp->SetProperty(AMF_VIDEO_ENCODER_AV1_Q_INDEX_INTRA, std::clamp<amf_int64>(qp * 4, 60, 220));
            comp->SetProperty(AMF_VIDEO_ENCODER_AV1_Q_INDEX_INTER, std::clamp<amf_int64>(qp * 4 + 12, 68, 232));
        } else {
            comp->SetProperty(AMF_VIDEO_ENCODER_AV1_TARGET_BITRATE, targetBps);
        }
    }

    res = comp->Init(amf::AMF_SURFACE_NV12, config_.width, config_.height);
    if (res != AMF_OK && config_.rateControl == RateControlMode::QVBR) {
        // Stage 1 fallback: disable Pre-Analysis (unsupported on Polaris/older drivers) while keeping QVBR + 4-Ref.
        LogLine("WARN", "AmfEncoder: Init with PA failed (%d); retrying without Pre-Analysis.", static_cast<int>(res));
        if (config_.codec == VideoCodec::H264) {
            comp->SetProperty(AMF_VIDEO_ENCODER_PRE_ANALYSIS_ENABLE, false);
        } else if (config_.codec == VideoCodec::HEVC) {
            comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_PRE_ANALYSIS_ENABLE, false);
        }
        res = comp->Init(amf::AMF_SURFACE_NV12, config_.width, config_.height);
    }
    if (res != AMF_OK) {
        // Stage 2 fallback: universal 8-bit NV12 + CQP + 1 Ref + 0 B-frames (guaranteed on Polaris through RDNA).
        LogLine("WARN", "AmfEncoder: Stage 1 fallback failed (%d); retrying with 8-bit CQP + 0 B-frames.", static_cast<int>(res));
        bFramesActive_ = false;
        if (config_.codec == VideoCodec::H264) {
            comp->SetProperty(AMF_VIDEO_ENCODER_MAX_NUM_REFRAMES, static_cast<amf_int64>(1));
            comp->SetProperty(AMF_VIDEO_ENCODER_B_PIC_PATTERN, static_cast<amf_int64>(0));
            if (config_.rateControl == RateControlMode::CBR) {
                comp->SetProperty(AMF_VIDEO_ENCODER_USAGE, AMF_VIDEO_ENCODER_USAGE_LOW_LATENCY);
                comp->SetProperty(AMF_VIDEO_ENCODER_QUALITY_PRESET, AMF_VIDEO_ENCODER_QUALITY_PRESET_SPEED);
                comp->SetProperty(AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD,
                                  AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD_CBR);
                comp->SetProperty(AMF_VIDEO_ENCODER_TARGET_BITRATE, targetBps);
                comp->SetProperty(AMF_VIDEO_ENCODER_PEAK_BITRATE, targetBps);
                comp->SetProperty(AMF_VIDEO_ENCODER_VBV_BUFFER_SIZE, std::max<amf_int64>(500000, targetBps / 2));
                comp->SetProperty(AMF_VIDEO_ENCODER_FILLER_DATA_ENABLE, false);
                comp->SetProperty(AMF_VIDEO_ENCODER_ENFORCE_HRD, true);
            } else {
                comp->SetProperty(AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD,
                                  AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD_CONSTANT_QP);
                comp->SetProperty(AMF_VIDEO_ENCODER_QP_I, std::max<amf_int64>(14, qp - 2));
                comp->SetProperty(AMF_VIDEO_ENCODER_QP_P, qp);
            }
        } else if (config_.codec == VideoCodec::HEVC) {
            comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_PROFILE, AMF_VIDEO_ENCODER_HEVC_PROFILE_MAIN);
            comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_COLOR_BIT_DEPTH, static_cast<amf_int64>(AMF_COLOR_BIT_DEPTH_8));
            comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_MAX_NUM_REFRAMES, static_cast<amf_int64>(1));
            comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_RATE_CONTROL_METHOD,
                              AMF_VIDEO_ENCODER_HEVC_RATE_CONTROL_METHOD_CONSTANT_QP);
            comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_QP_I, std::max<amf_int64>(16, qp));
            comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_QP_P, std::min<amf_int64>(42, qp + 3));
        }
        res = comp->Init(amf::AMF_SURFACE_NV12, config_.width, config_.height);
        if (res != AMF_OK) {
            LogLine("ERROR", "AmfEncoder: Init(%ux%u) failed (%d).",
                    config_.width, config_.height, static_cast<int>(res));
            Cleanup();
            return false;
        }
    }

    if (config_.codec == VideoCodec::H264 && bFramesActive_) {
        amf_int64 actualB = 0;
        if (comp->GetProperty(AMF_VIDEO_ENCODER_B_PIC_PATTERN, &actualB) != AMF_OK || actualB <= 0) {
            bFramesActive_ = false;
        }
    }

    // Pre-allocate an 8-surface DX11 ring pool to eliminate per-frame AllocSurface() overhead.
    constexpr size_t kAmfPoolSize = 8;
    surfacePool_.reserve(kAmfPoolSize);
    surfaceTexes_.reserve(kAmfPoolSize);
    for (size_t i = 0; i < kAmfPoolSize; ++i) {
        amf::AMFSurface* s = nullptr;
        if (ctx->AllocSurface(amf::AMF_MEMORY_DX11, amf::AMF_SURFACE_NV12,
                              static_cast<amf_int32>(config_.width),
                              static_cast<amf_int32>(config_.height), &s) == AMF_OK && s) {
            auto* nativeTex = static_cast<ID3D11Texture2D*>(s->GetPlaneAt(0)->GetNative());
            if (nativeTex) {
                surfacePool_.push_back(s);
                surfaceTexes_.push_back(nativeTex);
            } else {
                s->Release();
            }
        }
    }

    LogLine("INFO", "AmfEncoder initialized (%ux%u @ %u fps, codec=%d, pool=%zu).",
            config_.width, config_.height, config_.fpsNum,
            static_cast<int>(config_.codec), surfacePool_.size());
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
    const int64_t frameDurUs = 1'000'000LL / static_cast<int64_t>(std::max(1u, config_.fpsNum));

    // Acquire a free pre-allocated surface from the ring pool (refcount == 1 means GPU is done with it).
    // Skip the pool on Frame 0 so FORCE_PICTURE_TYPE_IDR / INSERT_HEADER never lingers on a reused pool surface!
    amf::AMFSurface* surface = nullptr;
    ID3D11Texture2D* dstTex = nullptr;
    bool fromPool = false;
    if (!firstFrame_ && !forceKeyframe_) {
        for (size_t i = 0; i < surfacePool_.size(); ++i) {
            const size_t idx = (surfacePoolIdx_ + i) % surfacePool_.size();
            auto* cand = static_cast<amf::AMFSurface*>(surfacePool_[idx]);
            if (cand) {
                cand->Acquire();
                const amf_long rc = cand->Release();
                if (rc == 1) {
                    surface = cand;
                    dstTex = surfaceTexes_[idx];
                    surfacePoolIdx_ = (idx + 1) % surfacePool_.size();
                    fromPool = true;
                    break;
                }
            }
        }
    }

    if (!surface) {
        const AMF_RESULT allocRes = ctx->AllocSurface(amf::AMF_MEMORY_DX11, amf::AMF_SURFACE_NV12,
                                                      static_cast<amf_int32>(config_.width),
                                                      static_cast<amf_int32>(config_.height),
                                                      &surface);
        if (allocRes != AMF_OK || !surface) {
            LogLine("ERROR", "AmfEncoder: AllocSurface failed (%d).", static_cast<int>(allocRes));
            return false;
        }
        dstTex = static_cast<ID3D11Texture2D*>(surface->GetPlaneAt(0)->GetNative());
    }
    if (!dstTex) {
        if (!fromPool) surface->Release();
        return false;
    }

    // Pure VRAM GPU-to-GPU copy + non-blocking Flush() so VCE/VCN sees the surface immediately.
    deviceContext_->CopyResource(dstTex, nv12Texture);
    deviceContext_->Flush();

    surface->SetPts(ptsUs * 10LL);
    if (firstFrame_ || forceKeyframe_) {
        if (config_.codec == VideoCodec::H264) {
            surface->SetProperty(AMF_VIDEO_ENCODER_INSERT_SPS, true);
            surface->SetProperty(AMF_VIDEO_ENCODER_INSERT_PPS, true);
            surface->SetProperty(AMF_VIDEO_ENCODER_FORCE_PICTURE_TYPE, AMF_VIDEO_ENCODER_PICTURE_TYPE_IDR);
        } else if (config_.codec == VideoCodec::HEVC) {
            surface->SetProperty(AMF_VIDEO_ENCODER_HEVC_INSERT_HEADER, true);
            surface->SetProperty(AMF_VIDEO_ENCODER_HEVC_FORCE_PICTURE_TYPE, AMF_VIDEO_ENCODER_HEVC_PICTURE_TYPE_IDR);
        } else if (config_.codec == VideoCodec::AV1) {
#ifdef AMF_VIDEO_ENCODER_AV1_FORCE_INSERT_SEQUENCE_HEADER
            surface->SetProperty(AMF_VIDEO_ENCODER_AV1_FORCE_INSERT_SEQUENCE_HEADER, true);
#endif
#ifdef AMF_VIDEO_ENCODER_AV1_FORCE_FRAME_TYPE
            surface->SetProperty(AMF_VIDEO_ENCODER_AV1_FORCE_FRAME_TYPE, AMF_VIDEO_ENCODER_AV1_FORCE_FRAME_TYPE_KEY);
#endif
        }
    }

    AMF_RESULT res = AMF_OK;
    bool submitted = false;
    for (int attempt = 0; attempt < 20; ++attempt) {
        res = comp->SubmitInput(surface);
        if (res == AMF_OK) {
            submitted = true;
            break;
        }
        if (res == AMF_INPUT_FULL || res == AMF_NEED_MORE_INPUT) {
            PullAmfOutputs(comp, config_.codec, bFramesActive_, frameDurUs, dtsQueue_, outPackets, false,
                           [this](std::vector<uint8_t>& b) { PreparePacketBuffer(b); });
            Sleep(1);
            continue;
        }
        LogLine("ERROR", "AmfEncoder: SubmitInput failed (%d).", static_cast<int>(res));
        if (!fromPool) surface->Release();
        return false;
    }
    if (!fromPool) {
        surface->Release();
    }
    if (!submitted) {
        LogLine("WARN", "AmfEncoder: Input queue stayed full; dropping frame.");
        return false;
    }

    firstFrame_ = false;
    forceKeyframe_ = false;
    if (bFramesActive_ && dtsQueue_.empty()) {
        dtsQueue_.push_back(ptsUs - 2 * frameDurUs);
        dtsQueue_.push_back(ptsUs - frameDurUs);
    }
    dtsQueue_.push_back(ptsUs);

    PullAmfOutputs(comp, config_.codec, bFramesActive_, frameDurUs, dtsQueue_, outPackets, false,
                           [this](std::vector<uint8_t>& b) { PreparePacketBuffer(b); });
    return true;
}


bool AmfEncoder::UpdateBitrate(uint32_t bitrateKbps) {
    if (!component_ || config_.rateControl != RateControlMode::CBR) return false;
    auto* comp = static_cast<amf::AMFComponent*>(component_);
    const amf_int64 targetBps = static_cast<amf_int64>(std::clamp(bitrateKbps, 1000u, 20000u)) * 1000LL;
    if (config_.codec == VideoCodec::H264) {
        // Only update TARGET/PEAK bitrate dynamically; mutating VBV_BUFFER_SIZE mid-stream
        // stalls Polaris VCE 3.4 rate-control for 15-30 ms.
        const AMF_RESULT r1 = comp->SetProperty(AMF_VIDEO_ENCODER_TARGET_BITRATE, targetBps);
        comp->SetProperty(AMF_VIDEO_ENCODER_PEAK_BITRATE, targetBps);
#ifdef AMF_VIDEO_ENCODER_MAX_AU_SIZE
        const amf_int64 maxAuBits = std::max<amf_int64>(160000, (targetBps / std::max<amf_int64>(1, config_.fpsNum)) * 3);
        comp->SetProperty(AMF_VIDEO_ENCODER_MAX_AU_SIZE, maxAuBits);
#endif
        if (r1 == AMF_OK) {
            config_.bitrateKbps = bitrateKbps;
            return true;
        }
    }
    return false;
}

bool AmfEncoder::Flush(std::vector<EncodedPacket>& outPackets) {
    if (!component_) {
        return true;
    }
    auto* comp = static_cast<amf::AMFComponent*>(component_);
    const int64_t frameDurUs = 1'000'000LL / static_cast<int64_t>(std::max(1u, config_.fpsNum));
    comp->Drain();
    PullAmfOutputs(comp, config_.codec, bFramesActive_, frameDurUs, dtsQueue_, outPackets, true,
                   [this](std::vector<uint8_t>& b) { PreparePacketBuffer(b); });
    return true;
}

#else

AmfEncoder::~AmfEncoder() = default;
void AmfEncoder::Cleanup() noexcept {}
bool AmfEncoder::Initialize(ID3D11Device*, const EncodeConfig&) { return false; }
bool AmfEncoder::EncodeFrame(ID3D11Texture2D*, int64_t, std::vector<EncodedPacket>&) { return false; }
bool AmfEncoder::Flush(std::vector<EncodedPacket>&) { return true; }
bool AmfEncoder::UpdateBitrate(uint32_t) { return false; }

#endif

}  // namespace fr
