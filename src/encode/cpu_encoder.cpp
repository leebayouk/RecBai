#include "encode/cpu_encoder.h"
#include "mux/nal_utils.h"
#include "util/logger.h"

#include <algorithm>
#include <cstring>
#include <thread>

#ifdef FR_ENABLE_FFMPEG
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4244)
#endif
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/opt.h>
#include <libavutil/pixfmt.h>
}
#ifdef _MSC_VER
#pragma warning(pop)
#endif
#endif

namespace fr {

CpuSoftwareEncoder::~CpuSoftwareEncoder() {
    Cleanup();
}

void CpuSoftwareEncoder::Cleanup() noexcept {
#ifdef FR_ENABLE_FFMPEG
    if (avPkt_) {
        av_packet_free(&avPkt_);
    }
    if (avFrame_) {
        av_frame_free(&avFrame_);
    }
    if (avCtx_) {
        avcodec_free_context(&avCtx_);
    }
#endif
    for (auto& s : staging_) {
        s.Reset();
    }
    pendingValid_ = {false, false};
    pendingForceKey_ = {false, false};
    pendingPts_ = {0, 0};
    writeIdx_ = 0;
    readIdx_ = 0;
    pendingCount_ = 0;
    ctx_.Reset();
    device_.Reset();
}

bool CpuSoftwareEncoder::IsAvailable() noexcept {
#ifdef FR_ENABLE_FFMPEG
    return (avcodec_find_encoder_by_name("libx264") != nullptr) ||
           (avcodec_find_encoder_by_name("libopenh264") != nullptr);
#else
    return false;
#endif
}

bool CpuSoftwareEncoder::Initialize(ID3D11Device* device, const EncodeConfig& config) {
    Cleanup();
#ifndef FR_ENABLE_FFMPEG
    (void)device;
    (void)config;
    return false;
#else
    if (!device || config.width < 2 || config.height < 2) {
        return false;
    }
    device_ = device;
    device_->GetImmediateContext(&ctx_);
    if (!ctx_) return false;
    config_ = config;
    config_.codec = VideoCodec::H264;  // Software encoder outputs universal H.264 Annex-B
    forceKeyframe_ = true;
    lastPtsUs_ = -1;

    const AVCodec* codec = avcodec_find_encoder_by_name("libx264");
    bool isX264 = (codec != nullptr);
    if (!codec) {
        codec = avcodec_find_encoder_by_name("libopenh264");
    }
    if (!codec) {
        LogLine("WARN", "CpuSoftwareEncoder: Neither libx264 nor libopenh264 available in FFmpeg.");
        Cleanup();
        return false;
    }

    avCtx_ = avcodec_alloc_context3(codec);
    if (!avCtx_) {
        Cleanup();
        return false;
    }

    const uint32_t fps = std::max(1u, config_.fpsNum);
    const uint32_t gop = std::max(30u, fps * std::max(1u, config_.gopSeconds));
    const uint32_t hwThreads = std::max(2u, std::thread::hardware_concurrency());
    // Cap x264 to half of logical CPU threads (e.g. 6 on a 12-thread CPU) so foreground games never freeze.
    const int encThreads = static_cast<int>(std::clamp(hwThreads / 2u, 2u, 6u));

    avCtx_->width = static_cast<int>(config_.width);
    avCtx_->height = static_cast<int>(config_.height);
    avCtx_->pix_fmt = AV_PIX_FMT_NV12;
    avCtx_->time_base = AVRational{1, 1'000'000};
    avCtx_->framerate = AVRational{static_cast<int>(fps), static_cast<int>(std::max(1u, config_.fpsDen))};
    avCtx_->gop_size = static_cast<int>(gop);
    // Keep 0 B-frames for live streaming so packets emit 1-in/1-out with zero FLV reorder/burst stutter.
    avCtx_->max_b_frames = config_.lowLatency ? 0 : 2;
    avCtx_->thread_count = encThreads;
    avCtx_->color_primaries = AVCOL_PRI_BT709;
    avCtx_->color_trc = AVCOL_TRC_BT709;
    avCtx_->colorspace = AVCOL_SPC_BT709;
    avCtx_->color_range = AVCOL_RANGE_MPEG;

    const int64_t targetBps = static_cast<int64_t>(std::clamp(config_.bitrateKbps, 1000u, 50000u)) * 1000LL;
    if (config_.rateControl == RateControlMode::CBR) {
        avCtx_->bit_rate = targetBps;
        avCtx_->rc_max_rate = targetBps;
        avCtx_->rc_buffer_size = static_cast<int>(targetBps);
    } else {
        avCtx_->bit_rate = targetBps;
        avCtx_->rc_max_rate = (targetBps * 3) / 2;
        avCtx_->rc_buffer_size = static_cast<int>(targetBps * 2);
    }

    if (isX264) {
        const char* x264Preset = "veryfast";
        if (config_.preset == EncoderPreset::Speed) {
            x264Preset = "superfast";
        } else if (config_.preset == EncoderPreset::Quality) {
            x264Preset = (hwThreads >= 12) ? "faster" : "veryfast";
        } else if (config_.lowLatency && config_.width >= 1920 && fps >= 60 && hwThreads <= 8) {
            x264Preset = "superfast";
        }
        av_opt_set(avCtx_->priv_data, "preset", x264Preset, 0);
        av_opt_set(avCtx_->priv_data, "profile", "high", 0);
        if (config_.lowLatency) {
            // 1-in/1-out zerolatency keeps live pacing silky smooth (no lookahead/B-frame bursts).
            av_opt_set(avCtx_->priv_data, "tune", "zerolatency", 0);
        }
        if (config_.rateControl == RateControlMode::CBR) {
            // Add lightweight perceptual sharpness (aq-mode=2, psy-rd, crisp deblock -1,-1) at ~0% extra CPU cost.
            char x264Params[320]{};
            std::snprintf(
                x264Params, sizeof(x264Params),
                "nal-hrd=cbr:force-cfr=1:keyint=%u:min-keyint=%u:scenecut=0:repeat-headers=1:"
                "aq-mode=2:psy-rd=1.0,0.15:deblock=-1,-1",
                gop, gop);
            av_opt_set(avCtx_->priv_data, "x264-params", x264Params, 0);
        } else {
            const int crf = static_cast<int>(std::clamp(config_.qp, 16u, 32u));
            char crfBuf[16]{};
            std::snprintf(crfBuf, sizeof(crfBuf), "%d", crf);
            av_opt_set(avCtx_->priv_data, "crf", crfBuf, 0);
            av_opt_set(avCtx_->priv_data, "x264-params",
                       "repeat-headers=1:aq-mode=2:psy-rd=1.0,0.15:deblock=-1,-1", 0);
        }
        name_ = std::string("CPU Software (x264 ") + x264Preset + ")";
    } else {
        av_opt_set(avCtx_->priv_data, "profile", "high", 0);
        av_opt_set(avCtx_->priv_data, "rc_mode", (config_.rateControl == RateControlMode::CBR) ? "bitrate" : "quality", 0);
        name_ = "CPU Software (OpenH264)";
    }

    if (avcodec_open2(avCtx_, codec, nullptr) < 0) {
        LogLine("ERROR", "CpuSoftwareEncoder: avcodec_open2 failed for %s.", name_.c_str());
        Cleanup();
        return false;
    }

    avFrame_ = av_frame_alloc();
    avPkt_ = av_packet_alloc();
    if (!avFrame_ || !avPkt_) {
        Cleanup();
        return false;
    }
    avFrame_->format = AV_PIX_FMT_NV12;
    avFrame_->width = avCtx_->width;
    avFrame_->height = avCtx_->height;
    if (av_frame_get_buffer(avFrame_, 32) < 0) {
        Cleanup();
        return false;
    }

    // Create 2-slot CPU-readable NV12 staging ring
    D3D11_TEXTURE2D_DESC stDesc{};
    stDesc.Width = config_.width;
    stDesc.Height = config_.height;
    stDesc.MipLevels = 1;
    stDesc.ArraySize = 1;
    stDesc.Format = DXGI_FORMAT_NV12;
    stDesc.SampleDesc.Count = 1;
    stDesc.Usage = D3D11_USAGE_STAGING;
    stDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    for (auto& s : staging_) {
        if (FAILED(device_->CreateTexture2D(&stDesc, nullptr, &s)) || !s) {
            LogLine("ERROR", "CpuSoftwareEncoder: Failed to create NV12 staging texture.");
            Cleanup();
            return false;
        }
    }

    LogLine("INFO", "%s initialized (%ux%u @ %u fps, threads=%d, bitrate=%u Kbps).",
            name_.c_str(), config_.width, config_.height, fps, encThreads, config_.bitrateKbps);
    return true;
#endif
}

void CpuSoftwareEncoder::DrainPackets(std::vector<EncodedPacket>& outPackets) {
#ifdef FR_ENABLE_FFMPEG
    if (!avCtx_ || !avPkt_) return;
    while (avcodec_receive_packet(avCtx_, avPkt_) == 0) {
        if (avPkt_->data && avPkt_->size > 0) {
            EncodedPacket pkt{};
            PreparePacketBuffer(pkt.data);
            pkt.data.resize(static_cast<size_t>(avPkt_->size));
            std::memcpy(pkt.data.data(), avPkt_->data, static_cast<size_t>(avPkt_->size));
            pkt.ptsUs = (avPkt_->pts != AV_NOPTS_VALUE) ? avPkt_->pts : std::max<int64_t>(0, lastPtsUs_);
            pkt.dtsUs = (avPkt_->dts != AV_NOPTS_VALUE) ? avPkt_->dts : pkt.ptsUs;
            pkt.keyframe = ((avPkt_->flags & AV_PKT_FLAG_KEY) != 0) ||
                           ContainsIdrNal(pkt.data, VideoCodec::H264);
            outPackets.push_back(std::move(pkt));
        }
        av_packet_unref(avPkt_);
    }
#else
    (void)outPackets;
#endif
}

bool CpuSoftwareEncoder::EncodeStagingSlot(size_t slotIdx,
                                           std::vector<EncodedPacket>& outPackets) {
#ifndef FR_ENABLE_FFMPEG
    (void)slotIdx;
    (void)outPackets;
    return false;
#else
    if (!avCtx_ || !avFrame_ || !ctx_ || slotIdx >= staging_.size()) return false;
    ID3D11Texture2D* stTex = staging_[slotIdx].Get();
    if (!stTex) return false;

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(ctx_->Map(stTex, 0, D3D11_MAP_READ, 0, &mapped)) || !mapped.pData) {
        return false;
    }

