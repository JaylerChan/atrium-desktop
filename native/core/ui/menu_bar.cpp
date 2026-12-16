#include "ui/menu_bar.h"

#include "localization.h"
#include "log.h"
#include "posted.h"
#include "render/capture.h"
#include "render/ui_font.h"
#include "render/wifi_glyph.h"
#include "shell/displays.h"
#include "shell/games.h"
#include "shell/radios.h"
#include "shell/shell_icon.h"
#include "shell/shell_taskbar.h"
#include "shell/tray_model.h"
#include "ui/popup_theme.h"
#include "ui/widget_faces.h"

#include <dwmapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <iterator>

namespace atrium {

namespace {

// macOS's menu bar: base 24 high, 13 text, titles 9 apart from their highlight's edge. Its symbols share
// one visual size (about the text's): kBaseGlyphPx for font symbols, the Wi-Fi fan kBaseFanR high, the
// battery kBaseBatteryW wide; the kept apps' icons kBaseAppPx, clear of the screen's edge. Scaling
// menuBarFontSize scales height, spacing and glyphs proportionally from 13 DIP.
constexpr float kBaseHeight = 24.f, kBaseTextPx = 13.f, kBaseTitlePad = 9.f, kBaseEdge = 10.f, kBaseSlotW = 30.f;
constexpr float kBasePlateInset = 2.5f, kBasePlateR = 5.f, kBaseGlyphPx = 14.f, kBaseFanR = 10.f, kBaseBatteryW = 24.f;
constexpr float kBasePercentPx = 12.f, kBaseAppPx = 14.f;
constexpr UINT_PTR kClockTimer = 0x4D31, kPointerTimer = 0x4D32, kWeatherHoverTimer = 0x4D33, kWeatherLeaveTimer = 0x4D34,
                   kPanelHoverTimer = 0x4D35, kPanelWatchTimer = 0x4D36;
constexpr UINT kPointerMs = 50, kWeatherHoverMs = 180, kWeatherLeaveMs = 220, kPanelHoverMs = 180, kPanelWatchMs = 100;
constexpr ULONGLONG kLeaveMs = 450, kPanelLeaveMs = 280;
constexpr DWORD kRadioEveryMs = 20000; // Bluetooth turned on or off elsewhere shows within this

MenuBar* g_menuBar = nullptr; // the WinEvent callback's

UINT AppBarNotice()
{
    static const UINT kNotice = RegisterWindowMessageW(L"Atrium.MenuBar.AppBar");
    return kNotice;
}

UINT WeatherNotice()
{
    static const UINT kNotice = RegisterWindowMessageW(L"Atrium.MenuBar.Weather");
    return kNotice;
}

UINT IconsNotice() // wParam: iconGen_ they were read for, lParam: std::vector<IconImage>* (taken)
{
    static const UINT kNotice = RegisterWindowMessageW(L"Atrium.MenuBar.Icons");
    return kNotice;
}

UINT RadioNotice() // wParam: a Bluetooth radio is there, lParam: it is on
{
    static const UINT kNotice = RegisterWindowMessageW(L"Atrium.MenuBar.Radios");
    return kNotice;
}

// Windows' taskbar and Start in light mode (Settings > Personalization > Colors), as the system style follows.
bool SystemUsesLight()
{
    DWORD v = 1, size = sizeof(v);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"SystemUsesLightTheme", RRF_RT_REG_DWORD, nullptr,
                 &v, &size);
    return v != 0;
}

// SetWindowCompositionAttribute's accent (user32, no header): the acrylic blur behind the window.
struct AccentPolicy {
    int state;
    int flags;
    DWORD color; // AABBGGRR
    int animation;
};
struct CompositionData {
    DWORD attribute;
    PVOID data;
    SIZE_T size;
};
constexpr DWORD kAccentPolicy = 19;
constexpr int kAccentDisabled = 0, kAccentAcrylic = 4;

void SetAccent(HWND hwnd, int state, DWORD color)
{
    using Fn = BOOL(WINAPI*)(HWND, CompositionData*);
    static auto fn = reinterpret_cast<Fn>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetWindowCompositionAttribute"));
    if (!fn)
        return;
    AccentPolicy accent{state, 2, color, 0};
    CompositionData data{kAccentPolicy, &accent, sizeof(accent)};
    fn(hwnd, &data);
}

D2D1_COLOR_F Rgba(uint32_t rgb, float a) { return D2D1::ColorF(rgb, a); }

std::wstring Degrees(float t) { return std::to_wstring(int(std::lround(t))) + L"°"; }

std::wstring Percent(const SystemStatus& s) { return s.batteryPercent < 0 ? std::wstring() : std::to_wstring(s.batteryPercent) + L"%"; }

bool AllowRaise(std::map<HWND, std::pair<int, ULONGLONG>>& raises, HWND target)
{
    const ULONGLONG now = GetTickCount64();
    for (auto it = raises.begin(); it != raises.end();)
        it = (now - it->second.second > 10000 || !IsWindow(it->first)) ? raises.erase(it) : std::next(it);
    auto& count = raises.try_emplace(target, 0, now).first->second;
    return ++count.first <= 4;
}

} // namespace

MenuBar::MenuBar(HINSTANCE instance) : surface_(instance, L"Atrium Menu Bar", false, 0), weatherPopup_(instance, L"Atrium Weather Preview", false, 12)
{
    g_menuBar = this;
    DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(dwrite_.put()));
    surface_.SetGlassless(true);
    surface_.SetRadius(0);
    surface_.paint = [this](Canvas& c) { Paint(c); };
    surface_.message = [this](UINT m, WPARAM w, LPARAM l, LRESULT& r) { return Message(m, w, l, r); };
    weatherPopup_.SetRadius(kWidgetRadius);
    weatherPopup_.paint = [this](Canvas& c) { PaintWeatherPopup(c); };
    weatherPopup_.message = [this](UINT m, WPARAM w, LPARAM l, LRESULT& r) { return WeatherPopupMessage(m, w, l, r); };
    weatherPopup_.onDismiss = [this] { HideWeatherPopup(true); };
}

MenuBar::~MenuBar()
{
    HideWeatherPopup(false);
    CloseHoverPopup();
    StopRadios();
    if (iconThread_.joinable())
        iconThread_.join();
    weatherSource_.reset();
    UnhookEvents();
    UpdateAppBar(false);
    if (g_menuBar == this)
        g_menuBar = nullptr;
}

void MenuBar::UnhookEvents()
{
    for (HWINEVENTHOOK& h : hooks_) {
        if (h) {
            UnhookWinEvent(h);
            h = nullptr;
        }
    }
}

