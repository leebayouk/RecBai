#include "encode/mf_hw_encoder.h"
#include "util/logger.h"

#include <dxgi.h>
#include <initguid.h>
#include <strmif.h>
#include <codecapi.h>
#include <mferror.h>
#include <mfreadwrite.h>

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

namespace fr {
namespace {

GUID CodecToMfSubtype(VideoCodec codec) noexcept {
    switch (codec) {
        case VideoCodec::HEVC:
            return MFVideoFormat_HEVC;
        case VideoCodec::AV1:
            return MFVideoFormat_AV1;
        case VideoCodec::H264:
        default:
            return MFVideoFormat_H264;
    }
}

std::string GetMftFriendlyName(IMFActivate* act) {
    if (!act) return "Unknown MFT";
    wchar_t* nameW = nullptr;
    UINT32 len = 0;
    if (FAILED(act->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &nameW, &len)) || !nameW) {
        return "Hardware MFT";
    }
    const int needed = WideCharToMultiByte(CP_UTF8, 0, nameW, -1, nullptr, 0, nullptr, nullptr);
    std::string out;
    if (needed > 1) {
        out.resize(static_cast<size_t>(needed - 1));
        WideCharToMultiByte(CP_UTF8, 0, nameW, -1, out.data(), needed, nullptr, nullptr);
    }
    CoTaskMemFree(nameW);
    return out.empty() ? "Hardware MFT" : out;
}

bool GetDeviceAdapterLuid(ID3D11Device* device, UINT64& outLuid) {
    if (!device) return false;
    Microsoft::WRL::ComPtr<IDXGIDevice> dxgiDev;
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&dxgiDev))) || !dxgiDev) return false;
    Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
    if (FAILED(dxgiDev->GetAdapter(&adapter)) || !adapter) return false;
    DXGI_ADAPTER_DESC desc{};
    if (FAILED(adapter->GetDesc(&desc))) return false;
    outLuid = 0;
    std::memcpy(&outLuid, &desc.AdapterLuid, sizeof(outLuid));
    return true;
}

}  // namespace

MfHwEncoder::~MfHwEncoder() {
    if (encoder_) {
        encoder_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
        encoder_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
        eventGen_.Reset();
        encoder_.Reset();
    }
    stagingTex_.Reset();
    dxgiManager_.Reset();
    deviceContext_.Reset();
    device_.Reset();
    if (mfStarted_) {
        MFShutdown();
        mfStarted_ = false;
    }
}

