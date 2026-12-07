#include "mux/quick_trim.h"
#include "util/logger.h"

#include <algorithm>
#include <climits>
#include <cstdio>
#include <cstring>
#include <fstream>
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
#include <libavutil/mathematics.h>
}
#ifdef _MSC_VER
#pragma warning(pop)
#endif
#endif

namespace fr {
namespace {

bool EndsWithInsensitive(const std::string& s, const char* suffix) {
    const size_t suffixLen = std::strlen(suffix);
    if (s.size() < suffixLen) return false;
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
std::string FfmpegErr(int err) {
    char buf[AV_ERROR_MAX_STRING_SIZE]{};
    av_strerror(err, buf, sizeof(buf));
    return std::string(buf);
}
#endif

}  // namespace

bool ProbeVideoDurationSec(const std::string& inputPath, double& outDurationSec) {
    outDurationSec = 0.0;
#ifdef FR_ENABLE_FFMPEG
    AVFormatContext* inCtx = nullptr;
    if (avformat_open_input(&inCtx, inputPath.c_str(), nullptr, nullptr) < 0 || !inCtx) {
        return false;
    }
    bool ok = false;
    if (avformat_find_stream_info(inCtx, nullptr) >= 0) {
        if (inCtx->duration != AV_NOPTS_VALUE && inCtx->duration > 0) {
            outDurationSec = static_cast<double>(inCtx->duration) / static_cast<double>(AV_TIME_BASE);
            ok = true;
        } else {
            for (unsigned i = 0; i < inCtx->nb_streams; ++i) {
                const AVStream* st = inCtx->streams[i];
                if (st && st->duration != AV_NOPTS_VALUE && st->duration > 0) {
                    const double d = static_cast<double>(st->duration) * av_q2d(st->time_base);
                    if (d > outDurationSec) {
                        outDurationSec = d;
                        ok = true;
                    }
                }
            }
        }
    }
    avformat_close_input(&inCtx);
    return ok && outDurationSec > 0.05;
#else
    (void)inputPath;
    return false;
#endif
}

bool LosslessTrimVideo(const std::string& inputPath,
                       const std::string& outputPath,
                       double startSec,
                       double endSec,
                       std::string& outError,
                       uint64_t& outBytes) {
    outBytes = 0;
#ifdef FR_ENABLE_FFMPEG
    if (inputPath.empty() || outputPath.empty() || inputPath == outputPath) {
        outError = "Invalid input or output path.";
        return false;
    }
    startSec = std::max(0.0, startSec);
    if (endSec <= startSec + 0.05) {
        outError = "End time must be after start time.";
        return false;
    }

    AVFormatContext* inCtx = nullptr;
    int ret = avformat_open_input(&inCtx, inputPath.c_str(), nullptr, nullptr);
    if (ret < 0 || !inCtx) {
        outError = "Could not open input video (" + FfmpegErr(ret) + ").";
        return false;
    }

    AVFormatContext* outCtx = nullptr;
    AVPacket* pkt = nullptr;
    auto cleanup = [&]() {
        if (pkt) av_packet_free(&pkt);
        if (outCtx) {
            if (!(outCtx->oformat->flags & AVFMT_NOFILE) && outCtx->pb) {
                avio_closep(&outCtx->pb);
            }
            avformat_free_context(outCtx);
            outCtx = nullptr;
        }
        if (inCtx) {
            avformat_close_input(&inCtx);
        }
    };

    ret = avformat_find_stream_info(inCtx, nullptr);
    if (ret < 0) {
        outError = "Failed to inspect video streams (" + FfmpegErr(ret) + ").";
        cleanup();
        return false;
    }

    ret = avformat_alloc_output_context2(&outCtx, nullptr, nullptr, outputPath.c_str());
    if (ret < 0 || !outCtx) {
        outError = "Failed to initialize output container (" + FfmpegErr(ret) + ").";
        cleanup();
        return false;
    }

    const bool isMp4 = EndsWithInsensitive(outputPath, ".mp4");
    std::vector<int> streamMap(inCtx->nb_streams, -1);
    int videoStreamIdx = -1;
    int outIdx = 0;

    for (unsigned i = 0; i < inCtx->nb_streams; ++i) {
        const AVStream* inSt = inCtx->streams[i];
        if (!inSt || !inSt->codecpar) continue;
        const AVMediaType type = inSt->codecpar->codec_type;
        if (type != AVMEDIA_TYPE_VIDEO && type != AVMEDIA_TYPE_AUDIO) {
            continue;
        }
        AVStream* outSt = avformat_new_stream(outCtx, nullptr);
        if (!outSt) {
            outError = "Failed to allocate output stream.";
            cleanup();
            return false;
        }
        if (avcodec_parameters_copy(outSt->codecpar, inSt->codecpar) < 0) {
            outError = "Failed to copy stream parameters.";
            cleanup();
            return false;
        }
        if (type == AVMEDIA_TYPE_VIDEO && inSt->codecpar->codec_id == AV_CODEC_ID_HEVC && isMp4) {
            outSt->codecpar->codec_tag = MKTAG('h', 'v', 'c', '1');
        } else {
            outSt->codecpar->codec_tag = 0;
        }
        outSt->time_base = inSt->time_base;
        outSt->avg_frame_rate = inSt->avg_frame_rate;
        outSt->r_frame_rate = inSt->r_frame_rate;
        streamMap[i] = outIdx++;
        if (type == AVMEDIA_TYPE_VIDEO && videoStreamIdx < 0) {
            videoStreamIdx = static_cast<int>(i);
        }
    }

    if (outIdx == 0) {
        outError = "No video or audio streams found.";
        cleanup();
        return false;
    }

    if (!(outCtx->oformat->flags & AVFMT_NOFILE)) {
        ret = avio_open(&outCtx->pb, outputPath.c_str(), AVIO_FLAG_WRITE);
        if (ret < 0) {
            outError = "Could not create trimmed file (" + FfmpegErr(ret) + ").";
            cleanup();
            return false;
        }
    }

    AVDictionary* opts = nullptr;
    if (isMp4) {
        av_dict_set(&opts, "movflags", "+faststart", 0);
    }
    ret = avformat_write_header(outCtx, &opts);
    av_dict_free(&opts);
    if (ret < 0) {
        outError = "Failed to write output header (" + FfmpegErr(ret) + ").";
        cleanup();
        std::remove(outputPath.c_str());
        return false;
    }

    if (startSec > 0.0) {
        const int64_t seekUs = static_cast<int64_t>(startSec * static_cast<double>(AV_TIME_BASE));
        av_seek_frame(inCtx, -1, seekUs, AVSEEK_FLAG_BACKWARD);
    }

    pkt = av_packet_alloc();
    if (!pkt) {
        outError = "Out of memory allocating packet.";
        cleanup();
        return false;
    }

    std::vector<int64_t> lastDts(static_cast<size_t>(outIdx), INT64_MIN);
    bool gotVideoStart = (videoStreamIdx < 0);
    double baseSec = startSec;
    uint64_t writtenPackets = 0;

    while (av_read_frame(inCtx, pkt) >= 0) {
        const int inIdx = pkt->stream_index;
        if (inIdx < 0 || static_cast<unsigned>(inIdx) >= inCtx->nb_streams || streamMap[inIdx] < 0) {
            av_packet_unref(pkt);
            continue;
        }
        const int mappedOut = streamMap[inIdx];
        const AVStream* inSt = inCtx->streams[inIdx];
        AVStream* outSt = outCtx->streams[mappedOut];

        const int64_t rawTs = (pkt->pts != AV_NOPTS_VALUE) ? pkt->pts : pkt->dts;
        const double pktSec = (rawTs != AV_NOPTS_VALUE) ? (static_cast<double>(rawTs) * av_q2d(inSt->time_base)) : 0.0;

        if (!gotVideoStart) {
            if (inIdx != videoStreamIdx) {
                av_packet_unref(pkt);
                continue;
            }
            if ((pkt->flags & AV_PKT_FLAG_KEY) == 0) {
                av_packet_unref(pkt);
                continue;
            }
            gotVideoStart = true;
            baseSec = pktSec;
        } else if (pktSec < baseSec - 0.005) {
            av_packet_unref(pkt);
            continue;
        }

        if (pktSec > endSec + 0.02) {
            if (inIdx == videoStreamIdx || videoStreamIdx < 0) {
                av_packet_unref(pkt);
                break;
            }
            av_packet_unref(pkt);
            continue;
        }

        const int64_t baseInTb = av_rescale_q(
            static_cast<int64_t>(baseSec * 1'000'000.0),
            AVRational{1, 1'000'000},
            inSt->time_base);

        if (pkt->pts != AV_NOPTS_VALUE) {
            pkt->pts = std::max<int64_t>(0, pkt->pts - baseInTb);
        }
        if (pkt->dts != AV_NOPTS_VALUE) {
            pkt->dts = std::max<int64_t>(0, pkt->dts - baseInTb);
        }
        av_packet_rescale_ts(pkt, inSt->time_base, outSt->time_base);

        if (pkt->dts != AV_NOPTS_VALUE) {
            if (lastDts[mappedOut] != INT64_MIN && pkt->dts <= lastDts[mappedOut]) {
                pkt->dts = lastDts[mappedOut] + 1;
            }
            if (pkt->pts != AV_NOPTS_VALUE && pkt->pts < pkt->dts) {
                pkt->pts = pkt->dts;
            }
            lastDts[mappedOut] = pkt->dts;
        }

        pkt->stream_index = mappedOut;
        pkt->pos = -1;
        if (av_interleaved_write_frame(outCtx, pkt) >= 0) {
            ++writtenPackets;
        }
        av_packet_unref(pkt);
    }

    av_write_trailer(outCtx);
    cleanup();

    if (writtenPackets == 0) {
        std::remove(outputPath.c_str());
        outError = "No keyframes found inside the selected trim range.";
        return false;
    }

    std::ifstream szCheck(outputPath, std::ios::binary | std::ios::ate);
    if (szCheck.is_open()) {
        const auto pos = szCheck.tellg();
        if (pos > 0) outBytes = static_cast<uint64_t>(pos);
    }

    LogLine("INFO", "QuickTrim: Trimmed [%.2fs..%.2fs] -> %s (%llu bytes, %llu pkts).",
            startSec, endSec, outputPath.c_str(),
            static_cast<unsigned long long>(outBytes),
            static_cast<unsigned long long>(writtenPackets));
    return outBytes > 0;
#else
    (void)inputPath;
    (void)outputPath;
    (void)startSec;
    (void)endSec;
    outError = "Quick-Trim requires an FFmpeg-enabled build.";
    return false;
#endif
}

}  // namespace fr