void MenuBar::Apply(bool on, MenuBarStyle style, int fontSize, const std::vector<std::wstring>& items, const std::vector<PinnedApp>& apps)
{
    fontSize = std::clamp(fontSize, 10, 28);
    const bool appsChanged = apps != apps_;
    const bool fontChanged = fontSize != fontSize_;
    const bool changed = style != style_ || fontChanged || items != shownItems_ || appsChanged;
    style_ = style;
    fontSize_ = fontSize;
    if (style_ == MenuBarStyle::System)
        systemLight_ = SystemUsesLight();
    shownItems_ = items;
    if (appsChanged) {
        apps_ = apps;
        appIds_.clear();
        for (const PinnedApp& app : apps_)
            appIds_.push_back(appIdentity ? appIdentity(app) : std::pair<std::wstring, std::wstring>{});
        appIcons_.assign(apps_.size(), IconImage{});
        ++iconGen_;
        LoadAppIcons();
    } else if (fontChanged && !apps_.empty()) {
        ++iconGen_;
        LoadAppIcons();
    }
    if (on == on_) {
        if (on && fontChanged) {
            UpdateSources();
            Place();
        } else if (on && changed) {
            UpdateSources();
            ApplyBackdrop();
            Layout();
            surface_.Invalidate();
        }
        return;
    }
    on_ = on;
    if (on) {
        // A full-screen app coming to the front: the bar steps aside (UpdateShown).
        const DWORD evs[] = {EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_MOVESIZEEND};
        for (int i = 0; i < 2; ++i)
            hooks_[i] = SetWinEventHook(evs[i], evs[i], nullptr, &MenuBar::ForegroundEvent, 0, 0, WINEVENT_OUTOFCONTEXT);
        clock_ = Clock();
        UpdateSources();
        Place();
        SetTimer(surface_.Hwnd(), kClockTimer, 1000, nullptr);
        Log(L"menubar: on (%s%s)", style_ == MenuBarStyle::System ? L"system, " : L"",
            Look() == MenuBarStyle::Dark        ? L"dark" :
            Look() == MenuBarStyle::Transparent ? L"transparent" :
                                                  L"light");
        return;
    }
    UnhookEvents();
    KillTimer(surface_.Hwnd(), kClockTimer);
    KillTimer(surface_.Hwnd(), kPointerTimer);
    HideWeatherPopup(false);
    CloseHoverPopup();
    steppedAside_ = revealed_ = false;
    leftAt_ = 0;
    raises_.clear();
    UpdateSources();
    UpdateAppBar(false);
    surface_.Hide(false);
    shown_ = false;
    if (onLayoutChanged)
        onLayoutChanged();
    Log(L"menubar: off");
}

bool MenuBar::Shows(const wchar_t* id) const { return std::ranges::find(shownItems_, id) != shownItems_.end(); }

// The forecast is fetched, and the radios read, only while the bar shows their entries.
void MenuBar::UpdateSources()
{
    const bool weather = on_ && Shows(L"weather");
    if (weather && !weatherSource_) {
        weatherSource_ = std::make_unique<WeatherSource>(surface_.Hwnd(), WeatherNotice());
        weatherSource_->SetLocation(weatherLocation_);
        weather_ = weatherSource_->Latest(); // the last one kept, until the first fetch
        weatherSource_->SetActive(true);
    } else if (!weather && weatherSource_) {
        weatherSource_.reset();
    }
    const bool radios = on_ && Shows(L"bluetooth");
    if (radios && !radioThread_.joinable()) {
        radioQuit_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        radioThread_ = std::thread([hwnd = surface_.Hwnd(), quit = radioQuit_] {
            winrt::init_apartment(winrt::apartment_type::multi_threaded);
            do {
                const RadioState r = QueryRadios();
                PostMessageW(hwnd, RadioNotice(), r.btPresent, r.btOn);
            } while (WaitForSingleObject(quit, kRadioEveryMs) == WAIT_TIMEOUT);
            winrt::uninit_apartment();
        });
    } else if (!radios) {
        StopRadios();
    }
}

// Read off the UI thread (the shell blocks), at the size the bar shows them on its display.
void MenuBar::LoadAppIcons()
{
    if (apps_.empty())
        return;
    if (iconThread_.joinable())
        iconThread_.join();
    std::vector<std::wstring> names;
    names.reserve(apps_.size());
    for (const PinnedApp& app : apps_)
        names.push_back(!app.path.empty() ? app.path : L"shell:AppsFolder\\" + app.aumid);
    const int px = std::max(16, int(std::lround(std::max(16.f, kBaseAppPx * FontScale()) * PopupScale(rect_.right > rect_.left ? rect_ : RECT{0, 0, 1, 1}))));
    iconThread_ = std::thread([hwnd = surface_.Hwnd(), gen = iconGen_, names = std::move(names), px] {
        winrt::init_apartment(winrt::apartment_type::single_threaded);
        auto icons = std::make_unique<std::vector<IconImage>>(names.size());
        for (size_t i = 0; i < names.size(); ++i)
            LoadShellImage(names[i], px, (*icons)[i]);
        PostOwned(hwnd, IconsNotice(), gen, std::move(icons)); // the bar has them now
        winrt::uninit_apartment();
    });
}

void MenuBar::StopRadios()
{
    if (!radioThread_.joinable())
        return;
    SetEvent(radioQuit_);
    radioThread_.join();
    CloseHandle(radioQuit_);
    radioQuit_ = nullptr;
}

void MenuBar::RefreshDisplays()
{
    if (on_)
        Place();
}

void MenuBar::OnTaskbarCreated()
{
    if (!on_)
        return;
    appBarNeedsReRegister_ = true;
    Place(true);
}

void MenuBar::SetStatus(const SystemStatus& status)
{
    if (status == status_)
        return;
    status_ = status;
    if (on_) {
        Layout();
        surface_.Invalidate();
    }
}

void MenuBar::SetIme(const std::wstring& glyph)
{
    if (glyph == ime_)
        return;
    ime_ = glyph;
    if (on_) {
        Layout();
        surface_.Invalidate();
    }
}

void MenuBar::SetStats(const std::wstring& full, const std::wstring& compact)
{
    if (full == statsFull_ && compact == statsCompact_)
        return;
    statsFull_ = full;
    statsCompact_ = compact;
    if (on_) {
        Layout();
        surface_.Invalidate();
    }
}

void MenuBar::SetWeatherLocation(const WeatherLocationOverride& location)
{
    if (location == weatherLocation_)
        return;
    weatherLocation_ = location;
    if (weatherSource_) {
        weatherSource_->SetLocation(weatherLocation_);
        weather_ = weatherSource_->Latest();
        if (on_) {
            Layout();
            surface_.Invalidate();
        }
    }
}

