#include "mux/discord_shrink.h"
#include "util/logger.h"

#include <Windows.h>
#include <initguid.h>
#include <strmif.h>
#include <codecapi.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdio>

namespace fr {
namespace {

constexpr uint64_t kDiscord20MbBytes = 20ULL * 1024ULL * 1024ULL;
constexpr uint64_t kDiscordSkipBytes = 19800ULL * 1024ULL;
constexpr DWORD kStreamMediaSource = static_cast<DWORD>(MF_SOURCE_READER_MEDIASOURCE);
constexpr DWORD kStreamFirstVideo  = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
constexpr DWORD kStreamFirstAudio  = static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM);

uint64_t GetFileSizeBytes(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) {
        return 0;
    }
    return (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | static_cast<uint64_t>(fad.nFileSizeLow);
}

std::wstring MakeDiscordOutputPath(const std::wstring& inputPath) {
    const size_t dot = inputPath.find_last_of(L'.');
    const size_t slash = inputPath.find_last_of(L"\\/");
    if (dot != std::wstring::npos && (slash == std::wstring::npos || dot > slash)) {
        return inputPath.substr(0, dot) + L"_Discord20MB.mp4";
    }
    return inputPath + L"_Discord20MB.mp4";
}

}  // namespace

ShrinkResult ShrinkVideoForDiscord20Mb(const std::wstring& inputPath) {
    ShrinkResult res{};
    if (inputPath.empty()) {
        res.message = L"No video selected to shrink.";
        return res;
    }

    const uint64_t origBytes = GetFileSizeBytes(inputPath);
    if (origBytes == 0) {
        res.message = L"Video file not found.";
        return res;
    }

    if (origBytes <= kDiscordSkipBytes) {
        res.ok = true;
        res.outputPath = inputPath;
        res.outputBytes = origBytes;
        wchar_t msg[128]{};
        std::swprintf(msg, 128, L"Already under 20 MB (%.2f MB) — ready for Discord!",
                      static_cast<double>(origBytes) / (1024.0 * 1024.0));
        res.message = msg;
        return res;
    }

    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool comOwned = SUCCEEDED(comHr);
    const bool mfStarted = SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_LITE));

    auto finish = [&]() -> ShrinkResult {
        if (mfStarted) MFShutdown();
        if (comOwned) CoUninitialize();
        return res;
    };

    if (!mfStarted) {
        res.message = L"Media Foundation startup failed.";
        return finish();
    }

    Microsoft::WRL::ComPtr<IMFAttributes> readerAttrs;
    MFCreateAttributes(&readerAttrs, 2);
    if (readerAttrs) {
        readerAttrs->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
        readerAttrs->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
    }

    Microsoft::WRL::ComPtr<IMFSourceReader> reader;
    HRESULT hr = MFCreateSourceReaderFromURL(inputPath.c_str(), readerAttrs.Get(), &reader);
    if (FAILED(hr) || !reader) {
        res.message = L"Could not open video for shrinking.";
        return finish();
    }

    double durationSec = 10.0;
    PROPVARIANT durVar{};
    PropVariantInit(&durVar);
    if (SUCCEEDED(reader->GetPresentationAttribute(kStreamMediaSource, MF_PD_DURATION, &durVar))) {
        if (durVar.vt == VT_UI8 && durVar.uhVal.QuadPart > 0) {
            durationSec = static_cast<double>(durVar.uhVal.QuadPart) / 10'000'000.0;
        } else if (durVar.vt == VT_I8 && durVar.hVal.QuadPart > 0) {
            durationSec = static_cast<double>(durVar.hVal.QuadPart) / 10'000'000.0;
        }
    }
    PropVariantClear(&durVar);
    durationSec = std::max(1.0, durationSec);

    Microsoft::WRL::ComPtr<IMFMediaType> nativeVidType;
    hr = reader->GetNativeMediaType(kStreamFirstVideo, 0, &nativeVidType);
    if (FAILED(hr) || !nativeVidType) {
        res.message = L"No video track found.";
        return finish();
    }

    UINT32 srcW = 1920, srcH = 1080, fpsNum = 60, fpsDen = 1;
    MFGetAttributeSize(nativeVidType.Get(), MF_MT_FRAME_SIZE, &srcW, &srcH);
    MFGetAttributeRatio(nativeVidType.Get(), MF_MT_FRAME_RATE, &fpsNum, &fpsDen);
    const uint32_t srcFps = (fpsNum > 0 && fpsDen > 0) ? std::max(1u, fpsNum / fpsDen) : 60u;

    // Check optional audio stream
    bool hasAudio = false;
    Microsoft::WRL::ComPtr<IMFMediaType> decAudType;
    {
        Microsoft::WRL::ComPtr<IMFMediaType> nativeAud;
        if (SUCCEEDED(reader->GetNativeMediaType(kStreamFirstAudio, 0, &nativeAud)) && nativeAud) {
            MFCreateMediaType(&decAudType);
            decAudType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
            decAudType->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
            decAudType->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
            decAudType->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, 48000);
            decAudType->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
            if (SUCCEEDED(reader->SetCurrentMediaType(kStreamFirstAudio, nullptr, decAudType.Get()))) {
                reader->GetCurrentMediaType(kStreamFirstAudio, &decAudType);
                hasAudio = true;
            }
        }
    }

    const DiscordShrinkPlan plan = ComputeDiscord20MbPlan(srcW, srcH, srcFps, durationSec, hasAudio, kDiscord20MbBytes);
    uint32_t outW = plan.outWidth;
    uint32_t outH = plan.outHeight;

    // Request NV12 decoded & hardware-scaled video from reader
    Microsoft::WRL::ComPtr<IMFMediaType> decVidType;
    MFCreateMediaType(&decVidType);
    decVidType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    decVidType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    MFSetAttributeSize(decVidType.Get(), MF_MT_FRAME_SIZE, outW, outH);
    hr = reader->SetCurrentMediaType(kStreamFirstVideo, nullptr, decVidType.Get());
    if (FAILED(hr)) {
        outW = std::max(2u, srcW & ~1u);
        outH = std::max(2u, srcH & ~1u);
        MFSetAttributeSize(decVidType.Get(), MF_MT_FRAME_SIZE, outW, outH);
        hr = reader->SetCurrentMediaType(kStreamFirstVideo, nullptr, decVidType.Get());
        if (FAILED(hr)) {
            res.message = L"Failed to decode video stream.";
            return finish();
        }
    }
    reader->GetCurrentMediaType(kStreamFirstVideo, &decVidType);

    const std::wstring outPath = MakeDiscordOutputPath(inputPath);

    Microsoft::WRL::ComPtr<IMFAttributes> writerAttrs;
    MFCreateAttributes(&writerAttrs, 2);
    if (writerAttrs) {
        writerAttrs->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
        writerAttrs->SetGUID(MF_TRANSCODE_CONTAINERTYPE, MFTranscodeContainerType_MPEG4);
    }

    Microsoft::WRL::ComPtr<IMFSinkWriter> sinkWriter;
    hr = MFCreateSinkWriterFromURL(outPath.c_str(), nullptr, writerAttrs.Get(), &sinkWriter);
    if (FAILED(hr) || !sinkWriter) {
        res.message = L"Could not create 20 MB Discord MP4.";
        return finish();
    }

    // HandBrake-grade H.264 High Profile output for maximum sharpness per MB & universal Discord playback
    Microsoft::WRL::ComPtr<IMFMediaType> outVidType;
    MFCreateMediaType(&outVidType);
    outVidType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    outVidType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
    outVidType->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_High);
    outVidType->SetUINT32(MF_MT_AVG_BITRATE, plan.videoBps);
    outVidType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    MFSetAttributeSize(outVidType.Get(), MF_MT_FRAME_SIZE, outW, outH);
    MFSetAttributeRatio(outVidType.Get(), MF_MT_FRAME_RATE, plan.outFps, 1);
    MFSetAttributeRatio(outVidType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);

    DWORD outVidIdx = 0;
    hr = sinkWriter->AddStream(outVidType.Get(), &outVidIdx);
    if (SUCCEEDED(hr)) {
        hr = sinkWriter->SetInputMediaType(outVidIdx, decVidType.Get(), nullptr);
    }
    if (FAILED(hr)) {
        res.message = L"Failed to configure Discord H.264 encoder.";
        return finish();
    }

    // Apply HandBrake-style encoder tuning via ICodecAPI (Constrained VBR + CABAC + 2 B-frames + High Quality)
    Microsoft::WRL::ComPtr<ICodecAPI> codecApi;
    if (SUCCEEDED(sinkWriter->GetServiceForStream(outVidIdx, GUID{}, IID_PPV_ARGS(&codecApi))) && codecApi) {
        VARIANT v{};
        v.vt = VT_UI4;
        v.ulVal = eAVEncCommonRateControlMode_PeakConstrainedVBR;
        codecApi->SetValue(&CODECAPI_AVEncCommonRateControlMode, &v);

        v.vt = VT_UI4;
        v.ulVal = plan.videoBps;
        codecApi->SetValue(&CODECAPI_AVEncCommonMeanBitRate, &v);

        v.vt = VT_UI4;
        v.ulVal = plan.peakVideoBps;
        codecApi->SetValue(&CODECAPI_AVEncCommonMaxBitRate, &v);

        v.vt = VT_BOOL;
        v.boolVal = VARIANT_TRUE;
        codecApi->SetValue(&CODECAPI_AVEncH264CABACEnable, &v);

        v.vt = VT_UI4;
        v.ulVal = 2;
        codecApi->SetValue(&CODECAPI_AVEncMPVDefaultBPictureCount, &v);

        v.vt = VT_UI4;
        v.ulVal = plan.outFps * 3u;
        codecApi->SetValue(&CODECAPI_AVEncMPVGOPSize, &v);

        v.vt = VT_UI4;
        v.ulVal = 85;  // Prioritize compression quality over speed
        codecApi->SetValue(&CODECAPI_AVEncCommonQualityVsSpeed, &v);
    }

    DWORD outAudIdx = 0;
    if (hasAudio && decAudType) {
        Microsoft::WRL::ComPtr<IMFMediaType> outAudType;
        MFCreateMediaType(&outAudType);
        outAudType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
        outAudType->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
        outAudType->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
        outAudType->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, 48000);
        outAudType->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
        outAudType->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, plan.audioBps / 8u);
        if (SUCCEEDED(sinkWriter->AddStream(outAudType.Get(), &outAudIdx)) &&
            SUCCEEDED(sinkWriter->SetInputMediaType(outAudIdx, decAudType.Get(), nullptr))) {
            // Audio stream configured
        } else {
            hasAudio = false;
        }
    }

    hr = sinkWriter->BeginWriting();
    if (FAILED(hr)) {
        res.message = L"Failed to start 20 MB Discord shrink.";
        return finish();
    }

    // Timestamp-interleaved pump with clean frame-rate decimation when downstepping FPS (e.g. 60->30fps).
    const LONGLONG minVidStep100ns = (10'000'000LL / static_cast<LONGLONG>(std::max(1u, plan.outFps))) * 85LL / 100LL;
    bool vidDone = false;
    bool audDone = !hasAudio;
    LONGLONG lastVidTs = 0;
    LONGLONG lastWrittenVidTs = -1;
    LONGLONG lastAudTs = 0;

    while (!vidDone || !audDone) {
        const bool pullVideo = !vidDone && (audDone || lastVidTs <= lastAudTs);
        DWORD flags = 0;
        LONGLONG ts = 0;
        Microsoft::WRL::ComPtr<IMFSample> sample;
        if (pullVideo) {
            hr = reader->ReadSample(kStreamFirstVideo, 0, nullptr, &flags, &ts, &sample);
            if (FAILED(hr) || (flags & MF_SOURCE_READERF_ENDOFSTREAM)) {
                vidDone = true;
            } else if (sample) {
                lastVidTs = ts;
                if (lastWrittenVidTs < 0 || (ts - lastWrittenVidTs) >= minVidStep100ns) {
                    lastWrittenVidTs = ts;
                    sinkWriter->WriteSample(outVidIdx, sample.Get());
                }
            }
        } else {
            hr = reader->ReadSample(kStreamFirstAudio, 0, nullptr, &flags, &ts, &sample);
            if (FAILED(hr) || (flags & MF_SOURCE_READERF_ENDOFSTREAM)) {
                audDone = true;
            } else if (sample) {
                lastAudTs = ts;
                sinkWriter->WriteSample(outAudIdx, sample.Get());
            }
        }
    }

    hr = sinkWriter->Finalize();
    if (FAILED(hr)) {
        res.message = L"Failed to finalize 20 MB Discord MP4.";
        return finish();
    }

    res.ok = true;
    res.outputPath = outPath;
    res.outputBytes = GetFileSizeBytes(outPath);
    wchar_t msg[256]{};
    std::swprintf(msg, 256, L"Discord 20MB ready: %.2f MB (%ux%u @ %u FPS)",
                  static_cast<double>(res.outputBytes) / (1024.0 * 1024.0),
                  outW, outH, plan.outFps);
    res.message = msg;
    return finish();
}

}  // namespace fr
