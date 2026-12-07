#include "encode/nvenc_encoder.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#ifdef FR_ENABLE_NVENC
#include <nvEncodeAPI.h>
#endif

namespace fr {

#ifdef FR_ENABLE_NVENC
namespace {

struct NvencApiHolder {
    NV_ENCODE_API_FUNCTION_LIST fn{};
    bool loaded = false;
};

NvencApiHolder& GetApi() {
    static NvencApiHolder holder{};
    return holder;
}

GUID SelectCodecGuid(VideoCodec codec) noexcept {
    switch (codec) {
        case VideoCodec::HEVC:
            return NV_ENC_CODEC_HEVC_GUID;
#ifdef NV_ENC_CODEC_AV1_GUID
        case VideoCodec::AV1:
            return NV_ENC_CODEC_AV1_GUID;
#endif
        case VideoCodec::H264:
        default:
            return NV_ENC_CODEC_H264_GUID;
    }
}

}  // namespace

NvencEncoder::~NvencEncoder() {
    auto& api = GetApi().fn;
    if (encoder_ && GetApi().loaded) {
        for (auto& [tex, reg] : registeredResources_) {
            if (reg) {
                api.nvEncUnregisterResource(encoder_, reg);
            }
        }
        registeredResources_.clear();
        if (bitstreamBuffer_) {
            api.nvEncDestroyBitstreamBuffer(encoder_, bitstreamBuffer_);
            bitstreamBuffer_ = nullptr;
        }
        api.nvEncDestroyEncoder(encoder_);
        encoder_ = nullptr;
    }
    if (dll_) {
        FreeLibrary(dll_);
        dll_ = nullptr;
    }
}

bool NvencEncoder::Initialize(ID3D11Device* device, const EncodeConfig& config) {
    if (!device) {
        return false;
    }
    config_ = config;

    dll_ = LoadLibraryW(L"nvEncodeAPI64.dll");
    if (!dll_) {
        return false;
    }

    using CreateInstanceFn = NVENCSTATUS(NVENCAPI*)(NV_ENCODE_API_FUNCTION_LIST*);
    auto createInstance = reinterpret_cast<CreateInstanceFn>(
        GetProcAddress(dll_, "NvEncodeAPICreateInstance"));
    if (!createInstance) {
        return false;
    }

    auto& api = GetApi();
    api.fn.version = NV_ENCODE_API_FUNCTION_LIST_VER;
    if (createInstance(&api.fn) != NV_ENC_SUCCESS) {
        return false;
    }
    api.loaded = true;

    NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS sessionParams{};
    sessionParams.version = NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER;
    sessionParams.deviceType = NV_ENC_DEVICE_TYPE_DIRECTX;
    sessionParams.device = device;
    sessionParams.apiVersion = NVENCAPI_VERSION;

    if (api.fn.nvEncOpenEncodeSessionEx(&sessionParams, &encoder_) != NV_ENC_SUCCESS) {
        return false;
    }

    const GUID codecGuid = SelectCodecGuid(config_.codec);
    const GUID presetGuid = NV_ENC_PRESET_P5_GUID;
    const NV_ENC_TUNING_INFO tuning =
        config_.lowLatency ? NV_ENC_TUNING_INFO_LOW_LATENCY : NV_ENC_TUNING_INFO_HIGH_QUALITY;

    NV_ENC_PRESET_CONFIG presetCfg{};
    presetCfg.version = NV_ENC_PRESET_CONFIG_VER;
    presetCfg.presetCfg.version = NV_ENC_CONFIG_VER;
    if (api.fn.nvEncGetEncodePresetConfigEx(encoder_, codecGuid, presetGuid, tuning, &presetCfg) !=
        NV_ENC_SUCCESS) {
        return false;
    }

    NV_ENC_CONFIG encCfg = presetCfg.presetCfg;
    const uint32_t qp = std::clamp(config_.qp, 16u, 38u);
    if (config_.rateControl == RateControlMode::QVBR) {
        encCfg.rcParams.rateControlMode = NV_ENC_PARAMS_RC_VBR;
        encCfg.rcParams.targetQuality = static_cast<uint8_t>(
            (config_.codec == VideoCodec::HEVC) ? std::min(40u, qp + 1u) : qp);
        encCfg.rcParams.averageBitRate = 0;
        encCfg.rcParams.maxBitRate = (config_.bitrateKbps * 1250u);
    } else if (config_.rateControl == RateControlMode::CQP) {
        encCfg.rcParams.rateControlMode = NV_ENC_PARAMS_RC_CONSTQP;
        if (config_.codec == VideoCodec::HEVC) {
            encCfg.rcParams.constQP.qpIntra = std::max(16u, qp);
            encCfg.rcParams.constQP.qpInterP = std::min(42u, qp + 3u);
            encCfg.rcParams.constQP.qpInterB = std::min(44u, qp + 4u);
        } else {
            encCfg.rcParams.constQP.qpIntra = std::max(15u, qp - 1u);
            encCfg.rcParams.constQP.qpInterP = std::min(40u, qp + 1u);
            encCfg.rcParams.constQP.qpInterB = std::min(42u, qp + 3u);
        }
    } else {
        encCfg.rcParams.rateControlMode = NV_ENC_PARAMS_RC_VBR;
        encCfg.rcParams.averageBitRate = config_.bitrateKbps * 1000u;
        encCfg.rcParams.maxBitRate = config_.bitrateKbps * 1500u;
    }
    encCfg.gopLength = (config_.fpsNum / std::max(1u, config_.fpsDen)) * std::max(1u, config_.gopSeconds);
    encCfg.rcParams.enableAQ = 1;
    encCfg.rcParams.aqStrength = 8;
    encCfg.rcParams.enableTemporalAQ = 1;
    encCfg.frameIntervalP = 1;  // Synchronous 1-in 1-out (matches single bitstream buffer + VFR DTS)
    if (config_.codec == VideoCodec::H264) {
        encCfg.encodeCodecConfig.h264Config.repeatSPSPPS = 1;
        encCfg.encodeCodecConfig.h264Config.idrPeriod = encCfg.gopLength;
    } else if (config_.codec == VideoCodec::HEVC) {
        encCfg.encodeCodecConfig.hevcConfig.repeatSPSPPS = 1;
        encCfg.encodeCodecConfig.hevcConfig.idrPeriod = encCfg.gopLength;
    }
    usingTenBit_ = false;
    if (config_.codec == VideoCodec::HEVC && config_.tenBit) {
        encCfg.profileGUID = NV_ENC_HEVC_PROFILE_MAIN10_GUID;
        encCfg.encodeCodecConfig.hevcConfig.pixelBitDepthMinus8 = 2;
        usingTenBit_ = true;
    }

    NV_ENC_INITIALIZE_PARAMS initParams{};
    initParams.version = NV_ENC_INITIALIZE_PARAMS_VER;
    initParams.encodeGUID = codecGuid;
    initParams.presetGUID = presetGuid;
    initParams.encodeWidth = config_.width;
    initParams.encodeHeight = config_.height;
    initParams.darWidth = config_.width;
    initParams.darHeight = config_.height;
    initParams.frameRateNum = config_.fpsNum;
    initParams.frameRateDen = config_.fpsDen;
    initParams.enablePTD = 1;
    initParams.tuningInfo = tuning;
    initParams.encodeConfig = &encCfg;

    if (api.fn.nvEncInitializeEncoder(encoder_, &initParams) != NV_ENC_SUCCESS) {
        if (usingTenBit_) {
            usingTenBit_ = false;
            encCfg.profileGUID = NV_ENC_HEVC_PROFILE_MAIN_GUID;
            encCfg.encodeCodecConfig.hevcConfig.pixelBitDepthMinus8 = 0;
            if (api.fn.nvEncInitializeEncoder(encoder_, &initParams) != NV_ENC_SUCCESS) {
                return false;
            }
        } else {
            return false;
        }
    }

    NV_ENC_CREATE_BITSTREAM_BUFFER bsParams{};
    bsParams.version = NV_ENC_CREATE_BITSTREAM_BUFFER_VER;
    if (api.fn.nvEncCreateBitstreamBuffer(encoder_, &bsParams) != NV_ENC_SUCCESS) {
        return false;
    }
    bitstreamBuffer_ = bsParams.bitstreamBuffer;
    return true;
}

bool NvencEncoder::EncodeFrame(ID3D11Texture2D* nv12Texture,
                               int64_t ptsUs,
                               std::vector<EncodedPacket>& outPackets) {
    if (!encoder_ || !nv12Texture) {
        return false;
    }
    auto& api = GetApi().fn;

    void* regResource = nullptr;
    auto it = registeredResources_.find(nv12Texture);
    if (it == registeredResources_.end()) {
        NV_ENC_REGISTER_RESOURCE reg{};
        reg.version = NV_ENC_REGISTER_RESOURCE_VER;
        reg.resourceType = NV_ENC_INPUT_RESOURCE_TYPE_DIRECTX;
        reg.resourceToRegister = nv12Texture;
        reg.width = config_.width;
        reg.height = config_.height;
        reg.bufferFormat = usingTenBit_ ? NV_ENC_BUFFER_FORMAT_YUV420_10BIT : NV_ENC_BUFFER_FORMAT_NV12;
        reg.bufferUsage = NV_ENC_INPUT_IMAGE;
        if (api.nvEncRegisterResource(encoder_, &reg) != NV_ENC_SUCCESS) {
            return false;
        }
        regResource = reg.registeredResource;
        registeredResources_.emplace(nv12Texture, regResource);
    } else {
        regResource = it->second;
    }

    NV_ENC_MAP_INPUT_RESOURCE mapParams{};
    mapParams.version = NV_ENC_MAP_INPUT_RESOURCE_VER;
    mapParams.registeredResource = regResource;
    if (api.nvEncMapInputResource(encoder_, &mapParams) != NV_ENC_SUCCESS) {
        return false;
    }

    NV_ENC_PIC_PARAMS pic{};
    pic.version = NV_ENC_PIC_PARAMS_VER;
    pic.inputWidth = config_.width;
    pic.inputHeight = config_.height;
    pic.inputBuffer = mapParams.mappedResource;
    pic.bufferFmt = mapParams.mappedBufferFmt;
    pic.pictureStruct = NV_ENC_PIC_STRUCT_FRAME;
    pic.outputBitstream = bitstreamBuffer_;
    pic.inputTimeStamp = static_cast<uint64_t>(ptsUs);

    const NVENCSTATUS encStatus = api.nvEncEncodePicture(encoder_, &pic);
    api.nvEncUnmapInputResource(encoder_, mapParams.mappedResource);
    if (encStatus != NV_ENC_SUCCESS && encStatus != NV_ENC_ERR_NEED_MORE_INPUT) {
        return false;
    }

    if (encStatus == NV_ENC_SUCCESS) {
        NV_ENC_LOCK_BITSTREAM lock{};
        lock.version = NV_ENC_LOCK_BITSTREAM_VER;
        lock.outputBitstream = bitstreamBuffer_;
        if (api.nvEncLockBitstream(encoder_, &lock) == NV_ENC_SUCCESS) {
            EncodedPacket pkt{};
            pkt.data.resize(lock.bitstreamSizeInBytes);
            std::memcpy(pkt.data.data(), lock.bitstreamBufferPtr, lock.bitstreamSizeInBytes);
            pkt.ptsUs = static_cast<int64_t>(lock.outputTimeStamp);
            pkt.dtsUs = pkt.ptsUs;
            pkt.keyframe = (lock.pictureType == NV_ENC_PIC_TYPE_IDR);
            outPackets.push_back(std::move(pkt));
            api.nvEncUnlockBitstream(encoder_, bitstreamBuffer_);
        }
    }
    return true;
}

bool NvencEncoder::Flush(std::vector<EncodedPacket>& outPackets) {
    if (!encoder_) {
        return true;
    }
    auto& api = GetApi().fn;
    NV_ENC_PIC_PARAMS eos{};
    eos.version = NV_ENC_PIC_PARAMS_VER;
    eos.encodePicFlags = NV_ENC_PIC_FLAG_EOS;
    eos.outputBitstream = bitstreamBuffer_;
    if (api.nvEncEncodePicture(encoder_, &eos) == NV_ENC_SUCCESS && bitstreamBuffer_) {
        NV_ENC_LOCK_BITSTREAM lock{};
        lock.version = NV_ENC_LOCK_BITSTREAM_VER;
        lock.outputBitstream = bitstreamBuffer_;
        if (api.nvEncLockBitstream(encoder_, &lock) == NV_ENC_SUCCESS) {
            if (lock.bitstreamSizeInBytes > 0 && lock.bitstreamBufferPtr) {
                EncodedPacket pkt{};
                pkt.data.resize(lock.bitstreamSizeInBytes);
                std::memcpy(pkt.data.data(), lock.bitstreamBufferPtr, lock.bitstreamSizeInBytes);
                pkt.ptsUs = static_cast<int64_t>(lock.outputTimeStamp);
                pkt.dtsUs = pkt.ptsUs;
                pkt.keyframe = (lock.pictureType == NV_ENC_PIC_TYPE_IDR);
                outPackets.push_back(std::move(pkt));
            }
            api.nvEncUnlockBitstream(encoder_, bitstreamBuffer_);
        }
    }
    return true;
}

#else

NvencEncoder::~NvencEncoder() = default;
bool NvencEncoder::Initialize(ID3D11Device*, const EncodeConfig&) { return false; }
bool NvencEncoder::EncodeFrame(ID3D11Texture2D*, int64_t, std::vector<EncodedPacket>&) { return false; }
bool NvencEncoder::Flush(std::vector<EncodedPacket>&) { return true; }

#endif

}  // namespace fr
