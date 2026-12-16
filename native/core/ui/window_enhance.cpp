#include "ui/window_enhance.h"

#include "localization.h"
#include "log.h"
#include "shell/displays.h"
#include "shell/games.h"

#include <d2d1.h>
#include <dwrite.h>
#include <dwmapi.h>
#include <psapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <wincodec.h>
#include <windowsx.h>
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/base.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <cwctype>
#include <mutex>
#include <unordered_map>

namespace atrium {

namespace json = winrt::Windows::Data::Json;

namespace {

constexpr wchar_t kHostClass[] = L"Atrium.WindowEnhance.Host";
constexpr wchar_t kTrailClass[] = L"Atrium.WindowEnhance.Trail";
constexpr wchar_t kHintClass[] = L"Atrium.WindowEnhance.Hint";
constexpr wchar_t kPinBadgeClass[] = L"Atrium.WindowEnhance.PinBadge";
constexpr wchar_t kHudClass[] = L"Atrium.WindowEnhance.Hud";

constexpr UINT_PTR kTimerPoll = 0x5410;
constexpr UINT_PTR kTimerHudHide = 0x5411;
constexpr UINT_PTR kTimerTrailFade = 0x5412;
constexpr UINT_PTR kTimerEdgeAnim = 0x5413;
constexpr UINT_PTR kTimerSnapPoll = 0x5414;

constexpr UINT kMsgHookAction = WM_APP + 0x71;
constexpr UINT kMsgReplayClick = WM_APP + 0x72;
constexpr UINT kMsgAltDragUpdate = WM_APP + 0x73;
constexpr UINT kMsgPinCheck = WM_APP + 0x74;
constexpr UINT kMsgZoneWheel = WM_APP + 0x75;
constexpr UINT kMsgZoneClick = WM_APP + 0x76;
constexpr UINT kMsgMoveEndCheck = WM_APP + 0x77;
constexpr UINT kMsgRpcInvoke = WM_APP + 0x78;
constexpr UINT kMsgMoveStartSnap = WM_APP + 0x79;
constexpr UINT kMsgSnapWheel = WM_APP + 0x7A;
constexpr UINT kMsgSyncDockMoving = WM_APP + 0x7B;

enum class HookTask : WPARAM {
    ExecuteGesture = 1,
    UpdateTrail = 2,
    HideTrail = 3,
};

WindowEnhance* g_enhanceSingleton = nullptr;
std::mutex g_hookMutex;
HHOOK g_mouseHook = nullptr;

// Helper for premultiplied 32-bpp layered window drawing via Direct2D + DirectWrite.
struct LayeredD2dCanvas {
    ID2D1Factory* d2dFactory = nullptr;
    IDWriteFactory* dwFactory = nullptr;
    HDC screenDc = nullptr;
    HDC memDc = nullptr;
    HBITMAP dib = nullptr;
    HGDIOBJ oldBmp = nullptr;
    winrt::com_ptr<ID2D1DCRenderTarget> rt;
    int width = 0;
    int height = 0;

    bool Begin(ID2D1Factory* factory, IDWriteFactory* dw, int w, int h)
    {
        if (!factory || !dw || w <= 0 || h <= 0)
            return false;
        d2dFactory = factory;
        dwFactory = dw;
        width = w;
        height = h;
        screenDc = GetDC(nullptr);
        memDc = CreateCompatibleDC(screenDc);
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = w;
        bmi.bmiHeader.biHeight = -h;
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        dib = CreateDIBSection(screenDc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!dib || !bits) {
            End(nullptr, 0, 0);
            return false;
        }
        std::memset(bits, 0, static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
        oldBmp = SelectObject(memDc, dib);

        const D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_DEFAULT,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
        if (FAILED(factory->CreateDCRenderTarget(&props, rt.put()))) {
            End(nullptr, 0, 0);
            return false;
        }
        RECT rc{0, 0, w, h};
        if (FAILED(rt->BindDC(memDc, &rc))) {
            End(nullptr, 0, 0);
            return false;
        }
        rt->BeginDraw();
        rt->Clear(D2D1::ColorF(0.f, 0.f, 0.f, 0.f));
        return true;
    }

    void End(HWND hwnd, int dstX, int dstY)
    {
        if (rt) {
            rt->EndDraw();
            rt = nullptr;
        }
        if (hwnd && memDc) {
            POINT ptDst{dstX, dstY};
            SIZE sz{width, height};
            POINT ptSrc{0, 0};
            BLENDFUNCTION bf{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
            UpdateLayeredWindow(hwnd, screenDc, &ptDst, &sz, memDc, &ptSrc, 0, &bf, ULW_ALPHA);
        }
        if (memDc && oldBmp) {
            SelectObject(memDc, oldBmp);
            oldBmp = nullptr;
        }
        if (dib) {
            DeleteObject(dib);
            dib = nullptr;
        }
        if (memDc) {
            DeleteDC(memDc);
            memDc = nullptr;
        }
        if (screenDc) {
            ReleaseDC(nullptr, screenDc);
            screenDc = nullptr;
        }
    }
};

std::wstring LowerStr(std::wstring_view sv)
{
    std::wstring out(sv);
    for (wchar_t& ch : out)
        ch = static_cast<wchar_t>(towlower(ch));
    return out;
}

std::wstring WindowProcessLower(HWND hwnd)
{
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (!pid)
        return {};
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!proc)
        return {};
    wchar_t buf[MAX_PATH]{};
    DWORD len = MAX_PATH;
    std::wstring name;
    if (QueryFullProcessImageNameW(proc, 0, buf, &len) && len > 0) {
        std::wstring full(buf, len);
        const size_t slash = full.find_last_of(L"\\/");
        name = LowerStr(slash == std::wstring::npos ? full : full.substr(slash + 1));
    }
    CloseHandle(proc);
    return name;
}

std::wstring WindowTitle(HWND hwnd)
{
    const int len = GetWindowTextLengthW(hwnd);
    if (len <= 0)
        return {};
    std::wstring title(static_cast<size_t>(len) + 1, L'\0');
    const int got = GetWindowTextW(hwnd, title.data(), len + 1);
    if (got <= 0)
        return {};
    title.resize(static_cast<size_t>(got));
    return title;
}

std::wstring WindowClassName(HWND hwnd)
{
    wchar_t cls[128]{};
    const int n = GetClassNameW(hwnd, cls, static_cast<int>(std::size(cls)));
    return n > 0 ? std::wstring(cls, static_cast<size_t>(n)) : std::wstring{};
}

bool ProcessInExclusionList(const std::wstring& procLower, const std::wstring& semicolonList)
{
    if (procLower.empty() || semicolonList.empty())
        return false;
    size_t pos = 0;
    while (pos <= semicolonList.size()) {
        const size_t sep = semicolonList.find_first_of(L";,\n", pos);
        const std::wstring_view raw = sep == std::wstring_view::npos
            ? std::wstring_view(semicolonList).substr(pos)
            : std::wstring_view(semicolonList).substr(pos, sep - pos);
        std::wstring item = LowerStr(raw);
        while (!item.empty() && iswspace(item.front())) item.erase(item.begin());
        while (!item.empty() && iswspace(item.back())) item.pop_back();
        if (!item.empty() && item == procLower)
            return true;
        if (sep == std::wstring_view::npos)
            break;
        pos = sep + 1;
    }
    return false;
}

bool IsManageableAppWindow(HWND hwnd, DWORD ownPid)
{
    if (!hwnd || !IsWindow(hwnd) || !IsWindowVisible(hwnd) || IsIconic(hwnd))
        return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == 0 || pid == ownPid)
        return false;
    if (IsCloakedWindow(hwnd))
        return false;
    const LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if ((ex & WS_EX_TOOLWINDOW) != 0 && (ex & WS_EX_APPWINDOW) == 0)
        return false;
    const std::wstring cls = WindowClassName(hwnd);
    if (cls == L"Progman" || cls == L"WorkerW" || cls == L"Shell_TrayWnd" || cls == L"Shell_SecondaryTrayWnd" ||
        cls == L"NotifyIconOverflowWindow" || cls == L"TopLevelWindowForOverflowXamlIsland" ||
        cls == L"Windows.UI.Core.CoreWindow" || cls.rfind(L"Atrium.", 0) == 0)
        return false;
    RECT rc{};
    if (!GetWindowRect(hwnd, &rc) || (rc.right - rc.left) < 60 || (rc.bottom - rc.top) < 40)
        return false;
    return true;
}

bool CaptureMonitorThumbnailPng(const std::wstring& path, const RECT& monBounds)
{
    const int srcW = static_cast<int>(monBounds.right - monBounds.left);
    const int srcH = static_cast<int>(monBounds.bottom - monBounds.top);
    if (srcW <= 0 || srcH <= 0)
        return false;

    const int dstW = 320;
    const int dstH = std::clamp((srcH * dstW) / srcW, 120, 240);

    HDC scr = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(scr);
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = dstW;
    bmi.bmiHeader.biHeight = -dstH;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(scr, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    bool copied = false;
    if (dib && bits) {
        HGDIOBJ old = SelectObject(mem, dib);
        SetStretchBltMode(mem, HALFTONE);
        copied = StretchBlt(mem, 0, 0, dstW, dstH, scr, monBounds.left, monBounds.top, srcW, srcH, SRCCOPY) != FALSE;
        SelectObject(mem, old);
    }
    DeleteDC(mem);
    ReleaseDC(nullptr, scr);

    if (!copied) {
        if (dib) DeleteObject(dib);
        return false;
    }

    const size_t slash = path.find_last_of(L"\\/");
    if (slash != std::wstring::npos)
        SHCreateDirectoryExW(nullptr, path.substr(0, slash).c_str(), nullptr);

    bool ok = false;
    winrt::com_ptr<IWICImagingFactory> factory;
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(factory.put())))) {
        winrt::com_ptr<IWICBitmap> bmp;
        if (SUCCEEDED(factory->CreateBitmapFromMemory(static_cast<UINT>(dstW), static_cast<UINT>(dstH),
                                                      GUID_WICPixelFormat32bppBGRA, static_cast<UINT>(dstW * 4),
                                                      static_cast<UINT>(dstW * dstH * 4), static_cast<BYTE*>(bits), bmp.put()))) {
            winrt::com_ptr<IWICStream> stream;
            if (SUCCEEDED(factory->CreateStream(stream.put())) &&
                SUCCEEDED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE))) {
                winrt::com_ptr<IWICBitmapEncoder> enc;
                if (SUCCEEDED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, enc.put())) &&
                    SUCCEEDED(enc->Initialize(stream.get(), WICBitmapEncoderNoCache))) {
                    winrt::com_ptr<IWICBitmapFrameEncode> frame;
                    if (SUCCEEDED(enc->CreateNewFrame(frame.put(), nullptr)) &&
                        SUCCEEDED(frame->Initialize(nullptr)) &&
                        SUCCEEDED(frame->SetSize(static_cast<UINT>(dstW), static_cast<UINT>(dstH)))) {
                        WICPixelFormatGUID pf = GUID_WICPixelFormat32bppBGRA;
                        frame->SetPixelFormat(&pf);
                        if (SUCCEEDED(frame->WriteSource(bmp.get(), nullptr)) &&
                            SUCCEEDED(frame->Commit()) &&
                            SUCCEEDED(enc->Commit()))
                            ok = true;
                    }
                }
            }
        }
    }
    DeleteObject(dib);
    return ok;
}

void SendKeyChord(UINT modifiers, WORD vk)
{
    INPUT seq[24]{};
    int n = 0;
    auto push = [&](WORD key, bool up, bool ext = false) {
        if (n >= static_cast<int>(std::size(seq)))
            return;
        seq[n].type = INPUT_KEYBOARD;
        seq[n].ki.wVk = key;
        DWORD flags = 0;
        if (up)
            flags |= KEYEVENTF_KEYUP;
        if (ext)
            flags |= KEYEVENTF_EXTENDEDKEY;
        seq[n].ki.dwFlags = flags;
        ++n;
    };
    auto isHeld = [](int key) { return (GetAsyncKeyState(key) & 0x8000) != 0; };

    const bool ctrlHeld = isHeld(VK_LCONTROL) || isHeld(VK_RCONTROL);
    const bool altHeld = isHeld(VK_LMENU) || isHeld(VK_RMENU);
    const bool shiftHeld = isHeld(VK_LSHIFT) || isHeld(VK_RSHIFT);
    const bool winHeld = isHeld(VK_LWIN) || isHeld(VK_RWIN);

    // Temporarily release conflicting physical modifiers (e.g. Shift+BottomRight -> clean Win+D instead of Win+Shift+D).
    if ((modifiers & MOD_CONTROL) == 0) {
        if (isHeld(VK_LCONTROL)) push(VK_LCONTROL, true);
        if (isHeld(VK_RCONTROL)) push(VK_RCONTROL, true, true);
    }
    if ((modifiers & MOD_ALT) == 0) {
        if (isHeld(VK_LMENU)) push(VK_LMENU, true);
        if (isHeld(VK_RMENU)) push(VK_RMENU, true, true);
    }
    if ((modifiers & MOD_SHIFT) == 0) {
        if (isHeld(VK_LSHIFT)) push(VK_LSHIFT, true);
        if (isHeld(VK_RSHIFT)) push(VK_RSHIFT, true);
    }
    if ((modifiers & MOD_WIN) == 0) {
        if (isHeld(VK_LWIN)) push(VK_LWIN, true, true);
        if (isHeld(VK_RWIN)) push(VK_RWIN, true, true);
    }

    if ((modifiers & MOD_CONTROL) && !ctrlHeld) push(VK_CONTROL, false);
    if ((modifiers & MOD_ALT) && !altHeld) push(VK_MENU, false);
    if ((modifiers & MOD_SHIFT) && !shiftHeld) push(VK_SHIFT, false);
    if ((modifiers & MOD_WIN) && !winHeld) push(VK_LWIN, false, true);

    push(vk, false);
    push(vk, true);

    if (modifiers & MOD_WIN) push(VK_LWIN, true, true);
    if (modifiers & MOD_SHIFT) push(VK_SHIFT, true);
    if (modifiers & MOD_ALT) push(VK_MENU, true);
    if (modifiers & MOD_CONTROL) push(VK_CONTROL, true);
    if (n > 0)
        SendInput(static_cast<UINT>(n), seq, sizeof(INPUT));
}

