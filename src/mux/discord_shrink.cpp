#include "mux/discord_shrink.h"
#include "encode/encoder_factory.h"
#include "gpu/d3d_context.h"
#include "mux/nal_utils.h"
#include "util/logger.h"

#include <Windows.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <winrt/base.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

#ifdef FR_ENABLE_FFMPEG
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4244)
#endif
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/opt.h>
}
#ifdef _MSC_VER
#pragma warning(pop)
#endif
#endif

namespace fr {
namespace {

constexpr uint64_t kDiscord20MbBytes = 20ULL * 1024ULL * 1024ULL;
constexpr uint64_t kDiscordSkipBytes = 19800ULL * 1024ULL;

uint64_t GetFileSizeBytes(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) {
        return 0;
    }
    return (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | static_cast<uint64_t>(fad.nFileSizeLow);
}

std::string WideToUtf8Local(const std::wstring& w) {
    if (w.empty()) return {};
    const int needed = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                                           nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                        out.data(), needed, nullptr, nullptr);
    return out;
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

#ifndef FR_ENABLE_FFMPEG
    res.message = L"FFmpeg support is required for Shrink.";
    return res;
#else
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    const std::string inUtf8 = WideToUtf8Local(inputPath);
    const std::wstring outPathW = MakeDiscordOutputPath(inputPath);
    const std::string outUtf8 = WideToUtf8Local(outPathW);

    AVFormatContext* inFmt = nullptr;
    if (avformat_open_input(&inFmt, inUtf8.c_str(), nullptr, nullptr) < 0 || !inFmt) {
        winrt::uninit_apartment();
        res.message = L"Could not open video file.";
        return res;
    }

    AVCodecContext* decCtx = nullptr;
    AVFormatContext* outFmt = nullptr;
    AVFrame* decFrame = nullptr;
    AVPacket* inPkt = nullptr;
    AVPacket* outPkt = nullptr;

    auto cleanup = [&]() -> ShrinkResult {
        if (outPkt) av_packet_free(&outPkt);
        if (inPkt) av_packet_free(&inPkt);
        if (decFrame) av_frame_free(&decFrame);
        if (decCtx) avcodec_free_context(&decCtx);
        if (outFmt) {
            if (!(outFmt->oformat->flags & AVFMT_NOFILE) && outFmt->pb) {
                avio_closep(&outFmt->pb);
            }
            avformat_free_context(outFmt);
        }
        if (inFmt) avformat_close_input(&inFmt);
        winrt::uninit_apartment();
        return res;
    };

    if (avformat_find_stream_info(inFmt, nullptr) < 0) {
        res.message = L"Could not read video stream info.";
        return cleanup();
    }

