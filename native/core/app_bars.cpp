#include "app_runtime.h"
#include "ui/memory_cleaner_panel.h"
#include "ui/window_enhance.h"

#include "app_launch.h"
#include "bar.h"
#include "bar_edge.h"
#include "desktop_helpers.h"
#include "extras_host.h"
#include "guard_process.h"
#include "host_messages.h"
#include "localization.h"
#include "log.h"
#include "render/capture.h"
#include "render/genie_mesh.h"
#include "render/shutdown_wait.h"
#include "settings_server.h"
#include "shell/quick_drop_service.h"
#include "shell/agent_monitor.h"
#include "shell/app_catalog.h"
#include "shell/clipboard_store.h"
#include "shell/desktop_agent_client.h"
#include "shell/displays.h"
#include "shell/feishu_source.h"
#include "shell/file_shelf.h"
#include "shell/games.h"
#include "shell/ime_assistant.h"
#include "shell/ime_status.h"
#include "shell/llm_cli.h"
#include "shell/mail_client.h"
#include "shell/productivity_store.h"
#include "shell/process_freezer.h"
#include "shell/messengers.h"
#include "shell/window_enhance_config.h"
#include "shell/notification_listener.h"
#include "shell/shell_launch.h"
#include "shell/system_chrome.h"
#include "shell/task_model.h"
#include "shell/tray_model.h"
#include "shell/update_checker.h"
#include "shell/wechat_source.h"
#include "shell/win_key.h"
#include "ui/calendar_panel.h"
#include "ui/clipboard_popup.h"
#include "ui/control_center.h"
#include "ui/desktop_widgets.h"
#include "ui/dynamic_island.h"
#include "ui/genie_minimize.h"
#include "ui/glass_menu.h"
#include "ui/mail_compose.h"
#include "ui/menu_bar.h"
#include "ui/screenshot_overlay.h"
#include "ui/screenshot_pin.h"
#include "ui/workspace_popup.h"
#include "ui/ime_bubble.h"
#include "ui/notifications.h"
#include "ui/popup_theme.h"
#include "ui/stage_host.h"
#include "ui/start_menu.h"
#include "ui/stats_overlay.h"
#include "ui/translate_popup.h"
#include "ui/tray_panel.h"
#include "ui/window_preview.h"
#include "win32_path.h"

#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>

#include <algorithm>
#include <optional>

