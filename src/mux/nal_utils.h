#pragma once

#include "encode/video_encoder.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace fr {

// Extracts Annex-B parameter set NAL units from an encoded keyframe packet:
// - H.264: SPS (type 7) and PPS (type 8)
// - HEVC:  VPS (type 32), SPS (type 33), and PPS (type 34)
// Returns empty vector if none found (e.g., AV1 or non-keyframe).
// Returns true if the Annex-B packet contains a true closed-GOP IDR frame (safe MP4 seek point).
inline bool ContainsIdrNal(const std::vector<uint8_t>& packet, VideoCodec codec) noexcept {
    if (codec != VideoCodec::H264 && codec != VideoCodec::HEVC) {
        return false;
    }
    const size_t n = packet.size();
    size_t i = 0;
    while (i + 3 < n) {
        size_t scLen = 0;
        if (packet[i] == 0 && packet[i + 1] == 0 && packet[i + 2] == 1) {
            scLen = 3;
        } else if (i + 4 < n && packet[i] == 0 && packet[i + 1] == 0 &&
                   packet[i + 2] == 0 && packet[i + 3] == 1) {
            scLen = 4;
        } else {
            ++i;
            continue;
        }
        const size_t nalStart = i + scLen;
        if (nalStart >= n) break;
        const uint8_t hdr = packet[nalStart];
        if (codec == VideoCodec::H264) {
            if ((hdr & 0x1Fu) == 5u) return true;  // H.264 IDR slice
        } else if (codec == VideoCodec::HEVC) {
            const uint8_t nalType = (hdr >> 1) & 0x3Fu;
            if (nalType == 19u || nalType == 20u) return true;  // HEVC IDR_W_RADL / IDR_N_LP
        }
        i = nalStart + 1;
    }
    return false;
}

inline std::vector<uint8_t> ExtractAnnexBExtradata(const std::vector<uint8_t>& packet,
                                                   VideoCodec codec) {
    if (codec != VideoCodec::H264 && codec != VideoCodec::HEVC) {
        return {};
    }

    const size_t n = packet.size();
    if (n < 5) {
        return {};
    }

    struct NalSpan {
        size_t startCodePos = 0;
        size_t headerPos = 0;
        size_t endPos = 0;
    };

    std::vector<NalSpan> spans;
    size_t i = 0;
    while (i + 3 < n) {
        size_t scLen = 0;
        if (packet[i] == 0x00 && packet[i + 1] == 0x00) {
            if (packet[i + 2] == 0x01) {
                scLen = 3;
            } else if (i + 3 < n && packet[i + 2] == 0x00 && packet[i + 3] == 0x01) {
                scLen = 4;
            }
        }
        if (scLen > 0) {
            if (!spans.empty()) {
                spans.back().endPos = i;
            }
            if (i + scLen < n) {
                spans.push_back(NalSpan{i, i + scLen, n});
            }
            i += scLen;
        } else {
            ++i;
        }
    }

    std::vector<uint8_t> extradata;
    for (const auto& s : spans) {
        if (s.headerPos >= s.endPos) continue;
        bool isParamSet = false;
        if (codec == VideoCodec::H264) {
            const uint8_t nalType = packet[s.headerPos] & 0x1Fu;
            isParamSet = (nalType == 7 || nalType == 8);  // SPS, PPS
        } else if (codec == VideoCodec::HEVC) {
            const uint8_t nalType = (packet[s.headerPos] >> 1) & 0x3Fu;
            isParamSet = (nalType == 32 || nalType == 33 || nalType == 34);  // VPS, SPS, PPS
        }
        if (isParamSet) {
            extradata.insert(extradata.end(),
                             packet.begin() + static_cast<ptrdiff_t>(s.startCodePos),
                             packet.begin() + static_cast<ptrdiff_t>(s.endPos));
        }
    }
    return extradata;
}

}  // namespace fr