void MenuBar::ReloadLanguage()
{
    if (weatherSource_)
        weatherSource_->Refresh();
    if (!on_)
        return;
    clock_ = Clock();
    Layout();
    surface_.Invalidate();
}

RECT MenuBar::EntryRect(const std::wstring& key) const
{
    for (const Item& it : items_)
        if (it.key == key)
            return RECT{rect_.left + LONG(std::lround(it.left * scale_)), rect_.top, rect_.left + LONG(std::lround(it.right * scale_)), rect_.bottom};
    return RECT{};
}

void CALLBACK MenuBar::ForegroundEvent(HWINEVENTHOOK, DWORD, HWND, LONG idObject, LONG, DWORD, DWORD)
{
    if (g_menuBar && idObject == OBJID_WINDOW && g_menuBar->on_) {
        g_menuBar->UpdateShown();
        g_menuBar->GuardStacking();
    }
}

void MenuBar::Place(bool reRegister)
{
    HMONITOR monitor = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{sizeof(mi)};
    if (!GetMonitorInfoW(monitor, &mi))
        return;
    monitor_ = monitor;
    scale_ = PopupScale(mi.rcMonitor);
    rect_ = RECT{mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right, mi.rcMonitor.top + LONG(std::lround(BarHeightDip() * scale_))};
    UpdateAppBar(true, reRegister);
    Layout();
    shown_ = false; // placed anew: UpdateShown shows it there
    UpdateShown();
    if (onLayoutChanged)
        onLayoutChanged();
}