namespace atrium {

namespace {

constexpr uint64_t kStackDropOverlayId = 0x535441434BULL;

void ApplyNotificationSources(const Settings& s, bool badgesChanged)
{
    const bool notifyHost = s.bar || s.islandEnabled;
    const bool toasts = s.notifyListener || s.notifyQQ;
    if (notifyHost && toasts && !g_app.listener)
        g_app.listener = std::make_unique<NotificationListener>(g_app.host, WM_NOTICE, WM_LISTENER_ACCESS);
    else if (!(notifyHost && toasts) && g_app.listener)
        g_app.listener.reset();
    if (g_app.listener)
        g_app.listener->SetAlways(s.notifyAlways);
    const bool needWeChat = notifyHost && (s.notifyWeChat || (s.bar && s.barBadges));
    if (needWeChat && !g_app.wechat)
        g_app.wechat = std::make_unique<WeChatSource>(g_app.host, WM_NOTICE, WM_BADGES);
    else if (!needWeChat && g_app.wechat)
        g_app.wechat.reset();
    if (g_app.wechat) {
        g_app.wechat->SetBlockOfficial(s.wechatBlockOfficial);
        g_app.wechat->SetPostCards(s.notifyWeChat);
        g_app.wechat->SetReadDb(s.wechatReadDb);
    }
    if (badgesChanged) {
        if (!s.barBadges)
            g_app.messengerBadges.ClearAll();
        if (g_app.tasks && g_app.bar) {
            const std::vector<TaskItem> items = BarItems();
            ForBars([&](Bar& bar) { bar.SetItems(items); });
        }
    }
    if (notifyHost && s.notifyFeishu && !g_app.feishu)
        g_app.feishu = std::make_unique<FeishuSource>(g_app.host, WM_NOTICE);
    else if (!(notifyHost && s.notifyFeishu) && g_app.feishu)
        g_app.feishu.reset();
}

void ApplyDesktopAndSystemSettings(const Settings& s)
{
    const auto displays = ConnectedDisplays();
    const HMONITOR desktop = ResolveDisplay(displays, s.desktopDisplay);
    g_app.widgets->SetMonitor(desktop);
    g_app.widgets->SetOnRight(s.widgetsOnRight);
    SetUserGames(s.stageExcluded);
    if (g_app.freezer)
        g_app.freezer->Configure(s.stageFreezeBreathIntervalSec, s.stageFreezeBreathWakeMs, s.stageFreezeTrimMemory);
    if (g_app.host) {
        if (g_app.stageFreezeHotkeyRegistered) {
            UnregisterHotKey(g_app.host, kHotkeyStageFreeze);
            g_app.stageFreezeHotkeyRegistered = false;
        }
        if (!s.stageFreezeHotkey.empty()) {
            const ParsedHotkey hk = ParseHotkeyString(s.stageFreezeHotkey);
            if (hk.valid && RegisterHotKey(g_app.host, kHotkeyStageFreeze, hk.modifiers | MOD_NOREPEAT, hk.vk) != FALSE)
                g_app.stageFreezeHotkeyRegistered = true;
        }
    }
    g_app.stage->ApplySettings(s, displays);
    g_app.widgets->SetStageSide(g_app.stage->StageSideOnMonitor(desktop));
    const GenieTiming gt = GenieTimingForSpeed(s.genieSpeed);
    g_app.genie->SetTiming(gt.flightMs, gt.dissolveMs);
    g_app.genie->SetEnabled(s.genieMinimize && s.bar);
    g_app.preview->SetPeek(s.windowPeek);
    g_app.control->SetStage(s.stageManager, s.stageOnRight);
    g_app.control->SetModules(s.controlModules);
    g_app.widgets->SetMaterial(s.widgetMaterial == L"dusk"  ? WidgetMaterial::Dusk :
                               s.widgetMaterial == L"color" ? WidgetMaterial::Color :
                                                              WidgetMaterial::Glass);
    WidgetLocationConfig widgetLoc;
    widgetLoc.manual = s.widgetLocationMode == L"manual";
    widgetLoc.country = s.widgetLocationCountry;
    widgetLoc.region = s.widgetLocationRegion;
    widgetLoc.city = s.widgetLocationCity;
    widgetLoc.coords = s.widgetLocationCoords;
    widgetLoc.timezone = s.widgetLocationTimezone;
    g_app.widgets->SetLocation(widgetLoc);
    g_app.widgets->SetEnabled(s.widgets);
    g_app.widgetsOn = s.widgets;

    const bool keyStart = s.bar && s.winKeyStart && !LowIntegrity(), keyNumbers = s.bar && s.winNumbers && !LowIntegrity();
    if (keyStart != g_app.winKeyStart || keyNumbers != g_app.winNumbers || bool(g_app.winKey) != (keyStart || keyNumbers)) {
        g_app.winKey.reset();
        if (keyStart || keyNumbers) {
            g_app.winKey = std::make_unique<WinKey>(g_app.host, WM_WIN_KEY, keyStart, keyNumbers);
            if (g_app.start)
                g_app.winKey->SetStartMenuOpen(g_app.start->Visible());
        }
        g_app.winKeyStart = keyStart;
        g_app.winNumbers = keyNumbers;
    }
    ApplyShellSettings(s);
    if (s.remoteVisible != RemoteVisible()) {
        SetRemoteVisible(s.remoteVisible);
        RefreshCaptureExclusion();
        Log(L"core: remote-control mode %s", s.remoteVisible ? L"on: Atrium shows in every capture, the glass shows the wallpaper" : L"off");
    }
}

Messenger ItemMessenger(const TaskItem& t, const PinnedApp& pin, std::wstring& exeLower)
{
    exeLower = FoldCase(pin.path);
    if (!exeLower.empty()) {
        if (const Messenger m = MessengerOfProgram(exeLower); m != Messenger::None)
            return m;
    }
    const std::wstring aumid = FoldCase(!pin.aumid.empty() ? pin.aumid : t.key);
    if (!aumid.empty()) {
        if (const Messenger m = MessengerOfNotice(L"windows", t.name, aumid); m != Messenger::None)
            return m;
        if (aumid.find(L"tencentqq") != std::wstring::npos || aumid.find(L".qq") != std::wstring::npos || aumid.find(L"qqdesktop") != std::wstring::npos ||
            aumid.find(L"qqnt") != std::wstring::npos)
            return Messenger::QQ;
    }
    return Messenger::None;
}

void ToggleIme()
{
    if (g_app.imeWatcher)
        g_app.imeWatcher->Toggle();
}

// A click on an entry while its panel is open closes it; the press that closed it must not open it again.
template<class Panel, class OpenFn> void TogglePanel(Panel& panel, OpenFn open)
{
    if (panel.Visible()) {
        panel.Close();
        return;
    }
    if (GetTickCount64() - panel.LastClosed() < 400)
        return;
    open();
    g_app.notes->PanelsChanged();
}

// What Stage Manager's list keeps for an app (stage_excluded.h): its program's file name, else its
// package's prefix (the AUMID's family, up to its '_'), else its AUMID.
std::wstring StageEntryFor(const CatalogApp& app)
{
    if (const std::wstring target = LowerAppKey(app.target); target.ends_with(L".exe"))
        return target.substr(target.find_last_of(L"\\/") + 1);
    std::wstring aumid = LowerAppKey(app.aumid);
    if (const size_t under = aumid.find(L'_'); under != std::wstring::npos && aumid.find(L'!') != std::wstring::npos)
        return aumid.substr(0, under + 1);
    return aumid;
}

// A kept app of the menu bar: to its windows as the bar's icon would (TaskModel's key for it), else started.
void OpenKeptApp(const PinnedApp& app)
{
    const std::wstring key = detail::ResolveTaskPin(app).key;
    for (const TaskItem& t : g_app.tasks->Snapshot())
        if (t.key == key && !t.windows.empty()) {
            g_app.tasks->Activate(key);
            return;
        }
    LaunchRequest req;
    if (!app.path.empty()) {
        req.target = app.path;
        req.parameters = app.args;
        req.kind = LowerAppKey(app.path).ends_with(L".lnk") ? LaunchTargetKind::Shortcut : LaunchTargetKind::Executable;
    } else {
        req.target = app.aumid;
        req.kind = LaunchTargetKind::AppUserModelId;
    }
    req.preferExplorerShell = !req.target.empty() && (req.kind != LaunchTargetKind::AppUserModelId || req.parameters.empty());
    ShellLaunchAsync(std::move(req));
}

// A kept app as the tray knows its icons: its program, else its package's family (the AUMID's part before '!').
std::pair<std::wstring, std::wstring> KeptAppIdentity(const PinnedApp& app)
{
    std::wstring family = FoldCase(app.aumid.substr(0, app.aumid.find(L'!')));
    if (family.find(L'_') == std::wstring::npos)
        family.clear(); // not a package's
    return {FoldCase(detail::ResolveTaskPin(app).exe), std::move(family)};
}

// Its tray icon, as the tray would open it (TrayModel::OpenExisting): one waiting for attention first.
std::shared_ptr<const TrayIcon> KeptAppTrayIcon(const std::wstring& exe, const std::wstring& family)
{
    if (!g_app.tray || (exe.empty() && family.empty()))
        return nullptr;
    const std::vector<TrayIcon> icons = g_app.tray->Icons();
    const TrayIcon* chosen = nullptr;
    for (const TrayIcon& icon : icons) {
        const bool mine = (!exe.empty() && tray_detail::IconMatchesTrustedExe(icon, exe)) || (!family.empty() && icon.packageFamily == family);
        if (mine && (!chosen || (!chosen->flashing && icon.flashing)))
            chosen = &icon;
    }
    return chosen ? std::make_shared<const TrayIcon>(*chosen) : nullptr;
}

std::string Utf8(const std::wstring& w)
{
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string out(size_t(std::max(n, 0)), '\0');
    if (n > 0)
        WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), out.data(), n, nullptr, nullptr);
    return out;
}

} // namespace