void MfHwEncoder::RefreshOutputStreamInfo() {
    MFT_OUTPUT_STREAM_INFO streamInfo{};
    if (encoder_ && SUCCEEDED(encoder_->GetOutputStreamInfo(outputStreamId_, &streamInfo))) {
        outputProvidesSamples_ =
            (streamInfo.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES |
                                   MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;
        if (streamInfo.cbSize > 0) {
            outputBufferSize_ = streamInfo.cbSize;
        } else if (outputBufferSize_ == 0) {
            outputBufferSize_ = config_.width * config_.height;
        }
    }
}

bool MfHwEncoder::TryInitializeCandidate(IMFActivate* activate, bool useD3dManager) {
    if (!activate) return false;
    const std::string name = GetMftFriendlyName(activate);

    encoder_.Reset();
    eventGen_.Reset();
    isAsyncMft_ = false;
    useD3dManager_ = useD3dManager;
    pendingNeedInput_ = 0;
    framesSubmitted_ = 0;
    inputStreamId_ = 0;
    outputStreamId_ = 0;

    HRESULT hr = activate->ActivateObject(IID_PPV_ARGS(&encoder_));
    if (FAILED(hr) || !encoder_) {
        LogLine("WARN", "MfHwEncoder: ActivateObject('%s') failed (0x%08X).",
                name.c_str(), static_cast<unsigned>(hr));
        return false;
    }

    Microsoft::WRL::ComPtr<IMFAttributes> mftAttrs;
    if (SUCCEEDED(encoder_->GetAttributes(&mftAttrs)) && mftAttrs) {
        UINT32 isAsync = 0;
        if (SUCCEEDED(mftAttrs->GetUINT32(MF_TRANSFORM_ASYNC, &isAsync)) && isAsync) {
            mftAttrs->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE);
            if (SUCCEEDED(encoder_.As(&eventGen_)) && eventGen_) {
                isAsyncMft_ = true;
            }
        }
    }

    if (useD3dManager && dxgiManager_) {
        hr = encoder_->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER,
                                      reinterpret_cast<ULONG_PTR>(dxgiManager_.Get()));
        if (FAILED(hr)) {
            LogLine("WARN", "MfHwEncoder: SET_D3D_MANAGER rejected by '%s' (0x%08X).",
                    name.c_str(), static_cast<unsigned>(hr));
            encoder_.Reset();
            eventGen_.Reset();
            return false;
        }
    }

    DWORD inCount = 0, outCount = 0;
    if (SUCCEEDED(encoder_->GetStreamCount(&inCount, &outCount)) && inCount > 0 && outCount > 0) {
        std::vector<DWORD> inIds(inCount, 0);
        std::vector<DWORD> outIds(outCount, 0);
        if (SUCCEEDED(encoder_->GetStreamIDs(inCount, inIds.data(), outCount, outIds.data()))) {
            inputStreamId_ = inIds[0];
            outputStreamId_ = outIds[0];
        }
    }

    Microsoft::WRL::ComPtr<IMFMediaType> outType;
    MFCreateMediaType(&outType);
    outType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    outType->SetGUID(MF_MT_SUBTYPE, CodecToMfSubtype(config_.codec));
    outType->SetUINT32(MF_MT_AVG_BITRATE, config_.bitrateKbps * 1000u);
    outType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    MFSetAttributeSize(outType.Get(), MF_MT_FRAME_SIZE, config_.width, config_.height);
    MFSetAttributeRatio(outType.Get(), MF_MT_FRAME_RATE, config_.fpsNum, config_.fpsDen);
    MFSetAttributeRatio(outType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);

    hr = encoder_->SetOutputType(outputStreamId_, outType.Get(), 0);
    if (FAILED(hr)) {
        LogLine("WARN", "MfHwEncoder: SetOutputType failed on '%s' (0x%08X).",
                name.c_str(), static_cast<unsigned>(hr));
        encoder_.Reset();
        eventGen_.Reset();
        return false;
    }

    Microsoft::WRL::ComPtr<IMFMediaType> inType;
    MFCreateMediaType(&inType);
    inType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    inType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    inType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    inType->SetUINT32(MF_MT_DEFAULT_STRIDE, config_.width);
    MFSetAttributeSize(inType.Get(), MF_MT_FRAME_SIZE, config_.width, config_.height);
    MFSetAttributeRatio(inType.Get(), MF_MT_FRAME_RATE, config_.fpsNum, config_.fpsDen);
    MFSetAttributeRatio(inType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);

    hr = encoder_->SetInputType(inputStreamId_, inType.Get(), 0);
    if (FAILED(hr)) {
        LogLine("WARN", "MfHwEncoder: SetInputType(NV12) failed on '%s' (0x%08X).",
                name.c_str(), static_cast<unsigned>(hr));
        encoder_.Reset();
        eventGen_.Reset();
        return false;
    }

    // Configure rate control / GOP / initial keyframe after types are negotiated (required by Intel QSV MFTs).
    Microsoft::WRL::ComPtr<ICodecAPI> codecApi;
    if (SUCCEEDED(encoder_.As(&codecApi)) && codecApi) {
        VARIANT var{};
        if (config_.rateControl == RateControlMode::CQP || config_.rateControl == RateControlMode::QVBR) {
            var.vt = VT_UI4;
            var.ulVal = eAVEncCommonRateControlMode_Quality;
            codecApi->SetValue(&CODECAPI_AVEncCommonRateControlMode, &var);

            const uint32_t clampedQp = std::clamp(config_.qp, 14u, 38u);
            const uint32_t mfQuality = 100u - ((clampedQp - 14u) * 80u) / 24u;
            var.vt = VT_UI4;
            var.ulVal = mfQuality;
            codecApi->SetValue(&CODECAPI_AVEncCommonQuality, &var);
        } else if (config_.rateControl == RateControlMode::CBR) {
            var.vt = VT_UI4;
            var.ulVal = eAVEncCommonRateControlMode_CBR;
            codecApi->SetValue(&CODECAPI_AVEncCommonRateControlMode, &var);

            var.vt = VT_UI4;
            var.ulVal = config_.bitrateKbps * 1000u;
            codecApi->SetValue(&CODECAPI_AVEncCommonMeanBitRate, &var);
        } else {
            var.vt = VT_UI4;
            var.ulVal = eAVEncCommonRateControlMode_UnconstrainedVBR;
            codecApi->SetValue(&CODECAPI_AVEncCommonRateControlMode, &var);

            var.vt = VT_UI4;
            var.ulVal = config_.bitrateKbps * 1000u;
            codecApi->SetValue(&CODECAPI_AVEncCommonMeanBitRate, &var);
        }

        var.vt = VT_UI4;
        var.ulVal = (config_.fpsNum / std::max(1u, config_.fpsDen)) * std::max(1u, config_.gopSeconds);
        codecApi->SetValue(&CODECAPI_AVEncMPVGOPSize, &var);

        var.vt = VT_UI4;
        var.ulVal = 70u;  // Higher compression efficiency on Intel QSV & NVIDIA MFT
        codecApi->SetValue(&CODECAPI_AVEncCommonQualityVsSpeed, &var);

        if (config_.codec == VideoCodec::H264) {
            var.vt = VT_BOOL;
            var.boolVal = VARIANT_TRUE;
            codecApi->SetValue(&CODECAPI_AVEncH264CABACEnable, &var);
        }

        if (config_.lowLatency) {
            var.vt = VT_BOOL;
            var.boolVal = VARIANT_TRUE;
            codecApi->SetValue(&CODECAPI_AVLowLatencyMode, &var);
        }

        var.vt = VT_UI4;
        var.ulVal = 1;
        codecApi->SetValue(&CODECAPI_AVEncVideoForceKeyFrame, &var);
    }

    RefreshOutputStreamInfo();

    hr = encoder_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    if (FAILED(hr)) {
        LogLine("WARN", "MfHwEncoder: BEGIN_STREAMING failed on '%s' (0x%08X).",
                name.c_str(), static_cast<unsigned>(hr));
        encoder_.Reset();
        eventGen_.Reset();
        return false;
    }
    encoder_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);

    LogLine("INFO", "MfHwEncoder: Initialized '%s' (async=%d, zeroCopyD3D=%d, %ux%u @ %u fps).",
            name.c_str(), isAsyncMft_ ? 1 : 0, useD3dManager_ ? 1 : 0,
            config_.width, config_.height, config_.fpsNum);
    return true;
}

