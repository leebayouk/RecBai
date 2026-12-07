#include "encode/mf_hw_encoder.h"

#include <initguid.h>
#include <strmif.h>
#include <codecapi.h>
#include <mferror.h>
#include <mfreadwrite.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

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

}  // namespace

MfHwEncoder::~MfHwEncoder() {
    if (encoder_) {
        encoder_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
        encoder_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
        eventGen_.Reset();
        encoder_.Reset();
    }
    dxgiManager_.Reset();
    if (mfStarted_) {
        MFShutdown();
        mfStarted_ = false;
    }
}

bool MfHwEncoder::Initialize(ID3D11Device* device, const EncodeConfig& config) {
    if (!device) {
        return false;
    }
    config_ = config;
    isAsyncMft_ = false;
    pendingNeedInput_ = 0;

    HRESULT hr = MFStartup(MF_VERSION, MFSTARTUP_LITE);
    if (FAILED(hr)) {
        std::fprintf(stderr, "[MfHwEncoder] MFStartup failed: 0x%08X\n",
                     static_cast<unsigned>(hr));
        return false;
    }
    mfStarted_ = true;

    hr = MFCreateDXGIDeviceManager(&resetToken_, &dxgiManager_);
    if (FAILED(hr)) {
        return false;
    }
    hr = dxgiManager_->ResetDevice(device, resetToken_);
    if (FAILED(hr)) {
        return false;
    }

    MFT_REGISTER_TYPE_INFO outTypeInfo{};
    outTypeInfo.guidMajorType = MFMediaType_Video;
    outTypeInfo.guidSubtype = CodecToMfSubtype(config_.codec);

    IMFActivate** activates = nullptr;
    UINT32 count = 0;
    hr = MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER,
                   MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER,
                   nullptr,
                   &outTypeInfo,
                   &activates,
                   &count);
    if (FAILED(hr) || count == 0 || !activates) {
        std::fprintf(stderr, "[MfHwEncoder] No hardware MFT found for requested codec.\n");
        return false;
    }

    hr = activates[0]->ActivateObject(IID_PPV_ARGS(&encoder_));
    for (UINT32 i = 0; i < count; ++i) {
        activates[i]->Release();
    }
    CoTaskMemFree(activates);

    if (FAILED(hr) || !encoder_) {
        return false;
    }

    Microsoft::WRL::ComPtr<IMFAttributes> mftAttrs;
    if (SUCCEEDED(encoder_->GetAttributes(&mftAttrs))) {
        UINT32 isAsync = 0;
        if (SUCCEEDED(mftAttrs->GetUINT32(MF_TRANSFORM_ASYNC, &isAsync)) && isAsync) {
            mftAttrs->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE);
            if (SUCCEEDED(encoder_.As(&eventGen_)) && eventGen_) {
                isAsyncMft_ = true;
            }
        }
    }

    encoder_->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER,
                             reinterpret_cast<ULONG_PTR>(dxgiManager_.Get()));

    DWORD inCount = 0, outCount = 0;
    if (SUCCEEDED(encoder_->GetStreamCount(&inCount, &outCount)) && inCount > 0 && outCount > 0) {
        std::vector<DWORD> inIds(inCount, 0);
        std::vector<DWORD> outIds(outCount, 0);
        if (SUCCEEDED(encoder_->GetStreamIDs(inCount, inIds.data(), outCount, outIds.data()))) {
            inputStreamId_ = inIds[0];
            outputStreamId_ = outIds[0];
        }
    }

    Microsoft::WRL::ComPtr<ICodecAPI> codecApi;
    if (SUCCEEDED(encoder_.As(&codecApi))) {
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

        if (config_.lowLatency) {
            var.vt = VT_BOOL;
            var.boolVal = VARIANT_TRUE;
            codecApi->SetValue(&CODECAPI_AVLowLatencyMode, &var);
        }

        var.vt = VT_UI4;
        var.ulVal = 1;
        codecApi->SetValue(&CODECAPI_AVEncVideoForceKeyFrame, &var);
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
        return false;
    }

    Microsoft::WRL::ComPtr<IMFMediaType> inType;
    MFCreateMediaType(&inType);
    inType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    inType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    inType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    MFSetAttributeSize(inType.Get(), MF_MT_FRAME_SIZE, config_.width, config_.height);
    MFSetAttributeRatio(inType.Get(), MF_MT_FRAME_RATE, config_.fpsNum, config_.fpsDen);
    MFSetAttributeRatio(inType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);

    hr = encoder_->SetInputType(inputStreamId_, inType.Get(), 0);
    if (FAILED(hr)) {
        return false;
    }

    MFT_OUTPUT_STREAM_INFO streamInfo{};
    if (SUCCEEDED(encoder_->GetOutputStreamInfo(outputStreamId_, &streamInfo))) {
        outputProvidesSamples_ =
            (streamInfo.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES |
                                   MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;
        outputBufferSize_ = streamInfo.cbSize > 0 ? streamInfo.cbSize : (config_.width * config_.height);
    }

    encoder_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    encoder_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    return true;
}

bool MfHwEncoder::ProcessAsyncEvents(std::vector<EncodedPacket>& outPackets,
                                     bool waitForNeedInput,
                                     bool waitForDrain) {
    if (!eventGen_) return false;
    int spin = 0;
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
        if (++spin > 256) {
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

    Microsoft::WRL::ComPtr<IMFMediaBuffer> dxgiBuffer;
    HRESULT hr = MFCreateDXGISurfaceBuffer(__uuidof(ID3D11Texture2D),
                                           nv12Texture,
                                           0,
                                           FALSE,
                                           &dxgiBuffer);
    if (FAILED(hr)) {
        return false;
    }

    Microsoft::WRL::ComPtr<IMFSample> sample;
    hr = MFCreateSample(&sample);
    if (FAILED(hr)) {
        return false;
    }
    sample->AddBuffer(dxgiBuffer.Get());
    sample->SetSampleTime(ptsUs * 10LL);
    const LONGLONG frameDur100ns =
        (10'000'000LL * static_cast<LONGLONG>(config_.fpsDen)) /
        static_cast<LONGLONG>(std::max(1u, config_.fpsNum));
    sample->SetSampleDuration(frameDur100ns);

    if (isAsyncMft_) {
        if (!ProcessAsyncEvents(outPackets, true, false) || pendingNeedInput_ == 0) {
            return false;
        }
        --pendingNeedInput_;
        hr = encoder_->ProcessInput(inputStreamId_, sample.Get(), 0);
        if (FAILED(hr)) {
            return false;
        }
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

    return DrainSyncOutputs(outPackets);
}

bool MfHwEncoder::Flush(std::vector<EncodedPacket>& outPackets) {
    if (!encoder_) {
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
                MFT_OUTPUT_STREAM_INFO streamInfo{};
                if (SUCCEEDED(encoder_->GetOutputStreamInfo(outputStreamId_, &streamInfo))) {
                    outputProvidesSamples_ =
                        (streamInfo.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES |
                                               MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;
                    if (streamInfo.cbSize > 0) {
                        outputBufferSize_ = streamInfo.cbSize;
                    }
                }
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
