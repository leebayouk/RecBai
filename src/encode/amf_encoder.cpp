#include "encode/amf_encoder.h"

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

void PullAmfOutputs(amf::AMFComponent* comp, std::vector<EncodedPacket>& outPackets) {
    while (true) {
        amf::AMFDataPtr data;
        const AMF_RESULT res = comp->QueryOutput(&data);
        if (res == AMF_REPEAT || !data || res != AMF_OK) {
            break;
        }
        amf::AMFBufferPtr buffer(data);
        if (buffer && buffer->GetSize() > 0) {
            EncodedPacket pkt{};
            pkt.data.resize(buffer->GetSize());
            std::memcpy(pkt.data.data(), buffer->GetNative(), buffer->GetSize());
            pkt.ptsUs = data->GetPts() / 10LL;
            pkt.dtsUs = pkt.ptsUs;
            amf_int64 frameType = 0;
            if (buffer->GetProperty(AMF_VIDEO_ENCODER_OUTPUT_DATA_TYPE, &frameType) == AMF_OK) {
                pkt.keyframe = (frameType == AMF_VIDEO_ENCODER_OUTPUT_DATA_TYPE_IDR ||
                                frameType == AMF_VIDEO_ENCODER_OUTPUT_DATA_TYPE_I);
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
    if (dll_) {
        FreeLibrary(dll_);
        dll_ = nullptr;
    }
}

bool AmfEncoder::Initialize(ID3D11Device* device, const EncodeConfig& config) {
    if (!device) {
        return false;
    }
    config_ = config;

    dll_ = LoadLibraryW(L"amfrt64.dll");
    if (!dll_) {
        return false;
    }

    auto initFn = reinterpret_cast<AMFInit_Fn>(GetProcAddress(dll_, AMF_INIT_FUNCTION_NAME));
    if (!initFn) {
        return false;
    }

    amf::AMFFactory* factory = nullptr;
    if (initFn(AMF_FULL_VERSION, &factory) != AMF_OK || !factory) {
        return false;
    }

    amf::AMFContext* ctx = nullptr;
    if (factory->CreateContext(&ctx) != AMF_OK || !ctx) {
        return false;
    }
    if (ctx->InitDX11(device) != AMF_OK) {
        ctx->Release();
        return false;
    }
    context_ = ctx;

    amf::AMFComponent* comp = nullptr;
    if (factory->CreateComponent(ctx, CodecToAmfComponent(config_.codec), &comp) != AMF_OK ||
        !comp) {
        return false;
    }
    component_ = comp;

    if (config_.codec == VideoCodec::H264) {
        comp->SetProperty(AMF_VIDEO_ENCODER_USAGE,
                          config_.lowLatency ? AMF_VIDEO_ENCODER_USAGE_LOW_LATENCY
                                             : AMF_VIDEO_ENCODER_USAGE_TRANSCONDING);
        if (config_.rateControl == RateControlMode::CQP) {
            const amf_int64 qp = static_cast<amf_int64>(std::clamp(config_.qp, 14u, 38u));
            comp->SetProperty(AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD,
                              AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD_CONSTANT_QP);
            comp->SetProperty(AMF_VIDEO_ENCODER_QP_I, qp);
            comp->SetProperty(AMF_VIDEO_ENCODER_QP_P, qp);
        } else {
            comp->SetProperty(AMF_VIDEO_ENCODER_TARGET_BITRATE,
                              static_cast<amf_int64>(config_.bitrateKbps) * 1000LL);
        }
        comp->SetProperty(AMF_VIDEO_ENCODER_FRAMESIZE,
                          AMFConstructSize(config_.width, config_.height));
        comp->SetProperty(AMF_VIDEO_ENCODER_FRAMERATE,
                          AMFConstructRate(config_.fpsNum, std::max(1u, config_.fpsDen)));
    }

    if (comp->Init(amf::AMF_SURFACE_NV12, config_.width, config_.height) != AMF_OK) {
        return false;
    }
    return true;
}

bool AmfEncoder::EncodeFrame(ID3D11Texture2D* nv12Texture,
                             int64_t ptsUs,
                             std::vector<EncodedPacket>& outPackets) {
    if (!context_ || !component_ || !nv12Texture) {
        return false;
    }
    auto* ctx = static_cast<amf::AMFContext*>(context_);
    auto* comp = static_cast<amf::AMFComponent*>(component_);

    amf::AMFSurface* surface = nullptr;
    if (ctx->CreateSurfaceFromDX11Native(nv12Texture, &surface, nullptr) != AMF_OK || !surface) {
        return false;
    }
    surface->SetPts(ptsUs * 10LL);

    const AMF_RESULT res = comp->SubmitInput(surface);
    surface->Release();
    if (res != AMF_OK && res != AMF_INPUT_FULL) {
        return false;
    }

    PullAmfOutputs(comp, outPackets);
    return true;
}

bool AmfEncoder::Flush(std::vector<EncodedPacket>& outPackets) {
    if (!component_) {
        return true;
    }
    auto* comp = static_cast<amf::AMFComponent*>(component_);
    comp->Drain();
    PullAmfOutputs(comp, outPackets);
    return true;
}

#else

AmfEncoder::~AmfEncoder() = default;
bool AmfEncoder::Initialize(ID3D11Device*, const EncodeConfig&) { return false; }
bool AmfEncoder::EncodeFrame(ID3D11Texture2D*, int64_t, std::vector<EncodedPacket>&) { return false; }
bool AmfEncoder::Flush(std::vector<EncodedPacket>&) { return true; }

#endif

}  // namespace fr
