#pragma once

#include <algorithm>
#include <cctype>
#include <string>

namespace fr {

inline constexpr const char* kFacebookLiveRtmpsUrl = "rtmps://live-api-s.facebook.com:443/rtmp/";
inline constexpr const wchar_t* kFacebookLiveRtmpsUrlW = L"rtmps://live-api-s.facebook.com:443/rtmp/";

inline std::string TrimAsciiWhitespace(std::string s) {
    auto isWs = [](unsigned char c) { return std::isspace(c) != 0; };
    s.erase(s.begin(), std::find_if(s.begin(), s.end(), [&](unsigned char c) { return !isWs(c); }));
    s.erase(std::find_if(s.rbegin(), s.rend(), [&](unsigned char c) { return !isWs(c); }).base(), s.end());
    return s;
}

inline bool IsRtmpStreamUrl(const std::string& url) noexcept {
    if (url.size() < 7) return false;
    auto eqLower = [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == b; };
    const char* p1 = "rtmp://";
    const char* p2 = "rtmps://";
    bool m1 = true;
    for (size_t i = 0; i < 7; ++i) {
        if (!eqLower(url[i], p1[i])) { m1 = false; break; }
    }
    if (m1) return true;
    if (url.size() < 8) return false;
    for (size_t i = 0; i < 8; ++i) {
        if (!eqLower(url[i], p2[i])) return false;
    }
    return true;
}

inline std::string BuildFullStreamUrl(const std::string& serverUrl, const std::string& streamKey) {
    std::string base = TrimAsciiWhitespace(serverUrl);
    std::string key = TrimAsciiWhitespace(streamKey);
    if (base.empty() || key.empty() || !IsRtmpStreamUrl(base)) {
        return {};
    }
    while (!key.empty() && key.front() == '/') {
        key.erase(key.begin());
    }
    if (key.empty()) return {};
    if (base.back() != '/') {
        base.push_back('/');
    }
    return base + key;
}

inline std::wstring MaskStreamKey(const std::wstring& key) {
    if (key.empty()) return L"Not set (click Paste)";
    const size_t dots = std::clamp<size_t>(key.size(), 8, 20);
    std::wstring masked(dots, L'\u2022');
    if (key.size() >= 6) {
        masked += L"  (" + key.substr(key.size() - 4) + L")";
    }
    return masked;
}


struct ParsedStreamEndpoint {
    std::string host;
    uint16_t port = 443;
    bool tls = true;
};

inline bool ParseStreamEndpoint(const std::string& serverUrl, ParsedStreamEndpoint& out) {
    out = {};
    const std::string s = TrimAsciiWhitespace(serverUrl);
    if (!IsRtmpStreamUrl(s)) return false;

    const bool isTls = (s.size() >= 8 && std::tolower(static_cast<unsigned char>(s[4])) == 's');
    const size_t schemeEnd = isTls ? 8u : 7u;
    const size_t slashPos = s.find('/', schemeEnd);
    const std::string hostPort = (slashPos == std::string::npos)
                                     ? s.substr(schemeEnd)
                                     : s.substr(schemeEnd, slashPos - schemeEnd);
    if (hostPort.empty()) return false;

    const size_t colonPos = hostPort.rfind(':');
    if (colonPos != std::string::npos) {
        out.host = hostPort.substr(0, colonPos);
        const std::string portStr = hostPort.substr(colonPos + 1);
        if (portStr.empty()) return false;
        int parsedPort = 0;
        for (char c : portStr) {
            if (!std::isdigit(static_cast<unsigned char>(c))) return false;
            parsedPort = parsedPort * 10 + (c - '0');
            if (parsedPort > 65535) return false;
        }
        if (parsedPort <= 0) return false;
        out.port = static_cast<uint16_t>(parsedPort);
    } else {
        out.host = hostPort;
        out.port = isTls ? 443 : 1935;
    }
    out.tls = isTls;
    return !out.host.empty();
}


struct StreamRecommendation {
    int bitrateKbps = 4500;       // Matches RecBai presets: 2500, 3500, 4500, 6000, 8000, 9000
    int streamResolution = 1;     // 1 = 1080p, 3 = 720p
    int fpsIndex = 2;             // 0 = 30 fps, 2 = 60 fps
    int safeVideoKbps = 0;        // 75% of measured upload minus 128 Kbps audio headroom
    const wchar_t* tierLabel = L"1080p 60fps";
    const wchar_t* qualityRating = L"Good";
};

// OBS-style bitrate & resolution advisor: reserves 25% upload headroom for game traffic and ISP jitter
// plus 128 Kbps for AAC stereo audio, then maps to the highest stable RecBai/Facebook Live tier.
inline StreamRecommendation RecommendStreamSettings(int measuredUploadKbps,
                                                    int latencyMs = 0) noexcept {
    StreamRecommendation rec{};
    (void)latencyMs;
    const int clampedUp = std::max(0, measuredUploadKbps);
    rec.safeVideoKbps = std::max(0, (clampedUp * 3) / 4 - 128);

    if (rec.safeVideoKbps >= 9000) {
        rec.bitrateKbps = 9000;
        rec.streamResolution = 1;
        rec.fpsIndex = 2;
        rec.tierLabel = L"1080p 60fps";
        rec.qualityRating = L"Excellent";
    } else if (rec.safeVideoKbps >= 8000) {
        rec.bitrateKbps = 8000;
        rec.streamResolution = 1;
        rec.fpsIndex = 2;
        rec.tierLabel = L"1080p 60fps";
        rec.qualityRating = L"Excellent";
    } else if (rec.safeVideoKbps >= 6000) {
        rec.bitrateKbps = 6000;
        rec.streamResolution = 1;
        rec.fpsIndex = 2;
        rec.tierLabel = L"1080p 60fps";
        rec.qualityRating = L"Good";
    } else if (rec.safeVideoKbps >= 4500) {
        rec.bitrateKbps = 4500;
        rec.streamResolution = 1;
        rec.fpsIndex = 2;
        rec.tierLabel = L"1080p 60fps";
        rec.qualityRating = L"Good";
    } else if (rec.safeVideoKbps >= 3500) {
        rec.bitrateKbps = 3500;
        rec.streamResolution = 3;
        rec.fpsIndex = 2;
        rec.tierLabel = L"720p 60fps";
        rec.qualityRating = L"Fair";
    } else {
        rec.bitrateKbps = 2500;
        rec.streamResolution = 3;
        rec.fpsIndex = 0;
        rec.tierLabel = L"720p 30fps";
        rec.qualityRating = L"Low";
    }
    return rec;
}

}  // namespace fr