void SendSingleVk(WORD vk)
{
    INPUT seq[2]{};
    seq[0].type = INPUT_KEYBOARD;
    seq[0].ki.wVk = vk;
    seq[1].type = INPUT_KEYBOARD;
    seq[1].ki.wVk = vk;
    seq[1].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(2, seq, sizeof(INPUT));
}

void SendMouseButtonClick(WORD btn)
{
    INPUT seq[2]{};
    seq[0].type = INPUT_MOUSE;
    seq[1].type = INPUT_MOUSE;
    if (btn == VK_RBUTTON) {
        seq[0].mi.dwFlags = MOUSEEVENTF_RIGHTDOWN;
        seq[1].mi.dwFlags = MOUSEEVENTF_RIGHTUP;
    } else if (btn == VK_MBUTTON) {
        seq[0].mi.dwFlags = MOUSEEVENTF_MIDDLEDOWN;
        seq[1].mi.dwFlags = MOUSEEVENTF_MIDDLEUP;
    } else {
        seq[0].mi.dwFlags = MOUSEEVENTF_XDOWN;
        seq[1].mi.dwFlags = MOUSEEVENTF_XUP;
        seq[0].mi.mouseData = btn == VK_XBUTTON2 ? XBUTTON2 : XBUTTON1;
        seq[1].mi.mouseData = seq[0].mi.mouseData;
    }
    SendInput(2, seq, sizeof(INPUT));
}

std::wstring ActionFriendlyName(std::wstring_view action)
{
    if (action == L"window_close") return Tr(L"Close window");
    if (action == L"window_min") return Tr(L"Minimize window");
    if (action == L"window_max_toggle") return Tr(L"Maximize / Restore");
    if (action == L"window_pin_toggle") return Tr(L"Pin always on top");
    if (action == L"window_edge_hide") return Tr(L"Edge hide window");
    if (action == L"window_restore_all") return Tr(L"Restore all edge windows");
    if (action == L"window_snap_left") return Tr(L"Snap left half");
    if (action == L"window_snap_right") return Tr(L"Snap right half");
    if (action == L"window_center") return Tr(L"Center window");
    if (action == L"window_next_monitor") return Tr(L"Move to next display");
    if (action == L"window_transparency_up") return Tr(L"Increase opacity");
    if (action == L"window_transparency_down") return Tr(L"Decrease opacity");
    if (action == L"desktop_show") return Tr(L"Show desktop");
    if (action == L"task_view") return Tr(L"Task view");
    if (action == L"desktop_prev") return Tr(L"Previous virtual desktop");
    if (action == L"desktop_next") return Tr(L"Next virtual desktop");
    if (action == L"media_play_pause") return Tr(L"Play / Pause media");
    if (action == L"media_next") return Tr(L"Next track");
    if (action == L"media_prev") return Tr(L"Previous track");
    if (action == L"volume_up") return Tr(L"Volume up");
    if (action == L"volume_down") return Tr(L"Volume down");
    if (action == L"volume_mute") return Tr(L"Mute / Unmute");
    if (action == L"screenshot_annotate") return Tr(L"Screenshot capture");
    if (action == L"screenshot_pin") return Tr(L"Quick pin screenshot");
    if (action == L"screenshot_ocr") return Tr(L"Quick OCR capture");
    if (action == L"screenshot_translate") return Tr(L"Quick translate screenshot");
    if (action == L"island_toggle") return Tr(L"Toggle Dynamic Island");
    if (action == L"clipboard_open") return Tr(L"Clipboard history");
    if (action == L"translate_open") return Tr(L"Quick translate");
    if (action == L"layout_save") return Tr(L"Save window layout");
    if (action == L"layout_restore_last") return Tr(L"Restore last layout");
    if (action == L"alt_tab") return Tr(L"Switch previous window");
    if (action == L"browser_back") return Tr(L"Back");
    if (action == L"browser_forward") return Tr(L"Forward");
    if (action == L"run_command") return Tr(L"Run command");
    if (action == L"send_keys") return Tr(L"Send shortcut");
    return {};
}

bool AltModifierMatches(const std::wstring& mode)
{
    const bool ctrl = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
    const bool alt = (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
    const bool shift = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
    if (mode == L"ctrl_alt") return ctrl && alt;
    if (mode == L"shift_alt") return shift && alt;
    if (mode == L"ctrl_shift") return ctrl && shift;
    return alt;
}

WORD ConfiguredGestureVk(const std::wstring& btn)
{
    if (btn == L"middle") return VK_MBUTTON;
    if (btn == L"x1") return VK_XBUTTON1;
    if (btn == L"x2") return VK_XBUTTON2;
    return VK_RBUTTON;
}

} // namespace

struct WindowEnhance::Impl {
    struct EdgeDockedWindow {
        HWND hwnd = nullptr;
        DockHideSide side = DockHideSide::None;
        RECT originalRect{};
        RECT hiddenRect{};
        RECT shownRect{};
        RECT workRect{};
        RECT animFrom{};
        RECT animTo{};
        ULONGLONG animStartMs = 0;
        bool animating = false;
        bool isHidden = false;
        ULONGLONG lastCursorInsideMs = 0;
        HWND hintHwnd = nullptr;
    };

    struct PinBadgeEntry {
        HWND targetHwnd = nullptr;
        HWND badgeHwnd = nullptr;
        bool hoverOnly = false;
        bool hovered = false;
        int lastX = LONG_MIN;
        int lastY = LONG_MIN;
        bool lastHovered = false;
        bool lastHoverOnly = false;
        bool painted = false;
        bool visible = false;
    };

    HINSTANCE instance = nullptr;
    HWND appHostHwnd = nullptr;
    Callbacks callbacks;
    Settings settings;
    WindowEnhanceConfig config;
    std::vector<RECT> occupiedAtriumRects;
    DWORD ownPid = GetCurrentProcessId();
    bool shutdown = false;

    HWND hostHwnd = nullptr;
    HWND trailHwnd = nullptr;
    HWND hotHintHwnd = nullptr;
    HWND hudHwnd = nullptr;
    std::wstring hudText;

    winrt::com_ptr<ID2D1Factory> d2dFactory;
    winrt::com_ptr<IDWriteFactory> dwFactory;
    HWINEVENTHOOK winEventHookMove = nullptr;
    HWINEVENTHOOK winEventHookFg = nullptr;
    HWINEVENTHOOK winEventHookDestroy = nullptr;

    // Hotkey registration state
    std::vector<int> registeredHotkeyIds;
    std::unique_ptr<SnapZonesOverlay> snapZones;
    bool stageEdgeDockSuppress = false;
    bool initialDockMovingCaptured = false;
    bool initialDockMoving = true;
    bool dockMovingSuppressed = false;
    bool appliedOnce = false;
    bool prevSuppressSystemSnap = false;

    // Alt-drag/resize state
    bool altDragging = false;
    HWND altDragHwnd = nullptr;
    POINT altDragStartCursor{};
    RECT altDragStartRect{};
    AltResizeAnchor altDragAnchor = AltResizeAnchor::Move;
    POINT altDragPendingCursor{};

    // Edge-hide state
    std::vector<EdgeDockedWindow> dockedWindows;
    bool normalDragActive = false;

    // Hot-zone rule/dwell state
    int activeZoneMonitorIdx = -1;
    int activeZoneIdx = -1;
    int activeRuleIdx = -1;
    int lastFiredRuleIdx = -1;
    ULONGLONG activeRuleMatchedMs = 0;
    bool activeRuleFired = false;
    RECT activeHotHintRect{};

    // Gesture capture state (guarded alongside low-level hook on UI thread)
    bool gestureCandidate = false;
    bool gestureActivated = false;
    WORD gestureVk = VK_RBUTTON;
    POINT gestureStartPt{};
    std::vector<POINT> gesturePoints;
    int virtX = 0, virtY = 0, virtW = 0, virtH = 0;
    bool trailShown = false;

    // Pushpin state
    std::vector<HWND> manuallyPinnedHwnds;
    std::vector<PinBadgeEntry> pinBadges;
    HWND hoverPinTarget = nullptr;
    POINT lastPinPollCursor{LONG_MIN, LONG_MIN};
    HWND lastPinFg = nullptr;
    uint8_t pinPollSkip = 0;

    // Cached connected display topology (invalidated every 3 s or on WM_DISPLAYCHANGE)
    mutable std::vector<DisplayInfo> cachedDisplays;
    mutable ULONGLONG displaysCachedMs = 0;

    const std::vector<DisplayInfo>& CachedDisplays() const
    {
        const ULONGLONG now = GetTickCount64();
        if (cachedDisplays.empty() || (now - displaysCachedMs) >= 3000ULL) {
            cachedDisplays = ConnectedDisplays();
            displaysCachedMs = now;
        }
        return cachedDisplays;
    }

