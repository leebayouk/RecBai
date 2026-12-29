#pragma once

#include <algorithm>
#include <climits>
#include <cstdint>
#include <mutex>

namespace fr {

struct AudioSyncAction {
    size_t skipFrames = 0;   // Skip frames before firstPtsUs
    size_t padSamples = 0;   // Silence samples to insert on real underrun gap
    size_t trimFrames = 0;   // Excess frames to trim on real lag (>30 ms)
    bool dropEntireChunk = false;
};

// Computes exact sample-level alignment between incoming audio chunks and video firstPtsUs.
// Uses a 5 ms initial lock when starting, then a jitter-safe deadband (-30 ms .. +40 ms) so
// normal Windows WASAPI 10-20 ms burst jitter never chops audio or inserts audible silence.
inline AudioSyncAction ComputeAudioSyncAction(int64_t chunkTimestampUs,
                                              size_t chunkFrameCount,
                                              int64_t firstPtsUs,
                                              int64_t syncOffsetUs,
                                              int sampleRate,
                                              int64_t queuedSamples,
                                              bool started) noexcept {
    AudioSyncAction act{};
    if (sampleRate <= 0 || chunkFrameCount == 0 || firstPtsUs < 0) {
        act.dropEntireChunk = true;
        return act;
    }

    size_t frames = chunkFrameCount;
    int64_t chunkPtsUs = chunkTimestampUs + syncOffsetUs;
    if (chunkPtsUs < firstPtsUs) {
        const int64_t skipUs = firstPtsUs - chunkPtsUs;
        const int64_t skipFrames = (skipUs * sampleRate) / 1'000'000LL;
        if (skipFrames >= static_cast<int64_t>(frames)) {
            act.dropEntireChunk = true;
            return act;
        }
        if (skipFrames > 0) {
            act.skipFrames = static_cast<size_t>(skipFrames);
            frames -= act.skipFrames;
            chunkPtsUs = firstPtsUs;
        }
    }

    const int64_t relUs = chunkPtsUs - firstPtsUs;
    const int64_t expectedSamples = (relUs * sampleRate) / 1'000'000LL;
    const int64_t gapSamples = expectedSamples - queuedSamples;
    const int64_t padThreshold = started ? (sampleRate / 25) : (sampleRate / 200);   // +40 ms steady / +5 ms init
    const int64_t trimThreshold = -(sampleRate / 33);                                 // -30 ms steady
    const int64_t maxFillSamples = static_cast<int64_t>(sampleRate) * 10LL;

    if (gapSamples > padThreshold && gapSamples <= maxFillSamples) {
        act.padSamples = static_cast<size_t>(gapSamples);
    } else if (started && gapSamples < trimThreshold) {
        act.trimFrames = std::min(frames, static_cast<size_t>(-gapSamples));
        if (act.trimFrames >= frames) {
            act.dropEntireChunk = true;
        }
    }
    return act;
}

// Guarantees strictly monotonic non-negative DTS/PTS in FLV/MP4 output timebase and drops
// only the single initial negative-PTS AAC priming packet in live FLV mode.
struct MonotonicAudioDts {
    int64_t lastDts = INT64_MIN;
    bool sentFirstPacket = false;

    bool FilterAndClamp(bool isLiveStream, int64_t rawCodecPts, int64_t& scaledPts, int64_t& scaledDts) noexcept {
        if (isLiveStream && !sentFirstPacket && rawCodecPts != INT64_MIN && rawCodecPts < 0) {
            return false;  // Skip initial negative-PTS AAC priming packet so audio starts at 0 ms
        }
        if (isLiveStream) {
            if (scaledDts < 0) scaledDts = 0;
            if (scaledPts < 0) scaledPts = 0;
        }
        if (lastDts != INT64_MIN && scaledDts <= lastDts) {
            scaledDts = lastDts + 1;
        }
        if (scaledPts < scaledDts) {
            scaledPts = scaledDts;
        }
        lastDts = scaledDts;
        sentFirstPacket = true;
        return true;
    }
};

// Keeps WASAPI loopback/mic packet timestamps monotonic across multi-packet drain bursts
// while preventing future DAC playout QPC values from introducing late-audio bias.
struct WasapiTimestampTracker {
    int64_t nextExpectedUs = -1;

