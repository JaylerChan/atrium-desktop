#include "ui/stats_overlay.h"

#include "localization.h"
#include "log.h"
#include "render/ui_font.h"
#include "shell/displays.h"
#include "ui/stats_format.h"

#include <shellscalingapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <string_view>

namespace atrium {

namespace {

constexpr UINT_PTR kSampleTimer = 0x5310;
constexpr UINT_PTR kRaiseFollowupTimer = 0x5311;
constexpr UINT_PTR kHostSampleTimer = 0x5312;
constexpr UINT kRaiseFollowupMs = 120;
constexpr float kOverlayInsetDip = 14.0f;

StatsOverlay* g_statsOverlay = nullptr;

bool IsTransientShellPopup(std::wstring_view cls)
{
    static constexpr std::wstring_view kTransient[] = {
        L"#32768",
        L"tooltips_class32",
        L"ComboLBox",
        L"IME",
        L"MSCTFIME UI",
        L"SysShadow",
        L"ForegroundStaging",
        L"MultitaskingViewFrame",
        L"Shell_InputSwitchTopLevelWindow",
        L"NotifyIconOverflowWindow",
        L"TopLevelWindowForOverflowXamlIsland",
        L"Xaml_WindowedPopupClass",
        L"XamlExplorerHostIslandWindow",
    };
    return std::ranges::find(kTransient, cls) != std::end(kTransient);
}

bool IsDesktopShellClass(std::wstring_view cls)
{
    return cls == L"Progman" || cls == L"WorkerW" || cls == L"SysShadow";
}

bool AllowTopmostRaise(std::map<HWND, std::pair<int, ULONGLONG>>& raises, HWND target)
{
    const ULONGLONG now = GetTickCount64();
    for (auto it = raises.begin(); it != raises.end();)
        it = (now - it->second.second > 10000 || !IsWindow(it->first)) ? raises.erase(it) : std::next(it);
    auto& count = raises.try_emplace(target, 0, now).first->second;
    return ++count.first <= 6;
}

bool IsWindowAbove(HWND self, HWND other)
{
    for (HWND w = GetWindow(self, GW_HWNDPREV); w; w = GetWindow(w, GW_HWNDPREV)) {
        if (w == other)
            return true;
    }
    return false;
}

bool SystemUsesLightApps()
{
    DWORD light = 0;
    DWORD size = sizeof(light);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme", RRF_RT_REG_DWORD,
                     nullptr, &light, &size) == ERROR_SUCCESS) {
        return light != 0;
    }
    return false;
}

// Draws layered outer drop shadow without darkening the interior of translucent crystal/frosted glass.
void DrawOuterDropShadow(ID2D1DeviceContext* d2d, float scale, D2D1_RECT_F pillDip, float radiusDip)
{
    if (!d2d)
        return;
    winrt::com_ptr<ID2D1Factory> factory;
    d2d->GetFactory(factory.put());
    if (!factory)
        return;

    const D2D1_ROUNDED_RECT innerRr = D2D1::RoundedRect(
        D2D1::RectF(pillDip.left * scale, pillDip.top * scale, pillDip.right * scale, pillDip.bottom * scale), radiusDip * scale, radiusDip * scale);
    winrt::com_ptr<ID2D1RoundedRectangleGeometry> innerGeom;
    if (FAILED(factory->CreateRoundedRectangleGeometry(innerRr, innerGeom.put())))
        return;

    struct ShadowRing {
        float spreadDip;
        float offsetYDip;
        float alpha;
    };
    static constexpr ShadowRing kRings[] = {
        {9.0f, 3.0f, 0.025f},
        {6.0f, 2.0f, 0.038f},
        {3.5f, 1.2f, 0.055f},
        {1.5f, 0.5f, 0.075f},
    };

    winrt::com_ptr<ID2D1SolidColorBrush> brush;
    if (FAILED(d2d->CreateSolidColorBrush(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.05f), brush.put())))
        return;

    for (const ShadowRing& ring : kRings) {
        const float sp = ring.spreadDip;
        const float oy = ring.offsetYDip;
        const D2D1_ROUNDED_RECT outerRr = D2D1::RoundedRect(
            D2D1::RectF((pillDip.left - sp) * scale, (pillDip.top - sp + oy) * scale, (pillDip.right + sp) * scale, (pillDip.bottom + sp + oy) * scale),
            (radiusDip + sp) * scale, (radiusDip + sp) * scale);
        winrt::com_ptr<ID2D1RoundedRectangleGeometry> outerGeom;
        winrt::com_ptr<ID2D1PathGeometry> band;
        winrt::com_ptr<ID2D1GeometrySink> sink;
        if (FAILED(factory->CreateRoundedRectangleGeometry(outerRr, outerGeom.put())) || FAILED(factory->CreatePathGeometry(band.put())) ||
            FAILED(band->Open(sink.put()))) {
            continue;
        }
        if (SUCCEEDED(outerGeom->CombineWithGeometry(innerGeom.get(), D2D1_COMBINE_MODE_EXCLUDE, nullptr, sink.get())) && SUCCEEDED(sink->Close())) {
            brush->SetColor(D2D1::ColorF(0.0f, 0.0f, 0.0f, ring.alpha));
            d2d->FillGeometry(band.get(), brush.get());
        }
    }
}

} // namespace

StatsOverlay::StatsOverlay(HINSTANCE instance, HWND hostHwnd, GlassMenu* menu)
    : hostHwnd_(hostHwnd), menu_(menu), surface_(instance, L"Atrium Performance Monitor", false, kOverlayInsetDip, false, true)
{
    g_statsOverlay = this;
    DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(dwrite_.put()));
    surface_.paint = [this](Canvas& c) { Paint(c); };
    surface_.message = [this](UINT m, WPARAM w, LPARAM l, LRESULT& r) { return HandleSurfaceMessage(m, w, l, r); };
}