bool MfHwEncoder::Initialize(ID3D11Device* device, const EncodeConfig& config) {
    if (!device) {
        return false;
    }
    config_ = config;
    device_ = device;
    device_->GetImmediateContext(&deviceContext_);
    isAsyncMft_ = false;
    useD3dManager_ = true;
    pendingNeedInput_ = 0;

    HRESULT hr = MFStartup(MF_VERSION, MFSTARTUP_LITE);
    if (FAILED(hr)) {
        LogLine("ERROR", "MfHwEncoder: MFStartup failed (0x%08X).", static_cast<unsigned>(hr));
        return false;
    }
    mfStarted_ = true;

    hr = MFCreateDXGIDeviceManager(&resetToken_, &dxgiManager_);
    if (FAILED(hr) || FAILED(dxgiManager_->ResetDevice(device, resetToken_))) {
        LogLine("ERROR", "MfHwEncoder: MFCreateDXGIDeviceManager failed.");
        return false;
    }

    MFT_REGISTER_TYPE_INFO outTypeInfo{};
    outTypeInfo.guidMajorType = MFMediaType_Video;
    outTypeInfo.guidSubtype = CodecToMfSubtype(config_.codec);

    auto tryList = [&](IMFActivate** activates, UINT32 count, bool allowD3d, bool allowStaging) -> bool {
        if (!activates || count == 0) return false;
        bool ok = false;
        if (allowD3d) {
            for (UINT32 i = 0; i < count && !ok; ++i) {
                ok = TryInitializeCandidate(activates[i], true);
            }
        }
        if (!ok && allowStaging) {
            for (UINT32 i = 0; i < count && !ok; ++i) {
                ok = TryInitializeCandidate(activates[i], false);
            }
        }
        for (UINT32 i = 0; i < count; ++i) {
            activates[i]->Release();
        }
        CoTaskMemFree(activates);
        return ok;
    };

    // Pass 1: Prefer hardware MFT bound to the exact D3D11 adapter LUID (prevents Intel/NVIDIA mismatch on Optimus).
    UINT64 adapterLuid = 0;
    if (GetDeviceAdapterLuid(device, adapterLuid)) {
        Microsoft::WRL::ComPtr<IMFAttributes> enumAttrs;
        if (SUCCEEDED(MFCreateAttributes(&enumAttrs, 1)) && enumAttrs) {
            enumAttrs->SetUINT64(MFT_ENUM_ADAPTER_LUID, adapterLuid);
            IMFActivate** matched = nullptr;
            UINT32 matchedCount = 0;
            if (SUCCEEDED(MFTEnum2(MFT_CATEGORY_VIDEO_ENCODER,
                                   MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER,
                                   nullptr,
                                   &outTypeInfo,
                                   enumAttrs.Get(),
                                   &matched,
                                   &matchedCount)) &&
                matchedCount > 0) {
                if (tryList(matched, matchedCount, true, false)) {
                    return true;
                }
            }
        }
    }

    // Pass 2: Enumerate all hardware MFTs on the system (zero-copy first, then cross-GPU staging fallback for Optimus).
    IMFActivate** activates = nullptr;
    UINT32 count = 0;
    hr = MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER,
                   MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER,
                   nullptr,
                   &outTypeInfo,
                   &activates,
                   &count);
    if (FAILED(hr) || count == 0 || !activates) {
        LogLine("WARN", "MfHwEncoder: No hardware MFT found for codec %d.", static_cast<int>(config_.codec));
        return false;
    }

    return tryList(activates, count, true, true);
}