void ApplyImeSettings(const Settings& s)
{
    g_app.imeOn = s.imeStatus;
    g_app.imeBubble = s.imeBubble;
    if (!s.imeBubble && g_app.ime)
        g_app.ime->Cancel();
    if (g_app.imeAssistant)
        g_app.imeAssistant->ApplyMasterEnabled(s.imeAssistantEnabled);
    const bool needWatcher = g_app.imeOn || (s.imeAssistantEnabled && g_app.imeAssistant && g_app.imeAssistant->NeedsWatcher());
    if (needWatcher && !g_app.imeWatcher) {
        g_app.imeWatcher = std::make_unique<ImeWatcher>(g_app.host, WM_IME_STATE);
        g_app.imeWatch.Reset();
    } else if (!needWatcher && g_app.imeWatcher) {
        g_app.imeWatcher.reset();
        g_app.imeWatch.Reset();
    }
    if (g_app.imeWatcher && g_app.imeAssistant)
        g_app.imeWatcher->SetDetectionTimeoutMs(UINT((std::max)(30, g_app.imeAssistant->DetectionTimeoutMs())));
    if (!g_app.imeOn) {
        ForBars([](Bar& bar) { bar.SetIme(L""); });
        if (g_app.menuBar)
            g_app.menuBar->SetIme(L"");
        if (g_app.ime)
            g_app.ime->Cancel(); // a bubble already on screen goes with the setting, not when its life ends
    }
}

void ApplyShellSettings(const Settings& s)
{
    ApplyTrayHostSetting(g_app.tray.get(), s.trayHost && g_app.shellReady);
    if (g_app.chrome) {
        g_app.chrome->SetTaskbarClear(s.hideTaskbarKeepWindow);
        g_app.chrome->SetTaskbarHidden(s.bar && s.hideTaskbar && g_app.shellReady);
        const bool hideBanners = (s.bar || s.islandEnabled) && s.hideBanners && g_app.listener && g_app.listener->AccessAllowed();
        g_app.chrome->SetBannersHidden(hideBanners);
        if ((s.bar && s.hideTaskbar) || hideBanners || s.trayHost)
            EnsureGuard(g_app.guard);
    }
}

