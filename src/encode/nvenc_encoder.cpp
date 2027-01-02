#include "encode/nvenc_encoder.h"
#include "util/logger.h"

#include <d3d11_4.h>
#include <dxgi.h>

#include <algorithm>
#include <cstring>
#include <vector>

#ifdef FR_ENABLE_NVENC
#include <nvEncodeAPI.h>
#endif

namespace fr {

#ifdef FR_ENABLE_NVENC
namespace {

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

int QueryNvencCap(const NV_ENCODE_API_FUNCTION_LIST& fn,
                  void* encoder,
                  GUID codecGuid,
                  NV_ENC_CAPS cap) noexcept {
    NV_ENC_CAPS_PARAM param{};
    param.version = NV_ENC_CAPS_PARAM_VER;
    param.capsToQuery = cap;
    int val = 0;
    if (fn.nvEncGetEncodeCaps(encoder, codecGuid, &param, &val) == NV_ENC_SUCCESS) {
        return val;
    }
    return 0;
}

}  // namespace

NvencEncoder::~NvencEncoder() {
    auto* api = static_cast<NV_ENCODE_API_FUNCTION_LIST*>(apiTable_);
    if (encoder_ && api) {
        while (!pendingAsyncSlots_.empty()) {
            const PendingAsyncFrame item = pendingAsyncSlots_.front();
            pendingAsyncSlots_.pop_front();
            if (asyncMode_ && item.slot < kBitstreamSlots && completionEvents_[item.slot]) {
                WaitForSingleObject(completionEvents_[item.slot], 500);
            }
            if (item.mappedInput) {
                api->nvEncUnmapInputResource(encoder_, item.mappedInput);
            }
        }
        for (auto& [tex, reg] : registeredResources_) {
            if (reg) {
                api->nvEncUnregisterResource(encoder_, reg);
            }
        }
        registeredResources_.clear();
        for (size_t i = 0; i < kBitstreamSlots; ++i) {
            if (completionEvents_[i]) {
                if (asyncMode_) {
                    NV_ENC_EVENT_PARAMS evParams{};
                    evParams.version = NV_ENC_EVENT_PARAMS_VER;
                    evParams.completionEvent = completionEvents_[i];
                    api->nvEncUnregisterAsyncEvent(encoder_, &evParams);
                }
                CloseHandle(completionEvents_[i]);
                completionEvents_[i] = nullptr;
            }
            if (bitstreamBuffers_[i]) {
                api->nvEncDestroyBitstreamBuffer(encoder_, bitstreamBuffers_[i]);
                bitstreamBuffers_[i] = nullptr;
            }
        }
        api->nvEncDestroyEncoder(encoder_);
        encoder_ = nullptr;
    } else {
        for (size_t i = 0; i < kBitstreamSlots; ++i) {
            if (completionEvents_[i]) {
                CloseHandle(completionEvents_[i]);
                completionEvents_[i] = nullptr;
            }
        }
    }
    pendingAsyncSlots_.clear();
    delete api;
    apiTable_ = nullptr;

    ResetSharedHandleSurfaces();
    for (auto& u : nvUploadTex_) u.Reset();
    nvStagingTex_.Reset();
    ownedNvContext_.Reset();
    ownedNvDevice_.Reset();
    for (auto& s : captureStaging_) s.Reset();
    captureContext_.Reset();
    captureDevice_.Reset();
    if (dll_) {
        FreeLibrary(dll_);
        dll_ = nullptr;
    }
}

bool NvencEncoder::Initialize(ID3D11Device* device, const EncodeConfig& config) {
    crossGpu_ = false;
    usingSharedHandle_ = false;
    hasPendingStaging_ = false;
    stagingWriteIdx_ = 0;
    return InitOnDevice(device, config);
}

bool NvencEncoder::InitializeCrossGpu(ID3D11Device* captureDevice,
                                      uint32_t nvidiaAdapterIndex,
                                      const EncodeConfig& config) {
    if (!captureDevice) return false;

    Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) || !factory) {
        return false;
    }
    Microsoft::WRL::ComPtr<IDXGIAdapter1> nvAdapter;
    if (FAILED(factory->EnumAdapters1(nvidiaAdapterIndex, &nvAdapter)) || !nvAdapter) {
        return false;
    }

    constexpr D3D_FEATURE_LEVEL levels[] = {
        D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0,
    };
    D3D_FEATURE_LEVEL achieved = D3D_FEATURE_LEVEL_11_0;
    const HRESULT hr = D3D11CreateDevice(
        nvAdapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
        D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
        levels, 2, D3D11_SDK_VERSION,
        &ownedNvDevice_, &achieved, &ownedNvContext_);
    if (FAILED(hr) || !ownedNvDevice_ || !ownedNvContext_) {
        LogLine("WARN", "NvencEncoder: Failed to create Optimus D3D11 device on adapter %u (0x%08X).",
                nvidiaAdapterIndex, static_cast<unsigned>(hr));
        return false;
    }

    Microsoft::WRL::ComPtr<ID3D11Multithread> multithread;
    if (SUCCEEDED(ownedNvDevice_.As(&multithread)) && multithread) {
        multithread->SetMultithreadProtected(TRUE);
    }

    captureDevice_ = captureDevice;
    captureDevice_->GetImmediateContext(&captureContext_);
    crossGpu_ = true;
    usingSharedHandle_ = false;
    hasPendingStaging_ = false;
    stagingWriteIdx_ = 0;

    if (!InitOnDevice(ownedNvDevice_.Get(), config)) {
        ownedNvContext_.Reset();
        ownedNvDevice_.Reset();
        captureContext_.Reset();
        captureDevice_.Reset();
        crossGpu_ = false;
        return false;
    }
    return true;
}