bool MfHwEncoder::EnsureStagingTexture(ID3D11Texture2D* srcTex) {
    if (!device_ || !srcTex) return false;
    D3D11_TEXTURE2D_DESC srcDesc{};
    srcTex->GetDesc(&srcDesc);
    if (stagingTex_) {
        D3D11_TEXTURE2D_DESC stDesc{};
        stagingTex_->GetDesc(&stDesc);
        if (stDesc.Width == srcDesc.Width && stDesc.Height == srcDesc.Height && stDesc.Format == srcDesc.Format) {
            return true;
        }
        stagingTex_.Reset();
    }
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = srcDesc.Width;
    desc.Height = srcDesc.Height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = srcDesc.Format;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    return SUCCEEDED(device_->CreateTexture2D(&desc, nullptr, &stagingTex_)) && stagingTex_;
}

bool MfHwEncoder::ProcessAsyncEvents(std::vector<EncodedPacket>& outPackets,
                                     bool waitForNeedInput,
                                     bool waitForDrain) {
    if (!eventGen_) return false;
    int spin = 0;
    const int maxSpin = waitForDrain ? 2048 : 256;
    while (true) {
        if (waitForNeedInput && pendingNeedInput_ > 0) {
            return true;
        }
        const bool blocking = (waitForNeedInput && pendingNeedInput_ == 0) || waitForDrain;
        const DWORD flags = blocking ? 0 : MF_EVENT_FLAG_NO_WAIT;
        Microsoft::WRL::ComPtr<IMFMediaEvent> ev;
        const HRESULT hr = eventGen_->GetEvent(flags, &ev);
        if (hr == MF_E_NO_EVENTS_AVAILABLE) {
            return !blocking;
        }
        if (FAILED(hr) || !ev) {
            return false;
        }
        MediaEventType met = MEUnknown;
        ev->GetType(&met);
        if (met == METransformNeedInput) {
            ++pendingNeedInput_;
        } else if (met == METransformHaveOutput) {
            PullSingleOutput(outPackets);
        } else if (met == METransformDrainComplete) {
            if (waitForDrain) return true;
        } else if (met == MEError) {
            return false;
        }
        if (++spin > maxSpin) {
            break;
        }
    }
    return true;
}