void MenuBar::UpdateShown()
{
    if (!on_ || !monitor_) {
        steppedAside_ = revealed_ = false;
        leftAt_ = 0;
        KillTimer(surface_.Hwnd(), kPointerTimer);
    } else {
        const bool fs = FullScreenInFront(monitor_);
        if (fs != steppedAside_) {
            steppedAside_ = fs;
            if (steppedAside_) {
                SetTimer(surface_.Hwnd(), kPointerTimer, kPointerMs, nullptr);
            } else {
                KillTimer(surface_.Hwnd(), kPointerTimer);
                revealed_ = false;
                leftAt_ = 0;
            }
        }
        if (steppedAside_ && revealed_ && BlocksEdgeReveal(monitor_)) {
            revealed_ = false;
            leftAt_ = 0;
        }
    }
    const bool want = on_ && monitor_ && (!steppedAside_ || revealed_);
    if (want == shown_ && want == surface_.Visible())
        return;
    shown_ = want;
    if (!want) {
        HideWeatherPopup(false);
        CloseHoverPopup();
        surface_.Hide(false);
        Log(L"menubar: steps aside (a full-screen app)");
        return;
    }
    const bool wasVisible = surface_.Visible();
    const CoverScan scan = ScanCoverAbove(!wasVisible);
    if (wasVisible) {
        surface_.Move(rect_, true);
        if (revealed_ && !scan.protectedAbove)
            surface_.RaiseTopmost();
    } else {
        if (scan.lowestProtected)
            SetWindowPos(surface_.Hwnd(), scan.lowestProtected, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        surface_.Show(rect_, false, POINT{(rect_.left + rect_.right) / 2, rect_.top}, false, !scan.protectedAbove);
    }
    ApplyBackdrop();
    surface_.Invalidate();
}

void MenuBar::WatchPointer()
{
    if (!on_ || !monitor_ || !steppedAside_) {
        KillTimer(surface_.Hwnd(), kPointerTimer);
        return;
    }
    POINT p{};
    if (!GetCursorPos(&p))
        return;
    const int summonPx = RemoteVisible() ? std::max(int(std::lround(6.f * scale_)), 6) : std::max(int(std::lround(2.f * scale_)), 2);
    if (!revealed_) {
        MONITORINFO mi{sizeof(mi)};
        if (GetMonitorInfoW(monitor_, &mi) && p.x >= mi.rcMonitor.left && p.x < mi.rcMonitor.right && p.y >= mi.rcMonitor.top &&
            p.y < mi.rcMonitor.top + summonPx && !BlocksEdgeReveal(monitor_)) {
            revealed_ = true;
            leftAt_ = 0;
            UpdateShown();
        }
        return;
    }
    if (BlocksEdgeReveal(monitor_)) {
        revealed_ = false;
        leftAt_ = 0;
        UpdateShown();
        return;
    }
    const ULONGLONG now = GetTickCount64();
    RECT zone = rect_;
    zone.bottom += LONG(std::lround(8.f * scale_));
    if (PtInRect(&zone, p) || (keepShown && keepShown()) || weatherPopup_.Visible()) {
        leftAt_ = 0;
        return;
    }
    if (!leftAt_)
        leftAt_ = now;
    else if (now - leftAt_ >= kLeaveMs) {
        revealed_ = false;
        leftAt_ = 0;
        UpdateShown();
    }
}

MenuBar::CoverScan MenuBar::ScanCoverAbove(bool scanAll) const
{
    CoverScan scan;
    if (!monitor_ || GameInFront(monitor_)) {
        scan.protectedAbove = monitor_ != nullptr;
        return scan;
    }
    const DWORD selfPid = GetCurrentProcessId();
    const HWND fg = GetForegroundWindow();
    const HWND selfHwnd = surface_.Hwnd();
    for (HWND w = GetTopWindow(nullptr); w; w = GetWindow(w, GW_HWNDNEXT)) {
        if (!scanAll && w == selfHwnd)
            break;
        if (w == selfHwnd || !IsWindowVisible(w) || IsIconic(w))
            continue;
        DWORD pid = 0;
        GetWindowThreadProcessId(w, &pid);
        if (pid == selfPid || IsCloakedWindow(w))
            continue;
        const LONG_PTR ex = GetWindowLongPtrW(w, GWL_EXSTYLE);
        if (IsClickThroughLayered(ex) || (scanAll && !(ex & WS_EX_TOPMOST)))
            continue;
        RECT r{}, overlap{};
        if (!GetWindowRect(w, &r) || !IntersectRect(&overlap, &r, &rect_))
            continue;
        const bool coversMon = CoversMonitor(w, r);
        const LONG_PTR style = GetWindowLongPtrW(w, GWL_STYLE);
        wchar_t cls[96] = {};
        GetClassNameW(w, cls, 96);
        const bool isProtected = ((ex & WS_EX_TOPMOST) && coversMon) || IsGameWindow(w) ||
                                 ShouldIgnoreTopmostOverlayWindow(cls, style, ex, fg && w == fg, fg && GetWindow(w, GW_OWNER) == fg, coversMon);
        if (isProtected) {
            scan.protectedAbove = true;
            scan.lowestProtected = w;
        } else if (!scan.cover) {
            scan.cover = w;
        }
    }
    return scan;
}

void MenuBar::GuardStacking()
{
    if (!on_ || !shown_ || !surface_.Visible() || !monitor_)
        return;
    const CoverScan scan = ScanCoverAbove(false);
    if (!scan.protectedAbove && scan.cover && AllowRaise(raises_, scan.cover))
        surface_.RaiseTopmost();
}

// The strip at the top of the screen is the bar's: maximized windows end below it.
void MenuBar::UpdateAppBar(bool on, bool reRegister)
{
    APPBARDATA abd{sizeof(abd)};
    abd.hWnd = surface_.Hwnd();
    UINT_PTR out = 0;
    if (!on) {
        if (appBar_)
            TryAppBarMessage(ABM_REMOVE, abd, out);
        appBar_ = false;
        appBarNeedsReRegister_ = false;
        appBarShellTray_ = nullptr;
        appBarShellPid_ = 0;
        return;
    }
    HWND currentTray = ShellTaskbar();
    DWORD currentPid = 0;
    if (currentTray)
        GetWindowThreadProcessId(currentTray, &currentPid);
    const bool sameConfirmedShell =
        appBar_ && appBarShellTray_ != nullptr && currentTray == appBarShellTray_ && currentPid != 0 && currentPid == appBarShellPid_;
    if (!sameConfirmedShell || reRegister || appBarNeedsReRegister_) {
        abd.uCallbackMessage = AppBarNotice();
        if (!TryAppBarMessage(ABM_NEW, abd, out)) {
            appBarNeedsReRegister_ = true;
            return;
        }
        if (out != 0) {
            appBar_ = true;
            appBarNeedsReRegister_ = false;
            appBarShellTray_ = currentTray;
            appBarShellPid_ = currentPid;
        } else if (sameConfirmedShell) {
            appBarNeedsReRegister_ = false;
        } else {
            appBar_ = false;
            appBarShellTray_ = nullptr;
            appBarShellPid_ = 0;
            appBarNeedsReRegister_ = true;
            return;
        }
    }
    const LONG h = rect_.bottom - rect_.top;
    abd.uEdge = ABE_TOP;
    abd.rc = rect_;
    if (!TryAppBarMessage(ABM_QUERYPOS, abd, out)) {
        appBarNeedsReRegister_ = true;
        return;
    }
    abd.rc.bottom = abd.rc.top + h;
    if (!TryAppBarMessage(ABM_SETPOS, abd, out)) {
        appBarNeedsReRegister_ = true;
        return;
    }
    if (!EqualRect(&abd.rc, &rect_))
        Log(L"menubar: app bar granted (%ld,%ld,%ld,%ld), wanted (%ld,%ld,%ld,%ld)", abd.rc.left, abd.rc.top, abd.rc.right, abd.rc.bottom, rect_.left,
            rect_.top, rect_.right, rect_.bottom);
}

// Light and dark: the system's acrylic, tinted as macOS's bar; transparent: nothing behind the ink, but
// an invisible piece of the bar's glass, through which its render thread measures what is behind it
// region by region (WM_GLASS_INK), as for the popups: the ink follows it.
void MenuBar::ApplyBackdrop()
{
    const MenuBarStyle look = Look();
    const bool transparent = look == MenuBarStyle::Transparent;
    surface_.SetGlassless(!transparent);
    if (transparent) {
        ShapeDip measure{D2D1::RectF(0, 0, float(rect_.right - rect_.left) / scale_, BarHeightDip()), 0};
        measure.fade = 1;
        surface_.SetShapes({measure});
    }
    switch (look) {
    case MenuBarStyle::Light:
    case MenuBarStyle::System: SetAccent(surface_.Hwnd(), kAccentAcrylic, 0x80F0F0F0); break;
    case MenuBarStyle::Dark: SetAccent(surface_.Hwnd(), kAccentAcrylic, 0x70201E1E); break;
    case MenuBarStyle::Transparent: SetAccent(surface_.Hwnd(), kAccentDisabled, 0); break;
    }
}

float MenuBar::TextWidth(const std::wstring& s, bool bold) const
{
    if (!dwrite_ || s.empty())
        return 0;
    return MeasureUiText(dwrite_.get(), s, float(fontSize_) * scale_, bold ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_NORMAL) / scale_;
}

std::wstring MenuBar::Clock() const
{
    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t date[64]{}, time[32]{};
    if (LanguageIsEnglish()) {
        GetDateFormatEx(L"en-US", 0, &st, L"ddd MMM d", date, int(std::size(date)), nullptr);
        GetTimeFormatEx(L"en-US", TIME_NOSECONDS, &st, nullptr, time, int(std::size(time)));
    } else {
        GetDateFormatEx(L"zh-CN", 0, &st, L"M月d日 ddd", date, int(std::size(date)), nullptr);
        GetTimeFormatEx(L"zh-CN", 0, &st, L"HH:mm", time, int(std::size(time)));
    }
    return std::wstring(date) + L"  " + time;
}

// The titles from the left, the entries from the right (DIP).
void MenuBar::Layout()
{
    items_.clear();
    const float k = FontScale(), edge = kBaseEdge * k, titlePad = kBaseTitlePad * k, slotW = kBaseSlotW * k, batteryW = kBaseBatteryW * k;
    const float w = float(rect_.right - rect_.left) / scale_;
    float x = edge;
    auto title = [&](const wchar_t* id, const std::wstring& text, bool bold) {
        if (!Shows(id))
            return;
        const float tw = std::ceil(TextWidth(text, bold)) + 2.f * titlePad;
        items_.push_back({std::wstring(L"#") + id, x, x + tw});
        x += tw;
    };
    title(L"atrium", L"Atrium", true);
    title(L"settings", Tr(L"Settings"), false);
    title(L"files", Tr(L"Files"), false);
    // The entries from the right end leftwards: the reverse of kMenuBarItems' order, then the kept apps.
    float r = w - edge;
    auto entry = [&](const wchar_t* id, float width) {
        if (!Shows(id))
            return;
        items_.push_back({std::wstring(L"#") + id, r - width, r});
        r -= width;
    };
    entry(L"clock", std::ceil(TextWidth(clock_, false)) + 2.f * titlePad);
    entry(L"control", slotW);
    entry(L"network", slotW);
    if (status_.battery) // the charge, then the symbol
        entry(L"battery", batteryW + 5.f * k + std::ceil(TextWidth(Percent(status_), false) * kBasePercentPx / kBaseTextPx) + 2.f * titlePad - 4.f * k);
    if (btPresent_)
        entry(L"bluetooth", slotW);
    if (weather_.ok)
        entry(L"weather", 18.f * k + 4.f * k + std::ceil(TextWidth(Degrees(weather_.temp), false)) + 2.f * titlePad);
    if (!ime_.empty())
        entry(L"ime", std::max(slotW, std::ceil(TextWidth(ime_, false)) + 2.f * titlePad));
    statsShown_.clear();
    if (!statsFull_.empty()) {
        auto statsW = [&](const std::wstring& s) { return std::ceil(TextWidth(s, false) * kBasePercentPx / kBaseTextPx) + 2.f * titlePad; };
        const float avail = r - x - 12.f * k;
        if (statsW(statsFull_) <= avail)
            statsShown_ = statsFull_;
        else if (!statsCompact_.empty() && statsW(statsCompact_) <= avail)
            statsShown_ = statsCompact_;
        if (!statsShown_.empty()) {
            const float sw = statsW(statsShown_);
            items_.push_back({L"#stats", r - sw, r});
            r -= sw;
        }
    }
    for (size_t i = apps_.size(); i-- > 0;) {
        items_.push_back({L"#app:" + std::to_wstring(i), r - slotW, r});
        r -= slotW;
    }
}

int MenuBar::ItemAt(POINT px) const
{
    const float x = float(px.x) / scale_, y = float(px.y) / scale_;
    if (y < 0 || y > BarHeightDip())
        return -1;
    for (size_t i = 0; i < items_.size(); ++i)
        if (x >= items_[i].left && x < items_[i].right)
            return items_[i].key == L"#battery" ? -1 : int(i); // the charge is only shown
    return -1;
}

void MenuBar::Paint(Canvas& c)
{
    // Transparent: the glass's measure decides the ink, region by region (its theme's ink and wash, which
    // Canvas switches where what is behind needs the other). Light and dark: the look decides it.
    const MenuBarStyle look = Look();
    const bool adaptive = look == MenuBarStyle::Transparent && !c.panel;
    const bool light = look == MenuBarStyle::Light;
    if (!adaptive) {
        c.ink.dark.clear();
        c.theme = Theme::For(light);
        c.inkDark = light ? 1.f : 0.f;
    }
    c.halo = look == MenuBarStyle::Transparent;
    const D2D1_COLOR_F ink = adaptive ? c.theme.text : light ? Rgba(0x000000, 0.86f) : Rgba(0xFFFFFF, 0.94f);
    // The plate under the pointer (pressed: deeper): a light wash of the ink's opposite (white over light ink).
    D2D1_COLOR_F plate = adaptive ? c.theme.hover : light ? Rgba(0x000000, 0.14f) : Rgba(0xFFFFFF, 0.40f);
    if (adaptive)
        plate.a = std::min(1.f, plate.a * 2.f);
    const float k = FontScale(), h = BarHeightDip(), plateInset = kBasePlateInset * k, plateR = kBasePlateR * k;
    const float w = float(rect_.right - rect_.left) / scale_;
    if (look != MenuBarStyle::Transparent) // a hairline under the bar, as macOS draws it
        c.Fill(D2D1::RectF(0, h - 0.5f, w, h), 0, light ? Rgba(0x000000, 0.08f) : Rgba(0x000000, 0.35f));
    for (size_t i = 0; i < items_.size(); ++i) {
        const Item& it = items_[i];
        const float hot = int(i) == pressed_ ? 1.f : int(i) == hover_ ? 0.6f : 0.f;
        if (hot > 0) { // grey under the pointer, deeper while pressed
            D2D1_COLOR_F p = plate;
            p.a *= hot;
            c.Fill(D2D1::RectF(it.left, plateInset, it.right, h - plateInset), plateR, p);
        }
        PaintEntry(c, it, ink);
    }
}

std::shared_ptr<const TrayIcon> MenuBar::TrayFor(size_t app) const
{
    return app < appIds_.size() && trayIconFor ? trayIconFor(appIds_[app].first, appIds_[app].second) : nullptr;
}

void MenuBar::TrayChanged()
{
    if (on_ && !apps_.empty())
        surface_.Invalidate();
}

// A kept app: its tray icon as the tray panel draws it (the picture it sends, a one-shade glyph in the
// ink the bar needs there, the red dot pulsing while it waits for attention); else its app's icon.
void MenuBar::PaintApp(Canvas& c, size_t i, float cx, float mid)
{
    const float k = FontScale(), appPx = kBaseAppPx * k;
    const D2D1_RECT_F ir = D2D1::RectF(cx - appPx / 2.f, mid - appPx / 2.f, cx + appPx / 2.f, mid + appPx / 2.f);
    const std::shared_ptr<const TrayIcon> tray = TrayFor(i);
    if (tray && tray->image) {
        const float dark = c.DarkAt(ir), inked = !tray->inked ? 0.f : tray->inkedOnLight ? dark : 1 - dark;
        wchar_t key[64];
        if (inked < 0.999f)
            swprintf_s(key, L"menubar-tray|%llu|normal", tray->imageVersion), c.Image(key, *tray->image, ir, 1 - inked);
        if (inked > 0.001f)
            swprintf_s(key, L"menubar-tray|%llu|inked", tray->imageVersion), c.Image(key, *tray->inked, ir, inked);
        if (trayAttention && trayAttention(*tray)) {
            const float pulse = 0.72f + 0.28f * float(std::sin(c.now * 0.006));
            const float dotR = 3.f * k;
            c.Fill(D2D1::RectF(ir.right - dotR, ir.top - 2.f * k, ir.right + dotR, ir.top + 4.f * k), dotR, D2D1::ColorF(0.96f, 0.22f, 0.25f, pulse));
            c.Continue();
        }
        return;
    }
    if (i < appIcons_.size() && !appIcons_[i].Empty())
        c.Image(L"menubar-app|" + std::to_wstring(iconGen_) + L"|" + std::to_wstring(i), appIcons_[i], ir);
}

void MenuBar::PaintEntry(Canvas& c, const Item& it, D2D1_COLOR_F ink)
{
    const float k = FontScale(), h = BarHeightDip();
    const float textPx = float(fontSize_), titlePad = kBaseTitlePad * k, glyphPx = kBaseGlyphPx * k;
    const float fanR = kBaseFanR * k, batteryW = kBaseBatteryW * k, percentPx = kBasePercentPx * k;
    const float mid = h / 2.f, cx = (it.left + it.right) / 2.f, glyphHalf = 9.f * k;
    const D2D1_RECT_F all = D2D1::RectF(it.left, 0, it.right, h);
    const D2D1_RECT_F glyph = D2D1::RectF(cx - glyphHalf, mid - glyphHalf, cx + glyphHalf, mid + glyphHalf);
    D2D1_COLOR_F faint = ink;
    faint.a *= 0.45f;
    if (it.key.starts_with(L"#app:"))
        PaintApp(c, std::stoul(it.key.substr(5)), cx, mid);
    else if (it.key == L"#atrium") // where macOS has its apple: the name, in bold
        c.Text(L"Atrium", all, textPx, ink, DWRITE_FONT_WEIGHT_SEMI_BOLD, 1);
    else if (it.key == L"#settings")
        c.Text(Tr(L"Settings"), all, textPx, ink, DWRITE_FONT_WEIGHT_NORMAL, 1);
    else if (it.key == L"#files")
        c.Text(Tr(L"Files"), all, textPx, ink, DWRITE_FONT_WEIGHT_NORMAL, 1);
    else if (it.key == L"#clock")
        c.Text(clock_, all, textPx, ink, DWRITE_FONT_WEIGHT_NORMAL, 1);
    else if (it.key == L"#ime")
        c.Text(ime_, all, textPx, ink, DWRITE_FONT_WEIGHT_MEDIUM, 1);
    else if (it.key == L"#stats")
        c.Text(statsShown_, all, percentPx, ink, DWRITE_FONT_WEIGHT_MEDIUM, 1);
    else if (it.key == L"#bluetooth")
        c.Glyph(L"\uE702", glyph, glyphPx, btOn_ ? ink : faint);
    else if (it.key == L"#weather") {
        const float l = it.left + titlePad;
        PaintWeatherSymbol(c, weather_.code, weather_.day, l + 9.f * k, mid, 16.f * k, ink);
        c.Text(Degrees(weather_.temp), D2D1::RectF(l + 22.f * k, 0, it.right, h), textPx, ink);
    } else if (it.key == L"#network") {
        if (status_.airplane)
            c.Glyph(L"\uE709", glyph, glyphPx, ink);
        else if (status_.connected && !status_.wifi)
            c.Glyph(L"\uE839", glyph, glyphPx, ink);
        else {
            c.WifiFan(cx, mid, fanR, status_.connected ? WifiSteps(status_.signal) : 0, ink);
        }
    } else if (it.key == L"#battery") {
        // As macOS with its percentage shown: "68%", then the symbol.
        const float right = it.right - titlePad + 2.f * k;
        c.Battery(D2D1::RectF(right - batteryW, mid - batteryW / 4.f, right, mid + batteryW / 4.f), status_.batteryPercent, status_.charging, ink);
        c.Text(Percent(status_), D2D1::RectF(it.left, 0, right - batteryW - 5.f * k, h), percentPx, ink, DWRITE_FONT_WEIGHT_MEDIUM, 2);
    } else if (it.key == L"#control") { // the control centre's two switches: light outlines, as macOS's
        const float l = cx - 7.f * k, r = cx + 7.f * k;
        c.Stroke(D2D1::RectF(l, mid - 5.6f * k, r, mid - 0.9f * k), 2.35f * k, ink, 1.1f * k);
        c.Stroke(D2D1::RectF(l, mid + 0.9f * k, r, mid + 5.6f * k), 2.35f * k, ink, 1.1f * k);
        c.Circle(l + 2.35f * k, mid - 3.25f * k, 1.5f * k, ink);
        c.Circle(r - 2.35f * k, mid + 3.25f * k, 1.5f * k, ink);
    }
}

bool MenuBar::Message(UINT m, WPARAM w, LPARAM l, LRESULT& result)
{
    if (m == AppBarNotice() && AppBarNotice()) {
        if (w == ABN_POSCHANGED) {
            Place();
            GuardStacking();
        } else if (w == ABN_FULLSCREENAPP) {
            fullScreen_ = l != 0;
            UpdateShown();
        }
        return true;
    }
    // Windows' light or dark mode changed: the system style turns with it.
    if (m == WM_SETTINGCHANGE && style_ == MenuBarStyle::System && l && wcscmp(reinterpret_cast<const wchar_t*>(l), L"ImmersiveColorSet") == 0) {
        if (const bool light = SystemUsesLight(); light != systemLight_) {
            systemLight_ = light;
            if (on_)
                ApplyBackdrop(), surface_.Invalidate();
        }
        return false;
    }
    if (m == WeatherNotice() && WeatherNotice()) {
        if (weatherSource_)
            weather_ = weatherSource_->Latest();
        Layout();
        surface_.Invalidate();
        if (weatherPopup_.Visible()) {
            if (weather_.ok)
                weatherPopup_.Invalidate();
            else
                HideWeatherPopup(false);
        }
        return true;
    }
    if (m == IconsNotice() && IconsNotice()) {
        const std::unique_ptr<std::vector<IconImage>> icons = TakePosted<std::vector<IconImage>>(l);
        if (w == iconGen_ && icons->size() == apps_.size()) {
            appIcons_ = std::move(*icons);
            surface_.Invalidate();
        }
        return true;
    }
    if (m == RadioNotice() && RadioNotice()) {
        if (btPresent_ != (w != 0) || btOn_ != (l != 0)) {
            btPresent_ = w != 0, btOn_ = l != 0;
            Layout();
            surface_.Invalidate();
        }
        return true;
    }
    switch (m) {
    case WM_TIMER: return TimerMessage(w);
    case WM_DISPLAYCHANGE:
    case WM_DPICHANGED:
        Place();
        result = 0;
        return true;
    default: return MouseMessage(m, POINT{GET_X_LPARAM(l), GET_Y_LPARAM(l)});
    }
}

bool MenuBar::TimerMessage(WPARAM w)
{
    if (w == kClockTimer) {
        HWND tray = ShellTaskbar();
        DWORD pid = 0;
        if (tray)
            GetWindowThreadProcessId(tray, &pid);
        const bool shellChanged = appBar_ && tray && (tray != appBarShellTray_ || pid != appBarShellPid_);
        if (monitor_ && (appBarNeedsReRegister_ || shellChanged))
            UpdateAppBar(true, true);
        if (std::wstring now = Clock(); now != clock_) {
            clock_ = std::move(now);
            Layout();
            surface_.Invalidate();
        }
        UpdateShown();
        GuardStacking();
        return true;
    }
    if (w == kPointerTimer) {
        WatchPointer();
        return true;
    }
    if (w == kWeatherHoverTimer) {
        KillTimer(surface_.Hwnd(), kWeatherHoverTimer);
        if (on_ && shown_ && weather_.ok && pressed_ < 0 && hover_ >= 0 && size_t(hover_) < items_.size() &&
            items_[size_t(hover_)].key == L"#weather") {
            ShowWeatherPopup();
        }
        return true;
    }
    if (w == kWeatherLeaveTimer) {
        KillTimer(surface_.Hwnd(), kWeatherLeaveTimer);
        if (weatherPopupHovered_)
            return true;
        POINT pt{};
        if (GetCursorPos(&pt)) {
            const RECT entry = EntryRect(L"#weather");
            const RECT popup = weatherPopup_.Rect();
            if (PtInRect(&entry, pt) || (weatherPopup_.Visible() && PtInRect(&popup, pt)))
                return true;
        }
        HideWeatherPopup(true);
        return true;
    }
    if (w == kPanelHoverTimer) {
        KillTimer(surface_.Hwnd(), kPanelHoverTimer);
        if (on_ && shown_ && pressed_ < 0 && hover_ >= 0 && size_t(hover_) < items_.size()) {
            const std::wstring key = items_[size_t(hover_)].key;
            if (key == hoverPopupPendingKey_ && IsHoverPopupKey(key))
                ShowHoverPopup(key);
        }
        hoverPopupPendingKey_.clear();
        return true;
    }
    if (w == kPanelWatchTimer) {
        if (hoverPopupKey_.empty()) {
            StopHoverWatch();
            return true;
        }
        if (hoverPopupVisible && !hoverPopupVisible(hoverPopupKey_)) {
            StopHoverWatch();
            return true;
        }
        POINT pt{};
        bool inside = false;
        if (GetCursorPos(&pt)) {
            const RECT entry = EntryRect(hoverPopupKey_);
            const RECT popup = hoverPopupRect ? hoverPopupRect(hoverPopupKey_) : RECT{};
            inside = PtInRect(&entry, pt) || (!IsRectEmpty(&popup) && PtInRect(&popup, pt));
        }
        const bool busy = hoverPopupBusy && hoverPopupBusy(hoverPopupKey_);
        if (inside || busy) {
            hoverPopupOutSince_ = 0;
        } else {
            const ULONGLONG now = GetTickCount64();
            if (hoverPopupOutSince_ == 0)
                hoverPopupOutSince_ = now;
            else if (now - hoverPopupOutSince_ >= kPanelLeaveMs)
                CloseHoverPopup();
        }
        return true;
    }
    return false;
}

bool MenuBar::MouseMessage(UINT m, POINT pt)
{
    switch (m) {
    case WM_MOUSEMOVE: {
        if (!tracking_) {
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, surface_.Hwnd(), 0};
            tracking_ = TrackMouseEvent(&tme) != FALSE;
        }
        if (const int i = ItemAt(pt); i != hover_) {
            hover_ = i;
            surface_.Invalidate();
            const std::wstring key = (i >= 0 && size_t(i) < items_.size()) ? items_[size_t(i)].key : std::wstring();
            const bool onWeatherItem = (key == L"#weather");
            if (onWeatherItem && weather_.ok && pressed_ < 0) {
                KillTimer(surface_.Hwnd(), kWeatherLeaveTimer);
                if (!weatherPopup_.Visible())
                    SetTimer(surface_.Hwnd(), kWeatherHoverTimer, kWeatherHoverMs, nullptr);
            } else {
                KillTimer(surface_.Hwnd(), kWeatherHoverTimer);
                if (weatherPopup_.Visible() && !weatherPopupHovered_)
                    SetTimer(surface_.Hwnd(), kWeatherLeaveTimer, kWeatherLeaveMs, nullptr);
            }
            if (IsHoverPopupKey(key) && pressed_ < 0) {
                const bool sameOpen = (key == hoverPopupKey_) && hoverPopupVisible && hoverPopupVisible(key);
                if (sameOpen) {
                    hoverPopupPendingKey_.clear();
                    KillTimer(surface_.Hwnd(), kPanelHoverTimer);
                    hoverPopupOutSince_ = 0;
                } else {
                    hoverPopupPendingKey_ = key;
                    SetTimer(surface_.Hwnd(), kPanelHoverTimer, kPanelHoverMs, nullptr);
                }
            } else {
                hoverPopupPendingKey_.clear();
                KillTimer(surface_.Hwnd(), kPanelHoverTimer);
            }
        }
        return true;
    }
    case WM_MOUSELEAVE:
        tracking_ = false;
        KillTimer(surface_.Hwnd(), kWeatherHoverTimer);
        hoverPopupPendingKey_.clear();
        KillTimer(surface_.Hwnd(), kPanelHoverTimer);
        if (weatherPopup_.Visible() && !weatherPopupHovered_)
            SetTimer(surface_.Hwnd(), kWeatherLeaveTimer, kWeatherLeaveMs, nullptr);
        if (pressed_ >= 0 || hover_ >= 0)
            pressed_ = hover_ = -1, surface_.Invalidate();
        return true;
    case WM_LBUTTONDOWN: {
        KillTimer(surface_.Hwnd(), kWeatherHoverTimer);
        hoverPopupPendingKey_.clear();
        KillTimer(surface_.Hwnd(), kPanelHoverTimer);
        HideWeatherPopup(true);
        hoverPopupJustPinned_ = false;
        const int i = ItemAt(pt);
        if (i >= 0) {
            const std::wstring key = items_[size_t(i)].key;
            if (!hoverPopupKey_.empty() && hoverPopupKey_ == key) {
                const bool visible = hoverPopupVisible && hoverPopupVisible(key);
                hoverPopupJustPinned_ = visible && (GetTickCount64() - hoverPopupOpenedAt_ < 450);
                StopHoverWatch();
            } else {
                CloseHoverPopup();
            }
            pressed_ = i;
            surface_.Invalidate();
        } else {
            CloseHoverPopup();
        }
        return true;
    }
    case WM_LBUTTONUP: {
        const int i = ItemAt(pt);
        const bool same = i >= 0 && i == pressed_;
        pressed_ = -1;
        surface_.Invalidate();
        if (same)
            Press(i);
        return true;
    }
    case WM_RBUTTONDOWN: return true;
    case WM_RBUTTONUP: { // a kept app's tray icon: its own menu, as in the tray
        const int i = ItemAt(pt);
        if (i >= 0 && items_[size_t(i)].key.starts_with(L"#app:")) {
            if (const auto tray = TrayFor(std::stoul(items_[size_t(i)].key.substr(5))); tray && onTrayClick)
                onTrayClick(*tray, EntryRect(items_[size_t(i)].key), true);
        } else if (i >= 0 && items_[size_t(i)].key == L"#stats" && onStatsRightClick) {
            POINT spt{};
            GetCursorPos(&spt);
            onStatsRightClick(spt);
        }
        return true;
    }
    default: return false;
    }
}