bool NvencEncoder::InitOnDevice(ID3D11Device* nvDevice, const EncodeConfig& config) {
    if (!nvDevice) {
        return false;
    }
    config_ = config;
    framesSubmitted_ = 0;
    errorLogCount_ = 0;
    asyncMode_ = false;
    asyncWriteIdx_ = 0;
    bFramesActive_ = false;
    dtsQueue_.clear();
    pendingAsyncSlots_.clear();

    dll_ = LoadLibraryW(L"nvEncodeAPI64.dll");
    if (!dll_) {
        LogLine("WARN", "NvencEncoder: nvEncodeAPI64.dll not found.");
        return false;
    }

    using GetMaxVerFn = NVENCSTATUS(NVENCAPI*)(uint32_t*);
    auto getMaxVer = reinterpret_cast<GetMaxVerFn>(
        GetProcAddress(dll_, "NvEncodeAPIGetMaxSupportedVersion"));
    if (getMaxVer) {
        uint32_t driverMaxVer = 0;
        if (getMaxVer(&driverMaxVer) == NV_ENC_SUCCESS) {
            const uint32_t headerVer = (NVENCAPI_MAJOR_VERSION << 4) | NVENCAPI_MINOR_VERSION;
            if (driverMaxVer < headerVer) {
                LogLine("WARN", "NvencEncoder: NVIDIA driver NVENC API %u.%u is older than build %u.%u; update GPU driver.",
                        driverMaxVer >> 4, driverMaxVer & 0xFu,
                        NVENCAPI_MAJOR_VERSION, NVENCAPI_MINOR_VERSION);
                return false;
            }
        }
    }

    using CreateInstanceFn = NVENCSTATUS(NVENCAPI*)(NV_ENCODE_API_FUNCTION_LIST*);
    auto createInstance = reinterpret_cast<CreateInstanceFn>(
        GetProcAddress(dll_, "NvEncodeAPICreateInstance"));
    if (!createInstance) {
        LogLine("ERROR", "NvencEncoder: NvEncodeAPICreateInstance not found.");
        return false;
    }

    auto* api = new NV_ENCODE_API_FUNCTION_LIST{};
    api->version = NV_ENCODE_API_FUNCTION_LIST_VER;
    if (createInstance(api) != NV_ENC_SUCCESS) {
        delete api;
        LogLine("ERROR", "NvencEncoder: NvEncodeAPICreateInstance failed.");
        return false;
    }
    apiTable_ = api;

    NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS sessionParams{};
    sessionParams.version = NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER;
    sessionParams.deviceType = NV_ENC_DEVICE_TYPE_DIRECTX;
    sessionParams.device = nvDevice;
    sessionParams.apiVersion = NVENCAPI_VERSION;

    NVENCSTATUS st = api->nvEncOpenEncodeSessionEx(&sessionParams, &encoder_);
    if (st != NV_ENC_SUCCESS || !encoder_) {
        LogLine("WARN", "NvencEncoder: nvEncOpenEncodeSessionEx failed (%d).", static_cast<int>(st));
        return false;
    }

    const GUID codecGuid = SelectCodecGuid(config_.codec);
    const bool ultraHighFps = (config_.fpsNum >= 144u);
    const bool highFps = (config_.fpsNum >= 100u);

    // Adaptive preset & tuning:
    // - 144/165 FPS: P3 + Low Latency + single-pass (keeps NVENC silicon well under 100% load with zero game stutter)
    // - 120 FPS:     P4 + Low Latency + single-pass
    // - 30..90 FPS:  P5 + High Quality
    const GUID presetGuid =
        (config_.preset == EncoderPreset::Quality)  ? NV_ENC_PRESET_P6_GUID
      : (config_.preset == EncoderPreset::Balanced) ? NV_ENC_PRESET_P4_GUID
      : (config_.preset == EncoderPreset::Speed)    ? NV_ENC_PRESET_P2_GUID
      : (ultraHighFps ? NV_ENC_PRESET_P3_GUID
                      : (highFps ? NV_ENC_PRESET_P4_GUID : NV_ENC_PRESET_P5_GUID));
    const NV_ENC_TUNING_INFO tuning =
        (config_.lowLatency || highFps) ? NV_ENC_TUNING_INFO_LOW_LATENCY
                                        : NV_ENC_TUNING_INFO_HIGH_QUALITY;

    NV_ENC_PRESET_CONFIG presetCfg{};
    presetCfg.version = NV_ENC_PRESET_CONFIG_VER;
    presetCfg.presetCfg.version = NV_ENC_CONFIG_VER;
    st = api->nvEncGetEncodePresetConfigEx(encoder_, codecGuid, presetGuid, tuning, &presetCfg);
    if (st != NV_ENC_SUCCESS) {
        LogLine("WARN", "NvencEncoder: nvEncGetEncodePresetConfigEx failed (%d) for codec %d.",
                static_cast<int>(st), static_cast<int>(config_.codec));
        return false;
    }

    const bool supportsTempAq = QueryNvencCap(*api, encoder_, codecGuid, NV_ENC_CAPS_SUPPORT_TEMPORAL_AQ) > 0;
    const bool supportsAsync = QueryNvencCap(*api, encoder_, codecGuid, NV_ENC_CAPS_ASYNC_ENCODE_SUPPORT) > 0;

    NV_ENC_CONFIG encCfg = presetCfg.presetCfg;
    const uint32_t qp = std::clamp(config_.qp, 16u, 38u);
    if (config_.rateControl == RateControlMode::QVBR) {
        encCfg.rcParams.rateControlMode = NV_ENC_PARAMS_RC_VBR;
        encCfg.rcParams.targetQuality = static_cast<uint8_t>(
            (config_.codec == VideoCodec::HEVC) ? std::min(40u, qp + 1u) : qp);
        encCfg.rcParams.averageBitRate = 0;
        encCfg.rcParams.maxBitRate = (config_.bitrateKbps * 1250u);
        encCfg.rcParams.multiPass = highFps ? NV_ENC_MULTI_PASS_DISABLED : NV_ENC_TWO_PASS_QUARTER_RESOLUTION;
    } else if (config_.rateControl == RateControlMode::CQP) {
        encCfg.rcParams.rateControlMode = NV_ENC_PARAMS_RC_CONSTQP;
        encCfg.rcParams.multiPass = NV_ENC_MULTI_PASS_DISABLED;  // Single-pass avoids wasted GPU work in CQP
        if (config_.codec == VideoCodec::AV1) {
            // AV1 uses 0..255 QIndex scale (roughly 4x H.264/HEVC QP).
            const uint32_t qIdxI = std::clamp(qp * 4u, 60u, 220u);
            const uint32_t qIdxP = std::clamp(qp * 4u + 12u, 68u, 232u);
            encCfg.rcParams.constQP.qpIntra = qIdxI;
            encCfg.rcParams.constQP.qpInterP = qIdxP;
            encCfg.rcParams.constQP.qpInterB = std::min(240u, qIdxP + 8u);
        } else if (config_.codec == VideoCodec::HEVC) {
            encCfg.rcParams.constQP.qpIntra = std::max(16u, qp);
            encCfg.rcParams.constQP.qpInterP = std::min(42u, qp + 3u);
            encCfg.rcParams.constQP.qpInterB = std::min(44u, qp + 4u);
        } else {
            encCfg.rcParams.constQP.qpIntra = std::max(15u, qp - 1u);
            encCfg.rcParams.constQP.qpInterP = std::min(40u, qp + 1u);
            encCfg.rcParams.constQP.qpInterB = std::min(42u, qp + 3u);
        }
    } else if (config_.rateControl == RateControlMode::CBR) {
        encCfg.rcParams.rateControlMode = NV_ENC_PARAMS_RC_CBR;
        encCfg.rcParams.averageBitRate = config_.bitrateKbps * 1000u;
        encCfg.rcParams.maxBitRate = config_.bitrateKbps * 1000u;
        encCfg.rcParams.vbvBufferSize = config_.bitrateKbps * 1000u;
        encCfg.rcParams.vbvInitialDelay = config_.bitrateKbps * 500u;
        encCfg.rcParams.multiPass = NV_ENC_MULTI_PASS_DISABLED;
    } else {
        encCfg.rcParams.rateControlMode = NV_ENC_PARAMS_RC_VBR;
        encCfg.rcParams.averageBitRate = config_.bitrateKbps * 1000u;
        encCfg.rcParams.maxBitRate = config_.bitrateKbps * 1500u;
        encCfg.rcParams.multiPass = highFps ? NV_ENC_MULTI_PASS_DISABLED : NV_ENC_TWO_PASS_QUARTER_RESOLUTION;
    }

    encCfg.gopLength = (config_.fpsNum / std::max(1u, config_.fpsDen)) * std::max(1u, config_.gopSeconds);
    // Enable 2 B-frames at 30..60 FPS on H.264/HEVC (~15-20% smaller files at identical sharpness);
    // keep 1-in 1-out (0 B-frames) above 60 FPS for minimum latency.
    const bool wantBFrames = !config_.lowLatency && (config_.fpsNum <= 60u) &&
                             (config_.codec == VideoCodec::H264 || config_.codec == VideoCodec::HEVC);
    encCfg.frameIntervalP = wantBFrames ? 3 : 1;

    // Never allocate CUDA lookahead shaders that steal 3D rendering cores from the game.
    encCfg.rcParams.enableLookahead = 0;
    encCfg.rcParams.zeroReorderDelay = wantBFrames ? 0 : 1;

    // Spatial AQ runs on CUDA cores: enable up to 120 FPS for crisp text/edges, disable at 144/165 FPS
    // so pure fixed-function NVENC silicon handles the high frame rate with zero game FPS drop.
    if (ultraHighFps) {
        encCfg.rcParams.enableAQ = 0;
        encCfg.rcParams.enableTemporalAQ = 0;
    } else {
        encCfg.rcParams.enableAQ = 1;
        encCfg.rcParams.aqStrength = highFps ? 5 : 8;
        encCfg.rcParams.enableTemporalAQ =
            (supportsTempAq && !highFps && config_.rateControl != RateControlMode::CQP) ? 1 : 0;
    }

    const uint32_t targetRefs = ultraHighFps ? 1u : (highFps ? 2u : 4u);
    if (config_.codec == VideoCodec::H264) {
        auto& h264 = encCfg.encodeCodecConfig.h264Config;
        encCfg.profileGUID = NV_ENC_H264_PROFILE_HIGH_GUID;
        h264.level = NV_ENC_LEVEL_AUTOSELECT;
        h264.repeatSPSPPS = 1;
        h264.enableFillerDataInsertion = (config_.rateControl == RateControlMode::CBR) ? 1u : 0u;
        h264.idrPeriod = encCfg.gopLength;
        h264.maxNumRefFrames = targetRefs;
        h264.entropyCodingMode = NV_ENC_H264_ENTROPY_CODING_MODE_CABAC;
        h264.adaptiveTransformMode = NV_ENC_H264_ADAPTIVE_TRANSFORM_ENABLE;
        h264.h264VUIParameters.videoSignalTypePresentFlag = 1;
        h264.h264VUIParameters.videoFullRangeFlag = 0;
        h264.h264VUIParameters.colourDescriptionPresentFlag = 1;
        h264.h264VUIParameters.colourPrimaries = static_cast<decltype(h264.h264VUIParameters.colourPrimaries)>(1);
        h264.h264VUIParameters.transferCharacteristics = static_cast<decltype(h264.h264VUIParameters.transferCharacteristics)>(1);
        h264.h264VUIParameters.colourMatrix = static_cast<decltype(h264.h264VUIParameters.colourMatrix)>(1);
    } else if (config_.codec == VideoCodec::HEVC) {
        auto& hevc = encCfg.encodeCodecConfig.hevcConfig;
        hevc.tier = NV_ENC_TIER_HEVC_HIGH;
        hevc.level = NV_ENC_LEVEL_AUTOSELECT;
        hevc.repeatSPSPPS = 1;
        hevc.enableFillerDataInsertion = (config_.rateControl == RateControlMode::CBR) ? 1u : 0u;
        hevc.idrPeriod = encCfg.gopLength;
        hevc.maxNumRefFramesInDPB = targetRefs;
        hevc.hevcVUIParameters.videoSignalTypePresentFlag = 1;
        hevc.hevcVUIParameters.videoFullRangeFlag = 0;
        hevc.hevcVUIParameters.colourDescriptionPresentFlag = 1;
        hevc.hevcVUIParameters.colourPrimaries = static_cast<decltype(hevc.hevcVUIParameters.colourPrimaries)>(1);
        hevc.hevcVUIParameters.transferCharacteristics = static_cast<decltype(hevc.hevcVUIParameters.transferCharacteristics)>(1);
        hevc.hevcVUIParameters.colourMatrix = static_cast<decltype(hevc.hevcVUIParameters.colourMatrix)>(1);
        encCfg.profileGUID = NV_ENC_HEVC_PROFILE_MAIN_GUID;
#if NVENCAPI_MAJOR_VERSION > 12 || (NVENCAPI_MAJOR_VERSION == 12 && NVENCAPI_MINOR_VERSION >= 2)
        hevc.inputBitDepth = NV_ENC_BIT_DEPTH_8;
        hevc.outputBitDepth = NV_ENC_BIT_DEPTH_8;
#else
        hevc.pixelBitDepthMinus8 = 0;
#endif
    }
#ifdef NV_ENC_CODEC_AV1_GUID
    else if (config_.codec == VideoCodec::AV1) {
        auto& av1 = encCfg.encodeCodecConfig.av1Config;
        av1.idrPeriod = encCfg.gopLength;
        av1.repeatSeqHdr = 1;
        av1.maxNumRefFramesInDPB = targetRefs;
        av1.colorRange = 0;  // Studio swing (16-235) matching ColorConverter BT.709
        av1.colorPrimaries = static_cast<decltype(av1.colorPrimaries)>(1);
        av1.transferCharacteristics = static_cast<decltype(av1.transferCharacteristics)>(1);
        av1.matrixCoefficients = static_cast<decltype(av1.matrixCoefficients)>(1);
    }
#endif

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
    initParams.enableEncodeAsync = supportsAsync ? 1u : 0u;
    initParams.enableWeightedPrediction = 0;  // Disabled for Pascal/Volta/Turing driver stability
    initParams.tuningInfo = tuning;
    initParams.encodeConfig = &encCfg;

    st = api->nvEncInitializeEncoder(encoder_, &initParams);
    if (st != NV_ENC_SUCCESS && encCfg.frameIntervalP > 1) {
        // Older Pascal GPUs support H.264 B-frames but not HEVC B-frames; fall back to P-only cleanly.
        encCfg.frameIntervalP = 1;
        encCfg.rcParams.zeroReorderDelay = 1;
        st = api->nvEncInitializeEncoder(encoder_, &initParams);
    }
    if (st != NV_ENC_SUCCESS && initParams.enableEncodeAsync) {
        initParams.enableEncodeAsync = 0;
        st = api->nvEncInitializeEncoder(encoder_, &initParams);
    }
    if (st != NV_ENC_SUCCESS) {
        encCfg.rcParams.enableTemporalAQ = 0;
        encCfg.rcParams.multiPass = NV_ENC_MULTI_PASS_DISABLED;
        st = api->nvEncInitializeEncoder(encoder_, &initParams);
    }
    if (st != NV_ENC_SUCCESS) {
        encCfg.rcParams.enableAQ = 0;
        st = api->nvEncInitializeEncoder(encoder_, &initParams);
        if (st != NV_ENC_SUCCESS) {
            LogLine("WARN", "NvencEncoder: nvEncInitializeEncoder failed (%d) for codec %d.",
                    static_cast<int>(st), static_cast<int>(config_.codec));
            return false;
        }
    }

    asyncMode_ = (initParams.enableEncodeAsync != 0);
    bFramesActive_ = (encCfg.frameIntervalP > 1);
    savedInitParams_.resize(sizeof(initParams));
    std::memcpy(savedInitParams_.data(), &initParams, sizeof(initParams));
    savedEncCfg_.resize(sizeof(encCfg));
    std::memcpy(savedEncCfg_.data(), &encCfg, sizeof(encCfg));
    activeSlotCount_ = bFramesActive_ ? kBitstreamSlots : (asyncMode_ ? 2u : 1u);

    for (size_t i = 0; i < activeSlotCount_; ++i) {
        NV_ENC_CREATE_BITSTREAM_BUFFER bsParams{};
        bsParams.version = NV_ENC_CREATE_BITSTREAM_BUFFER_VER;
        st = api->nvEncCreateBitstreamBuffer(encoder_, &bsParams);
        if (st != NV_ENC_SUCCESS) {
            LogLine("ERROR", "NvencEncoder: nvEncCreateBitstreamBuffer[%zu] failed (%d).", i, static_cast<int>(st));
            return false;
        }
        bitstreamBuffers_[i] = bsParams.bitstreamBuffer;

        if (asyncMode_) {
            completionEvents_[i] = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            if (!completionEvents_[i]) {
                LogLine("ERROR", "NvencEncoder: CreateEventW[%zu] failed.", i);
                return false;
            }
            NV_ENC_EVENT_PARAMS evParams{};
            evParams.version = NV_ENC_EVENT_PARAMS_VER;
            evParams.completionEvent = completionEvents_[i];
            st = api->nvEncRegisterAsyncEvent(encoder_, &evParams);
            if (st != NV_ENC_SUCCESS) {
                LogLine("ERROR", "NvencEncoder: nvEncRegisterAsyncEvent[%zu] failed (%d).", i, static_cast<int>(st));
                CloseHandle(completionEvents_[i]);
                completionEvents_[i] = nullptr;
                return false;
            }
        }
    }

    LogLine("INFO", "NvencEncoder initialized (crossGpu=%d, async=%d, bFrames=%d, %ux%u @ %u fps, preset=%s, codec=%d, AQ=%d).",
            crossGpu_ ? 1 : 0, asyncMode_ ? 1 : 0, bFramesActive_ ? 2 : 0, config_.width, config_.height, config_.fpsNum,
            ultraHighFps ? "P3-LL" : (highFps ? "P4-LL" : "P5-HQ"),
            static_cast<int>(config_.codec), encCfg.rcParams.enableAQ ? 1 : 0);
    return true;
}

