#include "app/updater.h"
#include "app/version.h"

#include <winhttp.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <vector>

namespace fr {
namespace {

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    const int needed = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), needed);
    return out;
}

std::string StripLeadingV(std::string v) {
    if (!v.empty() && (v[0] == 'v' || v[0] == 'V')) {
        v.erase(0, 1);
    }
    return v;
}

std::vector<int> ParseVersionParts(const std::string& raw) {
    std::vector<int> parts;
    std::string cleaned = StripLeadingV(raw);
    std::stringstream ss(cleaned);
    std::string token;
    while (std::getline(ss, token, '.')) {
        int val = 0;
        for (char c : token) {
            if (c >= '0' && c <= '9') {
                val = val * 10 + (c - '0');
            } else {
                break;
            }
        }
        parts.push_back(val);
    }
    while (parts.size() < 3) {
        parts.push_back(0);
    }
    return parts;
}

struct WinHttpHandle {
    HINTERNET h = nullptr;
    WinHttpHandle() = default;
    explicit WinHttpHandle(HINTERNET handle) : h(handle) {}
    ~WinHttpHandle() {
        if (h) WinHttpCloseHandle(h);
    }
    WinHttpHandle(const WinHttpHandle&) = delete;
    WinHttpHandle& operator=(const WinHttpHandle&) = delete;
    operator HINTERNET() const noexcept { return h; }
};

bool HttpGetToBuffer(const std::wstring& url, std::vector<uint8_t>& outData, std::string& outError) {
    URL_COMPONENTSW comps{};
    comps.dwStructSize = sizeof(comps);
    wchar_t hostBuf[256]{};
    wchar_t pathBuf[2048]{};
    comps.lpszHostName = hostBuf;
    comps.dwHostNameLength = static_cast<DWORD>(sizeof(hostBuf) / sizeof(hostBuf[0]));
    comps.lpszUrlPath = pathBuf;
    comps.dwUrlPathLength = static_cast<DWORD>(sizeof(pathBuf) / sizeof(pathBuf[0]));

    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &comps)) {
        outError = "Invalid update URL.";
        return false;
    }

    const std::wstring userAgent = L"RecBai/" + Utf8ToWide(kAppVersion);
    WinHttpHandle session(WinHttpOpen(userAgent.c_str(),
                                      WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                      WINHTTP_NO_PROXY_NAME,
                                      WINHTTP_NO_PROXY_BYPASS,
                                      0));
    if (!session) {
        outError = "WinHttpOpen failed.";
        return false;
    }

    WinHttpSetTimeouts(session, 10000, 10000, 15000, 30000);

    WinHttpHandle connect(WinHttpConnect(session, comps.lpszHostName, comps.nPort, 0));
    if (!connect) {
        outError = "Could not connect to GitHub.";
        return false;
    }

    const DWORD reqFlags = (comps.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    WinHttpHandle request(WinHttpOpenRequest(connect,
                                             L"GET",
                                             comps.lpszUrlPath,
                                             nullptr,
                                             WINHTTP_NO_REFERER,
                                             WINHTTP_DEFAULT_ACCEPT_TYPES,
                                             reqFlags));
    if (!request) {
        outError = "WinHttpOpenRequest failed.";
        return false;
    }

    DWORD redirectPolicy = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    WinHttpSetOption(request, WINHTTP_OPTION_REDIRECT_POLICY, &redirectPolicy, sizeof(redirectPolicy));

    const wchar_t* headers = L"Accept: application/vnd.github+json\r\n";
    if (!WinHttpSendRequest(request, headers, static_cast<DWORD>(-1), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request, nullptr)) {
        outError = "GitHub request failed (offline or blocked).";
        return false;
    }

    DWORD statusCode = 0;
    DWORD statusSize = sizeof(statusCode);
    WinHttpQueryHeaders(request,
                        WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX,
                        &statusCode,
                        &statusSize,
                        WINHTTP_NO_HEADER_INDEX);
    if (statusCode < 200 || statusCode >= 300) {
        outError = "GitHub returned HTTP " + std::to_string(statusCode);
        return false;
    }

    outData.clear();
    DWORD available = 0;
    while (WinHttpQueryDataAvailable(request, &available) && available > 0) {
        const size_t offset = outData.size();
        outData.resize(offset + available);
        DWORD bytesRead = 0;
        if (!WinHttpReadData(request, outData.data() + offset, available, &bytesRead)) {
            outError = "Error reading response stream.";
            return false;
        }
        outData.resize(offset + bytesRead);
    }
    return true;
}

// Extracts the JSON string value for a given key (handles simple GitHub API JSON fields).
std::string ExtractJsonStringField(const std::string& json, const std::string& key, size_t startPos = 0) {
    const std::string pattern = "\"" + key + "\"";
    size_t pos = json.find(pattern, startPos);
    if (pos == std::string::npos) return {};
    pos = json.find(':', pos + pattern.size());
    if (pos == std::string::npos) return {};
    pos = json.find('"', pos + 1);
    if (pos == std::string::npos) return {};
    const size_t end = json.find('"', pos + 1);
    if (end == std::string::npos) return {};
    return json.substr(pos + 1, end - pos - 1);
}