    int64_t ComputeChunkStartUs(int64_t nowUs, uint64_t qpcPos100ns, int64_t pktDurUs) noexcept {
        int64_t chunkStartUs = nowUs - pktDurUs;
        if (qpcPos100ns > 0) {
            const int64_t hwUs = static_cast<int64_t>(qpcPos100ns / 10ULL);
            if (hwUs <= chunkStartUs + 2'000LL && hwUs >= nowUs - 80'000LL) {
                chunkStartUs = hwUs;
            }
        }
        if (nextExpectedUs >= 0) {
            const int64_t driftUs = chunkStartUs - nextExpectedUs;
            if (driftUs < 0 && driftUs > -40'000LL) {
                // Back-to-back packet drained in the same wake burst: advance smoothly without overlap
                chunkStartUs = nextExpectedUs;
            } else if (driftUs > 0 && driftUs < 25'000LL) {
                // Minor scheduler jitter: keep continuous sample timeline
                chunkStartUs = nextExpectedUs;
            }
        }
        nextExpectedUs = chunkStartUs + pktDurUs;
        return chunkStartUs;
    }

    void Reset() noexcept { nextExpectedUs = -1; }
};

// Exact rational Constant Frame Rate (CFR) pacer for live streaming (e.g. 60.00 FPS on 100/144 Hz).
struct CfrPacer {
    int64_t targetFps = 60;
    int64_t frameIntervalUs = 16'666;
    int64_t jitterToleranceUs = 4'166;
    uint64_t frameIndex = 0;

    explicit CfrPacer(uint32_t fps = 60) noexcept { Configure(fps); }

    void Configure(uint32_t fps) noexcept {
        targetFps = static_cast<int64_t>(std::max(1u, fps));
        frameIntervalUs = 1'000'000LL / targetFps;
        jitterToleranceUs = frameIntervalUs / 4;
        frameIndex = 0;
    }

    int64_t NextDueUs() const noexcept {
        return (static_cast<int64_t>(frameIndex) * 1'000'000LL) / targetFps;
    }

    // Returns true if an incoming captured frame should be encoded now, outputting its exact CFR PTS.
    bool OnCapturedFrame(int64_t elapsedUs, int64_t& outPtsUs) noexcept {
        const int64_t nextDue = NextDueUs();
        if (frameIndex > 0 && elapsedUs < (nextDue - jitterToleranceUs)) {
            return false;  // Decimate excess frames from 100/144 Hz monitor cleanly
        }
        if (frameIndex == 0 || elapsedUs > nextDue + frameIntervalUs * 4) {
            frameIndex = static_cast<uint64_t>((std::max<int64_t>(0, elapsedUs) * targetFps) / 1'000'000LL);
        }
        outPtsUs = (static_cast<int64_t>(frameIndex++) * 1'000'000LL) / targetFps;
        return true;
    }

    // Returns true on capture timeout ONLY after a full frame-interval grace period (nextDue + frameIntervalUs),
    // so 60/100/144 Hz monitors never get preempted by stale duplicates right before a real frame arrives.
    bool OnTimeout(int64_t elapsedUs, int64_t& outPtsUs) noexcept {
        if (frameIndex == 0) return false;
        const int64_t nextDue = NextDueUs();
        if (elapsedUs < nextDue + frameIntervalUs) return false;
        if (elapsedUs > nextDue + frameIntervalUs * 4) {
            frameIndex = static_cast<uint64_t>((std::max<int64_t>(0, elapsedUs) * targetFps) / 1'000'000LL);
        }
        outPtsUs = (static_cast<int64_t>(frameIndex++) * 1'000'000LL) / targetFps;
        return true;
    }
};


// Wait-free-style triple-buffer slot mailbox for decoupling a variable-rate capture producer
// (e.g. 100 Hz / 144 Hz DXGI) from a fixed 60.000 Hz high-resolution encode consumer.
// Producer writes exclusively to writeSlot; consumer reads exclusively from readSlot.
class TripleBufferMailbox {
public:
    int AcquireWriteSlot() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return writeSlot_;
    }

    uint64_t PublishWriteSlot() noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        std::swap(writeSlot_, readySlot_);
        readySeq_ = ++seq_;
        hasFrame_ = true;
        return readySeq_;
    }

    bool AcquireReadSlot(int& outSlot, uint64_t& outSeq) noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!hasFrame_) return false;
        if (readySeq_ != readSeq_) {
            std::swap(readSlot_, readySlot_);
            readSeq_ = readySeq_;
        }
        outSlot = readSlot_;
        outSeq = readSeq_;
        return true;
    }

    void Reset() noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        hasFrame_ = false;
        readySeq_ = 0;
        readSeq_ = 0;
    }