void NvencEncoder::ResetSharedHandleSurfaces() {
    usingSharedHandle_ = false;
    for (auto& m : sharedNvMutex_) m.Reset();
    for (auto& t : sharedNvTex_) t.Reset();
    for (auto& m : sharedCaptureMutex_) m.Reset();
    for (auto& t : sharedCaptureTex_) t.Reset();
}

bool NvencEncoder::TryInitSharedHandleSurfaces(const D3D11_TEXTURE2D_DESC& srcDesc) {
    ResetSharedHandleSurfaces();
    Microsoft::WRL::ComPtr<ID3D11Device1> nvDev1;
    if (FAILED(ownedNvDevice_.As(&nvDev1)) || !nvDev1) {
        return false;
    }

    D3D11_TEXTURE2D_DESC shDesc{};
    shDesc.Width = srcDesc.Width;
    shDesc.Height = srcDesc.Height;
    shDesc.MipLevels = 1;
    shDesc.ArraySize = 1;
    shDesc.Format = srcDesc.Format;
    shDesc.SampleDesc.Count = 1;
    shDesc.Usage = D3D11_USAGE_DEFAULT;
    shDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    shDesc.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;

    for (size_t i = 0; i < kBitstreamSlots; ++i) {
        if (FAILED(captureDevice_->CreateTexture2D(&shDesc, nullptr, &sharedCaptureTex_[i])) || !sharedCaptureTex_[i]) {
            ResetSharedHandleSurfaces();
            return false;
        }
        if (FAILED(sharedCaptureTex_[i].As(&sharedCaptureMutex_[i])) || !sharedCaptureMutex_[i]) {
            ResetSharedHandleSurfaces();
            return false;
        }
        Microsoft::WRL::ComPtr<IDXGIResource1> dxgiRes;
        if (FAILED(sharedCaptureTex_[i].As(&dxgiRes)) || !dxgiRes) {
            ResetSharedHandleSurfaces();
            return false;
        }
        HANDLE sharedHandle = nullptr;
        const HRESULT shHr = dxgiRes->CreateSharedHandle(
            nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &sharedHandle);
        if (FAILED(shHr) || !sharedHandle) {
            ResetSharedHandleSurfaces();
            return false;
        }
        const HRESULT openHr = nvDev1->OpenSharedResource1(sharedHandle, IID_PPV_ARGS(&sharedNvTex_[i]));
        CloseHandle(sharedHandle);
        if (FAILED(openHr) || !sharedNvTex_[i] ||
            FAILED(sharedNvTex_[i].As(&sharedNvMutex_[i])) || !sharedNvMutex_[i]) {
            ResetSharedHandleSurfaces();
            return false;
        }
    }

    usingSharedHandle_ = true;
    LogLine("INFO", "NvencEncoder: Enabled zero-memcpy DXGI shared-handle Optimus transfer (%ux%u).",
            srcDesc.Width, srcDesc.Height);
    return true;
}

