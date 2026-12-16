#include "displays.h"
#include "shell/games.h"
#include "shell/task_model.h"

#include <dwmapi.h>
#include <shellapi.h>

#include <algorithm>

namespace atrium {

namespace {

bool IsShellChromeWindow(HWND w)
{
    wchar_t cls[64] = {};
    GetClassNameW(w, cls, 64);
    return !wcscmp(cls, L"Progman") || !wcscmp(cls, L"WorkerW") || !wcscmp(cls, L"Shell_TrayWnd") || !wcscmp(cls, L"Shell_SecondaryTrayWnd");
}

} // namespace

bool IsCloakedWindow(HWND window)
{
    BOOL cloaked = FALSE;
    return SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != FALSE;
}

bool CoversMonitor(HWND window, const RECT& r)
{
    MONITORINFO mi{sizeof(mi)};
    return GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &mi) && r.left <= mi.rcMonitor.left && r.top <= mi.rcMonitor.top &&
           r.right >= mi.rcMonitor.right && r.bottom >= mi.rcMonitor.bottom;
}

std::vector<DisplayInfo> ConnectedDisplays()
{
    std::vector<DisplayInfo> displays;
    EnumDisplayMonitors(
        nullptr, nullptr,
        [](HMONITOR monitor, HDC, LPRECT, LPARAM data) -> BOOL {
            MONITORINFOEXW info{};
            info.cbSize = sizeof(info);
            if (!GetMonitorInfoW(monitor, &info))
                return TRUE;
            std::wstring id = info.szDevice;
            std::wstring fallback;
            DISPLAY_DEVICEW device{};
            device.cb = sizeof(device);
            for (DWORD i = 0; EnumDisplayDevicesW(info.szDevice, i, &device, EDD_GET_DEVICE_INTERFACE_NAME); ++i) {
                if (i == 0 && device.DeviceID[0])
                    fallback = device.DeviceID;
                if ((device.StateFlags & DISPLAY_DEVICE_ACTIVE) && device.DeviceID[0]) {
                    id = device.DeviceID;
                    fallback.clear();
                    break;
                }
                device = {};
                device.cb = sizeof(device);
            }
            if (!fallback.empty())
                id = std::move(fallback);
            auto& list = *reinterpret_cast<std::vector<DisplayInfo>*>(data);
            list.push_back({monitor, std::move(id), info.rcMonitor, info.rcWork, (info.dwFlags & MONITORINFOF_PRIMARY) != 0});
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&displays));
    return displays;
}

HMONITOR ResolveDisplay(const std::vector<DisplayInfo>& displays, const std::wstring& id)
{
    auto selected = std::ranges::find_if(displays, [&](const DisplayInfo& d) { return !id.empty() && d.id == id; });
    if (selected != displays.end())
        return selected->monitor;
    return MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
}

bool FilterTasksOnDisplay(const std::wstring& mode, bool primary) { return mode == L"window" || (mode == L"primaryAndWindow" && !primary); }

bool AtDisplayEdge(BarEdge edge, POINT pointer, const RECT& bounds, LONG margin)
{
    if (margin <= 0 || !PtInRect(&bounds, pointer))
        return false;
    switch (edge) {
    case BarEdge::Top: return pointer.y < bounds.top + margin;
    case BarEdge::Left: return pointer.x < bounds.left + margin;
    case BarEdge::Right: return pointer.x >= bounds.right - margin;
    default: return pointer.y >= bounds.bottom - margin;
    }
}

bool AtDisplayEdge(BarEdge edge, POINT pointer, const RECT& bounds) { return AtDisplayEdge(edge, pointer, bounds, 2); }

bool FullScreenInFront(HMONITOR monitor)
{
    if (GameInFront(monitor)) // a game maximized or borderless counts as full screen
        return true;
    HWND fg = GetForegroundWindow();
    HWND root = fg ? GetAncestor(fg, GA_ROOT) : nullptr;
    if (root) {
        const LONG_PTR ex = GetWindowLongPtrW(root, GWL_EXSTYLE);
        if (!IsWindowVisible(root) || IsIconic(root) || (ex & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) || IsClickThroughLayered(ex) || IsCloakedWindow(root))
            root = nullptr;
    }
    const bool hadForeground = root != nullptr;
    // No foreground for a moment (it is changing hands): the top app window on this screen.
    for (HWND w = root ? nullptr : GetTopWindow(nullptr); w; w = GetWindow(w, GW_HWNDNEXT)) {
        const LONG_PTR ex = GetWindowLongPtrW(w, GWL_EXSTYLE);
        DWORD owner = 0;
        GetWindowThreadProcessId(w, &owner);
        if (IsWindowVisible(w) && !IsIconic(w) && owner != GetCurrentProcessId() && !(ex & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) &&
            !IsClickThroughLayered(ex) && !IsCloakedWindow(w) && !GetWindow(w, GW_OWNER) && MonitorFromWindow(w, MONITOR_DEFAULTTONULL) == monitor) {
            root = w;
            break;
        }
    }
    DWORD pid = 0;
    if (!root || IsIconic(root) || !GetWindowThreadProcessId(root, &pid) || pid == GetCurrentProcessId() ||
        MonitorFromWindow(root, MONITOR_DEFAULTTONULL) != monitor)
        return false;
    if (IsShellChromeWindow(root))
        return false;
    // GameInFront already queried SHQueryUserNotificationState when fg was non-iconic on this monitor.
    if (!hadForeground) {
        QUERY_USER_NOTIFICATION_STATE state{};
        if (SUCCEEDED(SHQueryUserNotificationState(&state)) && state == QUNS_RUNNING_D3D_FULL_SCREEN)
            return true;
    }
    MONITORINFO mi{sizeof(mi)};
    RECT r{};
    if (!GetMonitorInfoW(monitor, &mi) || !GetWindowRect(root, &r))
        return false;
    RECT ext = r;
    DwmGetWindowAttribute(root, DWMWA_EXTENDED_FRAME_BOUNDS, &ext, sizeof(ext));
    const DWORD style = static_cast<DWORD>(GetWindowLongPtrW(root, GWL_STYLE));
    return IsFullscreenWindowBounds(r, ext, mi.rcMonitor, mi.rcWork, style, IsZoomed(root) != FALSE);
}