bool MfHwEncoder::EncodeFrame(ID3D11Texture2D* nv12Texture,
                              int64_t ptsUs,
                              std::vector<EncodedPacket>& outPackets) {
    if (!encoder_ || !nv12Texture) {
        return false;
    }

    Microsoft::WRL::ComPtr<IMFMediaBuffer> inputBuffer;
    HRESULT hr = S_OK;
    if (useD3dManager_) {
        hr = MFCreateDXGISurfaceBuffer(__uuidof(ID3D11Texture2D),
                                       nv12Texture,
                                       0,
                                       FALSE,
                                       &inputBuffer);
        if (FAILED(hr)) {
            return false;
        }
    } else {
        // Cross-GPU Optimus fallback: copy NV12 from Intel capture GPU to system memory for NVIDIA MFT.
        if (!deviceContext_ || !EnsureStagingTexture(nv12Texture)) {
            return false;
        }
        deviceContext_->CopyResource(stagingTex_.Get(), nv12Texture);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(deviceContext_->Map(stagingTex_.Get(), 0, D3D11_MAP_READ, 0, &mapped))) {
            return false;
        }
        D3D11_TEXTURE2D_DESC stDesc{};
        stagingTex_->GetDesc(&stDesc);
        const uint32_t w = config_.width;
        const uint32_t h = config_.height;
        const uint32_t copyW = std::min(w, stDesc.Width);
        const uint32_t copyH = std::min(h, stDesc.Height);
        const uint32_t nv12Bytes = w * h + w * (h / 2u);
        hr = MFCreateMemoryBuffer(nv12Bytes, &inputBuffer);
        BYTE* dst = nullptr;
        if (SUCCEEDED(hr) && SUCCEEDED(inputBuffer->Lock(&dst, nullptr, nullptr)) && dst) {
            const auto* src = static_cast<const uint8_t*>(mapped.pData);
            const uint8_t* srcUv = src + static_cast<size_t>(stDesc.Height) * mapped.RowPitch;
            BYTE* dstUv = dst + static_cast<size_t>(w) * h;
            if (mapped.RowPitch == w && copyW == w) {
                std::memcpy(dst, src, static_cast<size_t>(w) * copyH);
                std::memcpy(dstUv, srcUv, static_cast<size_t>(w) * (copyH / 2u));
            } else {
                for (uint32_t row = 0; row < copyH; ++row) {
                    std::memcpy(dst + static_cast<size_t>(row) * w,
                                src + static_cast<size_t>(row) * mapped.RowPitch, copyW);
                }
                for (uint32_t row = 0; row < copyH / 2u; ++row) {
                    std::memcpy(dstUv + static_cast<size_t>(row) * w,
                                srcUv + static_cast<size_t>(row) * mapped.RowPitch, copyW);
                }
            }
            inputBuffer->Unlock();
            inputBuffer->SetCurrentLength(nv12Bytes);
        }
        deviceContext_->Unmap(stagingTex_.Get(), 0);
        if (FAILED(hr)) {
            return false;
        }
    }

    Microsoft::WRL::ComPtr<IMFSample> sample;
    hr = MFCreateSample(&sample);
    if (FAILED(hr)) {
        return false;
    }
    sample->AddBuffer(inputBuffer.Get());
    sample->SetSampleTime(ptsUs * 10LL);
    const LONGLONG frameDur100ns =
        (10'000'000LL * static_cast<LONGLONG>(config_.fpsDen)) /
        static_cast<LONGLONG>(std::max(1u, config_.fpsNum));
    sample->SetSampleDuration(frameDur100ns);

    if (forceKeyframe_) {
        forceKeyframe_ = false;
        Microsoft::WRL::ComPtr<ICodecAPI> codecApi;
        if (SUCCEEDED(encoder_.As(&codecApi)) && codecApi) {
            VARIANT var{};
            var.vt = VT_UI4;
            var.ulVal = 1u;
            codecApi->SetValue(&CODECAPI_AVEncVideoForceKeyFrame, &var);
        }
    }

    if (isAsyncMft_) {
        if (!ProcessAsyncEvents(outPackets, true, false) || pendingNeedInput_ == 0) {
            return false;
        }
        --pendingNeedInput_;
        hr = encoder_->ProcessInput(inputStreamId_, sample.Get(), 0);
        if (FAILED(hr)) {
            return false;
        }
        ++framesSubmitted_;
        return ProcessAsyncEvents(outPackets, false, false);
    }

    hr = encoder_->ProcessInput(inputStreamId_, sample.Get(), 0);
    if (hr == MF_E_NOTACCEPTING) {
        DrainSyncOutputs(outPackets);
        hr = encoder_->ProcessInput(inputStreamId_, sample.Get(), 0);
    }
    if (FAILED(hr)) {
        return false;
    }
    ++framesSubmitted_;

    return DrainSyncOutputs(outPackets);
}