ID3D11Texture2D* NvencEncoder::TransferSharedSlotToNv(ID3D11Texture2D* nv12Texture, size_t uploadSlot) {
    if (!usingSharedHandle_ || !captureContext_ || !ownedNvContext_ || uploadSlot >= kBitstreamSlots ||
        !sharedCaptureTex_[uploadSlot] || !sharedCaptureMutex_[uploadSlot] ||
        !sharedNvTex_[uploadSlot] || !sharedNvMutex_[uploadSlot] || !nvUploadTex_[uploadSlot]) {
        return nullptr;
    }

    if (sharedCaptureMutex_[uploadSlot]->AcquireSync(0, 100) != S_OK) {
        return nullptr;
    }
    captureContext_->CopyResource(sharedCaptureTex_[uploadSlot].Get(), nv12Texture);
    captureContext_->Flush();
    sharedCaptureMutex_[uploadSlot]->ReleaseSync(1);

    if (sharedNvMutex_[uploadSlot]->AcquireSync(1, 100) != S_OK) {
        return nullptr;
    }
    ownedNvContext_->CopyResource(nvUploadTex_[uploadSlot].Get(), sharedNvTex_[uploadSlot].Get());
    sharedNvMutex_[uploadSlot]->ReleaseSync(0);
    return nvUploadTex_[uploadSlot].Get();
}