// A right-hand entry: its panel opens below it.
void MenuBar::Press(int index)
{
    const std::wstring key = items_[size_t(index)].key;
    const RECT anchor = EntryRect(key);
    if (std::exchange(hoverPopupJustPinned_, false)) {
        if (onHoverOpen && IsHoverPopupKey(key))
            onHoverOpen(key, anchor, rect_, true);
        return;
    }
    if (key.starts_with(L"#app:")) { // its tray icon's click when it has one, as in the tray; else the app
        const size_t i = std::stoul(key.substr(5));
        if (const auto tray = TrayFor(i); tray && onTrayClick)
            onTrayClick(*tray, anchor, false);
        else if (i < apps_.size() && onApp)
            onApp(apps_[i]);
    } else if (key == L"#atrium" && onAtrium)
        onAtrium();
    else if (key == L"#settings" && onSettings)
        onSettings();
    else if (key == L"#files" && onFiles)
        onFiles();
    else if (key == L"#clock" && onClock)
        onClock(anchor, rect_);
    else if (key == L"#network" && onWifi)
        onWifi(anchor, rect_);
    else if (key == L"#bluetooth" && onBluetooth)
        onBluetooth(anchor, rect_);
    else if (key == L"#control" && onControl)
        onControl(anchor, rect_);
    else if (key == L"#weather" && onWeather)
        onWeather();
    else if (key == L"#ime" && onIme)
        onIme();
    else if (key == L"#stats" && onStatsClick)
        onStatsClick();
}