// Applies settings to the bar and the task model.
void ApplySettings(const Settings& s)
{
    if (SetLanguage(s.language)) {
        if (g_app.widgets)
            g_app.widgets->ReloadLanguage();
        if (g_app.menuBar)
            g_app.menuBar->ReloadLanguage();
        if (g_app.stats)
            g_app.stats->ReloadLanguage();
        if (g_app.island)
            g_app.island->ReloadLanguage();
        if (g_app.translate)
            g_app.translate->ReloadLanguage();
        if (g_app.clipboardPopup)
            g_app.clipboardPopup->ReloadLanguage();
        if (g_app.mailCompose)
            g_app.mailCompose->ReloadLanguage();
        if (g_app.screenshot)
            g_app.screenshot->ReloadLanguage();
        if (g_app.workspace)
            g_app.workspace->ReloadLanguage();
        if (g_app.windowEnhance)
            g_app.windowEnhance->ReloadLanguage();
        if (g_app.memClean)
            g_app.memClean->ReloadLanguage();
    }
    ApplyImeSettings(s);
    if (g_app.quickDrop)
        g_app.quickDrop->Apply(s);
    const bool badgesChanged = g_app.displaySettings.barBadges != s.barBadges;
    g_app.desktopDisplay = s.desktopDisplay;
    g_app.displaySettings = s;
    Theme::SetGlass(s.tint, s.transparency);
    const float radius = float(std::clamp(s.cornerRadius, 8.0, std::max(8.0, s.height / 2)));
    g_app.start->SetRadius(radius), g_app.trayPanel->SetRadius(radius), g_app.extras->Apply(s, radius);
    g_app.control->SetRadius(radius), g_app.control->SetBarHeight(float(s.height));
    g_app.calendar->SetRadius(radius), g_app.calendar->SetBarHeight(float(s.height));
    g_app.start->SetBarHeight(float(s.height)), g_app.start->SetShowTray(s.startTray), g_app.start->SetShowStatus(s.startStatus);
    g_app.start->SetHideLabels(s.startHideLabels);
    g_app.start->SetCentered(s.startCentered), g_app.start->SetPreferredSize(s.startSize), g_app.start->SetPreferredIcon(s.startIcon);
    g_app.notes->SetRadius(radius),
        g_app.notes->SetOptions(s.notifyTimeout, s.notifyHideBody, s.notifyPlacement, s.notifyFullscreen, s.notifyAlways, s.notifyCardsEnabled);
    ApplyNotificationSources(s, badgesChanged);
    g_app.tasks->SetPins(s.pins.value_or(std::vector<PinnedApp>{}));
    g_app.tasks->SetShowRunning(s.showRunning);
    ApplyDesktopAndSystemSettings(s);
    SyncDisplayBars(s);
    if (g_app.menuBar) {
        WeatherLocationOverride weatherLoc;
        weatherLoc.manual = s.widgetLocationMode == L"manual";
        weatherLoc.country = s.widgetLocationCountry;
        weatherLoc.region = s.widgetLocationRegion;
        weatherLoc.city = s.widgetLocationCity;
        double lat = 0, lon = 0;
        if (ParseWeatherCoords(s.widgetLocationCoords, lat, lon)) {
            weatherLoc.lat = lat;
            weatherLoc.lon = lon;
        }
        g_app.menuBar->SetWeatherLocation(weatherLoc);
        g_app.menuBar->Apply(s.menuBar, ParseMenuBarStyle(s.menuBarStyle), s.menuBarFontSize, s.menuBarItems, s.menuBarApps);
    }
    if (g_app.barOn != s.bar) {
        g_app.barOn = s.bar;
        if (!s.bar)
            CloseBarPopups();
        ForBars([&](Bar& bar) { bar.SetVisible(s.bar); });
        Log(L"modules: bar %s", s.bar ? L"on" : L"off");
    }
    if (g_app.stats)
        g_app.stats->Apply(s);
    if (g_app.memClean)
        g_app.memClean->Apply(s);
    if (g_app.translate)
        g_app.translate->Apply(s);
    if (g_app.clipboard)
        g_app.clipboard->Apply(s.islandEnabled && s.islandClipboardEnabled, s.islandClipboardMax, s.islandClipboardRetentionDays);
    if (g_app.clipboardPopup)
        g_app.clipboardPopup->Apply(s);
    if (g_app.screenshot)
        g_app.screenshot->Apply(s);
    if (g_app.shelf)
        g_app.shelf->Apply(s.islandEnabled && s.islandFileShelfEnabled, s.islandFileShelfCleanDays);
    if (g_app.agentMonitor)
        g_app.agentMonitor->Apply(s.islandEnabled && s.islandAgentEnabled);
    if (g_app.mail)
        g_app.mail->Apply(s.islandEnabled && s.islandMailEnabled, s.islandMailProxy);
    if (g_app.island) {
        g_app.island->SetWarmStatus(g_app.llmCli && g_app.llmCli->IsPrewarmReady());
        if (g_app.clipboard)
            g_app.island->SetClipboardCount(g_app.clipboard->Count());
        if (g_app.productivity)
            g_app.island->SetProductivityState(g_app.productivity->OpenTodoCount(), g_app.productivity->ActiveTimerSummary());
        if (g_app.shelf)
            g_app.island->SetShelfItems(g_app.shelf->List());
        if (g_app.agentMonitor)
            g_app.island->SetAgentsState(g_app.agentMonitor->Sessions(), g_app.agentMonitor->PendingApprovals());
        if (g_app.mail)
            g_app.island->SetMailMessages(g_app.mail->RecentMessages(), g_app.mail->UnreadCount());
        g_app.island->SetMemCleanEnabled(s.memCleanEnabled);
        g_app.island->Apply(s);
    }
    if (g_app.pins)
        g_app.pins->Apply(s);
    if (g_app.windowEnhance) {
        g_app.windowEnhance->Apply(s);
        SyncWindowEnhanceOccupiedRects();
    }
}

// A popup of the bar's is open: the notification cards keep clear of it.
bool BarPopupOpen()
{
    return g_app.start->Visible() || g_app.trayPanel->Visible() || g_app.control->Visible() || g_app.calendar->Visible() || g_app.extras->AnyPopupVisible();
}