bool NvencEncoder::EnsureCrossGpuSurfaces(const D3D11_TEXTURE2D_DESC& srcDesc) {
    if (!captureDevice_ || !ownedNvDevice_) return false;
    bool uploadReady = true;
    for (size_t i = 0; i < kBitstreamSlots; ++i) {
        if (!nvUploadTex_[i]) { uploadReady = false; break; }
        if (usingSharedHandle_ && (!sharedCaptureTex_[i] || !sharedNvTex_[i])) { uploadReady = false; break; }
    }
    const bool ready = uploadReady && (usingSharedHandle_ || (captureStaging_[0] && captureStaging_[1] && nvStagingTex_));
    if (ready &&
        stagingDesc_.Width == srcDesc.Width && stagingDesc_.Height == srcDesc.Height &&
        stagingDesc_.Format == srcDesc.Format) {
        return true;
    }

    auto* api = static_cast<NV_ENCODE_API_FUNCTION_LIST*>(apiTable_);
    if (encoder_ && api) {
        while (!pendingAsyncSlots_.empty()) {
            const PendingAsyncFrame item = pendingAsyncSlots_.front();
            pendingAsyncSlots_.pop_front();
            if (asyncMode_ && item.slot < kBitstreamSlots && completionEvents_[item.slot]) {
                WaitForSingleObject(completionEvents_[item.slot], 500);
            }
            if (item.mappedInput) {
                api->nvEncUnmapInputResource(encoder_, item.mappedInput);
            }
        }
        for (auto& u : nvUploadTex_) {
            if (!u) continue;
            auto it = registeredResources_.find(u.Get());
            if (it != registeredResources_.end()) {
                if (it->second) api->nvEncUnregisterResource(encoder_, it->second);
                registeredResources_.erase(it);
            }
        }
    }

    ResetSharedHandleSurfaces();
    stagingDesc_ = srcDesc;
    for (auto& s : captureStaging_) s.Reset();
    nvStagingTex_.Reset();
    for (auto& u : nvUploadTex_) u.Reset();
    hasPendingStaging_ = false;

    D3D11_TEXTURE2D_DESC stDesc = srcDesc;
    stDesc.Usage = D3D11_USAGE_STAGING;
    stDesc.BindFlags = 0;
    stDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    stDesc.MiscFlags = 0;
    for (size_t i = 0; i < captureStaging_.size(); ++i) {
        if (FAILED(captureDevice_->CreateTexture2D(&stDesc, nullptr, &captureStaging_[i])) || !captureStaging_[i]) {
            return false;
        }
    }

    D3D11_TEXTURE2D_DESC nvStDesc{};
    nvStDesc.Width = srcDesc.Width;
    nvStDesc.Height = srcDesc.Height;
    nvStDesc.MipLevels = 1;
    nvStDesc.ArraySize = 1;
    nvStDesc.Format = srcDesc.Format;
    nvStDesc.SampleDesc.Count = 1;
    nvStDesc.Usage = D3D11_USAGE_STAGING;
    nvStDesc.BindFlags = 0;
    nvStDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(ownedNvDevice_->CreateTexture2D(&nvStDesc, nullptr, &nvStagingTex_)) || !nvStagingTex_) {
        return false;
    }

    D3D11_TEXTURE2D_DESC upDesc{};
    upDesc.Width = srcDesc.Width;
    upDesc.Height = srcDesc.Height;
    upDesc.MipLevels = 1;
    upDesc.ArraySize = 1;
    upDesc.Format = srcDesc.Format;
    upDesc.SampleDesc.Count = 1;
    upDesc.Usage = D3D11_USAGE_DEFAULT;
    upDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    for (size_t i = 0; i < kBitstreamSlots; ++i) {
        if (FAILED(ownedNvDevice_->CreateTexture2D(&upDesc, nullptr, &nvUploadTex_[i])) || !nvUploadTex_[i]) {
            return false;
        }
    }
    // Prefer zero-memcpy DXGI shared-handle transfer when supported; keep staging surfaces as instant fallback.
    (void)TryInitSharedHandleSurfaces(srcDesc);
    return true;
}