void MenuBar::ShowWeatherPopup()
{
    if (!on_ || !shown_ || !weather_.ok)
        return;
    CloseHoverPopup();
    const RECT anchor = EntryRect(L"#weather");
    if (anchor.right <= anchor.left)
        return;
    MONITORINFO mi{sizeof(mi)};
    if (!monitor_ || !GetMonitorInfoW(monitor_, &mi))
        return;
    const float wDip = WidgetWidth(WidgetSize::Large);
    const float hDip = WidgetHeight(WidgetSize::Large);
    const int pw = int(std::lround(wDip * scale_));
    const int ph = int(std::lround(hDip * scale_));
    const int margin = int(std::lround(8.f * scale_));
    const int gap = int(std::lround(6.f * scale_));
    const int anchorCx = (anchor.left + anchor.right) / 2;
    const int minLeft = int(mi.rcMonitor.left) + margin;
    const int maxLeft = std::max(minLeft, int(mi.rcMonitor.right) - margin - pw);
    const int left = std::clamp(anchorCx - pw / 2, minLeft, maxLeft);
    const int top = rect_.bottom + gap;
    weatherPopupHovered_ = false;
    weatherPopup_.Show(RECT{left, top, left + pw, top + ph}, false, POINT{anchorCx, rect_.bottom}, true);
}

