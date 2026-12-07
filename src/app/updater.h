#pragma once

#include <Windows.h>
#include <functional>
#include <string>

namespace fr {

struct UpdateInfo {
    bool available = false;
    std::string latestVersion;
    std::string downloadUrl;
    std::string error;
};

// Queries GitHub Releases API (via native WinHTTP) for a newer RecBai-win64.zip release.
UpdateInfo CheckForGithubUpdate();

// Downloads `downloadUrl` into %TEMP%\RecBai_update\RecBai-win64.zip, verifies the ZIP header,
// and stages a hidden apply_update.ps1 script that waits for this process to exit,
// extracts the update over the current install directory, and relaunches RecBai.exe.
// If `shouldAbort` returns true before launching the helper, returns false without modifying files.
bool DownloadAndInstallUpdate(const std::string& downloadUrl,
                              std::string& outError,
                              const std::function<bool()>& shouldAbort = nullptr,
                              const std::function<void(int)>& onProgress = nullptr);

// Compares dotted semantic versions like "1.2.0" vs "1.0.0" (returns >0 if lhs > rhs).
int CompareSemVer(const std::string& lhs, const std::string& rhs);

}  // namespace fr