void CloseBarPopups()
{
    g_app.extras->ClosePopups();
    g_app.start->Close(false);
    g_app.trayPanel->Close();
    g_app.control->Close();
    g_app.calendar->Close();
    g_app.menu->Close();
    g_app.preview->Close();
    if (g_app.notes->CenterVisible())
        g_app.notes->ToggleCenter();
}

void ConfigureBar(Bar& bar)
{
    bar.onInteract = [&bar] {
        if (g_app.activeBar == &bar)
            return;
        CloseBarPopups();
        g_app.activeBar = &bar;
        g_app.switchedBarAt = GetTickCount64();
        g_app.notes->PanelsChanged();
    };
    bar.iconProvider = [](const std::wstring& key, int px) { return g_app.tasks->Icon(key, px); };
    bar.onActivate = [&bar](const std::wstring& key) { g_app.tasks->Activate(key, bar.TaskMonitor()); };
    bar.onLaunch = [](const std::wstring& key) { g_app.tasks->Launch(key); };
    bar.audioTargets = [](const std::wstring& key) { return g_app.tasks->AudioTargets(key); };
    bar.onAppAudioChanged = [] {
        if (g_app.control)
            g_app.control->AudioChanged();
    };
    bar.onItemMenu = ShowItemMenu;
    bar.onClockClick = ToggleCalendar;
    bar.onReorder = Reorder;
    bar.onOverflow = ShowOverflow;
    bar.onStartClick = ToggleStart;
    bar.onStartMenu = ShowStartMenu;
    bar.onNotifyClick = [](RECT) { g_app.notes->ToggleCenter(); };
    bar.onTrayClick = ToggleTray;
    bar.onDesktopClick = [] { SendWinShortcut('D'); }; // the system's Show Desktop: a second click brings the windows back
    bar.onStatusClick = ToggleControl;
    g_app.extras->ConfigureBar(bar);
    bar.onImeClick = ToggleIme;
    if (!g_app.imeWatch.State().Empty())
        bar.SetIme(ImeGlyph(g_app.imeWatch.State()));
    bar.keepShown = [&bar] { return g_app.activeBar == &bar && (BarPopupOpen() || g_app.notes->CenterVisible() || g_app.menu->Visible()); };
    bar.onStatusWheel = [](int notches) {
        AdjustVolume(2 * notches);
        UpdateStatus();
    };
    bar.onFileDragHover = [&bar](const std::wstring& key) {
        if (key == kStacksKey) {
            if (g_app.extras)
                g_app.extras->OpenStackForDrag(bar, bar.EntryRect(kStacksKey));
            return;
        }
        g_app.tasks->Show(key);
    };
    bar.canOpenFiles = [](const std::wstring& key) { return g_app.tasks->CanOpenFiles(key); };
    bar.onDropFiles = [](const std::wstring& key, const std::vector<std::wstring>& files) { g_app.tasks->OpenFiles(key, files); };
    bar.onContextMenu = ShowMenu;
    bar.onPreview = [&bar](const std::wstring& key, const std::vector<HWND>& windows, POINT anchor) {
        g_app.preview->Show(key, windows, anchor, bar.BarRect(), g_app.tasks->Icon(key, 64));
    };
    bar.onPreviewLeave = [&bar] {
        if (g_app.activeBar == &bar)
            g_app.preview->Leave();
    };
    bar.onPreviewClose = [&bar] {
        if (g_app.activeBar == &bar)
            g_app.preview->Close();
    };
    bar.previewOpen = [&bar] { return g_app.activeBar == &bar && g_app.preview->Visible(); };
    bar.onMonitorChanged = [&bar] {
        if (g_app.activeBar == &bar) {
            CloseBarPopups();
            g_app.notes->PanelsChanged();
        }
    };
    bar.onItemsChanged = [&bar] {
        if (g_app.activeBar == &bar)
            g_app.preview->Refresh(bar.Items());
    };
    bar.onCloseRequest = [] { PostMessageW(g_app.host, WM_CLOSE, 0, 0); };
    bar.onDropLayoutChanged = [] { SyncDesktopDropBars(); };
}

int WeChatBadgeForWindows(const std::vector<HWND>& windows, const std::vector<DWORD>& otherWeChatPids, bool wechatLive, int wechatUnread)
{
    std::vector<DWORD> pids;
    for (HWND hw : windows) {
        DWORD pid = 0;
        if (GetWindowThreadProcessId(hw, &pid) && pid != 0 && std::ranges::find(pids, pid) == pids.end())
            pids.push_back(pid);
    }
    int total = 0;
    std::set<DWORD> summed;
    for (DWORD pid : pids) {
        summed.insert(pid);
        total += (g_app.wechat && g_app.wechat->ReadingPid(pid)) ? g_app.wechat->UnreadForPid(pid) : g_app.messengerBadges.ExactCount(Messenger::WeChat, pid);
    }
    auto unclaimed = [&](DWORD pid) { return pid != 0 && !summed.contains(pid) && std::ranges::find(otherWeChatPids, pid) == otherWeChatPids.end(); };
    if (g_app.wechat) {
        for (const auto& [pid, cnt] : g_app.wechat->UnreadSnapshot())
            if (unclaimed(pid) && summed.insert(pid).second)
                total += cnt;
    } else if (pids.empty() && wechatLive) {
        total += wechatUnread;
    }
    for (DWORD pid : g_app.messengerBadges.Pids(Messenger::WeChat))
        if (unclaimed(pid) && summed.insert(pid).second && !(g_app.wechat && g_app.wechat->ReadingPid(pid)))
            total += g_app.messengerBadges.ExactCount(Messenger::WeChat, pid);
    return total + g_app.messengerBadges.ExactCount(Messenger::WeChat, 0);
}