private:
    mutable std::mutex mutex_;
    int writeSlot_ = 0;
    int readySlot_ = 1;
    int readSlot_ = 2;
    uint64_t seq_ = 0;
    uint64_t readySeq_ = 0;
    uint64_t readSeq_ = 0;
    bool hasFrame_ = false;
};


// OBS-style Adaptive Bitrate controller with a learned safe ceiling.
// Prevents sawtooth crash loops when targetBitrateKbps exceeds the user's real RTMPS upload speed:
// once congestion occurs at bitrate X, recovery stays capped at (X - 500 Kbps) for 45 seconds
// before gently probing +250 Kbps, eliminating repeated 119-frame GOP drops.
class AdaptiveBitrateController {
public:
    void Configure(uint32_t targetKbps) noexcept {
        targetKbps_ = std::max(1500u, targetKbps);
        minKbps_ = std::max(1500u, targetKbps_ / 2u);
        curKbps_ = targetKbps_;
        safeCeilingKbps_ = targetKbps_;
        congestStreak_ = 0;
        lastCongestUs_ = 0;
        lastProbeUs_ = 0;
    }

    uint32_t CurrentKbps() const noexcept { return curKbps_; }
    uint32_t SafeCeilingKbps() const noexcept { return safeCeilingKbps_; }

    // Call every ~1.5 s. Returns true if curKbps_ changed (caller should apply UpdateBitrate).
    bool Update(int64_t nowUs, size_t pendingVideoPkts, bool hadNewDrops, uint32_t& outNewKbps, bool& outCongested) noexcept {
        outNewKbps = curKbps_;
        if (hadNewDrops || pendingVideoPkts >= 50u) {
            ++congestStreak_;
        } else {
            congestStreak_ = 0;
        }

        if (hadNewDrops || congestStreak_ >= 2) {
            lastCongestUs_ = nowUs;
            lastProbeUs_ = nowUs;
            outCongested = true;
            // Learn the real upload ceiling just below the bitrate that caused congestion
            const uint32_t learned = (curKbps_ > minKbps_ + 500u) ? (curKbps_ - 500u) : minKbps_;
            safeCeilingKbps_ = std::min(safeCeilingKbps_, std::max(minKbps_, learned));
            const uint32_t stepped = std::max(minKbps_, (curKbps_ * 17u) / 20u);
            congestStreak_ = 0;
            if (stepped < curKbps_) {
                curKbps_ = stepped;
                outNewKbps = curKbps_;
                return true;
            }
            return false;
        }

        outCongested = (curKbps_ < targetKbps_);
        if (pendingVideoPkts <= 6u) {
            // Fast recovery up to safeCeilingKbps_ after 6 seconds clear
            if (curKbps_ < safeCeilingKbps_ && (nowUs - lastCongestUs_) >= 6'000'000LL) {
                curKbps_ = std::min(safeCeilingKbps_, curKbps_ + 400u);
                outNewKbps = curKbps_;
                outCongested = (curKbps_ < targetKbps_);
                return true;
            }
            // Gentle ceiling probe (+250 Kbps) only after 45 seconds of clean 0-drop stability
            if (curKbps_ >= safeCeilingKbps_ && safeCeilingKbps_ < targetKbps_ &&
                (nowUs - lastCongestUs_) >= 45'000'000LL && (nowUs - lastProbeUs_) >= 15'000'000LL) {
                lastProbeUs_ = nowUs;
                safeCeilingKbps_ = std::min(targetKbps_, safeCeilingKbps_ + 250u);
                curKbps_ = safeCeilingKbps_;
                outNewKbps = curKbps_;
                outCongested = (curKbps_ < targetKbps_);
                return true;
            }
        }
        return false;
    }

private:
    uint32_t targetKbps_ = 6000;
    uint32_t minKbps_ = 3000;
    uint32_t curKbps_ = 6000;
    uint32_t safeCeilingKbps_ = 6000;
    int congestStreak_ = 0;
    int64_t lastCongestUs_ = 0;
    int64_t lastProbeUs_ = 0;
};

}  // namespace fr