    if (av_frame_make_writable(avFrame_) < 0) {
        ctx_->Unmap(stTex, 0);
        return false;
    }

    const uint8_t* srcY = static_cast<const uint8_t*>(mapped.pData);
    const uint8_t* srcUV = srcY + static_cast<size_t>(mapped.RowPitch) * config_.height;
    const size_t rowBytes = config_.width;

    if (mapped.RowPitch == static_cast<UINT>(avFrame_->linesize[0]) && mapped.RowPitch == rowBytes) {
        std::memcpy(avFrame_->data[0], srcY, rowBytes * config_.height);
    } else {
        for (uint32_t y = 0; y < config_.height; ++y) {
            std::memcpy(avFrame_->data[0] + static_cast<size_t>(y) * avFrame_->linesize[0],
                        srcY + static_cast<size_t>(y) * mapped.RowPitch,
                        rowBytes);
        }
    }
    const uint32_t uvH = config_.height / 2u;
    if (mapped.RowPitch == static_cast<UINT>(avFrame_->linesize[1]) && mapped.RowPitch == rowBytes) {
        std::memcpy(avFrame_->data[1], srcUV, rowBytes * uvH);
    } else {
        for (uint32_t y = 0; y < uvH; ++y) {
            std::memcpy(avFrame_->data[1] + static_cast<size_t>(y) * avFrame_->linesize[1],
                        srcUV + static_cast<size_t>(y) * mapped.RowPitch,
                        rowBytes);
        }
    }
    ctx_->Unmap(stTex, 0);