    const int vidIdx = av_find_best_stream(inFmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (vidIdx < 0) {
        res.message = L"No video track found.";
        return cleanup();
    }
    const int audIdx = av_find_best_stream(inFmt, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);

    AVStream* inVidStream = inFmt->streams[vidIdx];
    const AVCodec* decoder = avcodec_find_decoder(inVidStream->codecpar->codec_id);
    if (!decoder) {
        res.message = L"Unsupported video codec for Shrink.";
        return cleanup();
    }

    decCtx = avcodec_alloc_context3(decoder);
    if (!decCtx || avcodec_parameters_to_context(decCtx, inVidStream->codecpar) < 0) {
        res.message = L"Failed to initialize video decoder.";
        return cleanup();
    }
    decCtx->thread_count = 0;  // Multi-threaded FFmpeg decoding (works for HEVC/H.264/AV1 on Win10!)
    if (avcodec_open2(decCtx, decoder, nullptr) < 0) {
        res.message = L"Failed to open FFmpeg video decoder.";
        return cleanup();
    }

    double durationSec = 10.0;
    if (inFmt->duration > 0) {
        durationSec = static_cast<double>(inFmt->duration) / static_cast<double>(AV_TIME_BASE);
    } else if (inVidStream->duration > 0) {
        durationSec = static_cast<double>(inVidStream->duration) * av_q2d(inVidStream->time_base);
    }
    durationSec = std::max(1.0, durationSec);

    const AVRational guessedFps = av_guess_frame_rate(inFmt, inVidStream, nullptr);
    const uint32_t srcFps = (guessedFps.num > 0 && guessedFps.den > 0)
                                ? std::clamp(static_cast<uint32_t>(guessedFps.num / guessedFps.den), 15u, 120u)
                                : 60u;

    const bool copyAacAudio = (audIdx >= 0 && inFmt->streams[audIdx]->codecpar->codec_id == AV_CODEC_ID_AAC);
    const DiscordShrinkPlan plan = ComputeDiscord20MbPlan(
        static_cast<uint32_t>(std::max(2, decCtx->width)),
        static_cast<uint32_t>(std::max(2, decCtx->height)),
        srcFps, durationSec, copyAacAudio, kDiscord20MbBytes);

    // Initialize D3D11 + Direct GPU Encoder (AMD AMF / NVIDIA NVENC / HW MFT)
    D3DContext gpu;
    if (!gpu.Initialize(0)) {
        res.message = L"Failed to initialize GPU for Shrink.";
        return cleanup();
    }

    EncodeConfig encCfg{};
    encCfg.width = plan.outWidth;
    encCfg.height = plan.outHeight;
    encCfg.fpsNum = plan.outFps;
    encCfg.fpsDen = 1;
    encCfg.gopSeconds = 3;
    encCfg.rateControl = RateControlMode::VBR;
    encCfg.bitrateKbps = std::max(220u, plan.videoBps / 1000u);
    encCfg.qp = 24;
    encCfg.codec = VideoCodec::H264;  // Universal Discord H.264 High Profile
    encCfg.lowLatency = false;

    auto encoder = CreateHardwareEncoder(gpu, encCfg);
    if (!encoder) {
        res.message = L"No hardware GPU encoder available for Shrink.";
        return cleanup();
    }

    // Create reusable GPU NV12 texture for uploading scaled decoded frames
    D3D11_TEXTURE2D_DESC texDesc{};
    texDesc.Width = plan.outWidth;
    texDesc.Height = plan.outHeight;
    texDesc.MipLevels = 1;
    texDesc.ArraySize = 1;
    texDesc.Format = DXGI_FORMAT_NV12;
    texDesc.SampleDesc.Count = 1;
    texDesc.Usage = D3D11_USAGE_DEFAULT;
    texDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> nv12Tex;
    if (FAILED(gpu.Device()->CreateTexture2D(&texDesc, nullptr, &nv12Tex)) || !nv12Tex) {
        res.message = L"Failed to allocate GPU NV12 surface.";
        return cleanup();
    }
    std::vector<uint8_t> nv12Buf(static_cast<size_t>(plan.outWidth) * plan.outHeight * 3u / 2u, 128u);

    // Setup output +faststart MP4 muxer
    if (avformat_alloc_output_context2(&outFmt, nullptr, nullptr, outUtf8.c_str()) < 0 || !outFmt) {
        res.message = L"Failed to create Discord MP4 output.";
        return cleanup();
    }

    AVStream* outVidStream = avformat_new_stream(outFmt, nullptr);
    if (!outVidStream) {
        res.message = L"Failed to add output video stream.";
        return cleanup();
    }
    outVidStream->time_base = AVRational{1, 1'000'000};
    outVidStream->avg_frame_rate = AVRational{static_cast<int>(plan.outFps), 1};
    outVidStream->r_frame_rate = outVidStream->avg_frame_rate;
    outVidStream->codecpar->codec_type = AVMEDIA_TYPE_VIDEO;
    outVidStream->codecpar->codec_id = AV_CODEC_ID_H264;
    outVidStream->codecpar->width = static_cast<int>(plan.outWidth);
    outVidStream->codecpar->height = static_cast<int>(plan.outHeight);
    outVidStream->codecpar->color_primaries = AVCOL_PRI_BT709;
    outVidStream->codecpar->color_trc = AVCOL_TRC_BT709;
    outVidStream->codecpar->color_space = AVCOL_SPC_BT709;
    outVidStream->codecpar->color_range = AVCOL_RANGE_MPEG;

    AVStream* outAudStream = nullptr;
    if (copyAacAudio) {
        outAudStream = avformat_new_stream(outFmt, nullptr);
        if (outAudStream && avcodec_parameters_copy(outAudStream->codecpar, inFmt->streams[audIdx]->codecpar) >= 0) {
            outAudStream->codecpar->codec_tag = 0;
            outAudStream->time_base = inFmt->streams[audIdx]->time_base;
        } else {
            outAudStream = nullptr;
        }
    }

    if (!(outFmt->oformat->flags & AVFMT_NOFILE)) {
        if (avio_open(&outFmt->pb, outUtf8.c_str(), AVIO_FLAG_WRITE) < 0) {
            res.message = L"Failed to open output Discord MP4 for writing.";
            return cleanup();
        }
    }

    decFrame = av_frame_alloc();
    inPkt = av_packet_alloc();
    outPkt = av_packet_alloc();
    std::vector<EncodedPacket> encBatch;
    encBatch.reserve(8);

    bool headerWritten = false;
    int64_t firstVidPtsUs = -1;
    int64_t lastMuxDts = -1;
    int64_t lastEncodedPtsUs = -1;
    const int64_t minStepUs = (1'000'000LL / static_cast<int64_t>(std::max(1u, plan.outFps))) * 85LL / 100LL;

    auto writeEncodedPacket = [&](const EncodedPacket& ep) -> bool {
        if (ep.data.empty()) return true;
        const bool isKey = ep.keyframe || ContainsIdrNal(ep.data, VideoCodec::H264);
        if (!headerWritten) {
            if (!isKey) return true;
            const auto extra = ExtractAnnexBExtradata(ep.data, VideoCodec::H264);
            if (!extra.empty()) {
                outVidStream->codecpar->extradata =
                    static_cast<uint8_t*>(av_mallocz(extra.size() + AV_INPUT_BUFFER_PADDING_SIZE));
                if (outVidStream->codecpar->extradata) {
                    std::memcpy(outVidStream->codecpar->extradata, extra.data(), extra.size());
                    outVidStream->codecpar->extradata_size = static_cast<int>(extra.size());
                }
            }
            AVDictionary* opts = nullptr;
            av_dict_set(&opts, "movflags", "+faststart", 0);
            const int hr = avformat_write_header(outFmt, &opts);
            av_dict_free(&opts);
            if (hr < 0) return false;
            headerWritten = true;
        }

        if (firstVidPtsUs < 0) firstVidPtsUs = ep.ptsUs;
        const int64_t relUs = std::max<int64_t>(0, ep.ptsUs - firstVidPtsUs);
        const int64_t nominalDur = std::max<int64_t>(
            1, av_rescale_q(1'000'000LL / static_cast<int64_t>(std::max(1u, plan.outFps)),
                            AVRational{1, 1'000'000}, outVidStream->time_base));
        int64_t pts = av_rescale_q(relUs, AVRational{1, 1'000'000}, outVidStream->time_base);
        int64_t dts = pts;
        if (lastMuxDts >= 0 && dts <= lastMuxDts) dts = lastMuxDts + 1;
        if (pts < dts) pts = dts;
        lastMuxDts = dts;

        av_packet_unref(outPkt);
        if (av_new_packet(outPkt, static_cast<int>(ep.data.size())) < 0) return true;
        std::memcpy(outPkt->data, ep.data.data(), ep.data.size());
        outPkt->stream_index = outVidStream->index;
        outPkt->pts = pts;
        outPkt->dts = dts;
        outPkt->duration = nominalDur;
        if (isKey) outPkt->flags |= AV_PKT_FLAG_KEY;
        av_interleaved_write_frame(outFmt, outPkt);
        return true;
    };

    auto encodeDecodedFrame = [&](AVFrame* f) -> bool {
        int64_t ptsUs = 0;
        if (f->best_effort_timestamp != AV_NOPTS_VALUE) {
            ptsUs = av_rescale_q(f->best_effort_timestamp, inVidStream->time_base, AVRational{1, 1'000'000});
        }
        if (lastEncodedPtsUs >= 0 && (ptsUs - lastEncodedPtsUs) < minStepUs) {
            return true;  // Clean frame-rate decimation (e.g. 60/90fps -> 30fps)
        }
        lastEncodedPtsUs = ptsUs;

        const bool isNv12 = (f->format == AV_PIX_FMT_NV12);
        const bool isYuv420 = (f->format == AV_PIX_FMT_YUV420P || f->format == AV_PIX_FMT_YUVJ420P);
        if (!isNv12 && !isYuv420) {
            return true;
        }

        ScaleYuv420ToNv12(
            f->data[0], f->linesize[0],
            f->data[1], f->linesize[1],
            isNv12 ? nullptr : f->data[2], isNv12 ? 0 : f->linesize[2],
            isNv12,
            static_cast<uint32_t>(f->width), static_cast<uint32_t>(f->height),
            nv12Buf.data(), plan.outWidth, plan.outHeight);

        gpu.ImmediateContext()->UpdateSubresource(nv12Tex.Get(), 0, nullptr, nv12Buf.data(), plan.outWidth, 0);

        encBatch.clear();
        if (encoder->EncodeFrame(nv12Tex.Get(), ptsUs, encBatch)) {
            for (const auto& ep : encBatch) {
                if (!writeEncodedPacket(ep)) return false;
            }
        }
        return true;
    };

    // Main decode -> GPU encode -> mux loop
    std::vector<AVPacket*> pendingAudio;
    bool okLoop = true;
    while (okLoop && av_read_frame(inFmt, inPkt) >= 0) {
        if (inPkt->stream_index == vidIdx) {
            if (avcodec_send_packet(decCtx, inPkt) >= 0) {
                while (avcodec_receive_frame(decCtx, decFrame) == 0) {
                    if (!encodeDecodedFrame(decFrame)) {
                        okLoop = false;
                        break;
                    }
                    av_frame_unref(decFrame);
                }
            }
        } else if (outAudStream && inPkt->stream_index == audIdx) {
            if (headerWritten) {
                av_packet_rescale_ts(inPkt, inFmt->streams[audIdx]->time_base, outAudStream->time_base);
                inPkt->stream_index = outAudStream->index;
                inPkt->pos = -1;
                av_interleaved_write_frame(outFmt, inPkt);
            } else if (pendingAudio.size() < 256) {
                AVPacket* clone = av_packet_clone(inPkt);
                if (clone) pendingAudio.push_back(clone);
            }
        }
        av_packet_unref(inPkt);

        // Flush any buffered initial audio packets once header is written
        if (headerWritten && !pendingAudio.empty() && outAudStream) {
            for (AVPacket* ap : pendingAudio) {
                av_packet_rescale_ts(ap, inFmt->streams[audIdx]->time_base, outAudStream->time_base);
                ap->stream_index = outAudStream->index;
                ap->pos = -1;
                av_interleaved_write_frame(outFmt, ap);
                av_packet_free(&ap);
            }
            pendingAudio.clear();
        }
    }

    for (AVPacket* ap : pendingAudio) av_packet_free(&ap);
    pendingAudio.clear();

    // Flush FFmpeg decoder & GPU encoder
    if (okLoop) {
        avcodec_send_packet(decCtx, nullptr);
        while (avcodec_receive_frame(decCtx, decFrame) == 0) {
            encodeDecodedFrame(decFrame);
            av_frame_unref(decFrame);
        }
        encBatch.clear();
        encoder->Flush(encBatch);
        for (const auto& ep : encBatch) {
            writeEncodedPacket(ep);
        }
    }

    if (!headerWritten) {
        res.message = L"Failed to encode Discord 20 MB MP4.";
        return cleanup();
    }

    av_write_trailer(outFmt);
    cleanup();

    res.ok = true;
    res.outputPath = outPathW;
    res.outputBytes = GetFileSizeBytes(outPathW);
    wchar_t msg[256]{};
    std::swprintf(msg, 256, L"Discord 20MB ready: %.2f MB (%ux%u @ %u FPS)",
                  static_cast<double>(res.outputBytes) / (1024.0 * 1024.0),
                  plan.outWidth, plan.outHeight, plan.outFps);
    res.message = msg;
    return res;
#endif
}

}  // namespace fr
