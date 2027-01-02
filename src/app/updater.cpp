#include "app/updater.h"
#include "app/version.h"

#include <Windows.h>
#include <winhttp.h>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <sstream>
#include <vector>
#include <string>

namespace fr {
namespace {

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    const int needed = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), needed);
    return out;
}

std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int needed = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                                           nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                        out.data(), needed, nullptr, nullptr);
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

bool HttpGetToBuffer(const std::wstring& url,
                     std::vector<uint8_t>& outData,
                     std::string& outError,
                     const std::function<bool()>& shouldAbort = nullptr,
                     const std::function<void(int)>& onProgress = nullptr) {
    URL_COMPONENTSW comps{};
    comps.dwStructSize = sizeof(comps);
    wchar_t hostBuf[256]{};
    wchar_t pathBuf[2048]{};
    comps.lpszHostName = hostBuf;
    comps.dwHostNameLength = static_cast<DWORD>(sizeof(hostBuf) / sizeof(hostBuf[0]));
    comps.lpszUrlPath = pathBuf;
    comps.dwUrlPathLength = static_cast<DWORD>(sizeof(pathBuf) / sizeof(pathBuf[0]));

    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &comps) || comps.nScheme != INTERNET_SCHEME_HTTPS) {
        outError = "Invalid or non-HTTPS update URL.";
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

    WinHttpSetTimeouts(session, 5000, 5000, 10000, 30000);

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

    DWORD redirectPolicy = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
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

    DWORD contentLen = 0;
    DWORD contentLenSize = sizeof(contentLen);
    const bool hasContentLen = (WinHttpQueryHeaders(request,
                                                    WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER,
                                                    WINHTTP_HEADER_NAME_BY_INDEX,
                                                    &contentLen,
                                                    &contentLenSize,
                                                    WINHTTP_NO_HEADER_INDEX) != FALSE);

    constexpr size_t kMaxUpdateBytes = 256ULL * 1024ULL * 1024ULL;
    if (hasContentLen && static_cast<size_t>(contentLen) > kMaxUpdateBytes) {
        outError = "Update archive exceeds safety size limit.";
        return false;
    }
    outData.clear();
    if (hasContentLen && contentLen > 0) {
        outData.reserve(contentLen);
    }
    int lastPct = -1;
    if (onProgress) {
        onProgress(0);
        lastPct = 0;
    }

    while (true) {
        if (shouldAbort && shouldAbort()) {
            outError = "Update deferred.";
            return false;
        }
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(request, &available)) {
            outError = "Connection dropped while downloading update.";
            return false;
        }
        if (available == 0) {
            break;
        }
        const size_t offset = outData.size();
        if (offset + static_cast<size_t>(available) > kMaxUpdateBytes) {
            outError = "Update archive exceeded safety size limit.";
            return false;
        }
        outData.resize(offset + available);
        DWORD bytesRead = 0;
        if (!WinHttpReadData(request, outData.data() + offset, available, &bytesRead)) {
            outError = "Error reading response stream.";
            return false;
        }
        outData.resize(offset + bytesRead);
        if (onProgress) {
            int pct = 0;
            if (hasContentLen && contentLen > 0) {
                pct = std::clamp(static_cast<int>((static_cast<uint64_t>(outData.size()) * 100ULL) / contentLen), 0, 100);
            } else {
                pct = std::min(95, static_cast<int>(outData.size() / (128ULL * 1024ULL)));
            }
            if (pct != lastPct) {
                lastPct = pct;
                onProgress(pct);
            }
        }
        if (bytesRead == 0) {
            break;
        }
    }

    if (hasContentLen && contentLen > 0 && outData.size() != static_cast<size_t>(contentLen)) {
        outError = "Incomplete update download.";
        return false;
    }
    return true;
}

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

