#include "mux/async_writer.h"
#include "mux/nal_utils.h"
#include "mux/stream_utils.h"
#include "util/logger.h"

#include <Windows.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <climits>
#include <cstring>
#include <fstream>
#include <future>
#include <string>
#include <vector>

#ifdef FR_ENABLE_FFMPEG
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4244)
#endif
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
}
#ifdef _MSC_VER
#pragma warning(pop)
#endif
#endif

namespace fr {
namespace {

bool EndsWithInsensitive(const std::string& s, const char* suffix) {
    const size_t suffixLen = std::strlen(suffix);
    if (s.size() < suffixLen) {
        return false;
    }
    const size_t offset = s.size() - suffixLen;
    for (size_t i = 0; i < suffixLen; ++i) {
        char a = s[offset + i];
        char b = suffix[i];
        if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}

#ifdef FR_ENABLE_FFMPEG
std::string FfmpegErrStr(int errnum) {
    char buf[AV_ERROR_MAX_STRING_SIZE]{};
    av_strerror(errnum, buf, sizeof(buf));
    return std::string(buf);
}

struct AudioTrackState {
    AVStream* stream = nullptr;
    AVCodecContext* ctx = nullptr;
    AVFrame* frame = nullptr;
    int inputChannels = 2;
    int channels = 2;
    int64_t samplesSent = 0;
    bool started = false;
    std::vector<std::vector<float>> fifo;
    size_t fifoOffset = 0;

    bool Init(AVFormatContext* fmtCtx,
              const std::string& outputPath,
              const AudioFormat& fmt,
              uint32_t bitrateKbps,
              const char* trackTitle,
              bool forceStereoMax = false) {
        if (fmt.sampleRate == 0) return false;
        inputChannels = std::max<int>(1, fmt.channels);
        channels = forceStereoMax ? std::min(2, inputChannels) : inputChannels;

        const bool wantOpus = !forceStereoMax && EndsWithInsensitive(outputPath, ".mkv") &&
                              fmt.sampleRate == 48000u &&
                              channels <= 2;
        const AVCodec* codec = wantOpus ? avcodec_find_encoder(AV_CODEC_ID_OPUS) : nullptr;
        bool usingOpus = (codec != nullptr);
        if (!codec) {
            codec = avcodec_find_encoder(AV_CODEC_ID_AAC);
            usingOpus = false;
        }
        if (!codec) return false;

        auto openCodec = [&](const AVCodec* c, bool isOpus) -> bool {
            ctx = avcodec_alloc_context3(c);
            if (!ctx) return false;
            ctx->sample_rate = static_cast<int>(fmt.sampleRate);
            av_channel_layout_default(&ctx->ch_layout, channels);
            ctx->sample_fmt = AV_SAMPLE_FMT_FLTP;
            const int64_t targetBps =
                static_cast<int64_t>(std::clamp(bitrateKbps, 32u, 320u)) * 1000LL;
            ctx->bit_rate = isOpus ? std::min<int64_t>(targetBps, 128000LL) : targetBps;
            if (isOpus) {
                av_opt_set(ctx->priv_data, "vbr", "on", 0);
                av_opt_set(ctx->priv_data, "application", "audio", 0);
            }
            ctx->time_base = AVRational{1, ctx->sample_rate};
            if (fmtCtx->oformat->flags & AVFMT_GLOBALHEADER) {
                ctx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
            }
            if (avcodec_open2(ctx, c, nullptr) < 0) {
                avcodec_free_context(&ctx);
                return false;
            }
            return true;
        };

        bool opened = openCodec(codec, usingOpus);
        if (!opened && usingOpus) {
            usingOpus = false;
            codec = avcodec_find_encoder(AV_CODEC_ID_AAC);
            if (codec) opened = openCodec(codec, false);
        }
        if (!opened || !ctx) return false;

        stream = avformat_new_stream(fmtCtx, nullptr);
        if (!stream || avcodec_parameters_from_context(stream->codecpar, ctx) < 0) {
            avcodec_free_context(&ctx);
            stream = nullptr;
            return false;
        }
        stream->time_base = ctx->time_base;
        if (trackTitle && trackTitle[0] != '\0') {
            av_dict_set(&stream->metadata, "title", trackTitle, 0);
        }

        frame = av_frame_alloc();
        if (!frame) {
            Cleanup();
            return false;
        }
        frame->nb_samples = ctx->frame_size > 0 ? ctx->frame_size : (usingOpus ? 960 : 1024);
        frame->format = ctx->sample_fmt;
        av_channel_layout_copy(&frame->ch_layout, &ctx->ch_layout);
        frame->sample_rate = ctx->sample_rate;
        if (av_frame_get_buffer(frame, 0) < 0) {
            Cleanup();
            return false;
        }
        fifo.resize(static_cast<size_t>(channels));

        LogLine("INFO", "AsyncWriter: Track '%s' (%s, %d Hz, %d ch, %u kbps) ready.",
                trackTitle ? trackTitle : "Audio",
                usingOpus ? "Opus" : "AAC",
                ctx->sample_rate, channels, bitrateKbps);
        return true;
    }

    void Drain(AVFormatContext* fmtCtx, AVPacket* avPkt, std::atomic<uint64_t>& bytesWritten,
               std::atomic<bool>* ioError = nullptr) {
        if (!ctx || !stream) return;
        const bool isLiveStream = (ioError != nullptr);
        while (avcodec_receive_packet(ctx, avPkt) == 0) {
            // In FLV/RTMPS, timestamps are unsigned ms. FFmpeg's AAC encoder outputs a priming
            // silence packet with pts = -1024 (-21.3 ms) that FLV shifts to 0 ms, making all real
            // audio +21.3 ms late. Drop the negative-PTS priming packet in live FLV mode.
            if (isLiveStream && avPkt->pts != AV_NOPTS_VALUE && avPkt->pts < 0) {
                av_packet_unref(avPkt);
                continue;
            }
            avPkt->stream_index = stream->index;
            av_packet_rescale_ts(avPkt, ctx->time_base, stream->time_base);
            if (isLiveStream) {
                if (avPkt->pts != AV_NOPTS_VALUE && avPkt->pts < 0) avPkt->pts = 0;
                if (avPkt->dts != AV_NOPTS_VALUE && avPkt->dts < 0) avPkt->dts = 0;
            }
            const int pktSize = avPkt->size;
            const int wr = av_interleaved_write_frame(fmtCtx, avPkt);
            if (wr >= 0 && pktSize > 0) {
                bytesWritten.fetch_add(static_cast<uint64_t>(pktSize), std::memory_order_relaxed);
            } else if (wr < 0 && ioError) {
                ioError->store(true, std::memory_order_release);
            }
            av_packet_unref(avPkt);
        }
    }

    void ProcessChunk(const AudioChunk& chunk,
                      int64_t firstPtsUs,
                      AVFormatContext* fmtCtx,
                      AVPacket* avPkt,
                      std::atomic<uint64_t>& bytesWritten,
                      std::atomic<bool>* ioError = nullptr,
                      int64_t syncOffsetUs = 0) {
        if (!ctx || !frame || chunk.frameCount == 0 || firstPtsUs < 0) return;

        size_t frames = chunk.frameCount;
        const size_t srcCh = static_cast<size_t>(inputChannels);
        const size_t chCount = static_cast<size_t>(channels);
        if (chunk.Samples().size() < frames * srcCh) return;

        size_t startFrame = 0;
        // Positive syncOffsetUs delays audio; negative syncOffsetUs advances audio earlier.
        int64_t chunkPtsUs = chunk.timestampUs + syncOffsetUs;
        if (chunkPtsUs < firstPtsUs) {
            const int64_t skipUs = firstPtsUs - chunkPtsUs;
            const int64_t skipFrames = (skipUs * ctx->sample_rate) / 1'000'000LL;
            if (skipFrames >= static_cast<int64_t>(frames)) {
                return;
            }
            if (skipFrames > 0) {
                startFrame = static_cast<size_t>(skipFrames);
                frames -= startFrame;
                chunkPtsUs = firstPtsUs;
            }
        }

        // Rhythm-game A/V sync lock: avoid inserting silence on small WASAPI jitter (only pad >35 ms
        // live / >20 ms local) while trimming any audio lag beyond 10 ms so audio never drifts late.
        const bool isLiveStream = (ioError != nullptr);
        const int64_t relUs = chunkPtsUs - firstPtsUs;
        const int64_t expectedSamples = (relUs * ctx->sample_rate) / 1'000'000LL;
        const int64_t queuedSamples = samplesSent + static_cast<int64_t>(fifo[0].size() - fifoOffset);
        const int64_t gapSamples = expectedSamples - queuedSamples;
        const int64_t padThreshold = started
                                         ? (isLiveStream ? (ctx->sample_rate / 28) : (ctx->sample_rate / 50))
                                         : (ctx->sample_rate / 200);
        const int64_t trimThreshold = -(ctx->sample_rate / 100);  // -10 ms
        const int64_t maxFillSamples = static_cast<int64_t>(ctx->sample_rate) * 10LL;
        if (gapSamples > padThreshold && gapSamples <= maxFillSamples) {
            const size_t pad = static_cast<size_t>(gapSamples);
            for (size_t c = 0; c < chCount; ++c) {
                fifo[c].insert(fifo[c].end(), pad, 0.0f);
            }
        } else if (started && gapSamples < trimThreshold) {
            const size_t trimFrames = std::min(frames, static_cast<size_t>(-gapSamples));
            startFrame += trimFrames;
            frames -= trimFrames;
        }
        started = true;
        if (frames == 0) return;

        if (srcCh == chCount) {
            for (size_t c = 0; c < chCount; ++c) {
                auto& chBuf = fifo[c];
                chBuf.reserve(chBuf.size() + frames);
                for (size_t i = 0; i < frames; ++i) {
                    chBuf.push_back(chunk.Samples()[(startFrame + i) * srcCh + c]);
                }
            }
        } else {
            // Stereo fold-down for 5.1/7.1 surround headsets when streaming over FLV/RTMPS
            auto& fl = fifo[0];
            auto& fr = fifo[1];
            fl.reserve(fl.size() + frames);
            fr.reserve(fr.size() + frames);
            for (size_t i = 0; i < frames; ++i) {
                const float* s = chunk.Samples().data() + (startFrame + i) * srcCh;
                float l = s[0];
                float r = s[1];
                if (srcCh >= 3) {
                    const float center = s[2] * 0.7071f;
                    l += center;
                    r += center;
                }
                if (srcCh >= 6) {
                    l += s[4] * 0.5f;
                    r += s[5] * 0.5f;
                }
                if (srcCh >= 8) {
                    l += s[6] * 0.5f;
                    r += s[7] * 0.5f;
                }
                fl.push_back(std::clamp(l, -1.0f, 1.0f));
                fr.push_back(std::clamp(r, -1.0f, 1.0f));
            }
        }

        const size_t needed = static_cast<size_t>(frame->nb_samples);
        while (fifo[0].size() - fifoOffset >= needed) {
            if (av_frame_make_writable(frame) < 0) break;
            for (size_t c = 0; c < chCount; ++c) {
                std::memcpy(frame->data[c], fifo[c].data() + fifoOffset, needed * sizeof(float));
            }
            fifoOffset += needed;
            frame->pts = samplesSent;
            samplesSent += static_cast<int64_t>(needed);
            if (avcodec_send_frame(ctx, frame) >= 0) {
                Drain(fmtCtx, avPkt, bytesWritten, ioError);
            }
        }
        if (fifoOffset > 0 && fifoOffset >= fifo[0].size()) {
            for (size_t c = 0; c < chCount; ++c) {
                fifo[c].clear();
            }
            fifoOffset = 0;
        } else if (fifoOffset >= 4096) {
            for (size_t c = 0; c < chCount; ++c) {
                fifo[c].erase(fifo[c].begin(), fifo[c].begin() + static_cast<ptrdiff_t>(fifoOffset));
            }
            fifoOffset = 0;
        }
    }

    void FeedSilenceUpTo(int64_t targetPtsUs,
                         AVFormatContext* fmtCtx,
                         AVPacket* avPkt,
                         std::atomic<uint64_t>& bytesWritten,
                         std::atomic<bool>* ioError = nullptr) {
        if (!ctx || !frame || targetPtsUs < 0) return;
        const int64_t targetSamples = (targetPtsUs * ctx->sample_rate) / 1'000'000LL;
        const int64_t step = static_cast<int64_t>(frame->nb_samples);
        int maxFramesThisCall = 8;
        while (samplesSent + step <= targetSamples && maxFramesThisCall-- > 0) {
            if (av_frame_make_writable(frame) < 0) break;
            for (int c = 0; c < channels; ++c) {
                std::memset(frame->data[c], 0, static_cast<size_t>(frame->nb_samples) * sizeof(float));
            }
            frame->pts = samplesSent;
            samplesSent += step;
            if (avcodec_send_frame(ctx, frame) >= 0) {
                Drain(fmtCtx, avPkt, bytesWritten, ioError);
            }
        }
    }

    void Flush(AVFormatContext* fmtCtx, AVPacket* avPkt, std::atomic<uint64_t>& bytesWritten,
               std::atomic<bool>* ioError = nullptr) {
        if (!ctx) return;
        avcodec_send_frame(ctx, nullptr);
        Drain(fmtCtx, avPkt, bytesWritten, ioError);
    }

    void Cleanup() {
        if (frame) av_frame_free(&frame);
        if (ctx) avcodec_free_context(&ctx);
        stream = nullptr;
    }
};
#endif

}  // namespace

AsyncWriter::AsyncWriter()
    : videoQueue_(512), audioQueue_(1024), gameAudioQueue_(1024), micAudioQueue_(1024),
      freeVideoBufs_(64), freeAudioBufs_(128), freeGameAudioBufs_(128), freeMicAudioBufs_(128) {}

AsyncWriter::~AsyncWriter() {
    Stop();
}

bool AsyncWriter::Start(const WriterConfig& config) {
    Stop();
    {
        EncodedPacket staleV{};
        while (videoQueue_.TryPop(staleV)) {}
        AudioChunk staleA{};
        while (audioQueue_.TryPop(staleA)) {}
        while (gameAudioQueue_.TryPop(staleA)) {}
        while (micAudioQueue_.TryPop(staleA)) {}
    }
    config_ = config;
    videoWritten_.store(0, std::memory_order_relaxed);
    videoDropped_.store(0, std::memory_order_relaxed);
    bytesWritten_.store(0, std::memory_order_relaxed);
    ioError_.store(false, std::memory_order_release);
    running_.store(true, std::memory_order_release);

    std::promise<bool> readyPromise;
    auto readyFuture = readyPromise.get_future();

    worker_ = std::thread([this, ready = std::move(readyPromise)]() mutable {
        bool signaled = false;
        auto signalReady = [&](bool ok) {
            if (!signaled) {
                signaled = true;
                ready.set_value(ok);
            }
        };

#ifdef FR_ENABLE_FFMPEG
        const bool streamMode = config_.isStream || IsRtmpStreamUrl(config_.outputPath);
        if (streamMode) {
            static std::once_flag sNetInitOnce;
            std::call_once(sNetInitOnce, []() { avformat_network_init(); });
        }
        AVFormatContext* fmtCtx = nullptr;
        int ret = avformat_alloc_output_context2(&fmtCtx, nullptr, streamMode ? "flv" : nullptr, config_.outputPath.c_str());
        if (ret < 0 || !fmtCtx) {
            LogLine("ERROR", "AsyncWriter: avformat_alloc_output_context2 failed (%s) for %s",
                    FfmpegErrStr(ret).c_str(), config_.outputPath.c_str());
            signalReady(false);
            return;
        }

        AVStream* videoStream = avformat_new_stream(fmtCtx, nullptr);
        if (!videoStream) {
            avformat_free_context(fmtCtx);
            signalReady(false);
            return;
        }
        videoStream->time_base = AVRational{1, 1'000'000};
        videoStream->avg_frame_rate = AVRational{
            static_cast<int>(std::max(1u, config_.video.fpsNum)),
            static_cast<int>(std::max(1u, config_.video.fpsDen))};
        videoStream->r_frame_rate = videoStream->avg_frame_rate;
        videoStream->codecpar->codec_type = AVMEDIA_TYPE_VIDEO;
        switch (config_.video.codec) {
            case VideoCodec::HEVC:
                videoStream->codecpar->codec_id = AV_CODEC_ID_HEVC;
                if (EndsWithInsensitive(config_.outputPath, ".mp4")) {
                    videoStream->codecpar->codec_tag = MKTAG('h', 'v', 'c', '1');
                }
                break;
            case VideoCodec::AV1:
                videoStream->codecpar->codec_id = AV_CODEC_ID_AV1;
                break;
            case VideoCodec::H264:
            default:
                videoStream->codecpar->codec_id = AV_CODEC_ID_H264;
                break;
        }
        videoStream->codecpar->width = static_cast<int>(config_.video.width);
        videoStream->codecpar->height = static_cast<int>(config_.video.height);
        if (config_.video.bitrateKbps > 0) {
            videoStream->codecpar->bit_rate = static_cast<int64_t>(config_.video.bitrateKbps) * 1000LL;
        }
        videoStream->codecpar->color_primaries = AVCOL_PRI_BT709;
        videoStream->codecpar->color_trc = AVCOL_TRC_BT709;
        videoStream->codecpar->color_space = AVCOL_SPC_BT709;
        videoStream->codecpar->color_range = AVCOL_RANGE_MPEG;

        AudioTrackState audioTrack{};
        AudioTrackState gameTrack{};
        AudioTrackState micTrack{};
        if (streamMode) {
            fmtCtx->max_interleave_delta = 250'000;
            fmtCtx->flags |= AVFMT_FLAG_FLUSH_PACKETS;
        }
        bool silentStreamAudio = false;
        if (config_.enableAudio && config_.audio.sampleRate > 0) {
            audioTrack.Init(fmtCtx, config_.outputPath, config_.audio, config_.audioBitrateKbps,
                            config_.enableSeparateTracks ? "Mixed Audio" : "Audio", streamMode);
            if (config_.enableSeparateTracks && config_.micAudio.sampleRate > 0) {
                gameTrack.Init(fmtCtx, config_.outputPath, config_.audio, config_.audioBitrateKbps, "Game Audio");
                micTrack.Init(fmtCtx, config_.outputPath, config_.micAudio, config_.audioBitrateKbps, "Microphone");
            }
        } else if (streamMode) {
            AudioFormat silFmt{};
            silFmt.sampleRate = 48000;
            silFmt.channels = 2;
            if (audioTrack.Init(fmtCtx, config_.outputPath, silFmt, 64u, "Silent Audio", true)) {
                silentStreamAudio = true;
            }
        }

        auto cleanup = [&]() {
            micTrack.Cleanup();
            gameTrack.Cleanup();
            audioTrack.Cleanup();
            if (fmtCtx) {
                if (!(fmtCtx->oformat->flags & AVFMT_NOFILE) && fmtCtx->pb) {
                    avio_closep(&fmtCtx->pb);
                }
                avformat_free_context(fmtCtx);
                fmtCtx = nullptr;
            }
        };

        if (!(fmtCtx->oformat->flags & AVFMT_NOFILE)) {
            AVDictionary* ioOpts = nullptr;
            if (streamMode) {
                av_dict_set(&ioOpts, "rw_timeout", "6000000", 0);
                av_dict_set(&ioOpts, "rtmp_live", "live", 0);
            } else {
                av_dict_set(&ioOpts, "blocksize", "1048576", 0);
            }
            ret = avio_open2(&fmtCtx->pb, config_.outputPath.c_str(), AVIO_FLAG_WRITE, nullptr, &ioOpts);
            av_dict_free(&ioOpts);
            if (ret < 0) {
                LogLine("ERROR", "AsyncWriter: avio_open2 failed (%s) for %s",
                        FfmpegErrStr(ret).c_str(), streamMode ? "<rtmps-stream>" : config_.outputPath.c_str());
                ioError_.store(true, std::memory_order_release);
                cleanup();
                signalReady(false);
                return;
            }
        }

        AVPacket* avPkt = av_packet_alloc();
        std::array<AVBufferRef*, 8> videoBufPool{};
        size_t videoBufPoolIdx = 0;
        if (!avPkt) {
            LogLine("ERROR", "AsyncWriter: av_packet_alloc failed.");
            cleanup();
            signalReady(false);
            return;
        }

        signalReady(true);

        bool headerWritten = false;
        int64_t firstPtsUs = -1;
        int64_t lastVideoDts = INT64_MIN;

        auto writeHeaderWithPacket = [&](const EncodedPacket& firstPkt) -> bool {
            const std::vector<uint8_t> extra = ExtractAnnexBExtradata(firstPkt.Payload(), config_.video.codec);
            if (!extra.empty()) {
                videoStream->codecpar->extradata =
                    static_cast<uint8_t*>(av_mallocz(extra.size() + AV_INPUT_BUFFER_PADDING_SIZE));
                if (videoStream->codecpar->extradata) {
                    std::memcpy(videoStream->codecpar->extradata, extra.data(), extra.size());
                    videoStream->codecpar->extradata_size = static_cast<int>(extra.size());
                    LogLine("INFO", "AsyncWriter: Extracted %zu bytes SPS/PPS extradata.", extra.size());
                }
            }

            AVDictionary* muxOpts = nullptr;
            if (streamMode) {
                av_dict_set(&muxOpts, "flvflags", "no_duration_filesize", 0);
            } else if (EndsWithInsensitive(config_.outputPath, ".mp4")) {
                av_dict_set(&muxOpts, "movflags", "+frag_keyframe+empty_moov+default_base_moof", 0);
            }

            const int hdrRet = avformat_write_header(fmtCtx, &muxOpts);
            av_dict_free(&muxOpts);
            if (hdrRet < 0) {
                LogLine("ERROR", "AsyncWriter: avformat_write_header failed (%s).", FfmpegErrStr(hdrRet).c_str());
                return false;
            }
            headerWritten = true;
            return true;
        };

        auto writeVideoPacket = [&](const EncodedPacket& pkt) -> bool {
            if (pkt.Payload().empty()) return true;
            const bool isTrueKey = (config_.video.codec == VideoCodec::H264 || config_.video.codec == VideoCodec::HEVC)
                                       ? (pkt.keyframe || ContainsIdrNal(pkt.Payload(), config_.video.codec))
                                       : pkt.keyframe;
            if (!headerWritten) {
                if (!isTrueKey) return true;
                if (!writeHeaderWithPacket(pkt)) return false;
            }
            if (firstPtsUs < 0) firstPtsUs = pkt.ptsUs;
            const int64_t relPts = std::max<int64_t>(0, pkt.ptsUs - firstPtsUs);
            const int64_t relDts = (pkt.dtsUs <= pkt.ptsUs) ? (pkt.dtsUs - firstPtsUs) : relPts;

            av_packet_unref(avPkt);
            const int pktSize = static_cast<int>(pkt.Payload().size());
            const size_t paddedSize = pkt.Payload().size() + AV_INPUT_BUFFER_PADDING_SIZE;
            AVBufferRef* pktRef = nullptr;
            for (size_t attempt = 0; attempt < videoBufPool.size(); ++attempt) {
                const size_t idx = (videoBufPoolIdx + attempt) % videoBufPool.size();
                AVBufferRef*& slot = videoBufPool[idx];
                if (!slot || av_buffer_is_writable(slot)) {
                    if (!slot || slot->size < paddedSize) {
                        if (av_buffer_realloc(&slot, paddedSize) < 0 || !slot) {
                            break;
                        }
                    }
                    pktRef = av_buffer_ref(slot);
                    videoBufPoolIdx = (idx + 1u) % videoBufPool.size();
                    break;
                }
            }
            if (!pktRef) {
                pktRef = av_buffer_alloc(paddedSize);
                if (!pktRef) return true;
            }
            avPkt->buf = pktRef;
            avPkt->data = pktRef->data;
            avPkt->size = pktSize;
            std::memcpy(avPkt->data, pkt.Payload().data(), pkt.Payload().size());
            std::memset(avPkt->data + pkt.Payload().size(), 0, AV_INPUT_BUFFER_PADDING_SIZE);
            avPkt->stream_index = videoStream->index;

            const int64_t nominalDur = std::max<int64_t>(
                1, av_rescale_q(1'000'000LL / static_cast<int64_t>(std::max(1u, config_.video.fpsNum)),
                                AVRational{1, 1'000'000}, videoStream->time_base));
            int64_t scaledPts = av_rescale_q(relPts, AVRational{1, 1'000'000}, videoStream->time_base);
            int64_t scaledDts = av_rescale_q(relDts, AVRational{1, 1'000'000}, videoStream->time_base);
            if (lastVideoDts != INT64_MIN && scaledDts <= lastVideoDts) {
                scaledDts = lastVideoDts + 1;
            }
            if (scaledPts < scaledDts) {
                scaledPts = scaledDts;
            }
            lastVideoDts = scaledDts;

            avPkt->pts = scaledPts;
            avPkt->dts = scaledDts;
            avPkt->duration = nominalDur;
            if (isTrueKey) {
                avPkt->flags |= AV_PKT_FLAG_KEY;
            }

            const int wr = av_interleaved_write_frame(fmtCtx, avPkt);
            if (wr >= 0) {
                videoWritten_.fetch_add(1, std::memory_order_relaxed);
                bytesWritten_.fetch_add(pkt.Payload().size(), std::memory_order_relaxed);
                if (silentStreamAudio) {
                    audioTrack.FeedSilenceUpTo(relPts, fmtCtx, avPkt, bytesWritten_, &ioError_);
                }
            } else {
                if (streamMode) ioError_.store(true, std::memory_order_release);
                LogLine("ERROR", "AsyncWriter: video write failed (%s).", FfmpegErrStr(wr).c_str());
            }
            return true;
        };

        bool fatalMuxError = false;
        while (!fatalMuxError &&
               (running_.load(std::memory_order_acquire) || !videoQueue_.Empty() ||
                (headerWritten && (!audioQueue_.Empty() || !gameAudioQueue_.Empty() || !micAudioQueue_.Empty())))) {
            bool didWork = false;

            bool waitingForKeyAfterFlush = false;
            EncodedPacket pkt{};
            while (videoQueue_.TryPop(pkt)) {
                if (streamMode && headerWritten) {
                    if (videoQueue_.Size() > 60 && !pkt.keyframe) {
                        waitingForKeyAfterFlush = true;
                        videoDropped_.fetch_add(1, std::memory_order_relaxed);
                        if (!pkt.sharedData && pkt.data.capacity() > 0) {
                            pkt.data.clear();
                            (void)freeVideoBufs_.TryPush(std::move(pkt.data));
                        }
                        didWork = true;
                        continue;
                    }
                    if (waitingForKeyAfterFlush) {
                        if (!pkt.keyframe) {
                            videoDropped_.fetch_add(1, std::memory_order_relaxed);
                            if (!pkt.sharedData && pkt.data.capacity() > 0) {
                                pkt.data.clear();
                                (void)freeVideoBufs_.TryPush(std::move(pkt.data));
                            }
                            didWork = true;
                            continue;
                        }
                        waitingForKeyAfterFlush = false;
                    }
                }
                const bool ok = writeVideoPacket(pkt);
                if (!pkt.sharedData && pkt.data.capacity() > 0) {
                    pkt.data.clear();
                    (void)freeVideoBufs_.TryPush(std::move(pkt.data));
                }
                if (!ok) {
                    fatalMuxError = true;
                    break;
                }
                didWork = true;
            }
            if (fatalMuxError) break;

            if (headerWritten) {
                AudioChunk chunk{};
                while (audioQueue_.TryPop(chunk)) {
                    audioTrack.ProcessChunk(chunk, firstPtsUs, fmtCtx, avPkt, bytesWritten_, streamMode ? &ioError_ : nullptr, static_cast<int64_t>(config_.audioSyncOffsetMs) * 1000LL);
                    if (!chunk.sharedSamples && chunk.samples.capacity() > 0) {
                        chunk.samples.clear();
                        (void)freeAudioBufs_.TryPush(std::move(chunk.samples));
                    }
                    didWork = true;
                }
                while (gameAudioQueue_.TryPop(chunk)) {
                    gameTrack.ProcessChunk(chunk, firstPtsUs, fmtCtx, avPkt, bytesWritten_, nullptr, static_cast<int64_t>(config_.audioSyncOffsetMs) * 1000LL);
                    if (!chunk.sharedSamples && chunk.samples.capacity() > 0) {
                        chunk.samples.clear();
                        (void)freeGameAudioBufs_.TryPush(std::move(chunk.samples));
                    }
                    didWork = true;
                }
                while (micAudioQueue_.TryPop(chunk)) {
                    micTrack.ProcessChunk(chunk, firstPtsUs, fmtCtx, avPkt, bytesWritten_, nullptr, static_cast<int64_t>(config_.audioSyncOffsetMs) * 1000LL);
                    if (!chunk.sharedSamples && chunk.samples.capacity() > 0) {
                        chunk.samples.clear();
                        (void)freeMicAudioBufs_.TryPush(std::move(chunk.samples));
                    }
                    didWork = true;
                }
            }

            if (!didWork && running_.load(std::memory_order_acquire)) {
                std::unique_lock<std::mutex> lock(wakeMutex_);
                wakeCv_.wait_for(lock, std::chrono::milliseconds(10), [this, headerWritten]() {
                    return !running_.load(std::memory_order_acquire) || !videoQueue_.Empty() ||
                           (headerWritten && (!audioQueue_.Empty() || !gameAudioQueue_.Empty() || !micAudioQueue_.Empty()));
                });
            }
        }

        if (headerWritten) {
            if (!streamMode || !ioError_.load(std::memory_order_acquire)) {
                audioTrack.Flush(fmtCtx, avPkt, bytesWritten_, streamMode ? &ioError_ : nullptr);
                gameTrack.Flush(fmtCtx, avPkt, bytesWritten_);
                micTrack.Flush(fmtCtx, avPkt, bytesWritten_);
                if (!streamMode || !ioError_.load(std::memory_order_acquire)) {
                    av_write_trailer(fmtCtx);
                }
            }
        }

        av_packet_free(&avPkt);
        for (AVBufferRef*& slot : videoBufPool) {
            av_buffer_unref(&slot);
        }
        cleanup();
        if (!headerWritten && !streamMode && !config_.outputPath.empty()) {
            const int wn = MultiByteToWideChar(CP_UTF8, 0, config_.outputPath.data(),
                                               static_cast<int>(config_.outputPath.size()), nullptr, 0);
            if (wn > 0) {
                std::wstring wp(static_cast<size_t>(wn), L'\0');
                MultiByteToWideChar(CP_UTF8, 0, config_.outputPath.data(),
                                    static_cast<int>(config_.outputPath.size()), wp.data(), wn);
                DeleteFileW(wp.c_str());
            }
        }
#else
        std::ofstream out(config_.outputPath, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) {
            signalReady(false);
            return;
        }
        signalReady(true);

        std::vector<char> ioBuf(2 * 1024 * 1024);
        out.rdbuf()->pubsetbuf(ioBuf.data(), static_cast<std::streamsize>(ioBuf.size()));

        std::ofstream audioOut;
        if (config_.enableAudio) {
            audioOut.open(config_.outputPath + ".f32.pcm", std::ios::binary | std::ios::trunc);
        }

        while (running_.load(std::memory_order_acquire) || !videoQueue_.Empty() || !audioQueue_.Empty()) {
            bool didWork = false;
            EncodedPacket pkt{};
            while (videoQueue_.TryPop(pkt)) {
                if (!pkt.Payload().empty()) {
                    out.write(reinterpret_cast<const char*>(pkt.Payload().data()),
                              static_cast<std::streamsize>(pkt.Payload().size()));
                    videoWritten_.fetch_add(1, std::memory_order_relaxed);
                    bytesWritten_.fetch_add(pkt.Payload().size(), std::memory_order_relaxed);
                }
                didWork = true;
            }
            AudioChunk chunk{};
            while (audioQueue_.TryPop(chunk)) {
                if (audioOut.is_open() && !chunk.Samples().empty()) {
                    audioOut.write(reinterpret_cast<const char*>(chunk.Samples().data()),
                                   static_cast<std::streamsize>(chunk.Samples().size() * sizeof(float)));
                }
                didWork = true;
            }
            if (!didWork && running_.load(std::memory_order_acquire)) {
                std::unique_lock<std::mutex> lock(wakeMutex_);
                wakeCv_.wait_for(lock, std::chrono::milliseconds(20), [this]() {
                    return !running_.load(std::memory_order_acquire) || !videoQueue_.Empty() ||
                           !audioQueue_.Empty();
                });
            }
        }

        out.flush();
        if (audioOut.is_open()) audioOut.flush();
#endif
    });

    if (!readyFuture.get()) {
        Stop();
        return false;
    }
    return true;
}

void AsyncWriter::Stop() {
    running_.store(false, std::memory_order_release);
    wakeCv_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
}

bool AsyncWriter::PushVideo(EncodedPacket&& packet) {
    if (!videoQueue_.TryPush(std::move(packet))) {
        videoDropped_.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    wakeCv_.notify_one();
    return true;
}

bool AsyncWriter::PushAudio(AudioChunk&& chunk) {
    if (!audioQueue_.TryPush(std::move(chunk))) {
        return false;
    }
    wakeCv_.notify_one();
    return true;
}

bool AsyncWriter::PushGameAudio(AudioChunk&& chunk) {
    if (!gameAudioQueue_.TryPush(std::move(chunk))) {
        return false;
    }
    wakeCv_.notify_one();
    return true;
}

bool AsyncWriter::PushMicAudio(AudioChunk&& chunk) {
    if (!micAudioQueue_.TryPush(std::move(chunk))) {
        return false;
    }
    wakeCv_.notify_one();
    return true;
}

void AsyncWriter::AcquireVideoBuffer(std::vector<uint8_t>& outBuf) noexcept {
    if (!freeVideoBufs_.TryPop(outBuf)) {
        outBuf.clear();
    }
}

void AsyncWriter::AcquireAudioBuffer(std::vector<float>& outBuf) noexcept {
    if (!freeAudioBufs_.TryPop(outBuf)) {
        outBuf.clear();
    }
}

void AsyncWriter::AcquireGameAudioBuffer(std::vector<float>& outBuf) noexcept {
    if (!freeGameAudioBufs_.TryPop(outBuf)) {
        outBuf.clear();
    }
}

void AsyncWriter::AcquireMicAudioBuffer(std::vector<float>& outBuf) noexcept {
    if (!freeMicAudioBufs_.TryPop(outBuf)) {
        outBuf.clear();
    }
}

}  // namespace fr