void MenuBar::HideWeatherPopup(bool animate)
{
    if (surface_.Hwnd()) {
        KillTimer(surface_.Hwnd(), kWeatherHoverTimer);
        KillTimer(surface_.Hwnd(), kWeatherLeaveTimer);
    }
    weatherPopupHovered_ = false;
    if (weatherPopup_.Visible())
        weatherPopup_.Hide(animate);
}

void MenuBar::PaintWeatherPopup(Canvas& c)
{
    const float fw = WidgetWidth(WidgetSize::Large);
    const float fh = WidgetHeight(WidgetSize::Large);
    if (c.panel) {
        c.Fill(D2D1::RectF(0, 0, fw, fh), kWidgetRadius, c.theme.panel);
        c.Stroke(D2D1::RectF(0, 0, fw, fh), kWidgetRadius, c.theme.border, 1.f);
    }
    WidgetContent content{};
    WidgetWorld world{};
    GetLocalTime(&world.now);
    world.weather = weather_;
    std::vector<WidgetHit> hits;
    const WidgetMaterial mat = (Look() == MenuBarStyle::Dark) ? WidgetMaterial::Dusk : WidgetMaterial::Glass;
    PaintWidget(c, WidgetKind::Weather, WidgetSize::Large, mat, content, world, hits);
    c.MaskRounded(D2D1::RectF(0, 0, fw, fh), kWidgetRadius);
}