StatsOverlay::~StatsOverlay() { Shutdown(); }

void StatsOverlay::Apply(const Settings& s)
{
    if (shutdown_)
        return;

    const bool wasEnabled = enabled_;
    const bool refreshChanged = refreshMs_ != s.statsRefreshMs;

    enabled_ = s.statsOverlay;
    if (!wasEnabled && enabled_)
        hiddenByHotkey_ = false;
    if (!enabled_)
        hiddenByHotkey_ = false;

    clickThrough_ = s.statsClickThrough;
    placement_ = s.statsPlacement;
    menuBarOn_ = s.menuBar;
    glassMode_ = s.statsGlassMode;
    theme_ = s.statsTheme;
    scalePct_ = s.statsScale;
    refreshMs_ = s.statsRefreshMs;
    showVram_ = s.statsShowVram;
    hotkeys_ = s.statsHotkeys;
    remoteVisible_ = s.remoteVisible;
    customPos_ = s.statsCustomPos;
    posX_ = s.statsPosX;
    posY_ = s.statsPosY;

    if (refreshChanged) {
        if (timerActive_ && surface_.Hwnd()) {
            KillTimer(surface_.Hwnd(), kSampleTimer);
            SetTimer(surface_.Hwnd(), kSampleTimer, static_cast<UINT>(refreshMs_), nullptr);
        }
        if (hostTimerActive_ && hostHwnd_) {
            KillTimer(hostHwnd_, kHostSampleTimer);
            SetTimer(hostHwnd_, kHostSampleTimer, static_cast<UINT>(refreshMs_), nullptr);
        }
    }

    ReconcileState(true);
}

bool StatsOverlay::HandleHotkey(WPARAM hotkeyId)
{
    if (shutdown_ || !enabled_)
        return false;

    if (hotkeyId == kHotkeyToggleVisible) {
        hiddenByHotkey_ = !hiddenByHotkey_;
        Log(L"stats: %s by shortcut", hiddenByHotkey_ ? L"hidden" : L"shown");
        ReconcileState(false);
        return true;
    }
    if (hotkeyId == kHotkeyToggleClickThrough) {
        if (placement_ == L"menubar")
            return false;
        clickThrough_ = !clickThrough_;
        surface_.SetClickThrough(clickThrough_);
        Log(L"stats: click-through %s by shortcut", clickThrough_ ? L"on" : L"off");
        if (onClickThroughChanged)
            onClickThroughChanged(clickThrough_);
        return true;
    }
    return false;
}

void StatsOverlay::RefreshDisplays()
{
    if (shutdown_ || !surface_.Visible())
        return;
    ComputeLayoutDip();
    float scale = 1.0f;
    const RECT target = TargetRectPx(scale);
    surface_.Move(target);
    surface_.Invalidate();
    GuardStacking(L"display", true);
}

void StatsOverlay::OnThemeOrWorkAreaChanged()
{
    if (shutdown_ || !surface_.Visible())
        return;
    RefreshDisplays();
}

void StatsOverlay::ReloadLanguage()
{
    if (shutdown_ || !surface_.Visible())
        return;
    surface_.Invalidate();
}

void StatsOverlay::Shutdown()
{
    if (shutdown_)
        return;
    shutdown_ = true;
    UnhookEvents();
    UnregisterHotkeys();
    if (hostTimerActive_ && hostHwnd_) {
        KillTimer(hostHwnd_, kHostSampleTimer);
        hostTimerActive_ = false;
    }
    PublishMenuBarStats(true);
    if (surface_.Hwnd()) {
        if (timerActive_) {
            KillTimer(surface_.Hwnd(), kSampleTimer);
            timerActive_ = false;
        }
        KillTimer(surface_.Hwnd(), kRaiseFollowupTimer);
    }
    raises_.clear();
    lastCover_ = nullptr;
    dragging_ = false;
    surface_.Hide(false);
    fps_.Stop();
    if (telemetryReady_) {
        telemetry_.Shutdown();
        telemetryReady_ = false;
    }
    if (g_statsOverlay == this)
        g_statsOverlay = nullptr;
}

void CALLBACK StatsOverlay::WinEvent(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG idObject, LONG idChild, DWORD, DWORD)
{
    if (!g_statsOverlay || idObject != OBJID_WINDOW || idChild != CHILDID_SELF || !hwnd)
        return;
    if (event == EVENT_OBJECT_SHOW && (GetAncestor(hwnd, GA_ROOT) != hwnd || !IsWindowVisible(hwnd)))
        return;
    g_statsOverlay->ScheduleTopmostCheck(event == EVENT_SYSTEM_FOREGROUND ? L"foreground" : event == EVENT_OBJECT_SHOW ? L"show" : L"window");
}

