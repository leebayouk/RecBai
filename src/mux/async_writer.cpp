#include "mux/async_writer.h"
#include "mux/nal_utils.h"
#include "util/logger.h"

#include <Windows.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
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
#endif

}  // namespace

AsyncWriter::AsyncWriter()
    : videoQueue_(512), audioQueue_(1024) {}

AsyncWriter::~AsyncWriter() {
    Stop();
}

bool AsyncWriter::Start(const WriterConfig& config) {
    Stop();
    config_ = config;
    videoWritten_.store(0, std::memory_order_relaxed);
    videoDropped_.store(0, std::memory_order_relaxed);
    bytesWritten_.store(0, std::memory_order_relaxed);
    running_.store(true, std::memory_order_release);
    worker_ = std::thread(&AsyncWriter::WriterLoop, this);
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

void AsyncWriter::WriterLoop() {
#ifdef FR_ENABLE_FFMPEG
    AVFormatContext* fmtCtx = nullptr;
    int ret = avformat_alloc_output_context2(&fmtCtx, nullptr, nullptr, config_.outputPath.c_str());
    if (ret < 0 || !fmtCtx) {
        LogLine("ERROR", "AsyncWriter: avformat_alloc_output_context2 failed (%s) for %s",
                FfmpegErrStr(ret).c_str(), config_.outputPath.c_str());
        return;
    }

    AVStream* videoStream = avformat_new_stream(fmtCtx, nullptr);
    if (!videoStream) {
        avformat_free_context(fmtCtx);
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
    // Explicit BT.709 color tags so recordings never look washed out on YouTube/Discord/VLC.
    videoStream->codecpar->color_primaries = AVCOL_PRI_BT709;
    videoStream->codecpar->color_trc = AVCOL_TRC_BT709;
    videoStream->codecpar->color_space = AVCOL_SPC_BT709;
    videoStream->codecpar->color_range = AVCOL_RANGE_MPEG;

    AVStream* audioStream = nullptr;
    AVCodecContext* audioCtx = nullptr;
    AVFrame* audioFrame = nullptr;
    const int audioChannels = std::max<int>(1, config_.audio.channels);
    std::vector<std::vector<float>> audioFifo;
    size_t audioFifoOffset = 0;

    if (config_.enableAudio && config_.audio.sampleRate > 0) {
        // Use ultra-compact Opus for MKV at 48 kHz when available; always use universal AAC for MP4 or fallback.
        const bool wantOpus = EndsWithInsensitive(config_.outputPath, ".mkv") &&
                              config_.audio.sampleRate == 48000u &&
                              audioChannels <= 2;
        const AVCodec* audioCodec = wantOpus ? avcodec_find_encoder(AV_CODEC_ID_OPUS) : nullptr;
        bool usingOpus = (audioCodec != nullptr);
        if (!audioCodec) {
            audioCodec = avcodec_find_encoder(AV_CODEC_ID_AAC);
            usingOpus = false;
        }
        if (audioCodec) {
            auto openAudioCodec = [&](const AVCodec* codec, bool isOpus) -> bool {
                audioCtx = avcodec_alloc_context3(codec);
                if (!audioCtx) return false;
                audioCtx->sample_rate = static_cast<int>(config_.audio.sampleRate);
                av_channel_layout_default(&audioCtx->ch_layout, audioChannels);
                audioCtx->sample_fmt = AV_SAMPLE_FMT_FLTP;
                const int64_t targetAudioBps =
                    static_cast<int64_t>(std::clamp(config_.audioBitrateKbps, 32u, 320u)) * 1000LL;
                audioCtx->bit_rate = isOpus ? std::min<int64_t>(targetAudioBps, 128000LL) : targetAudioBps;
                if (!isOpus) {
                    audioCtx->rc_max_rate = (targetAudioBps * 115LL) / 100LL;
                    audioCtx->rc_buffer_size = static_cast<int>(targetAudioBps);
                }
                audioCtx->time_base = AVRational{1, audioCtx->sample_rate};
                if (fmtCtx->oformat->flags & AVFMT_GLOBALHEADER) {
                    audioCtx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
                }
                if (avcodec_open2(audioCtx, codec, nullptr) < 0) {
                    avcodec_free_context(&audioCtx);
                    return false;
                }
                return true;
            };

            bool opened = openAudioCodec(audioCodec, usingOpus);
            if (!opened && usingOpus) {
                usingOpus = false;
                audioCodec = avcodec_find_encoder(AV_CODEC_ID_AAC);
                if (audioCodec) opened = openAudioCodec(audioCodec, false);
            }

            if (opened && audioCtx) {
                audioStream = avformat_new_stream(fmtCtx, nullptr);
                if (audioStream &&
                    avcodec_parameters_from_context(audioStream->codecpar, audioCtx) >= 0) {
                    audioStream->time_base = audioCtx->time_base;
                    audioFrame = av_frame_alloc();
                    audioFrame->nb_samples = audioCtx->frame_size > 0 ? audioCtx->frame_size : (usingOpus ? 960 : 1024);
                    audioFrame->format = audioCtx->sample_fmt;
                    av_channel_layout_copy(&audioFrame->ch_layout, &audioCtx->ch_layout);
                    audioFrame->sample_rate = audioCtx->sample_rate;
                    av_frame_get_buffer(audioFrame, 0);
                    audioFifo.resize(static_cast<size_t>(audioChannels));
                    LogLine("INFO", "AsyncWriter: %s audio ready (%d Hz, %d ch, %u kbps).",
                            usingOpus ? "Opus" : "AAC",
                            audioCtx->sample_rate, audioChannels, config_.audioBitrateKbps);
                } else {
                    avcodec_free_context(&audioCtx);
                    audioStream = nullptr;
                }
            }
        }
    }

    auto cleanup = [&]() {
        if (audioFrame) av_frame_free(&audioFrame);
        if (audioCtx) avcodec_free_context(&audioCtx);
        if (fmtCtx) {
            if (!(fmtCtx->oformat->flags & AVFMT_NOFILE) && fmtCtx->pb) {
                avio_closep(&fmtCtx->pb);
            }
            avformat_free_context(fmtCtx);
            fmtCtx = nullptr;
        }
    };

    if (!(fmtCtx->oformat->flags & AVFMT_NOFILE)) {
        ret = avio_open(&fmtCtx->pb, config_.outputPath.c_str(), AVIO_FLAG_WRITE);
        if (ret < 0) {
            LogLine("ERROR", "AsyncWriter: avio_open failed (%s) for %s",
                    FfmpegErrStr(ret).c_str(), config_.outputPath.c_str());
            cleanup();
            return;
        }
    }

    bool headerWritten = false;
    int64_t firstPtsUs = -1;
    int64_t lastVideoPts = -1;
    int64_t audioSamplesSent = 0;
    AVPacket* avPkt = av_packet_alloc();

    auto writeHeaderWithPacket = [&](const EncodedPacket& firstPkt) -> bool {
        const std::vector<uint8_t> extra = ExtractAnnexBExtradata(firstPkt.data, config_.video.codec);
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
        if (EndsWithInsensitive(config_.outputPath, ".mp4")) {
            // Standard MP4 with faststart moov seek index at front for instant, zero-glitch seeking in all players.
            av_dict_set(&muxOpts, "movflags", "+faststart", 0);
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
        if (pkt.data.empty()) return true;
        const bool isTrueKey = (config_.video.codec == VideoCodec::H264 || config_.video.codec == VideoCodec::HEVC)
                                   ? (pkt.keyframe || ContainsIdrNal(pkt.data, config_.video.codec))
                                   : pkt.keyframe;
        if (!headerWritten) {
            if (!isTrueKey) return true;  // Wait for first true IDR keyframe so SPS/PPS/VPS is always valid
            if (!writeHeaderWithPacket(pkt)) return false;
        }
        if (firstPtsUs < 0) firstPtsUs = pkt.ptsUs;
        const int64_t relPts = std::max<int64_t>(0, pkt.ptsUs - firstPtsUs);

        av_packet_unref(avPkt);
        if (av_new_packet(avPkt, static_cast<int>(pkt.data.size())) < 0) return true;
        std::memcpy(avPkt->data, pkt.data.data(), pkt.data.size());
        avPkt->stream_index = videoStream->index;

        const int64_t nominalDur = std::max<int64_t>(
            1, av_rescale_q(1'000'000LL / static_cast<int64_t>(std::max(1u, config_.video.fpsNum)),
                            AVRational{1, 1'000'000}, videoStream->time_base));
        int64_t scaledPts = av_rescale_q(relPts, AVRational{1, 1'000'000}, videoStream->time_base);
        // Handle out-of-order B-frame PTS cleanly while keeping strictly monotonic DTS (pts >= dts).
        int64_t scaledDts = scaledPts;
        if (lastVideoPts >= 0 && scaledDts <= lastVideoPts) {
            scaledDts = lastVideoPts + 1;
        }
        if (scaledPts < scaledDts) {
            scaledPts = scaledDts;
        }
        lastVideoPts = scaledDts;

        avPkt->pts = scaledPts;
        avPkt->dts = scaledDts;
        avPkt->duration = nominalDur;
        if (isTrueKey) {
            avPkt->flags |= AV_PKT_FLAG_KEY;
        }

        const int wr = av_interleaved_write_frame(fmtCtx, avPkt);
        if (wr >= 0) {
            videoWritten_.fetch_add(1, std::memory_order_relaxed);
            bytesWritten_.fetch_add(pkt.data.size(), std::memory_order_relaxed);
        } else {
            LogLine("ERROR", "AsyncWriter: video write failed (%s).", FfmpegErrStr(wr).c_str());
        }
        return true;
    };

    auto drainAudioEncoder = [&]() {
        if (!audioCtx || !audioStream || !headerWritten) return;
        while (avcodec_receive_packet(audioCtx, avPkt) == 0) {
            avPkt->stream_index = audioStream->index;
            av_packet_rescale_ts(avPkt, audioCtx->time_base, audioStream->time_base);
            const int pktSize = avPkt->size;
            const int wr = av_interleaved_write_frame(fmtCtx, avPkt);
            if (wr >= 0 && pktSize > 0) {
                bytesWritten_.fetch_add(static_cast<uint64_t>(pktSize), std::memory_order_relaxed);
            }
            av_packet_unref(avPkt);
        }
    };

    auto processAudioChunk = [&](const AudioChunk& chunk) {
        if (!audioCtx || !audioFrame || !headerWritten || chunk.frameCount == 0) return;
        if (firstPtsUs < 0 || chunk.timestampUs < firstPtsUs) return;

        const size_t frames = chunk.frameCount;
        const size_t chCount = static_cast<size_t>(audioChannels);
        if (chunk.samples.size() < frames * chCount) return;

        for (size_t c = 0; c < chCount; ++c) {
            auto& chBuf = audioFifo[c];
            chBuf.reserve(chBuf.size() + frames);
            for (size_t i = 0; i < frames; ++i) {
                chBuf.push_back(chunk.samples[i * chCount + c]);
            }
        }

        const size_t needed = static_cast<size_t>(audioFrame->nb_samples);
        while (audioFifo[0].size() - audioFifoOffset >= needed) {
            if (av_frame_make_writable(audioFrame) < 0) break;
            for (size_t c = 0; c < chCount; ++c) {
                std::memcpy(audioFrame->data[c], audioFifo[c].data() + audioFifoOffset, needed * sizeof(float));
            }
            audioFifoOffset += needed;
            audioFrame->pts = audioSamplesSent;
            audioSamplesSent += static_cast<int64_t>(needed);
            if (avcodec_send_frame(audioCtx, audioFrame) >= 0) {
                drainAudioEncoder();
            }
        }
        if (audioFifoOffset >= 4096) {
            for (size_t c = 0; c < chCount; ++c) {
                audioFifo[c].erase(audioFifo[c].begin(), audioFifo[c].begin() + static_cast<ptrdiff_t>(audioFifoOffset));
            }
            audioFifoOffset = 0;
        }
    };

    bool fatalMuxError = false;
    while (!fatalMuxError &&
           (running_.load(std::memory_order_acquire) || !videoQueue_.Empty() || !audioQueue_.Empty())) {
        bool didWork = false;

        EncodedPacket pkt{};
        while (videoQueue_.TryPop(pkt)) {
            if (!writeVideoPacket(pkt)) {
                fatalMuxError = true;
                break;
            }
            didWork = true;
        }
        if (fatalMuxError) break;

        AudioChunk chunk{};
        while (audioQueue_.TryPop(chunk)) {
            processAudioChunk(chunk);
            didWork = true;
        }

        if (!didWork && running_.load(std::memory_order_acquire)) {
            std::unique_lock<std::mutex> lock(wakeMutex_);
            wakeCv_.wait_for(lock, std::chrono::milliseconds(20), [this]() {
                return !running_.load(std::memory_order_acquire) || !videoQueue_.Empty() || !audioQueue_.Empty();
            });
        }
    }

    if (headerWritten) {
        if (audioCtx) {
            avcodec_send_frame(audioCtx, nullptr);
            drainAudioEncoder();
        }
        av_write_trailer(fmtCtx);
    }

    av_packet_free(&avPkt);
    cleanup();
#else
    std::ofstream out(config_.outputPath, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) return;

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
            if (!pkt.data.empty()) {
                out.write(reinterpret_cast<const char*>(pkt.data.data()),
                          static_cast<std::streamsize>(pkt.data.size()));
                videoWritten_.fetch_add(1, std::memory_order_relaxed);
                bytesWritten_.fetch_add(pkt.data.size(), std::memory_order_relaxed);
            }
            didWork = true;
        }
        AudioChunk chunk{};
        while (audioQueue_.TryPop(chunk)) {
            if (audioOut.is_open() && !chunk.samples.empty()) {
                audioOut.write(reinterpret_cast<const char*>(chunk.samples.data()),
                               static_cast<std::streamsize>(chunk.samples.size() * sizeof(float)));
            }
            didWork = true;
        }
        if (!didWork && running_.load(std::memory_order_acquire)) {
            std::unique_lock<std::mutex> lock(wakeMutex_);
            wakeCv_.wait_for(lock, std::chrono::milliseconds(20), [this]() {
                return !running_.load(std::memory_order_acquire) || !videoQueue_.Empty() || !audioQueue_.Empty();
            });
        }
    }

    out.flush();
    if (audioOut.is_open()) audioOut.flush();
#endif
}

}  // namespace fr
