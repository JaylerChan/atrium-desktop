#pragma once
#include <windows.h>
#include <vector>

namespace atrium::wallpaper {
struct Desktop {
    HWND host{};
    HWND icons{};
    HWND list{};
    bool Valid() const;
    HWND Attach(const RECT& rect, WNDPROC proc, void* owner) const;
    bool BlankAt(POINT point) const;
};
struct Screen {
    HMONITOR id{};
    RECT bounds{}, work{};
};
Desktop LocateDesktop();
std::vector<Screen> Screens();
std::vector<RECT> CoveringWindows();
} // namespace atrium::wallpaper
