#include "mux/replay_buffer.h"

#include <algorithm>
#include <thread>
#include <vector>

namespace fr {

void ReplayBuffer::Configure(uint32_t maxSeconds,
                             const EncodeConfig& videoCfg,
                             const AudioFormat& audioFmt,
                             uint32_t audioBitrateKbps,
                             bool enableAudio) {
    std::lock_guard<std::mutex> lock(mutex_);
    maxSeconds_ = std::clamp(maxSeconds, 5u, 300u);
    videoCfg_ = videoCfg;
    audioFmt_ = audioFmt;
    audioBitrateKbps_ = std::clamp(audioBitrateKbps, 32u, 320u);
    enableAudio_ = enableAudio;
    video_.clear();
    audio_.clear();
    bufferedBytes_ = 0;
}

void ReplayBuffer::Clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    video_.clear();
    audio_.clear();
    bufferedBytes_ = 0;
}

void ReplayBuffer::PushVideo(const EncodedPacket& packet) {
    if (packet.data.empty()) return;
    std::lock_guard<std::mutex> lock(mutex_);
    video_.push_back(packet);
    bufferedBytes_ += packet.data.size();
    TrimLocked(packet.ptsUs);
}

void ReplayBuffer::PushAudio(const AudioChunk& chunk) {
    if (chunk.samples.empty()) return;
    std::lock_guard<std::mutex> lock(mutex_);
    audio_.push_back(chunk);
    bufferedBytes_ += chunk.samples.size() * sizeof(float);
}

void ReplayBuffer::TrimLocked(int64_t latestPtsUs) {
    const int64_t cutoffUs = latestPtsUs - static_cast<int64_t>(maxSeconds_) * 1'000'000LL;
    if (cutoffUs <= 0 || video_.size() < 2) return;

    size_t dropCount = 0;
    for (size_t i = 1; i < video_.size(); ++i) {
        if (video_[i].ptsUs <= cutoffUs && video_[i].keyframe) {
            dropCount = i;
        } else if (video_[i].ptsUs > cutoffUs) {
            break;
        }
    }

    for (size_t i = 0; i < dropCount; ++i) {
        bufferedBytes_ -= std::min<uint64_t>(bufferedBytes_, video_.front().data.size());
        video_.pop_front();
    }

    if (!video_.empty()) {
        const int64_t firstVideoPts = video_.front().ptsUs;
        while (!audio_.empty() && audio_.front().timestampUs < firstVideoPts) {
            const uint64_t sz = audio_.front().samples.size() * sizeof(float);
            bufferedBytes_ -= std::min<uint64_t>(bufferedBytes_, sz);
            audio_.pop_front();
        }
    }
}

uint64_t ReplayBuffer::BufferedBytes() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return bufferedBytes_;
}

bool ReplayBuffer::SaveSnapshotAsync(const std::string& outputPath) {
    std::vector<EncodedPacket> videoSnap;
    std::vector<AudioChunk> audioSnap;
    WriterConfig wCfg{};

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (video_.empty()) {
            return false;
        }

        size_t startIdx = 0;
        while (startIdx < video_.size() && !video_[startIdx].keyframe) {
            ++startIdx;
        }
        if (startIdx >= video_.size()) {
            startIdx = 0;
        }

        videoSnap.reserve(video_.size() - startIdx);
        for (size_t i = startIdx; i < video_.size(); ++i) {
            videoSnap.push_back(video_[i]);
        }

        const int64_t clipStartPts = videoSnap.front().ptsUs;
        for (const auto& a : audio_) {
            if (a.timestampUs >= clipStartPts) {
                audioSnap.push_back(a);
            }
        }

        wCfg.outputPath = outputPath;
        wCfg.video = videoCfg_;
        wCfg.audio = audioFmt_;
        wCfg.audioBitrateKbps = audioBitrateKbps_;
        wCfg.enableAudio = enableAudio_ && !audioSnap.empty();
    }

    std::thread([wCfg, v = std::move(videoSnap), a = std::move(audioSnap)]() mutable {
        AsyncWriter writer;
        if (!writer.Start(wCfg)) {
            return;
        }
        size_t vi = 0;
        size_t ai = 0;
        int stalledMs = 0;
        while (vi < v.size() || ai < a.size()) {
            bool pushed = false;
            if (vi < v.size() && writer.PushVideo(std::move(v[vi]))) {
                ++vi;
                pushed = true;
            }
            if (ai < a.size() && writer.PushAudio(std::move(a[ai]))) {
                ++ai;
                pushed = true;
            }
            if (!pushed) {
                Sleep(1);
                if (++stalledMs > 5000) break;  // Prevent infinite spin on fatal disk error
            } else {
                stalledMs = 0;
            }
        }
        writer.Stop();
    }).detach();

    return true;
}

}  // namespace fr