void StatsOverlay::SyncHooks()
{
    const bool want = !shutdown_ && enabled_ && !hiddenByHotkey_ && surface_.Visible();
    if (!want) {
        UnhookEvents();
        return;
    }
    static constexpr DWORD kEvents[4] = {
        EVENT_SYSTEM_FOREGROUND,
        EVENT_OBJECT_SHOW,
        EVENT_SYSTEM_MINIMIZEEND,
        EVENT_SYSTEM_MOVESIZEEND,
    };
    for (size_t i = 0; i < hooks_.size(); ++i) {
        if (!hooks_[i]) {
            hooks_[i] = SetWinEventHook(kEvents[i], kEvents[i], nullptr, &StatsOverlay::WinEvent, 0, 0,
                                        WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
        }
    }
}

void StatsOverlay::UnhookEvents()
{
    for (HWINEVENTHOOK& h : hooks_) {
        if (h) {
            UnhookWinEvent(h);
            h = nullptr;
        }
    }
}

void StatsOverlay::ScheduleTopmostCheck(const wchar_t* why)
{
    GuardStacking(why, false);
    if (surface_.Visible() && surface_.Hwnd())
        SetTimer(surface_.Hwnd(), kRaiseFollowupTimer, kRaiseFollowupMs, nullptr);
}

void StatsOverlay::ForceRaiseTopmost(HWND cover)
{
    const HWND self = surface_.Hwnd();
    if (!self)
        return;
    surface_.RaiseTopmost(false);
    const bool stillLostTopmost = (GetWindowLongPtrW(self, GWL_EXSTYLE) & WS_EX_TOPMOST) == 0;
    const bool stillCovered = cover != nullptr && IsWindow(cover) && IsWindowAbove(self, cover);
    if (stillLostTopmost || stillCovered) {
        inTopmostBounce_ = true;
        surface_.RaiseTopmost(true);
        inTopmostBounce_ = false;
    }
}

void StatsOverlay::GuardStacking(const wchar_t* why, bool force)
{
    const HWND self = surface_.Hwnd();
    if (shutdown_ || !enabled_ || hiddenByHotkey_ || !surface_.Visible() || !self)
        return;
    if (dragging_ || (menu_ && menu_->Visible()))
        return;

    const bool lostTopmost = (GetWindowLongPtrW(self, GWL_EXSTYLE) & WS_EX_TOPMOST) == 0;
    RECT selfRect{};
    if (!GetWindowRect(self, &selfRect))
        return;

    const DWORD selfPid = GetCurrentProcessId();
    HWND nonTopmostCover = nullptr;
    HWND topmostCover = nullptr;
    for (HWND w = GetTopWindow(nullptr); w && w != self; w = GetWindow(w, GW_HWNDNEXT)) {
        if (!IsWindowVisible(w) || IsIconic(w))
            continue;
        DWORD pid = 0;
        GetWindowThreadProcessId(w, &pid);
        if (pid == selfPid || IsCloakedWindow(w))
            continue;
        const LONG_PTR ex = GetWindowLongPtrW(w, GWL_EXSTYLE);
        if (IsClickThroughLayered(ex))
            continue;
        wchar_t cls[96] = {};
        GetClassNameW(w, cls, 96);
        if ((ex & WS_EX_TOPMOST) == 0) {
            if (!IsDesktopShellClass(cls) && !nonTopmostCover) {
                nonTopmostCover = w;
                break;
            }
            continue;
        }
        RECT r{}, overlap{};
        if (!GetWindowRect(w, &r) || !IntersectRect(&overlap, &r, &selfRect))
            continue;
        if (IsTransientShellPopup(cls))
            continue;
        if (!topmostCover)
            topmostCover = w;
    }

    HWND cover = nonTopmostCover ? nonTopmostCover : topmostCover;
    if (force || lostTopmost || nonTopmostCover != nullptr) {
        ForceRaiseTopmost(cover);
    } else if (topmostCover != nullptr && AllowTopmostRaise(raises_, topmostCover)) {
        ForceRaiseTopmost(topmostCover);
    } else {
        return;
    }

    if (cover != lastCover_ || lostTopmost) {
        wchar_t cls[64] = {};
        if (cover)
            GetClassNameW(cover, cls, 64);
        else
            wcscpy_s(cls, L"(self)");
        Log(L"stats: raised over %s (%s%s)", cls, why ? why : L"check", lostTopmost ? L", lost topmost" : L"");
        lastCover_ = cover;
    }
}

void StatsOverlay::SyncHotkeys()
{
    const bool want = !shutdown_ && enabled_ && hotkeys_ && hostHwnd_ != nullptr;
    if (want == hotkeysRegistered_)
        return;
    if (want) {
        const bool okVis = RegisterHotKey(hostHwnd_, kHotkeyToggleVisible, MOD_CONTROL | MOD_SHIFT | MOD_NOREPEAT, 'O') != FALSE;
        const bool okClick = RegisterHotKey(hostHwnd_, kHotkeyToggleClickThrough, MOD_CONTROL | MOD_SHIFT | MOD_NOREPEAT, 'T') != FALSE;
        if (!okVis || !okClick)
            Log(L"stats: hotkey registration partial (O=%d, T=%d)", okVis ? 1 : 0, okClick ? 1 : 0);
        hotkeysRegistered_ = true;
    } else {
        UnregisterHotkeys();
    }
}

void StatsOverlay::UnregisterHotkeys()
{
    if (!hotkeysRegistered_ || !hostHwnd_)
        return;
    UnregisterHotKey(hostHwnd_, kHotkeyToggleVisible);
    UnregisterHotKey(hostHwnd_, kHotkeyToggleClickThrough);
    hotkeysRegistered_ = false;
}

void StatsOverlay::SampleTelemetry()
{
    lastSnap_ = telemetry_.Sample();
    if (!fps_.IsActive())
        fps_.Start();
    lastEtwActive_ = fps_.SampleForegroundFps(lastFps_);
    hasSample_ = true;
}

void StatsOverlay::PublishMenuBarStats(bool clear)
{
    if (!onMenuBarStats)
        return;
    if (clear) {
        onMenuBarStats(L"", L"");
        return;
    }
    std::wstring full, compact;
    FormatStatsMenuBarStrings(lastSnap_, lastFps_, lastEtwActive_, showVram_, full, compact);
    onMenuBarStats(full, compact);
}

bool StatsOverlay::HandleHostTimer(WPARAM timerId)
{
    if (timerId != kHostSampleTimer)
        return false;
    if (!shutdown_ && enabled_ && !hiddenByHotkey_ && placement_ == L"menubar" && menuBarOn_) {
        SampleTelemetry();
        PublishMenuBarStats(false);
    }
    return true;
}

void StatsOverlay::ReconcileState(bool forceReposition)
{
    SyncHotkeys();
    const bool wantActive = enabled_ && !hiddenByHotkey_;
    const bool wantMenuBar = wantActive && placement_ == L"menubar" && menuBarOn_;
    const bool wantFloating = wantActive && placement_ != L"menubar";
    if (!wantFloating) {
        UnhookEvents();
        if (surface_.Hwnd()) {
            if (timerActive_) {
                KillTimer(surface_.Hwnd(), kSampleTimer);
                timerActive_ = false;
            }
            KillTimer(surface_.Hwnd(), kRaiseFollowupTimer);
        }
        raises_.clear();
        lastCover_ = nullptr;
        dragging_ = false;
        surface_.Hide(false);
    }
    if (!wantMenuBar) {
        if (hostTimerActive_ && hostHwnd_) {
            KillTimer(hostHwnd_, kHostSampleTimer);
            hostTimerActive_ = false;
        }
        PublishMenuBarStats(true);
    }
    if (!wantFloating && !wantMenuBar) {
        fps_.Stop();
        return;
    }

    if (!telemetryReady_) {
        telemetry_.Init();
        telemetryReady_ = true;
    }
    if (!fps_.IsActive())
        fps_.Start();
    if (!hasSample_)
        SampleTelemetry();

    if (wantMenuBar) {
        PublishMenuBarStats(false);
        if (!hostTimerActive_ && hostHwnd_) {
            SetTimer(hostHwnd_, kHostSampleTimer, static_cast<UINT>(refreshMs_), nullptr);
            hostTimerActive_ = true;
        }
        return;
    }

    surface_.SetClickThrough(clickThrough_);
    surface_.SetGlassless(glassMode_ != L"liquid" || remoteVisible_);

    ComputeLayoutDip();
    surface_.SetRadius(contentHDip_ * 0.5f);

    float scale = 1.0f;
    const RECT prevRect = surface_.Rect();
    RECT target = TargetRectPx(scale);
    if (surface_.Visible() && !forceReposition && customPos_) {
        const LONG oldW = prevRect.right - prevRect.left;
        const LONG newW = target.right - target.left;
        if (oldW > 0 && oldW != newW) {
            int nx = prevRect.left + int(oldW - newW);
            int ny = prevRect.top;
            HMONITOR mon = MonitorFromPoint(POINT{nx + int(newW / 2), ny + int((target.bottom - target.top) / 2)}, MONITOR_DEFAULTTONEAREST);
            ClampToWorkArea(mon, int(newW), int(target.bottom - target.top), nx, ny);
            target = RECT{nx, ny, nx + newW, ny + (target.bottom - target.top)};
            posX_ = nx;
            posY_ = ny;
        }
    }

    if (!surface_.Visible()) {
        UpdateSurroundingLuma(target, true);
        const POINT anchor{(target.left + target.right) / 2, (target.top + target.bottom) / 2};
        surface_.Show(target, false, anchor, false, true);
    } else {
        UpdateSurroundingLuma(target, true);
        surface_.Move(target);
        surface_.Invalidate();
    }

    if (!timerActive_ && surface_.Hwnd()) {
        SetTimer(surface_.Hwnd(), kSampleTimer, static_cast<UINT>(refreshMs_), nullptr);
        timerActive_ = true;
    }
    SyncHooks();
    GuardStacking(L"reconcile", true);
}

void StatsOverlay::SampleAndPaint(bool repositionOnWidthChange)
{
    if (!enabled_ || hiddenByHotkey_ || !surface_.Visible())
        return;

    GuardStacking(L"sample", false);

    const bool prevGpuAvail = lastSnap_.gpuAvailable;
    SampleTelemetry();

    if (repositionOnWidthChange && prevGpuAvail != lastSnap_.gpuAvailable) {
        const RECT oldRect = surface_.Rect();
        ComputeLayoutDip();
        surface_.SetRadius(contentHDip_ * 0.5f);
        float scale = 1.0f;
        RECT target = TargetRectPx(scale);
        if (customPos_) {
            const LONG oldW = oldRect.right - oldRect.left;
            const LONG newW = target.right - target.left;
            int nx = oldRect.left + int(oldW - newW);
            int ny = oldRect.top;
            HMONITOR mon = MonitorFromPoint(POINT{nx + int(newW / 2), ny + int((target.bottom - target.top) / 2)}, MONITOR_DEFAULTTONEAREST);
            ClampToWorkArea(mon, int(newW), int(target.bottom - target.top), nx, ny);
            target = RECT{nx, ny, nx + newW, ny + (target.bottom - target.top)};
        }
        surface_.Move(target);
    }
    UpdateSurroundingLuma(surface_.Rect(), false);
    surface_.Invalidate();
}

void StatsOverlay::UpdateSurroundingLuma(const RECT& pillRect, bool force)
{
    if (!remoteVisible_ || glassMode_ != L"liquid" || theme_ != L"auto")
        return;
    const ULONGLONG now = GetTickCount64();
    const HWND fg = GetForegroundWindow();
    const bool fgChanged = (fg != lastLumaFg_);
    const ULONGLONG minInterval = fgChanged ? 1500ULL : 3000ULL;
    if (!force && lastLumaSampleMs_ != 0 && (now - lastLumaSampleMs_) < minInterval)
        return;
    lastLumaSampleMs_ = now;
    lastLumaFg_ = fg;

    HMONITOR mon = MonitorFromRect(&pillRect, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{sizeof(mi)};
    if (!GetMonitorInfoW(mon, &mi))
        return;
    const RECT& mb = mi.rcMonitor;
    const int midY = (pillRect.top + pillRect.bottom) / 2;
    const int midX = (pillRect.left + pillRect.right) / 2;
    const POINT probes[] = {
        {pillRect.left - 8, midY},
        {pillRect.right + 8, midY},
        {midX, pillRect.bottom + 8},
        {midX, pillRect.top - 8},
    };
    HDC scr = GetDC(nullptr);
    if (!scr)
        return;
    double sumLuma = 0.0;
    int count = 0;
    for (const POINT& pt : probes) {
        if (!PtInRect(&mb, pt) || PtInRect(&pillRect, pt))
            continue;
        const COLORREF rgb = GetPixel(scr, pt.x, pt.y);
        if (rgb == CLR_INVALID)
            continue;
        const double luma = (0.2126 * GetRValue(rgb) + 0.7152 * GetGValue(rgb) + 0.0722 * GetBValue(rgb)) / 255.0;
        sumLuma += luma;
        ++count;
    }
    ReleaseDC(nullptr, scr);
    if (count <= 0)
        return;
    const double avg = sumLuma / double(count);
    if (!surroundingLightBg_ && avg > 0.54)
        surroundingLightBg_ = true;
    else if (surroundingLightBg_ && avg < 0.46)
        surroundingLightBg_ = false;
}

void StatsOverlay::ComputeLayoutDip()
{
    const bool gpuAvail = hasSample_ ? lastSnap_.gpuAvailable : true;
    if (lastMeasuredScalePct_ == scalePct_ && lastMeasuredShowVram_ == showVram_ && lastMeasuredGpuAvail_ == gpuAvail && contentWDip_ > 0.0f)
        return;

    lastMeasuredScalePct_ = scalePct_;
    lastMeasuredShowVram_ = showVram_;
    lastMeasuredGpuAvail_ = gpuAvail;

    const float s = static_cast<float>(scalePct_) / 100.0f;
    contentHDip_ = 34.0f * s;
    padX_ = 10.5f * s;
    endPadX_ = 15.0f * s;
    segGapX_ = 4.5f * s;
    lblFontDip_ = 9.75f * s;
    valFontDip_ = 12.0f * s;

    auto measurePair = [&](const std::wstring& lbl, const std::wstring& val) -> float {
        const float w1 = MeasureUiText(dwrite_.get(), lbl, lblFontDip_, DWRITE_FONT_WEIGHT_BOLD);
        const float w2 = MeasureUiText(dwrite_.get(), val, valFontDip_, DWRITE_FONT_WEIGHT_BOLD);
        return std::ceil(w1 + segGapX_ + w2);
    };

    segW_[0] = measurePair(L"FPS", L"999");
    segW_[1] = measurePair(L"CPU", L"100%");
    const std::wstring gpuSample = gpuAvail ? (showVram_ ? L"100% · 99°C · 199W · 16.0G" : L"100% · 99°C · 199W") : L"N/A";
    segW_[2] = measurePair(L"GPU", gpuSample);
    segW_[3] = measurePair(L"MEM", L"100%");

    contentWDip_ = endPadX_ * 2.0f + segW_[0] + segW_[1] + segW_[2] + segW_[3] + padX_ * 6.0f;
}

float StatsOverlay::MonitorScaleAt(int x, int y, HMONITOR* outMonitor) const
{
    const HMONITOR mon = MonitorFromPoint(POINT{x, y}, customPos_ ? MONITOR_DEFAULTTONEAREST : MONITOR_DEFAULTTOPRIMARY);
    if (outMonitor)
        *outMonitor = mon;
    UINT dpi = 96, dpiY = 96;
    if (mon && SUCCEEDED(GetDpiForMonitor(mon, MDT_EFFECTIVE_DPI, &dpi, &dpiY)) && dpi > 0)
        return static_cast<float>(dpi) / 96.0f;
    return 1.0f;
}

void StatsOverlay::ClampToWorkArea(HMONITOR monitor, int w, int h, int& x, int& y) const
{
    MONITORINFO mi{sizeof(mi)};
    if (!monitor || !GetMonitorInfoW(monitor, &mi))
        return;
    const RECT& wa = mi.rcWork;
    const int minX = static_cast<int>(wa.left);
    const int maxX = std::max(minX, static_cast<int>(wa.right) - w);
    const int minY = static_cast<int>(wa.top);
    const int maxY = std::max(minY, static_cast<int>(wa.bottom) - h);
    x = std::clamp(x, minX, maxX);
    y = std::clamp(y, minY, maxY);
}

RECT StatsOverlay::TargetRectPx(float& outScale) const
{
    HMONITOR mon = nullptr;
    if (!customPos_) {
        mon = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
        UINT dpi = 96, dpiY = 96;
        if (mon && SUCCEEDED(GetDpiForMonitor(mon, MDT_EFFECTIVE_DPI, &dpi, &dpiY)) && dpi > 0)
            outScale = static_cast<float>(dpi) / 96.0f;
        else
            outScale = 1.0f;
        const int w = std::max(1, static_cast<int>(std::lround(contentWDip_ * outScale)));
        const int h = std::max(1, static_cast<int>(std::lround(contentHDip_ * outScale)));
        MONITORINFO mi{sizeof(mi)};
        RECT wa{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
        if (mon && GetMonitorInfoW(mon, &mi))
            wa = mi.rcWork;
        const int margin = static_cast<int>(std::lround(20.0f * outScale));
        int x = static_cast<int>(wa.right) - w - margin;
        int y = static_cast<int>(wa.top) + margin;
        ClampToWorkArea(mon, w, h, x, y);
        return RECT{x, y, x + w, y + h};
    }

    outScale = MonitorScaleAt(posX_, posY_, &mon);
    const int w = std::max(1, static_cast<int>(std::lround(contentWDip_ * outScale)));
    const int h = std::max(1, static_cast<int>(std::lround(contentHDip_ * outScale)));
    // Re-probe center in case left/top sits near a monitor edge.
    outScale = MonitorScaleAt(posX_ + w / 2, posY_ + h / 2, &mon);
    const int w2 = std::max(1, static_cast<int>(std::lround(contentWDip_ * outScale)));
    const int h2 = std::max(1, static_cast<int>(std::lround(contentHDip_ * outScale)));
    int x = posX_;
    int y = posY_;
    ClampToWorkArea(mon, w2, h2, x, y);
    return RECT{x, y, x + w2, y + h2};
}

void StatsOverlay::ShowContextMenu(POINT screenPt)
{
    if (!menu_)
        return;
    const bool inBar = (placement_ == L"menubar");
    std::vector<MenuEntry> entries;
    if (!inBar)
        entries.push_back({Tr(L"Click-through (Ctrl+Shift+T)"), CmdClickThrough, clickThrough_});
    entries.push_back({Tr(L"Show GPU memory (VRAM)"), CmdShowVram, showVram_});
    entries.push_back({inBar ? Tr(L"Switch to floating capsule") : Tr(L"Dock in top menu bar"), CmdSwitchPlacement});
    if (!inBar)
        entries.push_back({Tr(L"Reset position to top-right"), CmdResetPos});
    entries.push_back({});
    entries.push_back({Tr(L"Smart memory clean"), CmdQuickMemClean});
    entries.push_back({Tr(L"Memory Cleaner panel…"), CmdOpenMemClean});
    entries.push_back({});
    entries.push_back({Tr(L"Performance monitor settings…"), CmdOpenSettings});
    entries.push_back({Tr(L"Hide overlay (Ctrl+Shift+O)"), CmdHideOverlay});

    menu_->Open(std::move(entries), screenPt, MenuPlace::Below, [this](int cmd) {
        switch (cmd) {
        case CmdClickThrough:
            clickThrough_ = !clickThrough_;
            surface_.SetClickThrough(clickThrough_);
            if (onClickThroughChanged)
                onClickThroughChanged(clickThrough_);
            break;
        case CmdShowVram:
            showVram_ = !showVram_;
            if (onShowVramChanged)
                onShowVramChanged(showVram_);
            if (placement_ == L"menubar")
                PublishMenuBarStats(false);
            else
                SampleAndPaint(true);
            break;
        case CmdSwitchPlacement: {
            const std::wstring next = (placement_ == L"menubar") ? L"floating" : L"menubar";
            placement_ = next;
            if (onPlacementChanged)
                onPlacementChanged(next);
            break;
        }
        case CmdResetPos:
            customPos_ = false;
            posX_ = 0;
            posY_ = 0;
            if (onResetPosition)
                onResetPosition();
            RefreshDisplays();
            break;
        case CmdQuickMemClean:
            if (onQuickMemClean)
                onQuickMemClean();
            break;
        case CmdOpenMemClean:
            if (onOpenMemClean)
                onOpenMemClean();
            break;
        case CmdOpenSettings:
            if (onOpenSettings)
                onOpenSettings();
            break;
        case CmdHideOverlay:
            hiddenByHotkey_ = true;
            ReconcileState(false);
            break;
        default: break;
        }
    });
}

bool StatsOverlay::HandleSurfaceMessage(UINT m, WPARAM w, LPARAM l, LRESULT& result)
{
    result = 0;
    if (m == WM_TIMER && w == kSampleTimer) {
        SampleAndPaint(true);
        return true;
    }
    if (m == WM_TIMER && w == kRaiseFollowupTimer) {
        KillTimer(surface_.Hwnd(), kRaiseFollowupTimer);
        GuardStacking(L"followup", false);
        return true;
    }
    if (m == WM_WINDOWPOSCHANGING && !inTopmostBounce_ && enabled_ && !hiddenByHotkey_ && surface_.Visible()) {
        auto* wp = reinterpret_cast<WINDOWPOS*>(l);
        if (wp && !(wp->flags & SWP_HIDEWINDOW) && !(wp->flags & SWP_NOZORDER) && wp->hwndInsertAfter != HWND_TOPMOST) {
            bool allowAfter = false;
            if (wp->hwndInsertAfter != nullptr && wp->hwndInsertAfter != HWND_TOP && wp->hwndInsertAfter != HWND_BOTTOM &&
                wp->hwndInsertAfter != HWND_NOTOPMOST) {
                DWORD pid = 0;
                GetWindowThreadProcessId(wp->hwndInsertAfter, &pid);
                allowAfter = (pid == GetCurrentProcessId());
            }
            if (!allowAfter)
                wp->hwndInsertAfter = HWND_TOPMOST;
        }
        return false;
    }
    if (clickThrough_)
        return false;

    if (m == WM_LBUTTONDOWN) {
        dragging_ = true;
        movedDuringDrag_ = false;
        GetCursorPos(&dragCursorStart_);
        dragStartRect_ = surface_.Rect();
        SetCapture(surface_.Hwnd());
        const float s = std::max(surface_.Scale(), 0.5f);
        surface_.Ripple(static_cast<float>(GET_X_LPARAM(l)) / s, static_cast<float>(GET_Y_LPARAM(l)) / s);
        return true;
    }
    if (m == WM_MOUSEMOVE && dragging_) {
        POINT cur{};
        GetCursorPos(&cur);
        const int dx = cur.x - dragCursorStart_.x;
        const int dy = cur.y - dragCursorStart_.y;
        if (std::abs(dx) > 2 || std::abs(dy) > 2)
            movedDuringDrag_ = true;
        const int width = static_cast<int>(dragStartRect_.right - dragStartRect_.left);
        const int height = static_cast<int>(dragStartRect_.bottom - dragStartRect_.top);
        int nx = static_cast<int>(dragStartRect_.left) + dx;
        int ny = static_cast<int>(dragStartRect_.top) + dy;
        HMONITOR mon = MonitorFromPoint(POINT{nx + width / 2, ny + height / 2}, MONITOR_DEFAULTTONEAREST);
        ClampToWorkArea(mon, width, height, nx, ny);
        surface_.Move(RECT{nx, ny, nx + width, ny + height});
        return true;
    }
    if ((m == WM_LBUTTONUP || m == WM_CAPTURECHANGED) && dragging_) {
        dragging_ = false;
        if (GetCapture() == surface_.Hwnd())
            ReleaseCapture();
        if (movedDuringDrag_) {
            const RECT r = surface_.Rect();
            customPos_ = true;
            posX_ = static_cast<int>(r.left);
            posY_ = static_cast<int>(r.top);
            UpdateSurroundingLuma(r, true);
            if (onMoved)
                onMoved(posX_, posY_);
        }
        return true;
    }
    if (m == WM_RBUTTONUP) {
        POINT pt{};
        GetCursorPos(&pt);
        ShowContextMenu(pt);
        return true;
    }
    return false;
}

void StatsOverlay::Paint(Canvas& c)
{
    ComputeLayoutDip();
    const D2D1_RECT_F pill = D2D1::RectF(0.0f, 0.0f, contentWDip_, contentHDip_);
    const float radius = contentHDip_ * 0.5f;
    const float s = static_cast<float>(scalePct_) / 100.0f;

    const bool isLiquid = (glassMode_ == L"liquid");
    const bool liveLiquid = isLiquid && remoteVisible_;
    const bool useAdaptiveLiquid = isLiquid && (theme_ == L"auto") && !c.panel && !remoteVisible_;
    const bool sysLight = SystemUsesLightApps();
    const bool lightInk = useAdaptiveLiquid ? (c.inkDark < 0.5f)
                                            : (liveLiquid && theme_ == L"auto") ? !surroundingLightBg_
                                            : (theme_ == L"dark") ? true
                                            : (theme_ == L"light") ? false
                                            : !sysLight;

    if (!useAdaptiveLiquid) {
        c.ink.dark.clear();
        c.inkDark = lightInk ? 0.0f : 1.0f;
        c.theme = Theme::For(!lightInk);
    }
    c.halo = true;

    if (liveLiquid) {
        // Under remoteVisible=true, PanelGlassHost locks glass to the desktop wallpaper; render live translucent
        // DWM liquid glass over foreground apps instead while adapting ink from surrounding pixels.
        DrawOuterDropShadow(c.D2D(), c.scale, pill, radius);
        const D2D1_COLOR_F body =
            lightInk ? D2D1::ColorF(0.08f, 0.10f, 0.15f, 0.24f) : D2D1::ColorF(0.96f, 0.98f, 1.00f, 0.22f);
        c.Fill(pill, radius, body);
        c.Gradient(pill, radius, D2D1::ColorF(1.0f, 1.0f, 1.0f, lightInk ? 0.14f : 0.26f),
                   D2D1::ColorF(1.0f, 1.0f, 1.0f, lightInk ? 0.02f : 0.04f), true);
        const D2D1_COLOR_F outerRim =
            lightInk ? D2D1::ColorF(0.84f, 0.91f, 1.0f, 0.42f) : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.72f);
        c.Stroke(pill, radius, outerRim, 1.2f);
        const D2D1_RECT_F innerPill = D2D1::RectF(1.0f, 1.0f, contentWDip_ - 1.0f, contentHDip_ - 1.0f);
        c.Stroke(innerPill, std::max(0.0f, radius - 1.0f), D2D1::ColorF(1.0f, 1.0f, 1.0f, lightInk ? 0.18f : 0.36f), 0.75f);
    } else if (isLiquid) {
        if (c.panel) {
            c.Fill(pill, radius, c.theme.panel);
            c.Stroke(pill, radius, c.theme.border, 1.0f);
        } else if (theme_ == L"dark") {
            c.Fill(pill, radius, D2D1::ColorF(0x0E1119, 0.36f));
        } else if (theme_ == L"light") {
            c.Fill(pill, radius, D2D1::ColorF(0xF7FAFF, 0.30f));
        }
    } else {
        DrawOuterDropShadow(c.D2D(), c.scale, pill, radius);
        if (glassMode_ == L"crystal") {
            const D2D1_COLOR_F body = lightInk ? D2D1::ColorF(0.08f, 0.09f, 0.13f, 0.46f) : D2D1::ColorF(0.96f, 0.98f, 1.00f, 0.36f);
            c.Fill(pill, radius, body);
            c.Gradient(pill, radius, D2D1::ColorF(1.0f, 1.0f, 1.0f, lightInk ? 0.07f : 0.14f), D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.0f), true);
            const D2D1_COLOR_F outerRim = lightInk ? D2D1::ColorF(0.76f, 0.86f, 1.0f, 0.42f) : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.68f);
            c.Stroke(pill, radius, outerRim, 1.25f);
            const D2D1_RECT_F innerPill = D2D1::RectF(1.0f, 1.0f, contentWDip_ - 1.0f, contentHDip_ - 1.0f);
            c.Stroke(innerPill, std::max(0.0f, radius - 1.0f), D2D1::ColorF(1.0f, 1.0f, 1.0f, lightInk ? 0.16f : 0.35f), 0.75f);
        } else {
            const D2D1_COLOR_F body = lightInk ? D2D1::ColorF(0.09f, 0.10f, 0.14f, 0.74f) : D2D1::ColorF(0.96f, 0.97f, 0.99f, 0.74f);
            c.Fill(pill, radius, body);
            c.Gradient(pill, radius, D2D1::ColorF(1.0f, 1.0f, 1.0f, lightInk ? 0.05f : 0.12f), D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.0f), true);
            const D2D1_COLOR_F border = lightInk ? D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.22f) : D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.14f);
            c.Stroke(pill, radius, border, 1.0f);
        }
    }

    const D2D1_COLOR_F inkPrimary = useAdaptiveLiquid ? c.theme.text : (lightInk ? D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.96f) : D2D1::ColorF(0.07f, 0.08f, 0.09f, 0.94f));
    const D2D1_COLOR_F inkMuted = useAdaptiveLiquid ? c.theme.subtext : (lightInk ? D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.72f) : D2D1::ColorF(0.07f, 0.08f, 0.09f, 0.64f));
    const D2D1_COLOR_F dividerCol = useAdaptiveLiquid ? c.theme.divider : (lightInk ? D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.24f) : D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.16f));
    const D2D1_COLOR_F accentBlue = lightInk ? D2D1::ColorF(56.f / 255.f, 168.f / 255.f, 1.0f, 1.0f) : D2D1::ColorF(0.0f, 112.f / 255.f, 240.f / 255.f, 1.0f);
    const D2D1_COLOR_F warnOrange = lightInk ? D2D1::ColorF(1.0f, 166.f / 255.f, 30.f / 255.f, 1.0f) : D2D1::ColorF(212.f / 255.f, 110.f / 255.f, 0.0f, 1.0f);
    const D2D1_COLOR_F warnRed = lightInk ? D2D1::ColorF(1.0f, 82.f / 255.f, 72.f / 255.f, 1.0f) : D2D1::ColorF(220.f / 255.f, 45.f / 255.f, 38.f / 255.f, 1.0f);

    wchar_t fpsBuf[24]{};
    D2D1_COLOR_F fpsColor = inkMuted;
    if (!lastEtwActive_) {
        wcscpy_s(fpsBuf, L"--");
        fpsColor = warnOrange;
    } else if (lastFps_ >= 0) {
        swprintf_s(fpsBuf, L"%d", lastFps_);
        fpsColor = accentBlue;
    } else {
        wcscpy_s(fpsBuf, L"--");
    }

    wchar_t cpuBuf[24]{};
    swprintf_s(cpuBuf, L"%d%%", lastSnap_.cpuPercent);

    wchar_t gpuBuf[64]{};
    D2D1_COLOR_F gpuColor = inkPrimary;
    if (lastSnap_.gpuAvailable) {
        if (showVram_ && lastSnap_.vramTotalMb > 0) {
            const double vramGb = static_cast<double>(lastSnap_.vramUsedMb) / 1024.0;
            swprintf_s(gpuBuf, L"%d%% · %d°C · %.0fW · %.1fG", lastSnap_.gpuPercent, lastSnap_.gpuTempC, static_cast<double>(lastSnap_.gpuPowerW), vramGb);
        } else {
            swprintf_s(gpuBuf, L"%d%% · %d°C · %.0fW", lastSnap_.gpuPercent, lastSnap_.gpuTempC, static_cast<double>(lastSnap_.gpuPowerW));
        }
        if (lastSnap_.gpuTempC >= 85)
            gpuColor = warnRed;
        else if (lastSnap_.gpuTempC >= 75)
            gpuColor = warnOrange;
    } else {
        wcscpy_s(gpuBuf, L"N/A");
        gpuColor = inkMuted;
    }

    wchar_t memBuf[24]{};
    swprintf_s(memBuf, L"%d%%", lastSnap_.memPercent);
    D2D1_COLOR_F memColor = inkPrimary;
    if (lastSnap_.memPercent >= 92)
        memColor = warnRed;
    else if (lastSnap_.memPercent >= 85)
        memColor = warnOrange;

    auto drawSeg = [&](float sx, float wDip, const wchar_t* lbl, const wchar_t* val, D2D1_COLOR_F valCol) {
        const float lblW = std::ceil(MeasureUiText(dwrite_.get(), lbl, lblFontDip_, DWRITE_FONT_WEIGHT_BOLD)) + 2.0f;
        const float valX = sx + lblW + segGapX_;
        const float lblShiftY = 0.6f * s;
        c.Text(lbl, D2D1::RectF(sx, lblShiftY, sx + lblW + 4.0f, contentHDip_ + lblShiftY), lblFontDip_, inkMuted, DWRITE_FONT_WEIGHT_BOLD, 0);
        c.Text(val, D2D1::RectF(valX, 0.0f, sx + wDip + 4.0f, contentHDip_), valFontDip_, valCol, DWRITE_FONT_WEIGHT_BOLD, 0);
    };

    const float divTop = contentHDip_ * 0.26f;
    const float divBot = contentHDip_ * 0.74f;
    const float divW = std::max(0.8f, 0.55f * s + 0.30f);

    float x = endPadX_;
    drawSeg(x, segW_[0], L"FPS", fpsBuf, fpsColor);
    x += segW_[0] + padX_;
    c.Line(x, divTop, x, divBot, dividerCol, divW);

    x += padX_;
    drawSeg(x, segW_[1], L"CPU", cpuBuf, inkPrimary);
    x += segW_[1] + padX_;
    c.Line(x, divTop, x, divBot, dividerCol, divW);

    x += padX_;
    drawSeg(x, segW_[2], L"GPU", gpuBuf, gpuColor);
    x += segW_[2] + padX_;
    c.Line(x, divTop, x, divBot, dividerCol, divW);

    x += padX_;
    drawSeg(x, segW_[3], L"MEM", memBuf, memColor);
}

} // namespace atrium