ID3D11Texture2D* NvencEncoder::UploadStagingSlotToNv(size_t stagingSlot, size_t uploadSlot) {
    if (!captureContext_ || !ownedNvContext_ || uploadSlot >= kBitstreamSlots ||
        !captureStaging_[stagingSlot] || !nvStagingTex_ || !nvUploadTex_[uploadSlot]) {
        return nullptr;
    }

    D3D11_MAPPED_SUBRESOURCE srcMap{};
    if (FAILED(captureContext_->Map(captureStaging_[stagingSlot].Get(), 0, D3D11_MAP_READ, 0, &srcMap))) {
        return nullptr;
    }

    D3D11_MAPPED_SUBRESOURCE dstMap{};
    if (FAILED(ownedNvContext_->Map(nvStagingTex_.Get(), 0, D3D11_MAP_WRITE, 0, &dstMap))) {
        captureContext_->Unmap(captureStaging_[stagingSlot].Get(), 0);
        return nullptr;
    }

    const uint32_t rowBytes = stagingDesc_.Width;
    const uint32_t totalRows = stagingDesc_.Height + (stagingDesc_.Height / 2u);
    const auto* srcBytes = static_cast<const uint8_t*>(srcMap.pData);
    auto* dstBytes = static_cast<uint8_t*>(dstMap.pData);

    if (srcMap.RowPitch == dstMap.RowPitch && srcMap.RowPitch >= rowBytes) {
        std::memcpy(dstBytes, srcBytes, static_cast<size_t>(srcMap.RowPitch) * totalRows);
    } else {
        const uint32_t copyPitch = std::min({rowBytes, srcMap.RowPitch, dstMap.RowPitch});
        for (uint32_t row = 0; row < totalRows; ++row) {
            std::memcpy(dstBytes + static_cast<size_t>(row) * dstMap.RowPitch,
                        srcBytes + static_cast<size_t>(row) * srcMap.RowPitch,
                        copyPitch);
        }
    }

    ownedNvContext_->Unmap(nvStagingTex_.Get(), 0);
    captureContext_->Unmap(captureStaging_[stagingSlot].Get(), 0);

    ownedNvContext_->CopyResource(nvUploadTex_[uploadSlot].Get(), nvStagingTex_.Get());
    return nvUploadTex_[uploadSlot].Get();
}

void NvencEncoder::DrainAsyncSlot(const PendingAsyncFrame& item, std::vector<EncodedPacket>& outPackets) {
    auto* api = static_cast<NV_ENCODE_API_FUNCTION_LIST*>(apiTable_);
    if (!encoder_ || !api || item.slot >= kBitstreamSlots || !bitstreamBuffers_[item.slot]) {
        return;
    }
    bool ready = true;
    if (asyncMode_ && completionEvents_[item.slot]) {
        ready = (WaitForSingleObject(completionEvents_[item.slot], 2000) == WAIT_OBJECT_0);
    }
    if (ready) {
        NV_ENC_LOCK_BITSTREAM lock{};
        lock.version = NV_ENC_LOCK_BITSTREAM_VER;
        lock.outputBitstream = bitstreamBuffers_[item.slot];
        if (api->nvEncLockBitstream(encoder_, &lock) == NV_ENC_SUCCESS) {
            if (lock.bitstreamSizeInBytes > 0 && lock.bitstreamBufferPtr) {
                EncodedPacket pkt{};
                PreparePacketBuffer(pkt.data);
                pkt.data.resize(lock.bitstreamSizeInBytes);
                std::memcpy(pkt.data.data(), lock.bitstreamBufferPtr, lock.bitstreamSizeInBytes);
                pkt.ptsUs = static_cast<int64_t>(lock.outputTimeStamp);
                if (bFramesActive_ && !dtsQueue_.empty()) {
                    const int64_t frameDurUs = 1'000'000LL / static_cast<int64_t>(std::max(1u, config_.fpsNum));
                    const int64_t rawDts = std::min(dtsQueue_.front(), pkt.ptsUs);
                    dtsQueue_.pop_front();
                    pkt.dtsUs = std::max(rawDts, pkt.ptsUs - 2 * frameDurUs);
                } else {
                    pkt.dtsUs = pkt.ptsUs;
                    if (!dtsQueue_.empty()) dtsQueue_.pop_front();
                }
                pkt.keyframe = (lock.pictureType == NV_ENC_PIC_TYPE_IDR || lock.pictureType == NV_ENC_PIC_TYPE_I);
                outPackets.push_back(std::move(pkt));
            }
            api->nvEncUnlockBitstream(encoder_, bitstreamBuffers_[item.slot]);
        }
    }
    if (item.mappedInput) {
        api->nvEncUnmapInputResource(encoder_, item.mappedInput);
    }
}