    Impl(HINSTANCE inst, HWND host, Callbacks cb)
        : instance(inst), appHostHwnd(host), callbacks(std::move(cb))
    {
        config = LoadWindowEnhanceConfig();
        D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2dFactory.put());
        DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(dwFactory.put()));
        RegisterClasses();
        CreateWindows();
        snapZones = std::make_unique<SnapZonesOverlay>(inst, d2dFactory.get(), dwFactory.get());
        snapZones->SetLayouts(config.snapLayouts, settings.cwSnapZonesActiveLayoutId);
        InstallHooks();
    }

    ~Impl() { Shutdown(); }

    void RegisterClasses()
    {
        static bool done = false;
        if (done)
            return;
        auto reg = [&](const wchar_t* cls, WNDPROC proc, HCURSOR cur) {
            WNDCLASSEXW wc{sizeof(wc)};
            wc.hInstance = instance;
            wc.lpfnWndProc = proc;
            wc.lpszClassName = cls;
            wc.hCursor = cur;
            RegisterClassExW(&wc);
        };
        reg(kHostClass, HostWndProc, LoadCursorW(nullptr, IDC_ARROW));
        reg(kTrailClass, PassThroughProc, LoadCursorW(nullptr, IDC_ARROW));
        reg(kHintClass, PassThroughProc, LoadCursorW(nullptr, IDC_ARROW));
        reg(kHudClass, PassThroughProc, LoadCursorW(nullptr, IDC_ARROW));
        reg(kPinBadgeClass, PinBadgeWndProc, LoadCursorW(nullptr, IDC_HAND));
        done = true;
    }

    void CreateWindows()
    {
        hostHwnd = CreateWindowExW(0, kHostClass, L"Atrium WindowEnhance Host", WS_POPUP, 0, 0, 0, 0, HWND_MESSAGE, nullptr, instance, this);
        trailHwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE,
                                    kTrailClass, L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, instance, nullptr);
        hotHintHwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE,
                                      kHintClass, L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, instance, nullptr);
        hudHwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE,
                                  kHudClass, L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, instance, nullptr);
    }

    void InstallHooks()
    {
        winEventHookMove = SetWinEventHook(EVENT_SYSTEM_MOVESIZESTART, EVENT_SYSTEM_MOVESIZEEND, nullptr, WinEventProc, 0, 0,
                                           WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
        winEventHookFg = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, WinEventProc, 0, 0,
                                         WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
        winEventHookDestroy = SetWinEventHook(EVENT_OBJECT_DESTROY, EVENT_OBJECT_DESTROY, nullptr, WinEventProc, 0, 0,
                                              WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);

        std::lock_guard<std::mutex> lock(g_hookMutex);
        if (!g_mouseHook)
            g_mouseHook = SetWindowsHookExW(WH_MOUSE_LL, LowLevelMouseProc, instance, 0);
    }

    void SyncDockMoving()
    {
        const bool snapOverlay = snapZones && snapZones->IsOverlayActive();
        const bool wantSuppress = settings.cwSuppressSystemSnap || stageEdgeDockSuppress || snapOverlay;
        if (wantSuppress) {
            if (!initialDockMovingCaptured) {
                BOOL cur = TRUE;
                if (SystemParametersInfoW(SPI_GETDOCKMOVING, 0, &cur, 0))
                    initialDockMoving = (cur != FALSE);
                initialDockMovingCaptured = true;
            }
            if (!dockMovingSuppressed) {
                SystemParametersInfoW(SPI_SETDOCKMOVING, 0, reinterpret_cast<void*>(static_cast<uintptr_t>(FALSE)), 0);
                dockMovingSuppressed = true;
            }
        } else if (dockMovingSuppressed) {
            const BOOL restoreVal = initialDockMovingCaptured ? (initialDockMoving ? TRUE : FALSE) : TRUE;
            SystemParametersInfoW(SPI_SETDOCKMOVING, 0, reinterpret_cast<void*>(static_cast<uintptr_t>(restoreVal)), 0);
            dockMovingSuppressed = false;
        }
    }

    void Apply(const Settings& s)
    {
        if (shutdown)
            return;
        if (appliedOnce && prevSuppressSystemSnap && !s.cwSuppressSystemSnap)
            initialDockMoving = true;
        appliedOnce = true;
        prevSuppressSystemSnap = s.cwSuppressSystemSnap;
        settings = s;
        SyncHotkeys();
        SyncMouseHookState();
        if (snapZones) {
            snapZones->SetEnabled(settings.cwSnapZonesEnabled);
            snapZones->SetGapPx(settings.cwSnapZonesGapPx);
            snapZones->SetLayouts(config.snapLayouts, settings.cwSnapZonesActiveLayoutId);
        }
        SyncDockMoving();

        if (!settings.cwEnabled || !settings.cwEdgeHideEnabled)
            RestoreAllEdgeHidden();
        if (!settings.cwEnabled || !settings.cwPinTopEnabled || !settings.cwPinTopShowBadge)
            DestroyAllPinBadges();
        if (!settings.cwEnabled || !settings.cwHotCornersEnabled)
            HideHotHint();
        if (!settings.cwEnabled || !settings.cwGesturesEnabled)
            HideTrail();

        if (settings.cwEnabled && (settings.cwEdgeHideEnabled || settings.cwHotCornersEnabled || (settings.cwPinTopEnabled && settings.cwPinTopShowBadge)))
            SetTimer(hostHwnd, kTimerPoll, 40, nullptr);
        else if (hostHwnd)
            KillTimer(hostHwnd, kTimerPoll);
    }

    void SyncMouseHookState()
    {
        const bool needHook = settings.cwSnapZonesEnabled ||
            (settings.cwEnabled && (settings.cwAltDragEnabled || settings.cwGesturesEnabled || settings.cwHotCornersEnabled));
        std::lock_guard<std::mutex> lock(g_hookMutex);
        if (needHook && !g_mouseHook)
            g_mouseHook = SetWindowsHookExW(WH_MOUSE_LL, LowLevelMouseProc, instance, 0);
        else if (!needHook && g_mouseHook) {
            UnhookWindowsHookEx(g_mouseHook);
            g_mouseHook = nullptr;
        }
    }

    void UnregisterAllHotkeys()
    {
        if (!appHostHwnd) {
            registeredHotkeyIds.clear();
            return;
        }
        for (int id : registeredHotkeyIds)
            UnregisterHotKey(appHostHwnd, id);
        registeredHotkeyIds.clear();
    }

    void SyncHotkeys()
    {
        UnregisterAllHotkeys();
        if (!appHostHwnd || !settings.cwEnabled)
            return;

        auto reg = [&](int id, const std::wstring& str, bool enabled) {
            if (!enabled || str.empty())
                return;
            const ParsedHotkey hk = ParseHotkeyString(str);
            if (hk.valid && RegisterHotKey(appHostHwnd, id, hk.modifiers | MOD_NOREPEAT, hk.vk) != FALSE)
                registeredHotkeyIds.push_back(id);
        };

        reg(kHotkeyCwEdgeHide, settings.cwEdgeHideHotkey, settings.cwEdgeHideEnabled);
        reg(kHotkeyCwEdgeRestoreAll, settings.cwEdgeHideRestoreAllHotkey, settings.cwEdgeHideEnabled);
        reg(kHotkeyCwHotCornersToggle, settings.cwHotCornersToggleHotkey, true);
        reg(kHotkeyCwGesturesToggle, settings.cwGesturesToggleHotkey, true);
        reg(kHotkeyCwLayoutSave, settings.cwLayoutsSaveHotkey, settings.cwLayoutsEnabled);
        reg(kHotkeyCwLayoutRestoreLast, settings.cwLayoutsRestoreLastHotkey, settings.cwLayoutsEnabled);
        reg(kHotkeyCwPinTop, settings.cwPinTopHotkey, settings.cwPinTopEnabled);

        if (settings.cwLayoutsEnabled) {
            const size_t n = (std::min)(config.layouts.size(), static_cast<size_t>(kHotkeyCwLayoutMaxCount));
            for (size_t i = 0; i < n; ++i)
                reg(kHotkeyCwLayoutBase + static_cast<int>(i), config.layouts[i].hotkey, true);
        }
    }

    void Shutdown()
    {
        if (shutdown)
            return;
        shutdown = true;

        if (hostHwnd) {
            KillTimer(hostHwnd, kTimerPoll);
            KillTimer(hostHwnd, kTimerHudHide);
            KillTimer(hostHwnd, kTimerTrailFade);
            KillTimer(hostHwnd, kTimerEdgeAnim);
            KillTimer(hostHwnd, kTimerSnapPoll);
        }
        if (snapZones) {
            snapZones->Shutdown();
            snapZones.reset();
        }
        stageEdgeDockSuppress = false;
        settings.cwSuppressSystemSnap = false;
        SyncDockMoving();
        {
            std::lock_guard<std::mutex> lock(g_hookMutex);
            if (g_mouseHook) {
                UnhookWindowsHookEx(g_mouseHook);
                g_mouseHook = nullptr;
            }
        }
        if (winEventHookMove) { UnhookWinEvent(winEventHookMove); winEventHookMove = nullptr; }
        if (winEventHookFg) { UnhookWinEvent(winEventHookFg); winEventHookFg = nullptr; }
        if (winEventHookDestroy) { UnhookWinEvent(winEventHookDestroy); winEventHookDestroy = nullptr; }

        UnregisterAllHotkeys();
        RestoreAllEdgeHidden();
        DestroyAllPinBadges();
        HideTrail();
        HideHotHint();
        HideHud();

        for (HWND h : {trailHwnd, hotHintHwnd, hudHwnd, hostHwnd}) {
            if (h)
                DestroyWindow(h);
        }
        trailHwnd = hotHintHwnd = hudHwnd = hostHwnd = nullptr;
    }

    bool HandleHotkey(WPARAM hotkeyId)
    {
        if (shutdown || !settings.cwEnabled)
            return false;
        const int id = static_cast<int>(hotkeyId);
        if (id == kHotkeyCwEdgeHide && settings.cwEdgeHideEnabled) {
            ToggleEdgeHideForeground();
            return true;
        }
        if (id == kHotkeyCwEdgeRestoreAll && settings.cwEdgeHideEnabled) {
            RestoreAllEdgeHidden();
            ShowHud(Tr(L"All edge windows restored"));
            return true;
        }
        if (id == kHotkeyCwHotCornersToggle) {
            settings.cwHotCornersEnabled = !settings.cwHotCornersEnabled;
            Apply(settings);
            ShowHud(Tr(settings.cwHotCornersEnabled ? L"Hot corners: On" : L"Hot corners: Off"));
            return true;
        }
        if (id == kHotkeyCwGesturesToggle) {
            settings.cwGesturesEnabled = !settings.cwGesturesEnabled;
            Apply(settings);
            ShowHud(Tr(settings.cwGesturesEnabled ? L"Mouse gestures: On" : L"Mouse gestures: Off"));
            return true;
        }
        if (id == kHotkeyCwLayoutSave && settings.cwLayoutsEnabled) {
            CaptureLayoutSnapshot(L"", L"");
            ShowHud(Tr(L"Layout saved"));
            return true;
        }
        if (id == kHotkeyCwLayoutRestoreLast && settings.cwLayoutsEnabled) {
            if (!config.layouts.empty()) {
                std::wstring err;
                if (RestoreLayoutById(config.layouts.front().id, err))
                    ShowHud(Tr(L"Layout restored"));
            }
            return true;
        }
        if (id == kHotkeyCwPinTop && settings.cwPinTopEnabled) {
            TogglePinWindow(GetForegroundWindow());
            return true;
        }
        if (id >= kHotkeyCwLayoutBase && id < kHotkeyCwLayoutBase + kHotkeyCwLayoutMaxCount && settings.cwLayoutsEnabled) {
            const size_t idx = static_cast<size_t>(id - kHotkeyCwLayoutBase);
            if (idx < config.layouts.size()) {
                std::wstring err;
                if (RestoreLayoutById(config.layouts[idx].id, err))
                    ShowHud(config.layouts[idx].name);
            }
            return true;
        }
        return false;
    }

    // ---- HUD Pill ----
    void ShowHud(const std::wstring& text)
    {
        if (shutdown || text.empty() || !hudHwnd || !d2dFactory || !dwFactory)
            return;
        hudText = text;
        const int w = std::clamp(static_cast<int>(text.size() * 14 + 44), 140, 380);
        const int h = 38;
        const auto displays = ConnectedDisplays();
        RECT bounds{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
        for (const auto& d : displays) {
            if (d.primary) {
                bounds = d.work;
                break;
            }
        }
        const int x = bounds.left + (bounds.right - bounds.left - w) / 2;
        const int y = bounds.bottom - h - 76;

        LayeredD2dCanvas dc;
        if (dc.Begin(d2dFactory.get(), dwFactory.get(), w, h)) {
            winrt::com_ptr<ID2D1SolidColorBrush> bg, border, fg;
            dc.rt->CreateSolidColorBrush(D2D1::ColorF(0.08f, 0.10f, 0.14f, 0.90f), bg.put());
            dc.rt->CreateSolidColorBrush(D2D1::ColorF(0.22f, 0.74f, 0.97f, 0.65f), border.put());
            dc.rt->CreateSolidColorBrush(D2D1::ColorF(0.96f, 0.98f, 1.0f, 0.98f), fg.put());
            const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(D2D1::RectF(1.f, 1.f, static_cast<float>(w - 1), static_cast<float>(h - 1)), 18.f, 18.f);
            dc.rt->FillRoundedRectangle(rr, bg.get());
            dc.rt->DrawRoundedRectangle(rr, border.get(), 1.25f);

            winrt::com_ptr<IDWriteTextFormat> fmt;
            if (SUCCEEDED(dwFactory->CreateTextFormat(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL,
                                                      DWRITE_FONT_STRETCH_NORMAL, 13.f, L"", fmt.put()))) {
                fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
                fmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                dc.rt->DrawText(text.c_str(), static_cast<UINT32>(text.size()), fmt.get(),
                                D2D1::RectF(10.f, 2.f, static_cast<float>(w - 10), static_cast<float>(h - 2)), fg.get());
            }
            dc.End(hudHwnd, x, y);
            ShowWindow(hudHwnd, SW_SHOWNA);
            SetWindowPos(hudHwnd, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
        }
        SetTimer(hostHwnd, kTimerHudHide, 1350, nullptr);
    }

    void HideHud()
    {
        if (hostHwnd) KillTimer(hostHwnd, kTimerHudHide);
        if (hudHwnd) ShowWindow(hudHwnd, SW_HIDE);
    }

    // ---- Gesture Trail & HUD Overlay ----
    void UpdateTrailVisual()
    {
        if (shutdown || !settings.cwGesturesShowTrail || !gestureActivated || gesturePoints.size() < 2 || !trailHwnd || !d2dFactory || !dwFactory)
            return;

        virtX = GetSystemMetrics(SM_XVIRTUALSCREEN);
        virtY = GetSystemMetrics(SM_YVIRTUALSCREEN);
        virtW = (std::max)(1, GetSystemMetrics(SM_CXVIRTUALSCREEN));
        virtH = (std::max)(1, GetSystemMetrics(SM_CYVIRTUALSCREEN));

        LayeredD2dCanvas dc;
        if (!dc.Begin(d2dFactory.get(), dwFactory.get(), virtW, virtH))
            return;

        winrt::com_ptr<ID2D1SolidColorBrush> glowBrush, coreBrush, pillBg, pillBorder, pillInk;
        dc.rt->CreateSolidColorBrush(D2D1::ColorF(0.22f, 0.74f, 0.97f, 0.35f), glowBrush.put());
        dc.rt->CreateSolidColorBrush(D2D1::ColorF(0.38f, 0.85f, 1.0f, 0.96f), coreBrush.put());
        dc.rt->CreateSolidColorBrush(D2D1::ColorF(0.08f, 0.10f, 0.14f, 0.88f), pillBg.put());
        dc.rt->CreateSolidColorBrush(D2D1::ColorF(0.22f, 0.74f, 0.97f, 0.65f), pillBorder.put());
        dc.rt->CreateSolidColorBrush(D2D1::ColorF(0.96f, 0.98f, 1.0f, 0.98f), pillInk.put());

        winrt::com_ptr<ID2D1StrokeStyle> roundStroke;
        D2D1_STROKE_STYLE_PROPERTIES sp = D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
                                                                      D2D1_LINE_JOIN_ROUND);
        d2dFactory->CreateStrokeStyle(&sp, nullptr, 0, roundStroke.put());

        const size_t n = gesturePoints.size();
        for (size_t i = 1; i < n; ++i) {
            const D2D1_POINT_2F p0{static_cast<float>(gesturePoints[i - 1].x - virtX), static_cast<float>(gesturePoints[i - 1].y - virtY)};
            const D2D1_POINT_2F p1{static_cast<float>(gesturePoints[i].x - virtX), static_cast<float>(gesturePoints[i].y - virtY)};
            dc.rt->DrawLine(p0, p1, glowBrush.get(), 8.5f, roundStroke.get());
            dc.rt->DrawLine(p0, p1, coreBrush.get(), 3.2f, roundStroke.get());
        }

        // Live match badge near end point
        std::wstring pattern;
        const int matchIdx = MatchGestureBinding(config.gestures, gesturePoints, pattern);
        if (!pattern.empty()) {
            std::wstring label = pattern;
            if (matchIdx >= 0) {
                const auto& g = config.gestures[static_cast<size_t>(matchIdx)];
                const std::wstring act = !g.name.empty() ? g.name : ActionFriendlyName(g.action);
                if (!act.empty())
                    label += L" · " + act;
            }
            const float px = static_cast<float>(gesturePoints.back().x - virtX);
            const float py = static_cast<float>(gesturePoints.back().y - virtY);
            const float pw = std::clamp(static_cast<float>(label.size()) * 11.5f + 36.f, 92.f, 340.f);
            const float ph = 32.f;
            const float bx = std::clamp(px + 18.f, 8.f, (std::max)(8.f, static_cast<float>(virtW) - pw - 8.f));
            const float by = std::clamp(py - 44.f, 8.f, (std::max)(8.f, static_cast<float>(virtH) - ph - 8.f));
            const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(D2D1::RectF(bx, by, bx + pw, by + ph), 16.f, 16.f);
            dc.rt->FillRoundedRectangle(rr, pillBg.get());
            dc.rt->DrawRoundedRectangle(rr, pillBorder.get(), 1.2f);
            winrt::com_ptr<IDWriteTextFormat> fmt;
            if (SUCCEEDED(dwFactory->CreateTextFormat(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL,
                                                      DWRITE_FONT_STRETCH_NORMAL, 12.5f, L"", fmt.put()))) {
                fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
                fmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                dc.rt->DrawText(label.c_str(), static_cast<UINT32>(label.size()), fmt.get(),
                                D2D1::RectF(bx + 8.f, by + 1.f, bx + pw - 8.f, by + ph - 1.f), pillInk.get());
            }
        }

        dc.End(trailHwnd, virtX, virtY);
        if (!trailShown) {
            ShowWindow(trailHwnd, SW_SHOWNA);
            SetWindowPos(trailHwnd, HWND_TOPMOST, virtX, virtY, virtW, virtH, SWP_NOACTIVATE | SWP_SHOWWINDOW);
            trailShown = true;
        }
    }

    void HideTrail()
    {
        if (trailHwnd && trailShown) {
            ShowWindow(trailHwnd, SW_HIDE);
            trailShown = false;
        }
    }

    // ---- Hot-Zone Visual Hint ----
    void ShowHotHint(const RECT& r)
    {
        if (shutdown || !settings.cwHotCornersShowHint || !hotHintHwnd || !d2dFactory || !dwFactory)
            return;
        if (EqualRect(&r, &activeHotHintRect) && IsWindowVisible(hotHintHwnd))
            return;
        activeHotHintRect = r;
        const int w = (std::max)(4, static_cast<int>(r.right - r.left));
        const int h = (std::max)(4, static_cast<int>(r.bottom - r.top));
        LayeredD2dCanvas dc;
        if (dc.Begin(d2dFactory.get(), dwFactory.get(), w, h)) {
            winrt::com_ptr<ID2D1SolidColorBrush> fill;
            dc.rt->CreateSolidColorBrush(D2D1::ColorF(0.04f, 0.52f, 1.0f, 0.52f), fill.put());
            dc.rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(0.f, 0.f, static_cast<float>(w), static_cast<float>(h)), 4.f, 4.f), fill.get());
            dc.End(hotHintHwnd, r.left, r.top);
            SetWindowPos(hotHintHwnd, HWND_TOPMOST, r.left, r.top, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
        }
    }

    void HideHotHint()
    {
        SetRectEmpty(&activeHotHintRect);
        if (hotHintHwnd && IsWindowVisible(hotHintHwnd))
            ShowWindow(hotHintHwnd, SW_HIDE);
    }

    // ---- Unified Action Execution ----
    HWND ResolveActionTargetWindow() const
    {
        HWND fg = GetForegroundWindow();
        if (IsManageableAppWindow(fg, ownPid))
            return fg;
        POINT pt{};
        GetCursorPos(&pt);
        HWND under = GetAncestor(WindowFromPoint(pt), GA_ROOT);
        return IsManageableAppWindow(under, ownPid) ? under : nullptr;
    }

    void ExecuteAction(const std::wstring& action, const std::wstring& arg, HWND explicitTarget = nullptr)
    {
        if (shutdown || action.empty() || action == L"none")
            return;

        HWND target = explicitTarget ? explicitTarget : ResolveActionTargetWindow();

        if (action == L"window_close") {
            if (target) PostMessageW(target, WM_CLOSE, 0, 0);
        } else if (action == L"window_min") {
            if (target) ShowWindowAsync(target, SW_MINIMIZE);
        } else if (action == L"window_max_toggle") {
            if (target) ShowWindowAsync(target, IsZoomed(target) ? SW_RESTORE : SW_MAXIMIZE);
        } else if (action == L"window_pin_toggle") {
            if (target) TogglePinWindow(target);
        } else if (action == L"window_edge_hide") {
            if (target) ToggleEdgeHideWindow(target);
        } else if (action == L"window_restore_all") {
            RestoreAllEdgeHidden();
        } else if (action == L"window_snap_left" || action == L"window_snap_right" || action == L"window_center") {
            if (target) {
                if (IsZoomed(target)) ShowWindow(target, SW_RESTORE);
                HMONITOR mon = MonitorFromWindow(target, MONITOR_DEFAULTTONEAREST);
                MONITORINFO mi{sizeof(mi)};
                if (GetMonitorInfoW(mon, &mi)) {
                    const RECT& wk = mi.rcWork;
                    const int ww = wk.right - wk.left;
                    const int wh = wk.bottom - wk.top;
                    if (action == L"window_snap_left")
                        SetWindowPos(target, nullptr, wk.left, wk.top, ww / 2, wh, SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
                    else if (action == L"window_snap_right")
                        SetWindowPos(target, nullptr, wk.left + ww / 2, wk.top, ww - ww / 2, wh, SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
                    else {
                        const int cw = std::clamp((ww * 7) / 10, 480, ww);
                        const int ch = std::clamp((wh * 75) / 100, 360, wh);
                        SetWindowPos(target, nullptr, wk.left + (ww - cw) / 2, wk.top + (wh - ch) / 2, cw, ch,
                                     SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
                    }
                }
            }
        } else if (action == L"window_next_monitor") {
            if (target) {
                const auto displays = ConnectedDisplays();
                if (displays.size() > 1) {
                    HMONITOR cur = MonitorFromWindow(target, MONITOR_DEFAULTTONEAREST);
                    size_t idx = 0;
                    for (size_t i = 0; i < displays.size(); ++i) {
                        if (displays[i].monitor == cur) {
                            idx = (i + 1) % displays.size();
                            break;
                        }
                    }
                    const bool zoomed = IsZoomed(target) != FALSE;
                    if (zoomed) ShowWindow(target, SW_RESTORE);
                    RECT wr{};
                    GetWindowRect(target, &wr);
                    const int w = wr.right - wr.left;
                    const int h = wr.bottom - wr.top;
                    const RECT& dst = displays[idx].work;
                    const int nw = (std::min)(w, static_cast<int>(dst.right - dst.left));
                    const int nh = (std::min)(h, static_cast<int>(dst.bottom - dst.top));
                    const int nx = dst.left + (dst.right - dst.left - nw) / 2;
                    const int ny = dst.top + (dst.bottom - dst.top - nh) / 2;
                    SetWindowPos(target, nullptr, nx, ny, nw, nh, SWP_NOZORDER | SWP_NOACTIVATE);
                    if (zoomed) ShowWindow(target, SW_MAXIMIZE);
                }
            }
        } else if (action == L"window_transparency_up" || action == L"window_transparency_down") {
            if (target) {
                const LONG_PTR ex = GetWindowLongPtrW(target, GWL_EXSTYLE);
                BYTE curAlpha = 255;
                if (ex & WS_EX_LAYERED) {
                    DWORD flags = 0;
                    if (!GetLayeredWindowAttributes(target, nullptr, &curAlpha, &flags) || (flags & LWA_ALPHA) == 0)
                        curAlpha = 255;
                } else {
                    SetWindowLongPtrW(target, GWL_EXSTYLE, ex | WS_EX_LAYERED);
                }
                const int next = action == L"window_transparency_up"
                    ? (std::min)(255, static_cast<int>(curAlpha) + 25)
                    : (std::max)(90, static_cast<int>(curAlpha) - 25);
                if (next >= 255) {
                    SetLayeredWindowAttributes(target, 0, 255, LWA_ALPHA);
                    SetWindowLongPtrW(target, GWL_EXSTYLE, GetWindowLongPtrW(target, GWL_EXSTYLE) & ~WS_EX_LAYERED);
                } else {
                    SetLayeredWindowAttributes(target, 0, static_cast<BYTE>(next), LWA_ALPHA);
                }
            }
        } else if (action == L"desktop_show") {
            SendKeyChord(MOD_WIN, 'D');
        } else if (action == L"task_view") {
            SendKeyChord(MOD_WIN, VK_TAB);
        } else if (action == L"desktop_prev") {
            SendKeyChord(MOD_CONTROL | MOD_WIN, VK_LEFT);
        } else if (action == L"desktop_next") {
            SendKeyChord(MOD_CONTROL | MOD_WIN, VK_RIGHT);
        } else if (action == L"media_play_pause") {
            SendSingleVk(VK_MEDIA_PLAY_PAUSE);
        } else if (action == L"media_next") {
            SendSingleVk(VK_MEDIA_NEXT_TRACK);
        } else if (action == L"media_prev") {
            SendSingleVk(VK_MEDIA_PREV_TRACK);
        } else if (action == L"volume_up") {
            SendSingleVk(VK_VOLUME_UP);
        } else if (action == L"volume_down") {
            SendSingleVk(VK_VOLUME_DOWN);
        } else if (action == L"volume_mute") {
            SendSingleVk(VK_VOLUME_MUTE);
        } else if (action == L"screenshot_annotate") {
            if (callbacks.onScreenshotAnnotate) callbacks.onScreenshotAnnotate();
        } else if (action == L"screenshot_pin") {
            if (callbacks.onScreenshotPin) callbacks.onScreenshotPin();
        } else if (action == L"screenshot_ocr") {
            if (callbacks.onScreenshotOcr) callbacks.onScreenshotOcr();
        } else if (action == L"screenshot_translate") {
            if (callbacks.onScreenshotTranslate) callbacks.onScreenshotTranslate();
        } else if (action == L"island_toggle") {
            if (callbacks.onToggleIsland) callbacks.onToggleIsland();
        } else if (action == L"clipboard_open") {
            if (callbacks.onOpenClipboard) callbacks.onOpenClipboard();
        } else if (action == L"translate_open") {
            if (callbacks.onOpenTranslate) callbacks.onOpenTranslate();
        } else if (action == L"layout_save") {
            CaptureLayoutSnapshot(L"", L"");
            ShowHud(Tr(L"Layout saved"));
        } else if (action == L"layout_restore_last") {
            if (!config.layouts.empty()) {
                std::wstring err;
                if (RestoreLayoutById(config.layouts.front().id, err))
                    ShowHud(Tr(L"Layout restored"));
            }
        } else if (action == L"alt_tab") {
            SendKeyChord(MOD_ALT, VK_TAB);
        } else if (action == L"browser_back") {
            SendSingleVk(VK_BROWSER_BACK);
        } else if (action == L"browser_forward") {
            SendSingleVk(VK_BROWSER_FORWARD);
        } else if (action == L"run_command" && !arg.empty()) {
            ShellExecuteW(nullptr, L"open", arg.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        } else if (action == L"send_keys" && !arg.empty()) {
            const ParsedHotkey hk = ParseHotkeyString(arg);
            if (hk.valid)
                SendKeyChord(hk.modifiers, static_cast<WORD>(hk.vk));
        }
    }

    // ---- Edge Hiding ----
    EdgeDockedWindow* FindDocked(HWND hwnd)
    {
        for (auto& d : dockedWindows) {
            if (d.hwnd == hwnd)
                return &d;
        }
        return nullptr;
    }

    void StartWindowRectAnimation(EdgeDockedWindow& dw, const RECT& from, const RECT& to)
    {
        dw.animFrom = from;
        dw.animTo = to;
        dw.animStartMs = GetTickCount64();
        dw.animating = true;
        SetTimer(hostHwnd, kTimerEdgeAnim, 15, nullptr);
    }

    void OnEdgeAnimTimer()
    {
        if (shutdown || dockedWindows.empty()) {
            KillTimer(hostHwnd, kTimerEdgeAnim);
            return;
        }
        const ULONGLONG now = GetTickCount64();
        const double dur = static_cast<double>((std::max)(60, settings.cwEdgeHideSpeedMs));
        bool anyActive = false;
        for (auto& dw : dockedWindows) {
            if (!dw.animating)
                continue;
            if (!IsWindow(dw.hwnd)) {
                dw.animating = false;
                continue;
            }
            const double rawT = std::clamp(static_cast<double>(now - dw.animStartMs) / dur, 0.0, 1.0);
            const double e = 1.0 - std::pow(1.0 - rawT, 3.0);
            const RECT& f = dw.animFrom;
            const RECT& t = dw.animTo;
            const int l = f.left + static_cast<int>(std::lround(static_cast<double>(t.left - f.left) * e));
            const int tp = f.top + static_cast<int>(std::lround(static_cast<double>(t.top - f.top) * e));
            const int w = t.right - t.left;
            const int h = t.bottom - t.top;
            SetWindowPos(dw.hwnd, nullptr, l, tp, w, h, SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
            if (rawT >= 1.0) {
                dw.animating = false;
                if (dw.isHidden)
                    ShowEdgeDockedHint(dw);
            } else {
                anyActive = true;
            }
        }
        if (!anyActive)
            KillTimer(hostHwnd, kTimerEdgeAnim);
    }

    void ShowEdgeDockedHint(EdgeDockedWindow& dw)
    {
        if (!settings.cwEdgeHideShowHint || !dw.isHidden) {
            if (dw.hintHwnd) {
                DestroyWindow(dw.hintHwnd);
                dw.hintHwnd = nullptr;
            }
            return;
        }
        if (!dw.hintHwnd) {
            dw.hintHwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE,
                                          kHintClass, L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, instance, nullptr);
        }
        RECT r{};
        switch (dw.side) {
        case DockHideSide::Left:
            r = {dw.workRect.left, (std::max)(dw.workRect.top + 8, dw.hiddenRect.top + 20), dw.workRect.left + 5,
                 (std::min)(dw.workRect.bottom - 8, dw.hiddenRect.bottom - 20)};
            break;
        case DockHideSide::Right:
            r = {dw.workRect.right - 5, (std::max)(dw.workRect.top + 8, dw.hiddenRect.top + 20), dw.workRect.right,
                 (std::min)(dw.workRect.bottom - 8, dw.hiddenRect.bottom - 20)};
            break;
        case DockHideSide::Top:
            r = {(std::max)(dw.workRect.left + 8, dw.hiddenRect.left + 20), dw.workRect.top,
                 (std::min)(dw.workRect.right - 8, dw.hiddenRect.right - 20), dw.workRect.top + 5};
            break;
        case DockHideSide::Bottom:
            r = {(std::max)(dw.workRect.left + 8, dw.hiddenRect.left + 20), dw.workRect.bottom - 5,
                 (std::min)(dw.workRect.right - 8, dw.hiddenRect.right - 20), dw.workRect.bottom};
            break;
        default: return;
        }
        const int w = (std::max)(4, static_cast<int>(r.right - r.left));
        const int h = (std::max)(4, static_cast<int>(r.bottom - r.top));
        LayeredD2dCanvas dc;
        if (dc.Begin(d2dFactory.get(), dwFactory.get(), w, h)) {
            winrt::com_ptr<ID2D1SolidColorBrush> br;
            dc.rt->CreateSolidColorBrush(D2D1::ColorF(0.22f, 0.74f, 0.97f, 0.85f), br.put());
            dc.rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(0.f, 0.f, static_cast<float>(w), static_cast<float>(h)), 2.5f, 2.5f), br.get());
            dc.End(dw.hintHwnd, r.left, r.top);
            SetWindowPos(dw.hintHwnd, HWND_TOPMOST, r.left, r.top, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
        }
    }

    void DockEdgeWindow(HWND hwnd, DockHideSide side, const RECT& work)
    {
        if (!IsManageableAppWindow(hwnd, ownPid) || IsZoomed(hwnd))
            return;
        if (ProcessInExclusionList(WindowProcessLower(hwnd), settings.cwEdgeHideExclusions))
            return;

        RECT cur{};
        if (!GetWindowRect(hwnd, &cur))
            return;
        const RECT shown = ComputeEdgeHideWindowRect(cur, work, side, false, 4);
        const RECT hidden = ComputeEdgeHideWindowRect(cur, work, side, true, 4);

        if (EdgeDockedWindow* existing = FindDocked(hwnd)) {
            existing->side = side;
            existing->originalRect = cur;
            existing->workRect = work;
            existing->shownRect = shown;
            existing->hiddenRect = hidden;
            existing->isHidden = true;
            StartWindowRectAnimation(*existing, cur, hidden);
            return;
        }

        EdgeDockedWindow entry;
        entry.hwnd = hwnd;
        entry.side = side;
        entry.originalRect = cur;
        entry.workRect = work;
        entry.shownRect = shown;
        entry.hiddenRect = hidden;
        entry.isHidden = true;
        dockedWindows.push_back(entry);
        StartWindowRectAnimation(dockedWindows.back(), cur, hidden);
    }

    void ToggleEdgeHideWindow(HWND hwnd)
    {
        if (!hwnd)
            return;
        if (EdgeDockedWindow* dw = FindDocked(hwnd)) {
            if (dw->hintHwnd) {
                DestroyWindow(dw->hintHwnd);
                dw->hintHwnd = nullptr;
            }
            const RECT orig = dw->originalRect;
            dockedWindows.erase(dockedWindows.begin() + (dw - dockedWindows.data()));
            SetWindowPos(hwnd, nullptr, orig.left, orig.top, orig.right - orig.left, orig.bottom - orig.top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            ShowHud(Tr(L"Window undocked"));
            return;
        }
        if (!IsManageableAppWindow(hwnd, ownPid))
            return;
        HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi{sizeof(mi)};
        if (!GetMonitorInfoW(mon, &mi))
            return;
        RECT r{};
        GetWindowRect(hwnd, &r);
        const int dL = std::abs(r.left - mi.rcWork.left);
        const int dR = std::abs(mi.rcWork.right - r.right);
        const int dT = std::abs(r.top - mi.rcWork.top);
        const int dB = std::abs(mi.rcWork.bottom - r.bottom);
        DockHideSide best = DockHideSide::Right;
        int bestDist = INT_MAX;
        if (settings.cwEdgeHideLeft && dL < bestDist) { best = DockHideSide::Left; bestDist = dL; }
        if (settings.cwEdgeHideRight && dR < bestDist) { best = DockHideSide::Right; bestDist = dR; }
        if (settings.cwEdgeHideTop && dT < bestDist) { best = DockHideSide::Top; bestDist = dT; }
        if (settings.cwEdgeHideBottom && dB < bestDist) { best = DockHideSide::Bottom; }
        DockEdgeWindow(hwnd, best, mi.rcWork);
        ShowHud(Tr(L"Edge hidden"));
    }

    void ToggleEdgeHideForeground()
    {
        HWND fg = GetForegroundWindow();
        if (!FindDocked(fg) && !IsManageableAppWindow(fg, ownPid) && !dockedWindows.empty()) {
            RestoreAllEdgeHidden();
            return;
        }
        ToggleEdgeHideWindow(fg);
    }

    void RestoreAllEdgeHidden()
    {
        auto copy = std::move(dockedWindows);
        dockedWindows.clear();
        for (auto& dw : copy) {
            if (dw.hintHwnd) {
                DestroyWindow(dw.hintHwnd);
                dw.hintHwnd = nullptr;
            }
            if (IsWindow(dw.hwnd)) {
                SetWindowPos(dw.hwnd, nullptr, dw.originalRect.left, dw.originalRect.top,
                             dw.originalRect.right - dw.originalRect.left, dw.originalRect.bottom - dw.originalRect.top,
                             SWP_NOZORDER | SWP_NOACTIVATE);
            }
        }
    }

    void CheckMoveEndEdgeHide(HWND hwnd)
    {
        if (shutdown || !settings.cwEnabled || !settings.cwEdgeHideEnabled)
            return;
        if (!IsManageableAppWindow(hwnd, ownPid) || IsZoomed(hwnd))
            return;

        RECT wr{};
        if (!GetWindowRect(hwnd, &wr))
            return;
        if (EdgeDockedWindow* existing = FindDocked(hwnd)) {
            if (!existing->isHidden &&
                (std::abs(wr.left - existing->shownRect.left) > 28 || std::abs(wr.top - existing->shownRect.top) > 28)) {
                if (existing->hintHwnd) DestroyWindow(existing->hintHwnd);
                dockedWindows.erase(dockedWindows.begin() + (existing - dockedWindows.data()));
            }
            return;
        }

        HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi{sizeof(mi)};
        if (!GetMonitorInfoW(mon, &mi))
            return;
        const RECT& wk = mi.rcWork;
        const int ww = wk.right - wk.left;
        const int wh = wk.bottom - wk.top;
        if ((wr.right - wr.left) >= (ww * 92) / 100 && (wr.bottom - wr.top) >= (wh * 92) / 100)
            return;

        POINT cur{};
        GetCursorPos(&cur);
        for (const RECT& ar : occupiedAtriumRects) {
            if (PtInRect(&ar, cur))
                return;
        }

        DockHideSide side = DockHideSide::None;
        if (settings.cwEdgeHideLeft && wr.left <= wk.left + 8 && cur.x <= wk.left + 44)
            side = DockHideSide::Left;
        else if (settings.cwEdgeHideRight && wr.right >= wk.right - 8 && cur.x >= wk.right - 44)
            side = DockHideSide::Right;
        else if (settings.cwEdgeHideTop && wr.top <= wk.top + 8 && cur.y <= wk.top + 44)
            side = DockHideSide::Top;
        else if (settings.cwEdgeHideBottom && wr.bottom >= wk.bottom - 8 && cur.y >= wk.bottom - 44)
            side = DockHideSide::Bottom;

        if (side != DockHideSide::None)
            DockEdgeWindow(hwnd, side, wk);
    }

    // ---- Always-on-Top & Clickable Red Pushpin Badges ----
    bool IsTrackingPinnedWindow(HWND hwnd) const
    {
        if (!hwnd || !IsWindow(hwnd))
            return false;
        const bool topmost = (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
        if (!topmost)
            return false;
        return std::find(manuallyPinnedHwnds.begin(), manuallyPinnedHwnds.end(), hwnd) != manuallyPinnedHwnds.end();
    }

    void TogglePinWindow(HWND hwnd)
    {
        if (!IsManageableAppWindow(hwnd, ownPid))
            return;
        const bool currentlyTop = (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
        if (currentlyTop) {
            SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            std::erase(manuallyPinnedHwnds, hwnd);
            ShowHud(Tr(L"Unpinned"));
        } else {
            SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            if (std::find(manuallyPinnedHwnds.begin(), manuallyPinnedHwnds.end(), hwnd) == manuallyPinnedHwnds.end())
                manuallyPinnedHwnds.push_back(hwnd);
            ShowHud(Tr(L"Always on top"));
        }
        SyncPinBadges();
    }

    void UnpinAllWindows()
    {
        auto copy = std::move(manuallyPinnedHwnds);
        manuallyPinnedHwnds.clear();
        for (HWND h : copy) {
            if (IsWindow(h))
                SetWindowPos(h, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        }
        DestroyAllPinBadges();
    }

    void PaintPinBadge(PinBadgeEntry& entry)
    {
        if (!entry.badgeHwnd || !d2dFactory || !dwFactory)
            return;
        constexpr int kSize = 24;
        LayeredD2dCanvas dc;
        if (!dc.Begin(d2dFactory.get(), dwFactory.get(), kSize, kSize))
            return;
        const float alpha = entry.hoverOnly ? (entry.hovered ? 0.90f : 0.45f) : (entry.hovered ? 1.0f : 0.92f);
        winrt::com_ptr<ID2D1SolidColorBrush> circleBg, rim, pinInk;
        if (entry.hoverOnly) {
            dc.rt->CreateSolidColorBrush(D2D1::ColorF(0.12f, 0.14f, 0.20f, alpha), circleBg.put());
            dc.rt->CreateSolidColorBrush(D2D1::ColorF(0.94f, 0.27f, 0.27f, 0.9f), rim.put());
            dc.rt->CreateSolidColorBrush(D2D1::ColorF(0.98f, 0.45f, 0.45f, 0.95f), pinInk.put());
        } else {
            dc.rt->CreateSolidColorBrush(D2D1::ColorF(0.92f, 0.22f, 0.22f, alpha), circleBg.put());
            dc.rt->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.72f), rim.put());
            dc.rt->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.98f), pinInk.put());
        }
        dc.rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(12.f, 12.f), 10.5f, 10.5f), circleBg.get());
        dc.rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(12.f, 12.f), 10.5f, 10.5f), rim.get(), 1.2f);
        // Stylized pushpin needle + cap
        dc.rt->DrawLine(D2D1::Point2F(7.f, 17.f), D2D1::Point2F(12.f, 12.f), pinInk.get(), 1.8f);
        dc.rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(13.5f, 10.5f), 3.6f, 3.6f), pinInk.get());
        dc.rt->DrawLine(D2D1::Point2F(12.f, 6.5f), D2D1::Point2F(17.5f, 12.f), pinInk.get(), 2.0f);

        RECT br{};
        GetWindowRect(entry.badgeHwnd, &br);
        dc.End(entry.badgeHwnd, br.left, br.top);
    }

    void DestroyAllPinBadges()
    {
        for (auto& b : pinBadges) {
            if (b.badgeHwnd) {
                DestroyWindow(b.badgeHwnd);
                b.badgeHwnd = nullptr;
            }
        }
        pinBadges.clear();
    }

    void SyncPinBadges()
    {
        if (shutdown || !settings.cwEnabled || !settings.cwPinTopEnabled || !settings.cwPinTopShowBadge) {
            DestroyAllPinBadges();
            return;
        }

        // Prune destroyed or unpinned windows
        std::erase_if(manuallyPinnedHwnds, [&](HWND h) {
            return !IsWindow(h) || (GetWindowLongPtrW(h, GWL_EXSTYLE) & WS_EX_TOPMOST) == 0;
        });

        POINT cur{};
        GetCursorPos(&cur);
        HWND fg = GetForegroundWindow();
        hoverPinTarget = nullptr;
        if (IsManageableAppWindow(fg, ownPid) && !IsTrackingPinnedWindow(fg)) {
            RECT fgr{};
            if (GetWindowRect(fg, &fgr)) {
                const RECT hotTopLeft{fgr.left - 8, fgr.top - 10, fgr.left + 44, fgr.top + 36};
                if (PtInRect(&hotTopLeft, cur))
                    hoverPinTarget = fg;
            }
        }

        std::vector<std::pair<HWND, bool>> wanted;
        for (HWND h : manuallyPinnedHwnds) {
            if (IsManageableAppWindow(h, ownPid))
                wanted.emplace_back(h, false);
        }
        if (hoverPinTarget)
            wanted.emplace_back(hoverPinTarget, true);

        // Remove badges no longer wanted
        for (auto it = pinBadges.begin(); it != pinBadges.end();) {
            const bool keep = std::any_of(wanted.begin(), wanted.end(), [&](const auto& w) { return w.first == it->targetHwnd; });
            if (!keep) {
                if (it->badgeHwnd) DestroyWindow(it->badgeHwnd);
                it = pinBadges.erase(it);
            } else {
                ++it;
            }
        }

        for (const auto& [target, hoverOnly] : wanted) {
            auto it = std::find_if(pinBadges.begin(), pinBadges.end(), [&](const PinBadgeEntry& e) { return e.targetHwnd == target; });
            PinBadgeEntry* entry = nullptr;
            if (it == pinBadges.end()) {
                PinBadgeEntry nb;
                nb.targetHwnd = target;
                nb.hoverOnly = hoverOnly;
                nb.badgeHwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_NOACTIVATE,
                                               kPinBadgeClass, L"", WS_POPUP, 0, 0, 24, 24, nullptr, nullptr, instance, nullptr);
                if (!nb.badgeHwnd)
                    continue;
                SetWindowLongPtrW(nb.badgeHwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
                pinBadges.push_back(nb);
                entry = &pinBadges.back();
            } else {
                entry = &(*it);
                entry->hoverOnly = hoverOnly;
            }

            RECT wr{};
            if (!GetWindowRect(target, &wr))
                continue;
            HMONITOR mon = MonitorFromWindow(target, MONITOR_DEFAULTTONEAREST);
            MONITORINFO mi{sizeof(mi)};
            if (!GetMonitorInfoW(mon, &mi))
                continue;
            if (FullScreenInFront(mon)) {
                if (entry->visible) {
                    ShowWindow(entry->badgeHwnd, SW_HIDE);
                    entry->visible = false;
                }
                continue;
            }
            const int x = std::clamp(static_cast<int>(wr.left + 8), static_cast<int>(mi.rcMonitor.left + 2),
                                     static_cast<int>(mi.rcMonitor.right - 26));
            const int y = std::clamp(static_cast<int>(wr.top - 8), static_cast<int>(mi.rcMonitor.top + 2),
                                     static_cast<int>(mi.rcMonitor.bottom - 26));
            if (!entry->visible || x != entry->lastX || y != entry->lastY) {
                SetWindowPos(entry->badgeHwnd, HWND_TOPMOST, x, y, 24, 24, SWP_NOACTIVATE | SWP_SHOWWINDOW);
                entry->lastX = x;
                entry->lastY = y;
                entry->visible = true;
            }
            if (!entry->painted || entry->hoverOnly != entry->lastHoverOnly || entry->hovered != entry->lastHovered) {
                PaintPinBadge(*entry);
                entry->lastHoverOnly = entry->hoverOnly;
                entry->lastHovered = entry->hovered;
                entry->painted = true;
            }
        }
    }

    // ---- Layout Snapshots ----
    std::wstring ConfigJsonWithMonitors() const
    {
        WindowEnhanceConfig merged = config;
        const auto displays = ConnectedDisplays();
        for (const auto& d : displays) {
            const bool exists = std::any_of(merged.monitors.begin(), merged.monitors.end(),
                                            [&](const HotCornerMonitorConfig& m) { return m.deviceName == d.id; });
            if (!exists && !d.id.empty()) {
                HotCornerMonitorConfig mc = DefaultHotCornerMonitorConfig(d.id);
                // Seed from "default" template if present
                for (const auto& m : merged.monitors) {
                    if (m.deviceName == L"default" && m.zones.size() == 8) {
                        mc.zones = m.zones;
                        break;
                    }
                }
                merged.monitors.push_back(std::move(mc));
            }
        }
        return WindowEnhanceConfigToJson(merged);
    }

    bool SaveConfigJson(const std::wstring& jsonText, std::wstring& err)
    {
        WindowEnhanceConfig parsed;
        if (!WindowEnhanceConfigFromJson(jsonText, parsed)) {
            err = Tr(L"Invalid hot corners configuration");
            return false;
        }
        config = std::move(parsed);
        if (!SaveWindowEnhanceConfig(config)) {
            err = Tr(L"Failed to write hot corners configuration");
            return false;
        }
        if (snapZones)
            snapZones->SetLayouts(config.snapLayouts, settings.cwSnapZonesActiveLayoutId);
        SyncHotkeys();
        return true;
    }

    std::vector<RECT> CombinedOccupiedRects() const
    {
        std::vector<RECT> out = occupiedAtriumRects;
        if (callbacks.queryExtraOccupiedRects) {
            for (const RECT& r : callbacks.queryExtraOccupiedRects()) {
                if (r.right > r.left && r.bottom > r.top)
                    out.push_back(r);
            }
        }
        return out;
    }

    std::wstring CaptureLayoutSnapshot(const std::wstring& name, const std::wstring& hotkey)
    {
        WindowLayoutSnapshot snap;
        const auto nowSecs = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        snap.createdUtc = static_cast<int64_t>(nowSecs);
        snap.id = L"layout-" + std::to_wstring(nowSecs);
        snap.name = name.empty() ? (Tr(L"Layout") + std::wstring(L" ") + std::to_wstring(config.layouts.size() + 1)) : name;
        snap.hotkey = NormalizeHotkeyString(hotkey);

        const auto displays = ConnectedDisplays();
        auto deviceForMonitor = [&](HMONITOR mon) -> std::wstring {
            for (const auto& d : displays) {
                if (d.monitor == mon)
                    return d.id;
            }
            return {};
        };

        struct EnumCtx {
            DWORD ownPid;
            std::function<std::wstring(HMONITOR)> deviceOf;
            std::vector<LayoutWindowEntry>* entries;
        } ctx{ownPid, deviceForMonitor, &snap.entries};

        EnumWindows([](HWND h, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<EnumCtx*>(lp);
            if (!IsWindowVisible(h) || IsIconic(h) || IsCloakedWindow(h))
                return TRUE;
            DWORD pid = 0;
            GetWindowThreadProcessId(h, &pid);
            if (pid == 0 || pid == c->ownPid)
                return TRUE;
            const LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
            if ((ex & WS_EX_TOOLWINDOW) != 0 && (ex & WS_EX_APPWINDOW) == 0)
                return TRUE;
            const std::wstring cls = WindowClassName(h);
            if (cls == L"Progman" || cls == L"WorkerW" || cls == L"Shell_TrayWnd" || cls == L"Shell_SecondaryTrayWnd" ||
                cls == L"Windows.UI.Core.CoreWindow" || cls.rfind(L"Atrium.", 0) == 0)
                return TRUE;

            const std::wstring proc = WindowProcessLower(h);
            if (proc.empty())
                return TRUE;

            WINDOWPLACEMENT wp{sizeof(wp)};
            if (!GetWindowPlacement(h, &wp))
                return TRUE;
            RECT r = wp.rcNormalPosition;
            if (wp.showCmd != SW_SHOWMAXIMIZED)
                GetWindowRect(h, &r);
            if ((r.right - r.left) < 80 || (r.bottom - r.top) < 50)
                return TRUE;

            LayoutWindowEntry we;
            we.processName = proc;
            we.titleHint = WindowTitle(h);
            we.monitorDevice = c->deviceOf(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST));
            we.rect = r;
            we.showCmd = wp.showCmd == SW_SHOWMAXIMIZED ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL;
            we.topmost = (ex & WS_EX_TOPMOST) != 0;
            c->entries->push_back(std::move(we));
            return TRUE;
        }, reinterpret_cast<LPARAM>(&ctx));

        RECT primaryBounds{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
        for (const auto& d : displays) {
            if (d.primary) {
                primaryBounds = d.bounds;
                break;
            }
        }
        const std::wstring thumb = WindowEnhanceLayoutsDir() + L"\\" + snap.id + L".png";
        if (CaptureMonitorThumbnailPng(thumb, primaryBounds))
            snap.thumbnailPath = thumb;

        config.layouts.insert(config.layouts.begin(), std::move(snap));
        if (config.layouts.size() > static_cast<size_t>(kHotkeyCwLayoutMaxCount))
            config.layouts.resize(kHotkeyCwLayoutMaxCount);
        SaveWindowEnhanceConfig(config);
        SyncHotkeys();
        return ConfigJsonWithMonitors();
    }

    bool RestoreLayoutById(const std::wstring& id, std::wstring& err)
    {
        auto it = std::find_if(config.layouts.begin(), config.layouts.end(), [&](const WindowLayoutSnapshot& s) { return s.id == id; });
        if (it == config.layouts.end()) {
            err = Tr(L"Layout snapshot not found");
            return false;
        }
        const WindowLayoutSnapshot& snap = *it;

        struct LiveWin {
            HWND hwnd = nullptr;
            std::wstring proc;
            std::wstring title;
            bool used = false;
        };
        std::vector<LiveWin> live;
        EnumWindows([](HWND h, LPARAM lp) -> BOOL {
            auto* list = reinterpret_cast<std::vector<LiveWin>*>(lp);
            auto* self = g_enhanceSingleton ? g_enhanceSingleton->impl_.get() : nullptr;
            const DWORD pidSkip = self ? self->ownPid : GetCurrentProcessId();
            if (!IsWindowVisible(h) || IsCloakedWindow(h))
                return TRUE;
            DWORD pid = 0;
            GetWindowThreadProcessId(h, &pid);
            if (pid == 0 || pid == pidSkip)
                return TRUE;
            const LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
            if ((ex & WS_EX_TOOLWINDOW) != 0 && (ex & WS_EX_APPWINDOW) == 0)
                return TRUE;
            const std::wstring cls = WindowClassName(h);
            if (cls == L"Progman" || cls == L"WorkerW" || cls == L"Shell_TrayWnd" || cls == L"Shell_SecondaryTrayWnd" ||
                cls.rfind(L"Atrium.", 0) == 0)
                return TRUE;
            const std::wstring proc = WindowProcessLower(h);
            if (!proc.empty())
                list->push_back({h, proc, WindowTitle(h), false});
            return TRUE;
        }, reinterpret_cast<LPARAM>(&live));

        int restoredCount = 0;
        for (const auto& entry : snap.entries) {
            LiveWin* best = nullptr;
            int bestScore = -1;
            for (auto& lw : live) {
                if (lw.used || lw.proc != entry.processName)
                    continue;
                int score = 10;
                if (!entry.titleHint.empty() && !lw.title.empty()) {
                    if (lw.title == entry.titleHint) score = 100;
                    else if (lw.title.find(entry.titleHint) != std::wstring::npos || entry.titleHint.find(lw.title) != std::wstring::npos)
                        score = 60;
                }
                if (score > bestScore) {
                    bestScore = score;
                    best = &lw;
                }
            }
            if (!best)
                continue;
            best->used = true;

            if (IsIconic(best->hwnd) || IsZoomed(best->hwnd))
                ShowWindow(best->hwnd, SW_RESTORE);
            SetWindowPos(best->hwnd, entry.topmost ? HWND_TOPMOST : HWND_NOTOPMOST,
                         entry.rect.left, entry.rect.top,
                         entry.rect.right - entry.rect.left, entry.rect.bottom - entry.rect.top,
                         SWP_NOACTIVATE);
            if (entry.showCmd == SW_SHOWMAXIMIZED)
                ShowWindow(best->hwnd, SW_MAXIMIZE);
            ++restoredCount;
        }
        if (restoredCount == 0 && !snap.entries.empty()) {
            err = Tr(L"No matching open windows found for this layout");
            return false;
        }
        return true;
    }

    bool DeleteLayoutById(const std::wstring& id)
    {
        const size_t before = config.layouts.size();
        std::erase_if(config.layouts, [&](const WindowLayoutSnapshot& s) { return s.id == id; });
        if (config.layouts.size() == before)
            return false;
        SaveWindowEnhanceConfig(config);
        SyncHotkeys();
        return true;
    }

    // ---- Poll Tick (Edge Hide Hover + Hot Corners + Pushpin Hover) ----
    void OnPollTimer()
    {
        if (shutdown || !settings.cwEnabled)
            return;
        POINT cur{};
        GetCursorPos(&cur);
        const ULONGLONG now = GetTickCount64();

        // 1. Edge-hidden windows slide out on hover & retract after mouse leaves
        if (settings.cwEdgeHideEnabled && !dockedWindows.empty()) {
            for (auto it = dockedWindows.begin(); it != dockedWindows.end();) {
                if (!IsWindow(it->hwnd) || IsIconic(it->hwnd)) {
                    if (it->hintHwnd) DestroyWindow(it->hintHwnd);
                    it = dockedWindows.erase(it);
                    continue;
                }
                RECT activeRect = it->isHidden ? it->hiddenRect : it->shownRect;
                InflateRect(&activeRect, 10, 10);
                const bool inside = PtInRect(&activeRect, cur) != FALSE;
                if (inside) {
                    it->lastCursorInsideMs = now;
                    if (it->isHidden) {
                        if (it->hintHwnd) ShowWindow(it->hintHwnd, SW_HIDE);
                        it->isHidden = false;
                        RECT curWr{};
                        GetWindowRect(it->hwnd, &curWr);
                        StartWindowRectAnimation(*it, curWr, it->shownRect);
                        SetWindowPos(it->hwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
                    }
                } else if (!it->isHidden && !it->animating && (now - it->lastCursorInsideMs) >= 260 && !altDragging) {
                    it->isHidden = true;
                    RECT curWr{};
                    GetWindowRect(it->hwnd, &curWr);
                    StartWindowRectAnimation(*it, curWr, it->hiddenRect);
                }
                ++it;
            }
        }

        // 2. Hot Corners & Display Edges rules (modifier/key + zone -> action) + hover dwell + glow hint
        if (settings.cwHotCornersEnabled) {
            const auto& displays = CachedDisplays();
            int hitMonIdx = -1;
            int hitZoneIdx = -1;
            HotZoneHit hit{};
            const HotZoneSlotConfig* slot = nullptr;
            for (size_t i = 0; i < displays.size(); ++i) {
                const auto& d = displays[i];
                if (!PtInRect(&d.bounds, cur))
                    continue;
                hit = HotZoneHitTest(cur, d.bounds, settings.cwHotCornersSizePx, occupiedAtriumRects);
                if (hit.hit && !hit.blockedByAtrium && !FullScreenInFront(d.monitor)) {
                    const HotCornerMonitorConfig* mc = nullptr;
                    for (const auto& m : config.monitors) {
                        if (m.deviceName == d.id) {
                            mc = &m;
                            break;
                        }
                    }
                    if (!mc) {
                        for (const auto& m : config.monitors) {
                            if (m.deviceName == L"default") {
                                mc = &m;
                                break;
                            }
                        }
                    }
                    if (mc && hit.zoneIndex >= 0 && hit.zoneIndex < static_cast<int>(mc->zones.size())) {
                        slot = &mc->zones[static_cast<size_t>(hit.zoneIndex)];
                        const bool hasAnyAction = (!slot->rules.empty() || slot->hoverAction != L"none" ||
                                                   slot->clickAction != L"none" || slot->wheelUpAction != L"none" ||
                                                   slot->wheelDownAction != L"none");
                        if (hasAnyAction) {
                            hitMonIdx = static_cast<int>(i);
                            hitZoneIdx = hit.zoneIndex;
                        }
                    }
                }
                break;
            }

            if (hitZoneIdx >= 0 && slot) {
                ShowHotHint(hit.zoneRect);
                UINT heldMods = 0;
                if ((GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0) heldMods |= MOD_CONTROL;
                if ((GetAsyncKeyState(VK_MENU) & 0x8000) != 0) heldMods |= MOD_ALT;
                if ((GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0) heldMods |= MOD_SHIFT;
                if (((GetAsyncKeyState(VK_LWIN) & 0x8000) != 0) || ((GetAsyncKeyState(VK_RWIN) & 0x8000) != 0))
                    heldMods |= MOD_WIN;

                int matchedRuleIdx = -1;
                int bestSpecificity = -1;
                ParsedTriggerKey matchedKey{};
                for (int rIdx = 0; rIdx < static_cast<int>(slot->rules.size()); ++rIdx) {
                    const auto& r = slot->rules[static_cast<size_t>(rIdx)];
                    if (r.action.empty() || r.action == L"none")
                        continue;
                    const ParsedTriggerKey parsed = ParseTriggerKeyString(r.triggerKey);
                    const bool vkDown = (parsed.vk != 0) ? ((GetAsyncKeyState(static_cast<int>(parsed.vk)) & 0x8000) != 0) : true;
                    if (!TriggerKeyMatchesState(parsed, heldMods, vkDown))
                        continue;
                    const int specificity = (parsed.vk != 0 ? 2 : 0) + (parsed.modifiers != 0 ? 1 : 0);
                    if (specificity > bestSpecificity) {
                        bestSpecificity = specificity;
                        matchedRuleIdx = rIdx;
                        matchedKey = parsed;
                    }
                }

                if (activeZoneMonitorIdx != hitMonIdx || activeZoneIdx != hitZoneIdx) {
                    activeZoneMonitorIdx = hitMonIdx;
                    activeZoneIdx = hitZoneIdx;
                    activeRuleIdx = matchedRuleIdx;
                    lastFiredRuleIdx = -1;
                    activeRuleMatchedMs = now;
                    activeRuleFired = false;
                } else if (activeRuleIdx != matchedRuleIdx) {
                    activeRuleIdx = matchedRuleIdx;
                    activeRuleMatchedMs = now;
                    activeRuleFired = false;
                } else if (matchedRuleIdx >= 0 && !activeRuleFired && matchedRuleIdx != lastFiredRuleIdx) {
                    const ULONGLONG requiredMs = matchedKey.IsEmpty() ? static_cast<ULONGLONG>(settings.cwHotCornersDelayMs) : 30ULL;
                    if ((now - activeRuleMatchedMs) >= requiredMs) {
                        activeRuleFired = true;
                        lastFiredRuleIdx = matchedRuleIdx;
                        const auto& rule = slot->rules[static_cast<size_t>(matchedRuleIdx)];
                        ExecuteAction(rule.action, rule.arg);
                    }
                }
            } else {
                activeZoneMonitorIdx = -1;
                activeZoneIdx = -1;
                activeRuleIdx = -1;
                lastFiredRuleIdx = -1;
                activeRuleMatchedMs = 0;
                activeRuleFired = false;
                HideHotHint();
            }
        } else {
            activeZoneMonitorIdx = -1;
            activeZoneIdx = -1;
            activeRuleIdx = -1;
            lastFiredRuleIdx = -1;
            activeRuleMatchedMs = 0;
            activeRuleFired = false;
            HideHotHint();
        }

        // 3. Pushpin badges tracking
        if (settings.cwPinTopEnabled && settings.cwPinTopShowBadge) {
            const HWND fg = GetForegroundWindow();
            const bool activePins = !manuallyPinnedHwnds.empty() || !pinBadges.empty();
            const bool movedOrSwitched = cur.x != lastPinPollCursor.x || cur.y != lastPinPollCursor.y || fg != lastPinFg;
            if (activePins || movedOrSwitched || ++pinPollSkip >= 4) {
                lastPinPollCursor = cur;
                lastPinFg = fg;
                pinPollSkip = 0;
                SyncPinBadges();
            }
        }
    }

    const HotZoneSlotConfig* CurrentCursorZoneSlot(POINT pt, int& outZoneIdx) const
    {
        const auto& displays = CachedDisplays();
        for (const auto& d : displays) {
            if (!PtInRect(&d.bounds, pt))
                continue;
            if (FullScreenInFront(d.monitor))
                return nullptr;
            const HotZoneHit hit = HotZoneHitTest(pt, d.bounds, settings.cwHotCornersSizePx, occupiedAtriumRects);
            if (!hit.hit || hit.blockedByAtrium)
                return nullptr;
            const HotCornerMonitorConfig* mc = nullptr;
            for (const auto& m : config.monitors) {
                if (m.deviceName == d.id) { mc = &m; break; }
            }
            if (!mc) {
                for (const auto& m : config.monitors) {
                    if (m.deviceName == L"default") { mc = &m; break; }
                }
            }
            if (!mc || hit.zoneIndex < 0 || hit.zoneIndex >= static_cast<int>(mc->zones.size()))
                return nullptr;
            outZoneIdx = hit.zoneIndex;
            return &mc->zones[static_cast<size_t>(hit.zoneIndex)];
        }
        return nullptr;
    }

    bool PointInOccupiedAtrium(POINT pt) const
    {
        for (const RECT& r : occupiedAtriumRects) {
            if (PtInRect(&r, pt))
                return true;
        }
        return false;
    }

    // ---- Low-Level Mouse Hook (runs on UI thread; never blocks) ----
    LRESULT OnMouseHook(int code, WPARAM wParam, const MSLLHOOKSTRUCT* ms)
    {
        if (code < 0 || !ms || shutdown)
            return CallNextHookEx(g_mouseHook, code, wParam, reinterpret_cast<LPARAM>(ms));
        if ((ms->flags & LLMHF_INJECTED) != 0)
            return CallNextHookEx(g_mouseHook, code, wParam, reinterpret_cast<LPARAM>(ms));

        if (wParam == WM_MOUSEWHEEL && snapZones && snapZones->IsOverlayActive()) {
            const short delta = static_cast<short>(HIWORD(ms->mouseData));
            PostMessageW(hostHwnd, kMsgSnapWheel, static_cast<WPARAM>(delta > 0 ? -1 : 1), 0);
            return 1;
        }

        if (!settings.cwEnabled)
            return CallNextHookEx(g_mouseHook, code, wParam, reinterpret_cast<LPARAM>(ms));

        const POINT pt = ms->pt;

        // A. Modifier Drag / Resize Anywhere (Alt+Left Move / Alt+Right Resize)
        if (settings.cwAltDragEnabled && !altDragging &&
            (wParam == WM_LBUTTONDOWN || wParam == WM_RBUTTONDOWN) &&
            AltModifierMatches(settings.cwAltDragModifier) && !PointInOccupiedAtrium(pt)) {
            HWND target = GetAncestor(WindowFromPoint(pt), GA_ROOT);
            if (IsManageableAppWindow(target, ownPid) && !IsZoomed(target) &&
                !ProcessInExclusionList(WindowProcessLower(target), settings.cwAltDragExclusions)) {
                RECT wr{};
                if (GetWindowRect(target, &wr)) {
                    altDragging = true;
                    altDragHwnd = target;
                    altDragStartCursor = pt;
                    altDragStartRect = wr;
                    altDragPendingCursor = pt;
                    altDragAnchor = (wParam == WM_LBUTTONDOWN) ? AltResizeAnchor::Move : PickAltResizeAnchor(wr, pt);
                    return 1;
                }
            }
        }

        if (altDragging) {
            if (wParam == WM_MOUSEMOVE) {
                altDragPendingCursor = pt;
                PostMessageW(hostHwnd, kMsgAltDragUpdate, 0, 0);
            } else if ((altDragAnchor == AltResizeAnchor::Move && wParam == WM_LBUTTONUP) ||
                       (altDragAnchor != AltResizeAnchor::Move && wParam == WM_RBUTTONUP)) {
                altDragging = false;
                altDragHwnd = nullptr;
                return 1;
            }
        }

        // B. Hot Zone Left-Click or Wheel
        if (settings.cwHotCornersEnabled && (wParam == WM_LBUTTONDOWN || wParam == WM_MOUSEWHEEL)) {
            int zIdx = -1;
            if (const HotZoneSlotConfig* slot = CurrentCursorZoneSlot(pt, zIdx)) {
                if (wParam == WM_LBUTTONDOWN && slot->clickAction != L"none") {
                    PostMessageW(hostHwnd, kMsgZoneClick, static_cast<WPARAM>(pt.x), static_cast<LPARAM>(pt.y));
                    return 1;
                }
                if (wParam == WM_MOUSEWHEEL) {
                    const short delta = static_cast<short>(HIWORD(ms->mouseData));
                    const bool hasWheel = delta > 0 ? (slot->wheelUpAction != L"none") : (slot->wheelDownAction != L"none");
                    if (hasWheel) {
                        PostMessageW(hostHwnd, kMsgZoneWheel, static_cast<WPARAM>(delta > 0 ? 1 : 0), MAKELPARAM(pt.x, pt.y));
                        return 1;
                    }
                }
            }
        }

        // C. Global One-Stroke Mouse Gestures
        if (settings.cwGesturesEnabled) {
            const WORD cfgVk = ConfiguredGestureVk(settings.cwGesturesButton);
            const bool isDown =
                (cfgVk == VK_RBUTTON && wParam == WM_RBUTTONDOWN) ||
                (cfgVk == VK_MBUTTON && wParam == WM_MBUTTONDOWN) ||
                (wParam == WM_XBUTTONDOWN && ((HIWORD(ms->mouseData) == XBUTTON1 && cfgVk == VK_XBUTTON1) ||
                                               (HIWORD(ms->mouseData) == XBUTTON2 && cfgVk == VK_XBUTTON2)));
            const bool isUp =
                (cfgVk == VK_RBUTTON && wParam == WM_RBUTTONUP) ||
                (cfgVk == VK_MBUTTON && wParam == WM_MBUTTONUP) ||
                (wParam == WM_XBUTTONUP && ((HIWORD(ms->mouseData) == XBUTTON1 && cfgVk == VK_XBUTTON1) ||
                                             (HIWORD(ms->mouseData) == XBUTTON2 && cfgVk == VK_XBUTTON2)));

            if (isDown && !gestureCandidate && !PointInOccupiedAtrium(pt)) {
                HWND under = GetAncestor(WindowFromPoint(pt), GA_ROOT);
                HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
                const std::wstring proc = under ? WindowProcessLower(under) : std::wstring{};
                if (!FullScreenInFront(mon) && !ProcessInExclusionList(proc, settings.cwGesturesExclusions)) {
                    gestureCandidate = true;
                    gestureActivated = false;
                    gestureVk = cfgVk;
                    gestureStartPt = pt;
                    gesturePoints.clear();
                    gesturePoints.push_back(pt);
                    return 1;
                }
            } else if (gestureCandidate && wParam == WM_MOUSEMOVE) {
                const int dx = pt.x - gestureStartPt.x;
                const int dy = pt.y - gestureStartPt.y;
                if (!gestureActivated && (dx * dx + dy * dy) >= (14 * 14))
                    gestureActivated = true;
                if (gestureActivated) {
                    const POINT& last = gesturePoints.back();
                    if ((pt.x - last.x) * (pt.x - last.x) + (pt.y - last.y) * (pt.y - last.y) >= 16)
                        gesturePoints.push_back(pt);
                    PostMessageW(hostHwnd, kMsgHookAction, static_cast<WPARAM>(HookTask::UpdateTrail), 0);
                }
            } else if (gestureCandidate && isUp) {
                const bool wasActivated = gestureActivated;
                const WORD replayVk = gestureVk;
                gestureCandidate = false;
                gestureActivated = false;
                if (wasActivated) {
                    PostMessageW(hostHwnd, kMsgHookAction, static_cast<WPARAM>(HookTask::ExecuteGesture), 0);
                } else {
                    gesturePoints.clear();
                    PostMessageW(hostHwnd, kMsgReplayClick, static_cast<WPARAM>(replayVk), 0);
                }
                return 1;
            }
        }

        return CallNextHookEx(g_mouseHook, code, wParam, reinterpret_cast<LPARAM>(ms));
    }

    static LRESULT CALLBACK LowLevelMouseProc(int code, WPARAM wParam, LPARAM lParam)
    {
        if (g_enhanceSingleton && g_enhanceSingleton->impl_)
            return g_enhanceSingleton->impl_->OnMouseHook(code, wParam, reinterpret_cast<const MSLLHOOKSTRUCT*>(lParam));
        return CallNextHookEx(g_mouseHook, code, wParam, lParam);
    }

    static LRESULT CALLBACK PassThroughProc(HWND h, UINT m, WPARAM w, LPARAM l)
    {
        if (m == WM_MOUSEACTIVATE)
            return MA_NOACTIVATE;
        return DefWindowProcW(h, m, w, l);
    }

    static LRESULT CALLBACK PinBadgeWndProc(HWND h, UINT m, WPARAM w, LPARAM l)
    {
        auto* self = reinterpret_cast<Impl*>(GetWindowLongPtrW(h, GWLP_USERDATA));
        if (m == WM_MOUSEACTIVATE)
            return MA_NOACTIVATE;
        if (self) {
            for (auto& b : self->pinBadges) {
                if (b.badgeHwnd != h)
                    continue;
                if (m == WM_MOUSEMOVE) {
                    if (!b.hovered) {
                        b.hovered = true;
                        TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, h, 0};
                        TrackMouseEvent(&tme);
                        self->PaintPinBadge(b);
                    }
                    return 0;
                }
                if (m == WM_MOUSELEAVE) {
                    b.hovered = false;
                    self->PaintPinBadge(b);
                    return 0;
                }
                if (m == WM_LBUTTONUP) {
                    self->TogglePinWindow(b.targetHwnd);
                    return 0;
                }
                break;
            }
        }
        return DefWindowProcW(h, m, w, l);
    }

    static void CALLBACK WinEventProc(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG idObject, LONG, DWORD, DWORD)
    {
        if (!g_enhanceSingleton || !g_enhanceSingleton->impl_ || idObject != OBJID_WINDOW || !hwnd)
            return;
        auto* self = g_enhanceSingleton->impl_.get();
        if (self->shutdown)
            return;
        if (event == EVENT_SYSTEM_MOVESIZESTART) {
            if (self->settings.cwSnapZonesEnabled)
                PostMessageW(self->hostHwnd, kMsgMoveStartSnap, reinterpret_cast<WPARAM>(hwnd), 0);
        } else if (event == EVENT_SYSTEM_MOVESIZEEND) {
            PostMessageW(self->hostHwnd, kMsgMoveEndCheck, reinterpret_cast<WPARAM>(hwnd), 0);
        } else if (event == EVENT_SYSTEM_FOREGROUND || event == EVENT_OBJECT_DESTROY) {
            PostMessageW(self->hostHwnd, kMsgPinCheck, 0, 0);
        }
    }

    static LRESULT CALLBACK HostWndProc(HWND hwnd, UINT m, WPARAM w, LPARAM l)
    {
        auto* self = reinterpret_cast<Impl*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (m == WM_NCCREATE) {
            self = static_cast<Impl*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        if (!self || self->shutdown)
            return DefWindowProcW(hwnd, m, w, l);

        switch (m) {
        case WM_TIMER:
            if (w == kTimerPoll) {
                self->OnPollTimer();
                return 0;
            }
            if (w == kTimerHudHide) {
                self->HideHud();
                return 0;
            }
            if (w == kTimerTrailFade) {
                KillTimer(hwnd, kTimerTrailFade);
                self->HideTrail();
                return 0;
            }
            if (w == kTimerEdgeAnim) {
                self->OnEdgeAnimTimer();
                return 0;
            }
            if (w == kTimerSnapPoll) {
                if (self->snapZones && self->snapZones->IsDraggingWindow()) {
                    self->snapZones->PollDrag(self->CachedDisplays(), self->CombinedOccupiedRects());
                } else {
                    KillTimer(hwnd, kTimerSnapPoll);
                }
                self->SyncDockMoving();
                return 0;
            }
            break;
        case kMsgHookAction:
            if (w == static_cast<WPARAM>(HookTask::UpdateTrail)) {
                self->UpdateTrailVisual();
                return 0;
            }
            if (w == static_cast<WPARAM>(HookTask::ExecuteGesture)) {
                self->HideTrail();
                std::wstring pattern;
                const int idx = MatchGestureBinding(self->config.gestures, self->gesturePoints, pattern);
                self->gesturePoints.clear();
                if (idx >= 0) {
                    const auto& g = self->config.gestures[static_cast<size_t>(idx)];
                    const std::wstring label = !g.name.empty() ? g.name : ActionFriendlyName(g.action);
                    if (!label.empty())
                        self->ShowHud(pattern + L" · " + label);
                    self->ExecuteAction(g.action, g.actionArg);
                }
                return 0;
            }
            break;
        case kMsgReplayClick:
            SendMouseButtonClick(static_cast<WORD>(w));
            return 0;
        case kMsgAltDragUpdate:
            if (self->altDragging && IsWindow(self->altDragHwnd)) {
                const int dx = self->altDragPendingCursor.x - self->altDragStartCursor.x;
                const int dy = self->altDragPendingCursor.y - self->altDragStartCursor.y;
                const RECT r = ComputeAltDragResizeRect(self->altDragStartRect, dx, dy, self->altDragAnchor);
                SetWindowPos(self->altDragHwnd, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top,
                             SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
            }
            return 0;
        case kMsgZoneClick: {
            const POINT pt{static_cast<LONG>(w), static_cast<LONG>(l)};
            int zIdx = -1;
            if (const HotZoneSlotConfig* slot = self->CurrentCursorZoneSlot(pt, zIdx))
                self->ExecuteAction(slot->clickAction, slot->clickArg);
            return 0;
        }
        case kMsgZoneWheel: {
            const POINT pt{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
            int zIdx = -1;
            if (const HotZoneSlotConfig* slot = self->CurrentCursorZoneSlot(pt, zIdx))
                self->ExecuteAction(w ? slot->wheelUpAction : slot->wheelDownAction, w ? slot->wheelUpArg : slot->wheelDownArg);
            return 0;
        }
        case kMsgMoveStartSnap:
            if (self->snapZones && self->settings.cwSnapZonesEnabled) {
                HWND target = reinterpret_cast<HWND>(w);
                if (IsManageableAppWindow(target, self->ownPid)) {
                    self->snapZones->OnMoveSizeStart(target);
                    SetTimer(hwnd, kTimerSnapPoll, 20, nullptr);
                }
            }
            return 0;
        case kMsgSnapWheel:
            if (self->snapZones && self->snapZones->IsOverlayActive()) {
                self->settings.cwSnapZonesActiveLayoutId = self->snapZones->CycleLayout(static_cast<int>(w));
                if (self->callbacks.onSnapLayoutCycled)
                    self->callbacks.onSnapLayoutCycled(self->settings.cwSnapZonesActiveLayoutId);
                self->snapZones->PollDrag(self->CachedDisplays(), self->CombinedOccupiedRects());
            }
            return 0;
        case kMsgMoveEndCheck: {
            KillTimer(hwnd, kTimerSnapPoll);
            HWND target = reinterpret_cast<HWND>(w);
            const bool snapped = self->snapZones && self->snapZones->OnMoveSizeEnd(target, self->CachedDisplays(), self->CombinedOccupiedRects());
            self->SyncDockMoving();
            if (!snapped)
                self->CheckMoveEndEdgeHide(target);
            return 0;
        }
        case kMsgSyncDockMoving:
            self->SyncDockMoving();
            return 0;
        case kMsgPinCheck:
            self->SyncPinBadges();
            return 0;
        case kMsgRpcInvoke:
            if (auto* fn = reinterpret_cast<std::function<void()>*>(l))
                (*fn)();
            return 1;
        default: break;
        }
        return DefWindowProcW(hwnd, m, w, l);
    }
};

WindowEnhance::WindowEnhance(HINSTANCE instance, HWND appHostHwnd, Callbacks callbacks)
{
    g_enhanceSingleton = this;
    impl_ = std::make_unique<Impl>(instance, appHostHwnd, std::move(callbacks));
}

WindowEnhance::~WindowEnhance()
{
    Shutdown();
    if (g_enhanceSingleton == this)
        g_enhanceSingleton = nullptr;
}

void WindowEnhance::Apply(const Settings& s)
{
    if (impl_)
        impl_->Apply(s);
}

void WindowEnhance::SetOccupiedAtriumRects(const std::vector<RECT>& rects)
{
    if (impl_)
        impl_->occupiedAtriumRects = rects;
}

void WindowEnhance::RefreshDisplays()
{
    if (impl_) {
        impl_->displaysCachedMs = 0;
        impl_->SyncPinBadges();
    }
}

void WindowEnhance::ReloadLanguage()
{
    // Dynamic HUD labels evaluate Tr(...) when shown.
}

bool WindowEnhance::HandleHotkey(WPARAM hotkeyId)
{
    return impl_ && impl_->HandleHotkey(hotkeyId);
}

bool WindowEnhance::IsSnapZonesActive() const
{
    return impl_ && impl_->snapZones && impl_->snapZones->IsOverlayActive();
}

void WindowEnhance::SetEdgeShelveDockSuppress(bool on)
{
    if (!impl_ || impl_->shutdown)
        return;
    impl_->stageEdgeDockSuppress = on;
    if (impl_->hostHwnd && IsWindow(impl_->hostHwnd)) {
        if (GetCurrentThreadId() == GetWindowThreadProcessId(impl_->hostHwnd, nullptr))
            impl_->SyncDockMoving();
        else
            PostMessageW(impl_->hostHwnd, kMsgSyncDockMoving, 0, 0);
    }
}

void WindowEnhance::ShowToast(const std::wstring& text)
{
    if (impl_)
        impl_->ShowHud(text);
}

void WindowEnhance::Shutdown()
{
    if (impl_)
        impl_->Shutdown();
}

namespace {

template <typename Fn>
void RunOnUi(HWND hostHwnd, Fn&& fn)
{
    if (!hostHwnd || !IsWindow(hostHwnd))
        return;
    if (GetCurrentThreadId() == GetWindowThreadProcessId(hostHwnd, nullptr)) {
        fn();
        return;
    }
    std::function<void()> task = std::forward<Fn>(fn);
    DWORD_PTR res = 0;
    SendMessageTimeoutW(hostHwnd, kMsgRpcInvoke, 0, reinterpret_cast<LPARAM>(&task), SMTO_ABORTIFHUNG | SMTO_BLOCK, 5000, &res);
}

} // namespace

std::wstring WindowEnhance::ConfigJsonWithMonitors() const
{
    if (!impl_)
        return L"{}";
    std::wstring out = L"{}";
    RunOnUi(impl_->hostHwnd, [&] { out = impl_->ConfigJsonWithMonitors(); });
    return out;
}

bool WindowEnhance::SaveConfigJson(const std::wstring& json, std::wstring& err)
{
    if (!impl_)
        return false;
    bool ok = false;
    RunOnUi(impl_->hostHwnd, [&] { ok = impl_->SaveConfigJson(json, err); });
    return ok;
}

std::wstring WindowEnhance::CaptureLayoutJson(const std::wstring& name, const std::wstring& hotkey)
{
    if (!impl_)
        return L"{}";
    std::wstring out = L"{}";
    RunOnUi(impl_->hostHwnd, [&] { out = impl_->CaptureLayoutSnapshot(name, hotkey); });
    return out;
}

bool WindowEnhance::RestoreLayoutById(const std::wstring& id, std::wstring& err)
{
    if (!impl_)
        return false;
    bool ok = false;
    RunOnUi(impl_->hostHwnd, [&] { ok = impl_->RestoreLayoutById(id, err); });
    return ok;
}

bool WindowEnhance::DeleteLayoutById(const std::wstring& id)
{
    if (!impl_)
        return false;
    bool ok = false;
    RunOnUi(impl_->hostHwnd, [&] { ok = impl_->DeleteLayoutById(id); });
    return ok;
}

void WindowEnhance::RestoreAllEdgeHidden()
{
    if (!impl_)
        return;
    RunOnUi(impl_->hostHwnd, [&] { impl_->RestoreAllEdgeHidden(); });
}

void WindowEnhance::UnpinAllWindows()
{
    if (!impl_)
        return;
    RunOnUi(impl_->hostHwnd, [&] { impl_->UnpinAllWindows(); });
}

} // namespace atrium
