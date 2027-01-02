#pragma once

#include "encode/video_encoder.h"

#include <algorithm>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <vector>

namespace fr {

struct ReplayAudioPacket {
    std::vector<float> samples;
    std::shared_ptr<const std::vector<float>> sharedSamples;
    int64_t timestampUs = 0;
    uint32_t frameCount = 0;

    const std::vector<float>& Samples() const noexcept {
        return sharedSamples ? *sharedSamples : samples;
    }
};

// Bounded circular RAM ring holding the last N seconds of compressed video packets
// and aligned audio chunks, guaranteeing every extracted snapshot starts on an IDR keyframe.
class ReplayBuffer {
public:
    explicit ReplayBuffer(int64_t maxDurationUs = 30'000'000LL,
                          size_t maxBytes = 256ULL * 1024ULL * 1024ULL) noexcept
        : maxDurationUs_(std::max<int64_t>(1'000'000LL, maxDurationUs)),
          maxBytes_(std::max<size_t>(4ULL * 1024ULL * 1024ULL, maxBytes)) {}

    void Configure(int64_t maxDurationUs, size_t maxBytes) {
        std::lock_guard<std::mutex> lock(mutex_);
        maxDurationUs_ = std::max<int64_t>(1'000'000LL, maxDurationUs);
        maxBytes_ = std::max<size_t>(4ULL * 1024ULL * 1024ULL, maxBytes);
        EvictLocked();
    }

    void Clear() {
        std::lock_guard<std::mutex> lock(mutex_);
        video_.clear();
        audio_.clear();
        totalBytes_ = 0;
    }

    void PushVideo(const EncodedPacket& pkt) {
        if (pkt.Payload().empty()) return;
        std::lock_guard<std::mutex> lock(mutex_);
        totalBytes_ += pkt.Payload().size();
        video_.push_back(pkt);
        EvictLocked();
    }

    void PushAudio(const ReplayAudioPacket& chunk) {
        if (chunk.Samples().empty()) return;
        std::lock_guard<std::mutex> lock(mutex_);
        totalBytes_ += chunk.Samples().size() * sizeof(float);
        audio_.push_back(chunk);
        EvictLocked();
    }

    // Extracts a keyframe-aligned snapshot of the buffered clip (rebased so first video PTS == 0).
    bool ExtractSnapshot(std::vector<EncodedPacket>& outVideo,
                         std::vector<ReplayAudioPacket>& outAudio) const {
        outVideo.clear();
        outAudio.clear();
        std::lock_guard<std::mutex> lock(mutex_);
        if (video_.empty()) return false;

        size_t firstKeyIdx = video_.size();
        for (size_t i = 0; i < video_.size(); ++i) {
            if (video_[i].keyframe) {
                firstKeyIdx = i;
                break;
            }
        }
        if (firstKeyIdx >= video_.size()) return false;

        const int64_t basePtsUs = video_[firstKeyIdx].ptsUs;
        outVideo.reserve(video_.size() - firstKeyIdx);
        for (size_t i = firstKeyIdx; i < video_.size(); ++i) {
            EncodedPacket p = video_[i];
            p.ptsUs = std::max<int64_t>(0, p.ptsUs - basePtsUs);
            p.dtsUs = std::max<int64_t>(0, p.dtsUs - basePtsUs);
            outVideo.push_back(std::move(p));
        }

        for (const auto& a : audio_) {
            if (a.timestampUs >= basePtsUs) {
                ReplayAudioPacket copy = a;
                copy.timestampUs = std::max<int64_t>(0, copy.timestampUs - basePtsUs);
                outAudio.push_back(std::move(copy));
            }
        }
        return !outVideo.empty();
    }

    size_t BytesUsed() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return totalBytes_;
    }

    size_t VideoPacketCount() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return video_.size();
    }

private:
    void EvictLocked() {
        const int64_t newestUs = !video_.empty() ? video_.back().ptsUs
                               : (!audio_.empty() ? audio_.back().timestampUs : 0);
        const int64_t cutoffUs = newestUs - maxDurationUs_;

        while (video_.size() > 1 && (video_.front().ptsUs < cutoffUs || totalBytes_ > maxBytes_)) {
            size_t nextKey = 1;
            while (nextKey < video_.size() && !video_[nextKey].keyframe) {
                ++nextKey;
            }
            if (nextKey < video_.size()) {
                for (size_t i = 0; i < nextKey; ++i) {
                    totalBytes_ -= std::min(totalBytes_, video_.front().Payload().size());
                    video_.pop_front();
                }
            } else {
                if (totalBytes_ <= maxBytes_) break;
                totalBytes_ -= std::min(totalBytes_, video_.front().Payload().size());
                video_.pop_front();
            }
        }

        const int64_t audioCutoffUs = !video_.empty() ? video_.front().ptsUs : cutoffUs;
        while (!audio_.empty() && (audio_.front().timestampUs < audioCutoffUs || totalBytes_ > maxBytes_)) {
            totalBytes_ -= std::min(totalBytes_, audio_.front().Samples().size() * sizeof(float));
            audio_.pop_front();
        }
    }

    mutable std::mutex mutex_;
    int64_t maxDurationUs_ = 30'000'000LL;
    size_t maxBytes_ = 256ULL * 1024ULL * 1024ULL;
    size_t totalBytes_ = 0;
    std::deque<EncodedPacket> video_;
    std::deque<ReplayAudioPacket> audio_;
};

}  // namespace fr