void ApplyBarItemStatus(TaskItem& t, Messenger messenger, const std::wstring& exe, const std::vector<std::wstring>& flashing, bool badgesOn, bool wechatLive,
                        int wechatUnread, const std::vector<DWORD>& allWeChatItemPids)
{
    if (!t.attention && !flashing.empty()) {
        if (!exe.empty())
            t.attention = std::ranges::find(flashing, exe) != flashing.end();
        else if (messenger != Messenger::None)
            t.attention = std::ranges::any_of(flashing, [messenger](const std::wstring& f) { return MessengerOfProgram(f) == messenger; });
    }
    if (!badgesOn || messenger == Messenger::None)
        return;
    int msgBadge = 0;
    if (messenger != Messenger::WeChat) {
        msgBadge = g_app.messengerBadges.Count(messenger);
    } else {
        std::vector<DWORD> otherPids = allWeChatItemPids;
        for (HWND hw : t.windows) {
            DWORD pid = 0;
            if (GetWindowThreadProcessId(hw, &pid) && pid != 0)
                std::erase(otherPids, pid);
        }
        msgBadge = WeChatBadgeForWindows(t.windows, otherPids, wechatLive, wechatUnread);
    }
    if (msgBadge > 0)
        t.badge = std::max(t.badge, msgBadge);
}

// The bar's items, lit for attention also where an app's tray icon flashes (QQ and WeChat flash
// theirs for a new message while they sit in the tray, with no window to flash).
std::vector<TaskItem> BarItems()
{
    std::vector<TaskItem> items = g_app.tasks->Snapshot();
    const bool badgesOn = g_app.displaySettings.barBadges;
    if (!badgesOn) {
        for (TaskItem& t : items)
            t.badge = 0;
    }
    const std::vector<std::wstring> flashing = g_app.tray ? g_app.tray->Flashing() : std::vector<std::wstring>{};
    const bool wechatLive = badgesOn && g_app.wechat && g_app.wechat->Reading();
    const int wechatUnread = wechatLive ? g_app.wechat->Unread() : 0;
    const bool anyMessengerBadges =
        badgesOn &&
        (wechatUnread > 0 || std::ranges::any_of(std::array{Messenger::WeChat, Messenger::QQ, Messenger::Feishu, Messenger::WeCom, Messenger::DingTalk},
                                                 [](Messenger m) { return g_app.messengerBadges.Count(m) > 0; }));
    if (flashing.empty() && !anyMessengerBadges)
        return items;
    std::vector<DWORD> allWeChatItemPids;
    std::vector<std::pair<Messenger, std::wstring>> itemMeta;
    itemMeta.reserve(items.size());
    for (const TaskItem& t : items) {
        std::wstring exe;
        const Messenger messenger = ItemMessenger(t, g_app.tasks->PinFor(t.key), exe);
        if (messenger == Messenger::WeChat) {
            for (HWND hw : t.windows) {
                DWORD pid = 0;
                if (GetWindowThreadProcessId(hw, &pid) && pid != 0 && std::ranges::find(allWeChatItemPids, pid) == allWeChatItemPids.end())
                    allWeChatItemPids.push_back(pid);
            }
        }
        itemMeta.emplace_back(messenger, std::move(exe));
    }
    for (size_t i = 0; i < items.size(); ++i)
        ApplyBarItemStatus(items[i], itemMeta[i].first, itemMeta[i].second, flashing, badgesOn, wechatLive, wechatUnread, allWeChatItemPids);
    return items;
}