std::string FindZipAssetDownloadUrl(const std::string& json) {
    size_t pos = 0;
    while (true) {
        const size_t found = json.find("\"browser_download_url\"", pos);
        if (found == std::string::npos) break;
        const std::string url = ExtractJsonStringField(json, "browser_download_url", found);
        if (url.find("RecBai-win64.zip") != std::string::npos) {
            return url;
        }
        pos = found + 22;
    }
    return {};
}

}  // namespace

int CompareSemVer(const std::string& lhs, const std::string& rhs) {
    const auto a = ParseVersionParts(lhs);
    const auto b = ParseVersionParts(rhs);
    for (size_t i = 0; i < 3; ++i) {
        if (a[i] != b[i]) {
            return (a[i] > b[i]) ? 1 : -1;
        }
    }
    return 0;
}

UpdateInfo CheckForGithubUpdate() {
    UpdateInfo info{};
    if (!kGithubRepo || std::strlen(kGithubRepo) == 0) {
        info.error = "GitHub repository not configured in this local build.";
        return info;
    }

    const std::wstring apiUrl =
        L"https://api.github.com/repos/" + Utf8ToWide(kGithubRepo) + L"/releases/latest";

    std::vector<uint8_t> body;
    if (!HttpGetToBuffer(apiUrl, body, info.error)) {
        return info;
    }

    const std::string json(reinterpret_cast<const char*>(body.data()), body.size());
    const std::string tag = ExtractJsonStringField(json, "tag_name");
    const std::string zipUrl = FindZipAssetDownloadUrl(json);

    if (tag.empty() || zipUrl.empty()) {
        info.error = "No RecBai-win64.zip release asset found.";
        return info;
    }

    info.latestVersion = StripLeadingV(tag);
    info.downloadUrl = zipUrl;
    info.available = (CompareSemVer(info.latestVersion, kAppVersion) > 0);
    return info;
}

bool DownloadAndInstallUpdate(const std::string& downloadUrl, std::string& outError) {
    if (downloadUrl.empty()) {
        outError = "Empty download URL.";
        return false;
    }

    std::vector<uint8_t> zipBytes;
    if (!HttpGetToBuffer(Utf8ToWide(downloadUrl), zipBytes, outError)) {
        return false;
    }

    // Verify ZIP local file header magic ("PK\x03\x04") so a corrupt response never overwrites the app.
    if (zipBytes.size() < 4 || zipBytes[0] != 0x50 || zipBytes[1] != 0x4B ||
        zipBytes[2] != 0x03 || zipBytes[3] != 0x04) {
        outError = "Downloaded update is not a valid ZIP archive.";
        return false;
    }

    wchar_t tempDir[MAX_PATH]{};
    if (GetTempPathW(MAX_PATH, tempDir) == 0) {
        outError = "Failed to locate Windows TEMP directory.";
        return false;
    }

    const std::wstring stageDir = std::wstring(tempDir) + L"RecBai_update";
    CreateDirectoryW(stageDir.c_str(), nullptr);

    const std::wstring zipPath = stageDir + L"\\RecBai-win64.zip";
    {
        std::ofstream out(zipPath, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) {
            outError = "Failed to write update archive to TEMP.";
            return false;
        }
        out.write(reinterpret_cast<const char*>(zipBytes.data()),
                  static_cast<std::streamsize>(zipBytes.size()));
    }

    wchar_t exePathBuf[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exePathBuf, MAX_PATH);
    std::wstring exePath(exePathBuf);
    const size_t slash = exePath.find_last_of(L"\\/");
    const std::wstring installDir = (slash != std::wstring::npos) ? exePath.substr(0, slash) : L".";

    const DWORD pid = GetCurrentProcessId();
    const std::wstring scriptPath = stageDir + L"\\apply_update.cmd";
    {
        std::wofstream bat(scriptPath, std::ios::trunc);
        if (!bat.is_open()) {
            outError = "Failed to create updater script.";
            return false;
        }
        auto escapePsSingle = [](const std::wstring& s) {
            std::wstring out;
            out.reserve(s.size());
            for (wchar_t c : s) {
                if (c == L'\'') out += L"''";
                else out += c;
            }
            return out;
        };
        bat << L"@echo off\r\n"
            << L"setlocal\r\n"
            << L":waitloop\r\n"
            << L"tasklist /FI \"PID eq " << pid << L"\" 2>nul | find \"" << pid << L"\" >nul\r\n"
            << L"if not errorlevel 1 (\r\n"
            << L"  timeout /t 1 /nobreak >nul\r\n"
            << L"  goto waitloop\r\n"
            << L")\r\n"
            << L"timeout /t 1 /nobreak >nul\r\n"
            << L"powershell -NoProfile -ExecutionPolicy Bypass -Command \"Expand-Archive -LiteralPath '"
            << escapePsSingle(zipPath) << L"' -DestinationPath '" << escapePsSingle(installDir) << L"' -Force\"\r\n"
            << L"start \"\" \"" << exePath << L"\"\r\n"
            << L"rd /s /q \"" << stageDir << L"\" 2>nul\r\n";
    }

    std::wstring cmdLine = L"cmd.exe /C \"" + scriptPath + L"\"";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};

    if (!CreateProcessW(nullptr, cmdLine.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        outError = "Failed to launch updater helper.";
        return false;
    }

    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

}  // namespace fr
