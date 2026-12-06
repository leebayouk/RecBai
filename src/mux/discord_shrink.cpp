#include "mux/discord_shrink.h"
#include "util/logger.h"

#include <Windows.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdio>

namespace fr {
namespace {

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
        return inputPath.substr(0, dot) + L"_Discord.mp4";
    }
    return inputPath + L"_Discord.mp4";
}

}  // namespace

ShrinkResult ShrinkVideoForDiscord(const std::wstring& inputPath, uint64_t targetMaxBytes) {
    ShrinkResult res{};
    if (inputPath.empty()) {
        res.message = L"No recent recording to shrink.";
        return res;
    }

    const uint64_t origBytes = GetFileSizeBytes(inputPath);
    if (origBytes == 0) {
        res.message = L"Recording file not found.";
        return res;
    }

    // If file is already under 24 MB, target 9.5 MB (free Discord 10 MB tier).
    uint64_t budgetBytes = targetMaxBytes;
    if (origBytes <= budgetBytes) {
        budgetBytes = 9500ULL * 1024ULL;
        if (origBytes <= budgetBytes) {
            res.ok = true;
            res.outputPath = inputPath;
            res.outputBytes = origBytes;
            res.message = L"Already compact (< 9.5 MB) — ready for Discord!";
            return res;
        }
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
        res.message = L"Could not open recording for shrinking.";
        return finish();
    }

    // Query duration in 100-ns units
    double durationSec = 10.0;
    PROPVARIANT durVar{};
    PropVariantInit(&durVar);
    if (SUCCEEDED(reader->GetPresentationAttribute(MF_SOURCE_READER_MEDIASOURCE, MF_PD_DURATION, &durVar))) {
        if (durVar.vt == VT_UI8 && durVar.uhVal.QuadPart > 0) {
            durationSec = static_cast<double>(durVar.uhVal.QuadPart) / 10'000'000.0;
        } else if (durVar.vt == VT_I8 && durVar.hVal.QuadPart > 0) {
            durationSec = static_cast<double>(durVar.hVal.QuadPart) / 10'000'000.0;
        }
    }
    PropVariantClear(&durVar);
    durationSec = std::max(1.0, durationSec);

    // Inspect native video stream
    Microsoft::WRL::ComPtr<IMFMediaType> nativeVidType;
    hr = reader->GetNativeMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &nativeVidType);
    if (FAILED(hr) || !nativeVidType) {
        res.message = L"No video track found in recording.";
        return finish();
    }

    UINT32 srcW = 1280, srcH = 720, fpsNum = 60, fpsDen = 1;
    MFGetAttributeSize(nativeVidType.Get(), MF_MT_FRAME_SIZE, &srcW, &srcH);
    MFGetAttributeRatio(nativeVidType.Get(), MF_MT_FRAME_RATE, &fpsNum, &fpsDen);
    if (fpsNum == 0 || fpsDen == 0) {
        fpsNum = 30;
        fpsDen = 1;
    }

    // Scale down to 720p max for ultra-compact Discord sharing if original is larger.
    UINT32 outW = srcW;
    UINT32 outH = srcH;
    if (outH > 720u) {
        outW = ((srcW * 720u) / std::max(1u, srcH)) & ~1u;
        outH = 720u;
    }
    outW = std::max(2u, outW & ~1u);
    outH = std::max(2u, outH & ~1u);

    // Request NV12 decoded video from reader
    Microsoft::WRL::ComPtr<IMFMediaType> decVidType;
    MFCreateMediaType(&decVidType);
    decVidType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    decVidType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    MFSetAttributeSize(decVidType.Get(), MF_MT_FRAME_SIZE, outW, outH);
    hr = reader->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, decVidType.Get());
    if (FAILED(hr)) {
        // Fallback: keep original dimensions
        outW = srcW & ~1u;
        outH = srcH & ~1u;
        MFSetAttributeSize(decVidType.Get(), MF_MT_FRAME_SIZE, outW, outH);
        hr = reader->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, decVidType.Get());
        if (FAILED(hr)) {
            res.message = L"Failed to decode video stream.";
            return finish();
        }
    }
    reader->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, &decVidType);

    // Check optional audio stream
    bool hasAudio = false;
    Microsoft::WRL::ComPtr<IMFMediaType> decAudType;
    {
        Microsoft::WRL::ComPtr<IMFMediaType> nativeAud;
        if (SUCCEEDED(reader->GetNativeMediaType(MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0, &nativeAud)) && nativeAud) {
            MFCreateMediaType(&decAudType);
            decAudType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
            decAudType->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
            decAudType->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
            decAudType->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, 48000);
            decAudType->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
            if (SUCCEEDED(reader->SetCurrentMediaType(MF_SOURCE_READER_FIRST_AUDIO_STREAM, nullptr, decAudType.Get()))) {
                reader->GetCurrentMediaType(MF_SOURCE_READER_FIRST_AUDIO_STREAM, &decAudType);
                hasAudio = true;
            }
        }
    }

    // Calculate exact video bitrate with ~8% container headroom so output fits cleanly under budgetBytes.
    const uint32_t audioBps = hasAudio ? 96000u : 0u;
    const double totalBps = (static_cast<double>(budgetBytes) * 8.0 * 0.92) / durationSec;
    const uint32_t videoBps = static_cast<uint32_t>(
        std::clamp(totalBps - static_cast<double>(audioBps), 350'000.0, 10'000'000.0));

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
        res.message = L"Could not create Discord MP4 output.";
        return finish();
    }

    // Configure compact H.264 output (universal Discord playback on web, mobile & desktop)
    Microsoft::WRL::ComPtr<IMFMediaType> outVidType;
    MFCreateMediaType(&outVidType);
    outVidType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    outVidType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
    outVidType->SetUINT32(MF_MT_AVG_BITRATE, videoBps);
    outVidType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    MFSetAttributeSize(outVidType.Get(), MF_MT_FRAME_SIZE, outW, outH);
    MFSetAttributeRatio(outVidType.Get(), MF_MT_FRAME_RATE, fpsNum, fpsDen);
    MFSetAttributeRatio(outVidType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);

    DWORD outVidIdx = 0;
    hr = sinkWriter->AddStream(outVidType.Get(), &outVidIdx);
    if (SUCCEEDED(hr)) {
        hr = sinkWriter->SetInputMediaType(outVidIdx, decVidType.Get(), nullptr);
    }
    if (FAILED(hr)) {
        res.message = L"Failed to configure compact video encoder.";
        return finish();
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
        outAudType->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, audioBps / 8u);
        if (SUCCEEDED(sinkWriter->AddStream(outAudType.Get(), &outAudIdx)) &&
            SUCCEEDED(sinkWriter->SetInputMediaType(outAudIdx, decAudType.Get(), nullptr))) {
            // Audio stream ready
        } else {
            hasAudio = false;
        }
    }

    hr = sinkWriter->BeginWriting();
    if (FAILED(hr)) {
        res.message = L"Failed to start Discord transcode.";
        return finish();
    }

    // Pump video & audio samples interleaved by timestamp so RAM stays low even on long recordings.
    bool vidDone = false;
    bool audDone = !hasAudio;
    LONGLONG lastVidTs = 0;
    LONGLONG lastAudTs = 0;
    while (!vidDone || !audDone) {
        const bool pullVideo = !vidDone && (audDone || lastVidTs <= lastAudTs);
        DWORD flags = 0;
        LONGLONG ts = 0;
        Microsoft::WRL::ComPtr<IMFSample> sample;
        if (pullVideo) {
            hr = reader->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, nullptr, &flags, &ts, &sample);
            if (FAILED(hr) || (flags & MF_SOURCE_READERF_ENDOFSTREAM)) {
                vidDone = true;
            } else if (sample) {
                lastVidTs = ts;
                sinkWriter->WriteSample(outVidIdx, sample.Get());
            }
        } else {
            hr = reader->ReadSample(MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0, nullptr, &flags, &ts, &sample);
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
        res.message = L"Failed to finalize Discord MP4.";
        return finish();
    }

    res.ok = true;
    res.outputPath = outPath;
    res.outputBytes = GetFileSizeBytes(outPath);
    wchar_t msg[256]{};
    std::swprintf(msg, 256, L"Discord MP4 ready (%.2f MB)!",
                  static_cast<double>(res.outputBytes) / (1024.0 * 1024.0));
    res.message = msg;
    return finish();
}

}  // namespace fr