    int64_t ptsUs = pendingPts_[slotIdx];
    if (lastPtsUs_ >= 0 && ptsUs <= lastPtsUs_) {
        ptsUs = lastPtsUs_ + 1;
    }
    lastPtsUs_ = ptsUs;
    avFrame_->pts = ptsUs;
    avFrame_->pict_type = pendingForceKey_[slotIdx] ? AV_PICTURE_TYPE_I : AV_PICTURE_TYPE_NONE;
    pendingForceKey_[slotIdx] = false;

    const int sendRet = avcodec_send_frame(avCtx_, avFrame_);
    if (sendRet < 0) {
        return false;
    }
    DrainPackets(outPackets);
    return true;
#endif
}

bool CpuSoftwareEncoder::EncodeFrame(ID3D11Texture2D* nv12Texture,
                                     int64_t ptsUs,
                                     std::vector<EncodedPacket>& outPackets) {
#ifndef FR_ENABLE_FFMPEG
    (void)nv12Texture;
    (void)ptsUs;
    (void)outPackets;
    return false;
#else
    if (!avCtx_ || !avFrame_ || !ctx_ || !nv12Texture) return false;

    // 1. Enqueue async GPU->staging copy of the current frame into writeIdx_ and kick DMA immediately
    ID3D11Texture2D* writeTex = staging_[writeIdx_].Get();
    if (!writeTex) return false;
    ctx_->CopyResource(writeTex, nv12Texture);
    ctx_->Flush();
    pendingPts_[writeIdx_] = ptsUs;
    pendingForceKey_[writeIdx_] = forceKeyframe_;
    pendingValid_[writeIdx_] = true;
    forceKeyframe_ = false;
    writeIdx_ = (writeIdx_ + 1) % staging_.size();
    ++pendingCount_;

    // 2. Keep 1 frame in flight so Map() always reads the PREVIOUS frame (completed ~16 ms ago)
    //    instead of stalling the CPU waiting for the GPU copy we just submitted.
    if (pendingCount_ < staging_.size()) {
        return true;
    }

    const size_t slotToEncode = readIdx_;
    readIdx_ = (readIdx_ + 1) % staging_.size();
    --pendingCount_;
    pendingValid_[slotToEncode] = false;
    return EncodeStagingSlot(slotToEncode, outPackets);
#endif
}

