#pragma once

#include <algorithm>
#include <cstdint>
#include <cwctype>
#include <string>

namespace fr {

struct WindowCandidate {
    std::wstring title;
    std::wstring className;
    std::wstring processName;  // Lowercase or raw exe stem (empty if protected by anti-cheat)
    uint32_t width = 0;
    uint32_t height = 0;
    bool isMinimized = false;
    bool isFullscreen = false;
    bool isPopupNoCaption = false;
};

inline std::wstring TrimWhitespaceW(std::wstring s) {
    auto isSpace = [](wchar_t c) noexcept {
        return c == L' ' || c == L'\t' || c == L'\r' || c == L'\n';
    };
    while (!s.empty() && isSpace(s.front())) s.erase(s.begin());
    while (!s.empty() && isSpace(s.back())) s.pop_back();
    return s;
}

inline std::wstring ToLowerAsciiW(std::wstring s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return s;
}

inline bool IsIgnoredSystemOrAppClass(const std::wstring& className) {
    const std::wstring c = ToLowerAsciiW(TrimWhitespaceW(className));
    if (c.empty()) return false;
    static constexpr const wchar_t* kIgnoredClasses[] = {
        L"progman",
        L"workerw",
        L"shell_traywnd",
        L"shell_secondarytraywnd",
        L"windows.ui.core.corewindow",
        L"foregroundstaging",
        L"multitaskingviewframe",
        L"tasklistthumbnailwnd",
        L"dv2controlhost",
        L"msctls_statusbar32",
        L"recbaimainwindow",
        L"recbaistatusoverlay",
        L"recbaid2dtrimstudio",
        L"recbaid2dinfodialog",
        L"recbaid2ddropdown",
    };
    for (const wchar_t* ig : kIgnoredClasses) {
        if (c == ig) return true;
    }
    return false;
}

inline bool IsNonGameLauncherOrUtility(const std::wstring& procLower, const std::wstring& titleLower) {
    static constexpr const wchar_t* kNonGameProcs[] = {
        L"recbai", L"explorer", L"chrome", L"msedge", L"firefox", L"opera", L"brave",
        L"discord", L"slack", L"teams", L"spotify", L"vlc", L"obs64", L"obs32",
        L"code", L"devenv", L"rider64", L"clion64", L"notepad", L"notepad++",
        L"taskmgr", L"cmd", L"powershell", L"pwsh", L"windowsterminal", L"conhost",
        L"riotclientux", L"riotclientservices", L"riotclientcrashhandler",
        L"steam", L"steamwebhelper", L"epicgameslauncher", L"battle.net",
        L"eaapp", L"eadesktop", L"upc", L"ubisoftconnect", L"playnite.desktopapp",
        L"gamesbai", L"rambai", L"nvidia overlay", L"nvcontainer",
        L"applicationframehost", L"shellexperiencehost", L"searchhost", L"startmenuexperiencehost",
    };
    for (const wchar_t* ng : kNonGameProcs) {
        if (!procLower.empty() && procLower == ng) return true;
    }
    if (titleLower == L"riot client" || titleLower == L"riot client main" ||
        titleLower == L"program manager" || titleLower == L"settings" ||
        titleLower == L"task manager" || titleLower == L"steam" ||
        titleLower == L"epic games launcher") {
        return true;
    }
    return false;
}

inline bool IsKnownGameClass(const std::wstring& classLower) {
    static constexpr const wchar_t* kGameClasses[] = {
        L"unrealwindow",        // Valorant, Fortnite, Rocket League, UE4/UE5 games
        L"unitywndclass",       // Unity engine games
        L"riotwindowclass",     // League of Legends / Riot engine
        L"valve001",            // CS2, Dota 2, TF2, Source/Source2
        L"sdl_app",             // SDL2/SDL3 games
        L"glfw30",              // Geometry Dash / Minecraft / OpenGL/Vulkan games
        L"lwjgl",               // Minecraft Java
        L"cryengine",           // CryEngine
        L"frostbite",           // Frostbite
        L"grcwindow",           // GTA V / RAGE engine
        L"godot_engine",        // Godot games
        L"direct3dwindowclass", // Direct3D games
        L"d3dwindow",           // Direct3D games
        L"iw8",                 // Call of Duty
        L"tankwindowclass",     // Overwatch
        L"respawn001",          // Apex Legends / Titanfall
    };
    for (const wchar_t* gc : kGameClasses) {
        if (classLower == gc) return true;
    }
    return false;
}

inline bool IsKnownGameName(const std::wstring& procLower, const std::wstring& titleLower) {
    static constexpr const wchar_t* kKnownGames[] = {
        L"valorant",
        L"geometry dash",
        L"geometrydash",
        L"counter-strike",
        L"cs2",
        L"dota 2",
        L"dota2",
        L"league of legends",
        L"fortnite",
        L"apex legends",
        L"r5apex",
        L"overwatch",
        L"minecraft",
        L"roblox",
        L"genshin",
        L"star rail",
        L"zenless",
        L"elden ring",
        L"cyberpunk",
        L"grand theft auto",
        L"gta5",
        L"rocket league",
        L"rainbow six",
        L"osu!",
        L"terraria",
        L"stardew valley",
        L"hollow knight",
        L"celeste",
        L"balatro",
        L"marvel rivals",
        L"deadlock",
        L"pubg",
        L"tslgame",
        L"call of duty",
        L"destiny 2",
    };
    for (const wchar_t* kw : kKnownGames) {
        if (!titleLower.empty() && titleLower.find(kw) != std::wstring::npos) return true;
        if (!procLower.empty() && procLower.find(kw) != std::wstring::npos) return true;
    }
    // Common Unreal Engine shipping executable suffix
    if (!procLower.empty() && procLower.find(L"-win64-shipping") != std::wstring::npos) {
        return true;
    }
    return false;
}

// Scores how likely a window is to be an active/running game (>= 40 means likely game).
// Works even when anti-cheat (such as Riot Vanguard) blocks OpenProcess so processName is empty.
inline int ScoreGameWindowCandidate(const WindowCandidate& c) {
    const std::wstring title = TrimWhitespaceW(c.title);
    const std::wstring titleLower = ToLowerAsciiW(title);
    const std::wstring classLower = ToLowerAsciiW(TrimWhitespaceW(c.className));
    const std::wstring procLower = ToLowerAsciiW(TrimWhitespaceW(c.processName));

    if (IsIgnoredSystemOrAppClass(classLower)) return -100;
    if (IsNonGameLauncherOrUtility(procLower, titleLower)) return -100;
    if (title.empty() && procLower.empty() && !IsKnownGameClass(classLower)) return -100;
    if (c.width < 320 || c.height < 240) return -100;

    int score = 0;
    if (IsKnownGameClass(classLower)) score += 65;
    if (IsKnownGameName(procLower, titleLower)) score += 60;
    if (c.isFullscreen) score += 35;
    if (c.isPopupNoCaption && c.width >= 800 && c.height >= 600) score += 20;
    if (c.width >= 1024 && c.height >= 600) score += 10;
    if (c.isMinimized) score -= 10;  // Prefer visible/active game over minimized game, but still detect minimized games!
    return score;
}

}  // namespace fr