void SyncDisplayBars(const Settings& settings, bool refresh, bool workAreaOnly)
{
    const auto displays = ConnectedDisplays();
    // Keep existing renderers when changing appearance; only retire disconnected or unused bars.
    const bool all = settings.bar && settings.dockDisplayMode == L"all";
    std::vector<std::unique_ptr<Bar>> retired;
    bool closeActive = false;
    std::erase_if(g_app.secondaryBars, [&](auto& bar) {
        if (all && std::ranges::any_of(displays, [&](const DisplayInfo& d) { return !d.primary && d.id == bar->DisplayOverride(); }))
            return false;
        if (g_app.activeBar == bar.get())
            g_app.activeBar = g_app.bar.get(), closeActive = true;
        retired.push_back(std::move(bar));
        return true;
    });
    if (closeActive)
        CloseBarPopups();
    for (const auto& bar : retired)
        g_app.extras->OnBarRetiring(bar.get());
    std::ranges::for_each(retired, [](const auto& bar) { bar->SetVisible(false), bar->DetachInput(), bar->SignalStopRendering(); });
    const size_t beforeSlow = g_app.drainingBars.size();
    CollectSlowWithinDeadline(retired, g_app.drainingBars, 200, [](const auto& bar, DWORD ms) { return bar->WaitStopRendering(ms); });
    if (g_app.drainingBars.size() > beforeSlow)
        Log(L"core: %zu secondary display renderer(s) slow during removal; draining", g_app.drainingBars.size() - beforeSlow);
    if (all)
        for (const DisplayInfo& display : displays) {
            if (display.primary || std::ranges::any_of(g_app.secondaryBars, [&](const auto& bar) { return bar->DisplayOverride() == display.id; }))
                continue;
            auto bar = std::make_unique<Bar>(g_app.instance, g_app.capturable, display.id);
            ConfigureBar(*bar);
            bar->Apply(settings);
            bar->SetStatus(g_app.lastStatus);
            bar->SetUnread(g_app.notes->Unread()), bar->SetDoNotDisturb(g_app.notes->DoNotDisturb());
            g_app.secondaryBars.push_back(std::move(bar));
        }
    const auto items = BarItems();
    ForBars([&](Bar& bar) {
        if (refresh)
            bar.RefreshDisplays(workAreaOnly);
        bar.Apply(settings);
        bar.SetItems(items);
        bar.SetVisible(settings.bar);
    });
    const BarEdge edge = ParseBarEdge(settings.barEdge);
    g_app.widgets->SetBarEdge(edge);
    g_app.stage->SetBarEdge(edge);
    g_app.notes->PanelsChanged();
    SyncDesktopDropBars();
}

void SyncWindowEnhanceOccupiedRects();

void SyncDesktopDropBars()
{
    SyncWindowEnhanceOccupiedRects();
    if (!g_app.desktopAgent || !g_app.bar || g_app.desktopAgentStopping.load())
        return;
    std::vector<AgentBarRect> bars;
    ForBars([&](Bar& bar) {
        const RECT r = bar.DropBarRect();
        if (!IsRectEmpty(&r))
            bars.push_back({bar.DropBarId(), r, true});
    });
    if (g_app.extras) {
        const RECT sr = g_app.extras->StackDropRect();
        if (!IsRectEmpty(&sr))
            bars.push_back({kStackDropOverlayId, sr, true});
    }
    if (g_app.island && g_app.displaySettings.islandFileShelfEnabled) {
        const RECT ir = g_app.island->DropRect();
        if (!IsRectEmpty(&ir))
            bars.push_back({kIslandDropOverlayId, ir, true});
    }
    g_app.desktopAgent->SyncDropBars(bars);
}

void SyncWindowEnhanceOccupiedRects()
{
    if (!g_app.windowEnhance)
        return;
    std::vector<RECT> occupied;
    ForBars([&](Bar& bar) {
        const RECT r = bar.DropBarRect();
        if (!IsRectEmpty(&r))
            occupied.push_back(r);
    });
    if (g_app.menuBar && g_app.menuBar->On()) {
        const RECT mr = g_app.menuBar->BarRect();
        if (!IsRectEmpty(&mr))
            occupied.push_back(mr);
    }
    if (g_app.island && g_app.displaySettings.islandEnabled) {
        const RECT ir = g_app.island->DropRect();
        if (!IsRectEmpty(&ir))
            occupied.push_back(ir);
    }
    if (g_app.stage) {
        for (const RECT& sr : g_app.stage->VisibleStripRects())
            occupied.push_back(sr);
    }
    g_app.windowEnhance->SetOccupiedAtriumRects(occupied);
}

void UpdateDesktopMonitor(bool notify)
{
    const auto displays = ConnectedDisplays();
    const HMONITOR desktop = ResolveDisplay(displays, g_app.desktopDisplay);
    g_app.widgets->SetMonitor(desktop, true);
    g_app.stage->SyncDisplays(displays, true);
    g_app.widgets->SetStageSide(g_app.stage->StageSideOnMonitor(desktop));
    if (notify)
        g_app.notes->PanelsChanged();
}

void PickAppsForSettings(uint64_t id, PickPurpose purpose)
{
    namespace json = winrt::Windows::Data::Json;
    const wchar_t* title = purpose == PickPurpose::Stage ? Tr(L"Choose apps Stage Manager leaves alone") : Tr(L"Choose apps for the menu bar");
    g_app.extras->PickApps(title, {}, [id](const std::optional<std::vector<CatalogApp>>& picked) {
        json::JsonObject r;
        r.SetNamedValue(L"op", json::JsonValue::CreateStringValue(picked ? L"ok" : L"cancelled"));
        json::JsonArray apps;
        for (const CatalogApp& app : picked.value_or(std::vector<CatalogApp>{})) {
            const PinnedApp pin = AppCatalog::PinFor(app);
            json::JsonObject a;
            a.SetNamedValue(L"name", json::JsonValue::CreateStringValue(pin.name));
            a.SetNamedValue(L"path", json::JsonValue::CreateStringValue(pin.path));
            a.SetNamedValue(L"args", json::JsonValue::CreateStringValue(pin.args));
            a.SetNamedValue(L"aumid", json::JsonValue::CreateStringValue(pin.aumid));
            a.SetNamedValue(L"exe", json::JsonValue::CreateStringValue(app.target));
            a.SetNamedValue(L"stageEntry", json::JsonValue::CreateStringValue(StageEntryFor(app)));
            apps.Append(a);
        }
        r.SetNamedValue(L"apps", apps);
        if (g_app.server)
            g_app.server->FinishPick(id, Utf8(std::wstring(r.Stringify())));
    });
}

