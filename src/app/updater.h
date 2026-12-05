#pragma once

#include <Windows.h>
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
// and stages a hidden apply_update.cmd script that waits for this process to exit,
// extracts the update over the current install directory, and relaunches RecBai.exe.
// Returns true if the updater script was launched (caller should immediately exit RecBai.exe).
bool DownloadAndInstallUpdate(const std::string& downloadUrl, std::string& outError);

// Compares dotted semantic versions like "1.2.0" vs "1.0.0" (returns >0 if lhs > rhs).
int CompareSemVer(const std::string& lhs, const std::string& rhs);

}  // namespace fr