bool DownloadAndInstallUpdate(const std::string& downloadUrl, std::string& outError, const std::function<bool()>& shouldAbort, const std::function<void(int)>& onProgress) {
    if (downloadUrl.empty()) {
        outError = "Empty download URL.";
        return false;
    }

    std::vector<uint8_t> zipBytes;
    if (!HttpGetToBuffer(Utf8ToWide(downloadUrl), zipBytes, outError, shouldAbort, onProgress)) {
        return false;
    }

    if (shouldAbort && shouldAbort()) {
        outError = "Update deferred.";
        return false;
    }

    // Verify ZIP local file header magic ("PK\x03\x04") and minimum End-of-Central-Directory size.
    if (zipBytes.size() < 26 || zipBytes[0] != 0x50 || zipBytes[1] != 0x4B ||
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
        out.flush();
        if (!out.good()) {
            outError = "Failed to finish writing update archive (disk full?).";
            return false;
        }
    }

    wchar_t exePathBuf[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exePathBuf, MAX_PATH);
    std::wstring exePath(exePathBuf);
    const size_t slash = exePath.find_last_of(L"\\/");
    const std::wstring installDir = (slash != std::wstring::npos) ? exePath.substr(0, slash) : L".";

    const DWORD pid = GetCurrentProcessId();
    const std::wstring psScriptPath = stageDir + L"\\apply_update.ps1";
    {
        // Write UTF-8 with BOM so PowerShell 5.1 reads non-ASCII Windows usernames/paths cleanly.
        std::ofstream ps(psScriptPath, std::ios::binary | std::ios::trunc);
        if (!ps.is_open()) {
            outError = "Failed to create updater PowerShell script.";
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
        const std::wstring scriptW =
            L"$ErrorActionPreference = 'Stop'\r\n"
            L"try {\r\n"
            L"  $p = Get-Process -Id " + std::to_wstring(pid) + L" -ErrorAction SilentlyContinue\r\n"
            L"  if ($p) {\r\n"
            L"    $p.WaitForExit(30000) | Out-Null\r\n"
            L"    if (-not $p.HasExited) { exit 1 }\r\n"
            L"  }\r\n"
            L"} catch {}\r\n"
            L"Start-Sleep -Milliseconds 400\r\n"
            L"$ok = $false\r\n"
            L"for ($i = 0; $i -lt 5; $i++) {\r\n"
            L"  try {\r\n"
            L"    Expand-Archive -LiteralPath '" + escapePsSingle(zipPath) +
            L"' -DestinationPath '" + escapePsSingle(installDir) + L"' -Force\r\n"
            L"    $ok = $true; break\r\n"
            L"  } catch { Start-Sleep -Milliseconds 500 }\r\n"
            L"}\r\n"
            L"if (-not $ok) { exit 1 }\r\n"
            L"Start-Process -FilePath '" + escapePsSingle(exePath) + L"'\r\n"
            L"Start-Sleep -Milliseconds 300\r\n"
            L"Remove-Item -LiteralPath '" + escapePsSingle(stageDir) + L"' -Recurse -Force -ErrorAction SilentlyContinue\r\n";

        const unsigned char bom[3] = {0xEF, 0xBB, 0xBF};
        ps.write(reinterpret_cast<const char*>(bom), 3);
        const std::string utf8Script = WideToUtf8(scriptW);
        ps.write(utf8Script.data(), static_cast<std::streamsize>(utf8Script.size()));
        ps.flush();
        if (!ps.good()) {
            outError = "Failed to finish writing updater PowerShell script.";
            return false;
        }
    }

    std::wstring cmdLine = L"powershell.exe -NoProfile -NonInteractive -WindowStyle Hidden -ExecutionPolicy Bypass -File \"" + psScriptPath + L"\"";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};

    if (shouldAbort && shouldAbort()) {
        outError = "Update deferred.";
        return false;
    }
    if (!CreateProcessW(nullptr, cmdLine.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        outError = "Failed to launch updater helper.";
        return false;
    }

    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (onProgress) onProgress(100);
    return true;
}

}  // namespace fr