bool BlocksEdgeReveal(HMONITOR monitor)
{
    if (!monitor)
        return false;
    if (GameInFront(monitor))
        return true;
    if (!GetForegroundWindow()) {
        QUERY_USER_NOTIFICATION_STATE state{};
        if (SHQueryUserNotificationState(&state) == S_OK && state == QUNS_RUNNING_D3D_FULL_SCREEN)
            return true;
    }
    MONITORINFO mi{sizeof(mi)};
    if (!GetMonitorInfoW(monitor, &mi))
        return false;
    const DWORD selfPid = GetCurrentProcessId();
    for (HWND w = GetTopWindow(nullptr); w; w = GetWindow(w, GW_HWNDNEXT)) {
        const LONG_PTR ex = GetWindowLongPtrW(w, GWL_EXSTYLE);
        if (!(ex & WS_EX_TOPMOST))
            break;
        if (!IsWindowVisible(w) || IsIconic(w))
            continue;
        DWORD pid = 0;
        GetWindowThreadProcessId(w, &pid);
        if (pid == selfPid || IsClickThroughLayered(ex) || IsCloakedWindow(w) || IsShellChromeWindow(w))
            continue;
        RECT r{};
        if (GetWindowRect(w, &r) && r.left <= mi.rcMonitor.left && r.top <= mi.rcMonitor.top && r.right >= mi.rcMonitor.right &&
            r.bottom >= mi.rcMonitor.bottom)
            return true;
    }
    return false;
}

bool ShouldIgnoreTopmostOverlayWindow(std::wstring_view cls, LONG_PTR style, LONG_PTR exStyle, bool isForeground, bool ownerIsForeground, bool coversMonitor)
{
    static const wchar_t* const kClasses[] = {L"#32768",
                                              L"tooltips_class32",
                                              L"Shell_SecondaryTrayWnd",
                                              L"NotifyIconOverflowWindow",
                                              L"TopLevelWindowForOverflowXamlIsland",
                                              L"Xaml_WindowedPopupClass",
                                              L"XamlExplorerHostIslandWindow",
                                              L"Windows.UI.Core.CoreWindow",
                                              L"SysShadow",
                                              L"IME",
                                              L"MSCTFIME UI",
                                              L"ForegroundStaging",
                                              L"MultitaskingViewFrame",
                                              L"Shell_InputSwitchTopLevelWindow",
                                              L"Progman",
                                              L"WorkerW"};
    for (const wchar_t* c : kClasses)
        if (cls == c)
            return true;
    if (IsClickThroughLayered(exStyle))
        return true; // click-through overlays
    const bool menuPopup = !coversMonitor && (style & WS_POPUP) && (style & WS_CAPTION) != WS_CAPTION && !(exStyle & WS_EX_APPWINDOW);
    return menuPopup && ((exStyle & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) || isForeground || ownerIsForeground);
}

bool FillsScreen(HWND window)
{
    MONITORINFO mi{sizeof(mi)};
    RECT r{};
    if (!IsWindowVisible(window) || IsIconic(window) || !GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &mi) ||
        !GetWindowRect(window, &r))
        return false;
    RECT ext = r;
    DwmGetWindowAttribute(window, DWMWA_EXTENDED_FRAME_BOUNDS, &ext, sizeof(ext));
    const DWORD style = static_cast<DWORD>(GetWindowLongPtrW(window, GWL_STYLE));
    return IsFullscreenWindowBounds(r, ext, mi.rcMonitor, mi.rcWork, style, IsZoomed(window) != FALSE);
}

std::vector<TaskItem> TaskItemsForDisplay(const std::vector<TaskItem>& items, const std::wstring& mode, bool primary, HMONITOR monitor, HWND foreground,
                                          const std::function<HMONITOR(HWND)>& monitorOf)
{
    auto result = items;
    if (!FilterTasksOnDisplay(mode, primary))
        return result;
    // Keep pins, but restrict running dots, previews and active state to this display.
    for (TaskItem& item : result) {
        const bool hadWindows = !item.windows.empty();
        std::erase_if(item.windows, [&](HWND window) { return monitorOf(window) != monitor; });
        item.active = std::ranges::find(item.windows, foreground) != item.windows.end();
        if (hadWindows && item.windows.empty())
            item.attention = false;
    }
    std::erase_if(result, [](const TaskItem& item) { return !item.pinned && item.windows.empty(); });
    return result;
}

} // namespace atrium
