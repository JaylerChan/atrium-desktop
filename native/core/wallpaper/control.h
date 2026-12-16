#pragma once
#include <windows.h>
#include <string>
#include <string_view>

namespace atrium::wallpaper {
// Small, data-free control channel. No file names, script or Core commands cross this window.
constexpr wchar_t kControlClass[] = L"Atrium.Wallpaper.Control.1";
enum Command : UINT { Reload = WM_APP + 520, Pause, Resume, Disable, Shutdown, Report, Preview, MusicAction };

inline std::wstring ChannelName(std::wstring_view directory)
{
    unsigned long long key = 14695981039346656037ULL;
    for (wchar_t c : directory)
        key = (key ^ static_cast<unsigned long long>(towlower(c))) * 1099511628211ULL;
    return L"Atrium.Wallpaper." + std::to_wstring(key);
}

inline HWND Controller(std::wstring_view directory) { return FindWindowW(kControlClass, ChannelName(directory).c_str()); }
} // namespace atrium::wallpaper