bool CpuSoftwareEncoder::Flush(std::vector<EncodedPacket>& outPackets) {
#ifdef FR_ENABLE_FFMPEG
    if (!avCtx_) return true;
    // Drain any in-flight pipelined staging frame before sending EOF to x264
    while (pendingCount_ > 0) {
        const size_t slotToEncode = readIdx_;
        readIdx_ = (readIdx_ + 1) % staging_.size();
        --pendingCount_;
        if (pendingValid_[slotToEncode]) {
            pendingValid_[slotToEncode] = false;
            (void)EncodeStagingSlot(slotToEncode, outPackets);
        }
    }
    avcodec_send_frame(avCtx_, nullptr);
    DrainPackets(outPackets);
#else
    (void)outPackets;
#endif
    return true;
}

bool CpuSoftwareEncoder::UpdateBitrate(uint32_t bitrateKbps) {
#ifdef FR_ENABLE_FFMPEG
    if (!avCtx_) return false;
    const int64_t targetBps = static_cast<int64_t>(std::clamp(bitrateKbps, 1000u, 50000u)) * 1000LL;
    avCtx_->bit_rate = targetBps;
    avCtx_->rc_max_rate = targetBps;
    avCtx_->rc_buffer_size = static_cast<int>(targetBps);
    config_.bitrateKbps = bitrateKbps;
    return true;
#else
    (void)bitrateKbps;
    return false;
#endif
}

}  // namespace fr