bool MfHwEncoder::UpdateBitrate(uint32_t bitrateKbps) {
    if (!encoder_ || config_.rateControl != RateControlMode::CBR) return false;
    Microsoft::WRL::ComPtr<ICodecAPI> codecApi;
    if (FAILED(encoder_.As(&codecApi)) || !codecApi) return false;
    const uint32_t clampedKbps = std::clamp(bitrateKbps, 1000u, 20000u);
    VARIANT var{};
    var.vt = VT_UI4;
    var.ulVal = clampedKbps * 1000u;
    if (SUCCEEDED(codecApi->SetValue(&CODECAPI_AVEncCommonMeanBitRate, &var))) {
        config_.bitrateKbps = clampedKbps;
        return true;
    }
    return false;
}

bool MfHwEncoder::Flush(std::vector<EncodedPacket>& outPackets) {
    if (!encoder_ || framesSubmitted_ == 0) {
        return true;
    }
    encoder_->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);
    if (isAsyncMft_) {
        return ProcessAsyncEvents(outPackets, false, true);
    }
    return DrainSyncOutputs(outPackets);
}

bool MfHwEncoder::PullSingleOutput(std::vector<EncodedPacket>& outPackets) {
    int streamChanges = 0;
    while (true) {
        MFT_OUTPUT_DATA_BUFFER outBuf{};
        outBuf.dwStreamID = outputStreamId_;

        Microsoft::WRL::ComPtr<IMFSample> allocatedSample;
        if (!outputProvidesSamples_) {
            if (FAILED(MFCreateSample(&allocatedSample))) {
                return false;
            }
            Microsoft::WRL::ComPtr<IMFMediaBuffer> buf;
            if (FAILED(MFCreateMemoryBuffer(outputBufferSize_, &buf))) {
                return false;
            }
            allocatedSample->AddBuffer(buf.Get());
            outBuf.pSample = allocatedSample.Get();
        }

        DWORD status = 0;
        const HRESULT hr = encoder_->ProcessOutput(0, 1, &outBuf, &status);
        if (outBuf.pEvents) {
            outBuf.pEvents->Release();
        }

        if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) {
            return false;
        }
        if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
            if (++streamChanges > 4) {
                return false;
            }
            Microsoft::WRL::ComPtr<IMFMediaType> newType;
            if (SUCCEEDED(encoder_->GetOutputAvailableType(outputStreamId_, 0, &newType))) {
                encoder_->SetOutputType(outputStreamId_, newType.Get(), 0);
                RefreshOutputStreamInfo();
            }
            continue;
        }
        if (FAILED(hr)) {
            if (outputProvidesSamples_ && outBuf.pSample) {
                outBuf.pSample->Release();
            }
            return false;
        }

        IMFSample* produced = outBuf.pSample;
        if (produced) {
            Microsoft::WRL::ComPtr<IMFMediaBuffer> contiguous;
            if (SUCCEEDED(produced->ConvertToContiguousBuffer(&contiguous))) {
                BYTE* raw = nullptr;
                DWORD maxLen = 0;
                DWORD curLen = 0;
                if (SUCCEEDED(contiguous->Lock(&raw, &maxLen, &curLen)) && raw && curLen > 0) {
                    EncodedPacket pkt{};
                    PreparePacketBuffer(pkt.data);
                    pkt.data.resize(curLen);
                    std::memcpy(pkt.data.data(), raw, curLen);

                    LONGLONG sampleTime = 0;
                    if (SUCCEEDED(produced->GetSampleTime(&sampleTime))) {
                        pkt.ptsUs = sampleTime / 10LL;
                        pkt.dtsUs = pkt.ptsUs;
                    }
                    UINT32 cleanPoint = 0;
                    if (SUCCEEDED(produced->GetUINT32(MFSampleExtension_CleanPoint, &cleanPoint))) {
                        pkt.keyframe = (cleanPoint != 0);
                    }
                    outPackets.push_back(std::move(pkt));
                    contiguous->Unlock();
                }
            }
            if (outputProvidesSamples_) {
                produced->Release();
            }
        }
        return true;
    }
}

bool MfHwEncoder::DrainSyncOutputs(std::vector<EncodedPacket>& outPackets) {
    while (PullSingleOutput(outPackets)) {
    }
    return true;
}

}  // namespace fr