// The menu bar (ui/menu_bar.h) wired to the host: Atrium opens the settings, and the entries open the
// same panels as the bar's, below it.
void InitializeMenuBar(HINSTANCE instance)
{
    g_app.menuBar = std::make_unique<MenuBar>(instance);
    MenuBar& bar = *g_app.menuBar;
    auto control = [](ControlCenter::Panel panel) {
        return [panel](RECT anchor, RECT strip) {
            if (g_app.calendar && g_app.calendar->Visible())
                g_app.calendar->Close();
            TogglePanel(*g_app.control, [&] { g_app.control->Open(anchor, strip, panel); });
        };
    };
    bar.onControl = control(ControlCenter::Panel::All);
    bar.onWifi = control(ControlCenter::Panel::Wifi);
    bar.onBluetooth = control(ControlCenter::Panel::Bluetooth);
    bar.onClock = [](RECT anchor, RECT strip) {
        if (g_app.control && g_app.control->Visible())
            g_app.control->Close();
        TogglePanel(*g_app.calendar, [&] { g_app.calendar->Open(anchor, strip); });
    };
    bar.onHoverOpen = [](const std::wstring& key, RECT anchor, RECT strip, bool activate) {
        if (key == L"#clock") {
            if (g_app.control && g_app.control->Visible())
                g_app.control->Close();
            if (g_app.calendar) {
                g_app.calendar->Open(anchor, strip, activate);
                if (g_app.notes)
                    g_app.notes->PanelsChanged();
            }
            return;
        }
        if (g_app.calendar && g_app.calendar->Visible())
            g_app.calendar->Close();
        if (g_app.control) {
            const auto panel = key == L"#bluetooth" ? ControlCenter::Panel::Bluetooth
                             : key == L"#network"   ? ControlCenter::Panel::Wifi
                                                    : ControlCenter::Panel::All;
            g_app.control->Open(anchor, strip, panel, activate);
            if (g_app.notes)
                g_app.notes->PanelsChanged();
        }
    };
    bar.onHoverClose = [](const std::wstring& key) {
        if (key == L"#clock") {
            if (g_app.calendar)
                g_app.calendar->Close();
        } else if (g_app.control) {
            g_app.control->Close();
        }
    };
    bar.hoverPopupVisible = [](const std::wstring& key) {
        if (key == L"#clock")
            return g_app.calendar && g_app.calendar->Visible();
        return g_app.control && g_app.control->Visible();
    };
    bar.hoverPopupRect = [](const std::wstring& key) -> RECT {
        if (key == L"#clock")
            return g_app.calendar ? g_app.calendar->WindowRect() : RECT{};
        return g_app.control ? g_app.control->WindowRect() : RECT{};
    };
    bar.hoverPopupBusy = [](const std::wstring& key) {
        if (key == L"#clock")
            return g_app.calendar && g_app.calendar->IsInteracting();
        return g_app.control && g_app.control->IsInteracting();
    };
    bar.onAtrium = [] { OpenSettings(); }; // as macOS's apple menu opens the system's settings
    bar.onApp = OpenKeptApp;
    bar.appIdentity = KeptAppIdentity;
    bar.trayIconFor = KeptAppTrayIcon;
    bar.trayAttention = [](const TrayIcon& icon) { return g_app.trayPanel && g_app.trayPanel->HasAttention(icon); };
    bar.onTrayClick = [](const TrayIcon& icon, RECT cell, bool right) {
        if (g_app.trayPanel)
            g_app.trayPanel->ActivateIcon(icon, cell, right);
    };
    bar.onSettings = [] { // Windows' Settings
        LaunchRequest req;
        req.target = L"ms-settings:";
        req.kind = LaunchTargetKind::Uri;
        ShellLaunchAsync(std::move(req));
    };
    bar.onWeather = [] { // Windows' Weather (MSN Weather)
        LaunchRequest req;
        req.target = L"bingweather:";
        req.kind = LaunchTargetKind::Uri;
        ShellLaunchAsync(std::move(req));
    };
    bar.onFiles = [] { // File Explorer, a new window
        LaunchRequest req;
        req.target = L"explorer.exe";
        req.kind = LaunchTargetKind::Executable;
        ShellLaunchAsync(std::move(req));
    };
    bar.onIme = ToggleIme;
    bar.onStatsClick = [] { OpenSettings(L"stats"); };
    bar.onStatsRightClick = [](POINT pt) {
        if (g_app.stats)
            g_app.stats->OpenContextMenuAt(pt);
    };
    bar.keepShown = [] {
        return g_app.control->Visible() || g_app.calendar->Visible() ||
               (g_app.trayPanel && (g_app.trayPanel->Visible() || g_app.trayPanel->MenuSessionActive())) || g_app.menu->Visible();
    };
    bar.SetStatus(g_app.lastStatus);
}

} // namespace atrium