bool NvencEncoder::EncodeNativeTexture(ID3D11Texture2D* encodeTex,
                                       int64_t ptsUs,
                                       std::vector<EncodedPacket>& outPackets) {
    auto* api = static_cast<NV_ENCODE_API_FUNCTION_LIST*>(apiTable_);
    if (!encoder_ || !api || !encodeTex) {
        return false;
    }

    void* regResource = nullptr;
    auto it = registeredResources_.find(encodeTex);
    if (it == registeredResources_.end()) {
        NV_ENC_REGISTER_RESOURCE reg{};
        reg.version = NV_ENC_REGISTER_RESOURCE_VER;
        reg.resourceType = NV_ENC_INPUT_RESOURCE_TYPE_DIRECTX;
        reg.resourceToRegister = encodeTex;
        reg.width = config_.width;
        reg.height = config_.height;
        reg.bufferFormat = NV_ENC_BUFFER_FORMAT_NV12;
        reg.bufferUsage = NV_ENC_INPUT_IMAGE;
        const NVENCSTATUS regSt = api->nvEncRegisterResource(encoder_, &reg);
        if (regSt != NV_ENC_SUCCESS) {
            if (errorLogCount_++ < 5) {
                LogLine("ERROR", "NvencEncoder: nvEncRegisterResource failed (%d).", static_cast<int>(regSt));
            }
            return false;
        }
        regResource = reg.registeredResource;
        registeredResources_.emplace(encodeTex, regResource);
    } else {
        regResource = it->second;
    }

    NV_ENC_MAP_INPUT_RESOURCE mapParams{};
    mapParams.version = NV_ENC_MAP_INPUT_RESOURCE_VER;
    mapParams.registeredResource = regResource;
    const NVENCSTATUS mapSt = api->nvEncMapInputResource(encoder_, &mapParams);
    if (mapSt != NV_ENC_SUCCESS) {
        if (errorLogCount_++ < 5) {
            LogLine("ERROR", "NvencEncoder: nvEncMapInputResource failed (%d).", static_cast<int>(mapSt));
        }
        return false;
    }

    const size_t slot = (activeSlotCount_ > 1u) ? asyncWriteIdx_ : 0u;

    NV_ENC_PIC_PARAMS pic{};
    pic.version = NV_ENC_PIC_PARAMS_VER;
    pic.inputWidth = config_.width;
    pic.inputHeight = config_.height;
    pic.inputBuffer = mapParams.mappedResource;
    pic.bufferFmt = mapParams.mappedBufferFmt;
    pic.pictureStruct = NV_ENC_PIC_STRUCT_FRAME;
    pic.outputBitstream = bitstreamBuffers_[slot];
    pic.completionEvent = asyncMode_ ? completionEvents_[slot] : nullptr;
    pic.inputTimeStamp = static_cast<uint64_t>(ptsUs);
    if (framesSubmitted_ == 0) {
        pic.encodePicFlags = static_cast<uint32_t>(NV_ENC_PIC_FLAG_FORCEIDR | NV_ENC_PIC_FLAG_OUTPUT_SPSPPS);
    }

    const NVENCSTATUS encStatus = api->nvEncEncodePicture(encoder_, &pic);
    if (encStatus != NV_ENC_SUCCESS && encStatus != NV_ENC_ERR_NEED_MORE_INPUT) {
        api->nvEncUnmapInputResource(encoder_, mapParams.mappedResource);
        if (errorLogCount_++ < 5) {
            LogLine("ERROR", "NvencEncoder: nvEncEncodePicture failed (%d).", static_cast<int>(encStatus));
        }
        return false;
    }
    ++framesSubmitted_;
    if (bFramesActive_) {
        const int64_t frameDurUs = 1'000'000LL / static_cast<int64_t>(std::max(1u, config_.fpsNum));
        if (dtsQueue_.empty()) {
            dtsQueue_.push_back(ptsUs - 2 * frameDurUs);
            dtsQueue_.push_back(ptsUs - frameDurUs);
        }
        dtsQueue_.push_back(ptsUs);
    }

    pendingAsyncSlots_.push_back(PendingAsyncFrame{slot, mapParams.mappedResource});
    if (activeSlotCount_ > 1u) {
        asyncWriteIdx_ = (asyncWriteIdx_ + 1u) % activeSlotCount_;
    }

    if (encStatus == NV_ENC_SUCCESS) {
        const size_t keepInFlight = (asyncMode_ && !bFramesActive_) ? 1u : 0u;
        while (pendingAsyncSlots_.size() > keepInFlight) {
            const PendingAsyncFrame readyItem = pendingAsyncSlots_.front();
            pendingAsyncSlots_.pop_front();
            DrainAsyncSlot(readyItem, outPackets);
        }
    }
    return true;
}

