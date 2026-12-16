#include "desktop.h"
#include <dwmapi.h>
#include <oleacc.h>
#include <winrt/base.h>

namespace atrium::wallpaper {
namespace {
HWND DefView(HWND parent) { return FindWindowExW(parent, nullptr, L"SHELLDLL_DefView", nullptr); }

BOOL CALLBACK LocateWorker(HWND top, LPARAM param)
{
    if (auto view = DefView(top)) {
        if (auto behind = FindWindowExW(nullptr, top, L"WorkerW", nullptr)) {
            auto& d = *reinterpret_cast<Desktop*>(param);
            d.host = behind;
            d.icons = view;
            return FALSE;
        }
    }
    return TRUE;
}
} // namespace

Desktop LocateDesktop()
{
    Desktop d;
    HWND progman = FindWindowW(L"Progman", nullptr);
    if (!progman)
        return d;
    // Windows 11 24H2+ raised desktop keeps SHELLDLL_DefView inside Progman, but still requires
    // 0x052C once per Explorer session to split Windows' wallpaper onto a child WorkerW sibling.
    const bool raised = (GetWindowLongPtrW(progman, GWL_EXSTYLE) & WS_EX_NOREDIRECTIONBITMAP) != 0;
    if (raised) {
        if (DefView(progman) && !FindWindowExW(progman, nullptr, L"WorkerW", nullptr)) {
            DWORD_PTR ignored = 0;
            SendMessageTimeoutW(progman, 0x052C, 0xD, 1, SMTO_ABORTIFHUNG | SMTO_BLOCK, 800, &ignored);
        }
        if (auto view = DefView(progman)) {
            d.host = progman;
            d.icons = view;
        }
    }
    if (!d.host) {
        EnumWindows(LocateWorker, reinterpret_cast<LPARAM>(&d));
        if (!d.host) {
            DWORD_PTR ignored = 0;
            SendMessageTimeoutW(progman, 0x052C, 0xD, 1, SMTO_ABORTIFHUNG | SMTO_BLOCK, 800, &ignored);
            EnumWindows(LocateWorker, reinterpret_cast<LPARAM>(&d));
        }
        if (!d.host && DefView(progman)) {
            d.host = progman;
            d.icons = DefView(progman);
        }
    }
    if (d.icons)
        d.list = FindWindowExW(d.icons, nullptr, L"SysListView32", nullptr);
    return d;
}

bool Desktop::Valid() const { return IsWindow(host) && IsWindow(icons); }

HWND Desktop::Attach(const RECT& rect, WNDPROC proc, void* owner) const
{
    WNDCLASSW wc{};
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"Atrium.Wallpaper.Screen";
    wc.lpfnWndProc = proc;
    RegisterClassW(&wc);
    RECT local = rect;
    MapWindowPoints(nullptr, host, reinterpret_cast<POINT*>(&local), 2);
    const bool raised = GetParent(icons) == host;
    DWORD ex = WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW;
    if (raised)
        ex |= WS_EX_LAYERED;
    auto window = CreateWindowExW(ex, wc.lpszClassName, L"Atrium Wallpaper", WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, local.left, local.top,
                                  local.right - local.left, local.bottom - local.top, host, nullptr, wc.hInstance, owner);
    if (!window)
        return nullptr;
    if (raised)
        SetLayeredWindowAttributes(window, 0, 255, LWA_ALPHA);
    if (!SetWindowPos(window, raised ? icons : HWND_TOP, 0, 0, 0, 0, SWP_NOACTIVATE | SWP_NOSIZE | SWP_NOMOVE)) {
        DestroyWindow(window);
        return nullptr;
    }
    return window;
}

bool Desktop::BlankAt(POINT point) const
{
    const auto under = WindowFromPoint(point);
    if (!under || !Valid())
        return false;
    if (!IsWindowVisible(icons) || !IsWindowVisible(list))
        return under == host || under == icons || under == list;
    if (under != list && under != icons)
        return false;
    // Query Explorer's list via accessibility. Unknown hits are never forwarded.
    winrt::com_ptr<IAccessible> accessible;
    if (FAILED(AccessibleObjectFromWindow(list, static_cast<DWORD>(OBJID_CLIENT), IID_IAccessible, accessible.put_void())))
        return false;
    VARIANT hit{};
    const auto result = accessible->accHitTest(point.x, point.y, &hit);
    const bool blank = result == S_OK && hit.vt == VT_I4 && hit.lVal == CHILDID_SELF;
    VariantClear(&hit);
    return blank;
}

std::vector<Screen> Screens()
{
    std::vector<Screen> result;
    EnumDisplayMonitors(
        nullptr, nullptr,
        [](HMONITOR id, HDC, LPRECT, LPARAM p) -> BOOL {
            MONITORINFO mi{};
            mi.cbSize = sizeof(mi);
            if (GetMonitorInfoW(id, &mi))
                reinterpret_cast<std::vector<Screen>*>(p)->push_back({id, mi.rcMonitor, mi.rcWork});
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&result));
    return result;
}

std::vector<RECT> CoveringWindows()
{
    std::vector<RECT> result;
    EnumWindows(
        [](HWND w, LPARAM p) -> BOOL {
            if (!IsWindowVisible(w) || IsIconic(w))
                return TRUE;
            DWORD pid = 0;
            GetWindowThreadProcessId(w, &pid);
            if (pid == GetCurrentProcessId() || w == GetShellWindow())
                return TRUE;
            const auto style = GetWindowLongPtrW(w, GWL_EXSTYLE);
            if (style & (WS_EX_TOOLWINDOW | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE))
                return TRUE;
            wchar_t name[80]{};
            GetClassNameW(w, name, 80);
            if (!wcscmp(name, L"WorkerW") || !wcscmp(name, L"Progman") || !wcscmp(name, L"Shell_TrayWnd") || !wcscmp(name, L"Shell_SecondaryTrayWnd"))
                return TRUE;
            BOOL cloaked = FALSE;
            if (SUCCEEDED(DwmGetWindowAttribute(w, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked)
                return TRUE;
            if (style & WS_EX_LAYERED) {
                BYTE alpha = 255;
                DWORD flags = 0;
                if (GetLayeredWindowAttributes(w, nullptr, &alpha, &flags) && (flags & LWA_ALPHA) && alpha < 230)
                    return TRUE;
            }
            RECT bounds{};
            if (SUCCEEDED(DwmGetWindowAttribute(w, DWMWA_EXTENDED_FRAME_BOUNDS, &bounds, sizeof(bounds))) || GetWindowRect(w, &bounds))
                reinterpret_cast<std::vector<RECT>*>(p)->push_back(bounds);
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&result));
    return result;
}

} // namespace atrium::wallpaper