bool MenuBar::WeatherPopupMessage(UINT m, WPARAM, LPARAM, LRESULT&)
{
    switch (m) {
    case WM_MOUSEMOVE:
        if (!weatherPopupHovered_) {
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, weatherPopup_.Hwnd(), 0};
            TrackMouseEvent(&tme);
            weatherPopupHovered_ = true;
        }
        if (surface_.Hwnd())
            KillTimer(surface_.Hwnd(), kWeatherLeaveTimer);
        return true;
    case WM_MOUSELEAVE:
        weatherPopupHovered_ = false;
        if (surface_.Hwnd() && weatherPopup_.Visible())
            SetTimer(surface_.Hwnd(), kWeatherLeaveTimer, kWeatherLeaveMs, nullptr);
        return true;
    case WM_LBUTTONUP:
        HideWeatherPopup(true);
        if (onWeather)
            onWeather();
        return true;
    default:
        return false;
    }
}

bool MenuBar::IsHoverPopupKey(const std::wstring& key)
{
    return key == L"#bluetooth" || key == L"#network" || key == L"#control" || key == L"#clock";
}

void MenuBar::ShowHoverPopup(const std::wstring& key)
{
    if (!on_ || !shown_ || !onHoverOpen || !IsHoverPopupKey(key))
        return;
    const RECT anchor = EntryRect(key);
    if (anchor.right <= anchor.left)
        return;
    HideWeatherPopup(true);
    if (!hoverPopupKey_.empty() && hoverPopupKey_ != key) {
        const bool prevCtrl = hoverPopupKey_ != L"#clock";
        const bool nextCtrl = key != L"#clock";
        if (prevCtrl != nextCtrl && onHoverClose)
            onHoverClose(hoverPopupKey_);
    }
    hoverPopupKey_ = key;
    hoverPopupOpenedAt_ = GetTickCount64();
    hoverPopupOutSince_ = 0;
    onHoverOpen(key, anchor, rect_, false);
    if (surface_.Hwnd())
        SetTimer(surface_.Hwnd(), kPanelWatchTimer, kPanelWatchMs, nullptr);
}

void MenuBar::StopHoverWatch()
{
    hoverPopupPendingKey_.clear();
    hoverPopupKey_.clear();
    hoverPopupOpenedAt_ = 0;
    hoverPopupOutSince_ = 0;
    if (surface_.Hwnd()) {
        KillTimer(surface_.Hwnd(), kPanelHoverTimer);
        KillTimer(surface_.Hwnd(), kPanelWatchTimer);
    }
}

void MenuBar::CloseHoverPopup()
{
    const std::wstring key = hoverPopupKey_;
    StopHoverWatch();
    if (!key.empty() && onHoverClose)
        onHoverClose(key);
}

} // namespace atrium