bool NvencEncoder::EncodeFrame(ID3D11Texture2D* nv12Texture,
                               int64_t ptsUs,
                               std::vector<EncodedPacket>& outPackets) {
    if (!encoder_ || !apiTable_ || !nv12Texture) {
        return false;
    }

    if (!crossGpu_) {
        return EncodeNativeTexture(nv12Texture, ptsUs, outPackets);
    }

    // Pipelined 2-slot Optimus transfer: kick off async CopyResource for frame N into writeSlot,
    // while mapping & encoding already-completed frame N-1 from readSlot (zero GPU pipeline stall).
    D3D11_TEXTURE2D_DESC srcDesc{};
    nv12Texture->GetDesc(&srcDesc);
    if (!EnsureCrossGpuSurfaces(srcDesc)) {
        return false;
    }

    if (usingSharedHandle_) {
        const size_t uploadSlot = (activeSlotCount_ > 1u) ? asyncWriteIdx_ : 0u;
        if (ID3D11Texture2D* nvTex = TransferSharedSlotToNv(nv12Texture, uploadSlot)) {
            return EncodeNativeTexture(nvTex, ptsUs, outPackets);
        }
        LogLine("WARN", "NvencEncoder: Shared-handle transfer failed; falling back to 2-slot staging ring.");
        ResetSharedHandleSurfaces();
    }

    const size_t writeSlot = stagingWriteIdx_;
    const size_t readSlot = 1u - writeSlot;
    captureContext_->CopyResource(captureStaging_[writeSlot].Get(), nv12Texture);
    captureContext_->Flush();

    if (!hasPendingStaging_) {
        hasPendingStaging_ = true;
        pendingStagingPts_ = ptsUs;
        stagingWriteIdx_ = readSlot;
        return true;
    }

    const int64_t encodePts = pendingStagingPts_;
    pendingStagingPts_ = ptsUs;
    stagingWriteIdx_ = readSlot;

    const size_t uploadSlot = (activeSlotCount_ > 1u) ? asyncWriteIdx_ : 0u;
    ID3D11Texture2D* nvTex = UploadStagingSlotToNv(readSlot, uploadSlot);
    if (!nvTex) {
        return false;
    }
    return EncodeNativeTexture(nvTex, encodePts, outPackets);
}


bool NvencEncoder::UpdateBitrate(uint32_t bitrateKbps) {
    if (!encoder_ || !apiTable_ || config_.rateControl != RateControlMode::CBR) return false;
    if (savedInitParams_.size() != sizeof(NV_ENC_INITIALIZE_PARAMS) ||
        savedEncCfg_.size() != sizeof(NV_ENC_CONFIG)) {
        return false;
    }
    auto* api = static_cast<NV_ENCODE_API_FUNCTION_LIST*>(apiTable_);
    if (!api->nvEncReconfigureEncoder) return false;

    const uint32_t clampedKbps = std::clamp(bitrateKbps, 1000u, 20000u);
    NV_ENC_INITIALIZE_PARAMS initParams{};
    NV_ENC_CONFIG encCfg{};
    std::memcpy(&initParams, savedInitParams_.data(), sizeof(initParams));
    std::memcpy(&encCfg, savedEncCfg_.data(), sizeof(encCfg));

    encCfg.rcParams.rateControlMode = NV_ENC_PARAMS_RC_CBR;
    encCfg.rcParams.averageBitRate = clampedKbps * 1000u;
    encCfg.rcParams.maxBitRate = clampedKbps * 1000u;
    encCfg.rcParams.vbvBufferSize = clampedKbps * 1000u;
    encCfg.rcParams.vbvInitialDelay = clampedKbps * 500u;
    initParams.encodeConfig = &encCfg;

    NV_ENC_RECONFIGURE_PARAMS reconf{};
    reconf.version = NV_ENC_RECONFIGURE_PARAMS_VER;
    reconf.reInitEncodeParams = initParams;
    reconf.forceIDR = 0;

    if (api->nvEncReconfigureEncoder(encoder_, &reconf) == NV_ENC_SUCCESS) {
        config_.bitrateKbps = clampedKbps;
        std::memcpy(savedEncCfg_.data(), &encCfg, sizeof(encCfg));
        return true;
    }
    return false;
}

bool NvencEncoder::Flush(std::vector<EncodedPacket>& outPackets) {
    auto* api = static_cast<NV_ENCODE_API_FUNCTION_LIST*>(apiTable_);
    if (!encoder_ || !api) {
        return true;
    }

    if (crossGpu_ && hasPendingStaging_) {
        const size_t lastSlot = 1u - stagingWriteIdx_;
        hasPendingStaging_ = false;
        const size_t uploadSlot = (activeSlotCount_ > 1u) ? asyncWriteIdx_ : 0u;
        if (ID3D11Texture2D* nvTex = UploadStagingSlotToNv(lastSlot, uploadSlot)) {
            EncodeNativeTexture(nvTex, pendingStagingPts_, outPackets);
        }
    }

    if (framesSubmitted_ > 0) {
        // Send EOS before draining buffered B-frame slots so NVENC flushes reordered frames into their
        // already-submitted outputBitstream buffers.
        NV_ENC_PIC_PARAMS eos{};
        eos.version = NV_ENC_PIC_PARAMS_VER;
        eos.encodePicFlags = NV_ENC_PIC_FLAG_EOS;
        eos.outputBitstream = nullptr;
        eos.completionEvent = nullptr;
        (void)api->nvEncEncodePicture(encoder_, &eos);
    }

    while (!pendingAsyncSlots_.empty()) {
        const PendingAsyncFrame readyItem = pendingAsyncSlots_.front();
        pendingAsyncSlots_.pop_front();
        DrainAsyncSlot(readyItem, outPackets);
    }
    return true;
}

#else

NvencEncoder::~NvencEncoder() = default;
bool NvencEncoder::Initialize(ID3D11Device*, const EncodeConfig&) { return false; }
bool NvencEncoder::InitializeCrossGpu(ID3D11Device*, uint32_t, const EncodeConfig&) { return false; }
bool NvencEncoder::EncodeFrame(ID3D11Texture2D*, int64_t, std::vector<EncodedPacket>&) { return false; }
bool NvencEncoder::Flush(std::vector<EncodedPacket>&) { return true; }

#endif

}  // namespace fr
