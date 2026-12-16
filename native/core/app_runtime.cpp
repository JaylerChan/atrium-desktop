#include "app_runtime.h"

#include "app_handlers.h"
#include "wallpaper/controller.h"
#include "app_launch.h"
#include "bar.h"
#include "clock.h"
#include "crash_dump.h"
#include "desktop_helpers.h"
#include "extras_host.h"
#include "guard_process.h"
#include "host_messages.h"
#include "lifecycle_server.h"
#include "log.h"
#include "posted.h"
#include "render/capture.h"
#include "render/shutdown_wait.h"
#include "resource.h"
#include "settings_server.h"
#include "shell/agent_monitor.h"
#include "shell/ai_usage_monitor.h"
#include "shell/app_catalog.h"
#include "shell/clipboard_store.h"
#include "shell/desktop_agent_client.h"
#include "shell/feishu_source.h"
#include "shell/file_shelf.h"
#include "shell/ime_assistant.h"
#include "shell/jump_list.h"
#include "shell/llm_cli.h"
#include "shell/mail_client.h"
#include "shell/ocr_engine.h"
#include "shell/notification_listener.h"
#include "shell/productivity_store.h"
#include "shell/process_freezer.h"
#include "shell/process_integrity.h"
#include "shell/quick_drop_service.h"
#include "shell/shell_icon.h"
#include "shell/shell_launch.h"
#include "shell/system_chrome.h"
#include "shell/tray_model.h"
#include "shell/update_checker.h"
#include "shell/usb_volume.h"
#include "shell/wechat_source.h"
#include "shell/win_key.h"
#include "ui/calendar_panel.h"
#include "ui/clipboard_popup.h"
#include "ui/control_center.h"
#include "ui/desktop_widgets.h"
#include "ui/dynamic_island.h"
#include "ui/genie_minimize.h"
#include "ui/glass_menu.h"
#include "ui/ime_bubble.h"
#include "ui/mail_compose.h"
#include "ui/memory_cleaner_panel.h"
#include "ui/menu_bar.h"
#include "ui/notifications.h"
#include "shell/games.h"
#include "ui/screenshot_overlay.h"
#include "ui/window_enhance.h"
#include "ui/screenshot_pin.h"
#include "ui/stage_host.h"
#include "ui/start_menu.h"
#include "ui/stats_overlay.h"
#include "ui/translate_popup.h"
#include "ui/tray_panel.h"
#include "ui/window_preview.h"
#include "ui/workspace_popup.h"
#include "win32_path.h"

#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <shellapi.h>

#include <algorithm>
#include <unordered_set>

namespace atrium {

namespace {

// Atrium's tray panel and control centre open above their entries on the
// bar; a click on the entry while one is open closes it (and must not reopen
// it: the press that deactivated it is the same click).
template<class Panel, class OpenFn> void TogglePopup(Panel& panel, OpenFn open)
{
    if (panel.Visible()) {
        panel.Close();
        return;
    }
    if (GetTickCount64() - panel.LastClosed() < 400 && panel.LastClosed() > g_app.switchedBarAt)
        return;
    open();
    g_app.notes->PanelsChanged();
}

std::optional<RECT> GenieIconTarget(HWND window)
{
    std::optional<RECT> icon;
    ForBars([&](Bar& bar) {
        if (icon || !bar.Visible())
            return;
        for (const TaskItem& item : bar.Items())
            if (std::ranges::find(item.windows, window) != item.windows.end()) {
                if (bar.Seen()) {
                    icon = bar.EntryRect(item.key);
                } else {
                    const RECT r = bar.BarRect();
                    const LONG cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
                    icon = RECT{cx - 1, cy - 1, cx + 1, cy + 1};
                }
                return;
            }
    });
    return icon;
}

// Games seen running join Stage Manager's exclusions (stageExcluded), so the settings app lists them.
// A window is looked at once; an entry the user removed comes back the next time the game runs.
void RecordGames(const std::vector<TaskItem>& all)
{
    static std::unordered_set<HWND> looked;
    if (looked.size() > 4096)
        looked.clear();
    std::vector<std::wstring> found;
    for (const TaskItem& t : all)
        for (HWND h : t.windows)
            if (looked.insert(h).second)
                if (std::wstring entry = GameListEntry(h); !entry.empty() && std::ranges::find(found, entry) == found.end())
                    found.push_back(std::move(entry));
    if (found.empty() || !g_app.server)
        return;
    g_app.server->Modify([&](Settings& s) {
        for (const std::wstring& entry : found)
            if (std::ranges::none_of(s.stageExcluded, [&](const std::wstring& e) { return _wcsicmp(e.c_str(), entry.c_str()) == 0; })) {
                s.stageExcluded.push_back(entry);
                Log(L"stage: the game %s joins the excluded apps", entry.c_str());
            }
    });
}

void OnTasksChanged()
{
    const double t0 = ClockMs();
    WithdrawForegroundMessenger(g_app.alerts, g_app.notes.get(), &g_app.messengerBadges, g_app.wechat.get(), g_app.tray.get(), g_app.tasks.get());
    const std::vector<TaskItem> all = g_app.tasks->Snapshot(true);
    RecordGames(all);
    if (g_app.stage)
        g_app.stage->Update(all);
    if (g_app.trayPanel)
        g_app.trayPanel->SetAttention(all);
    if (g_app.menuBar)
        g_app.menuBar->TrayChanged(); // the kept apps' tray icons wait for attention as the tray's do
    const double t1 = ClockMs();
    const auto items = BarItems();
    const double t2 = ClockMs();
    ForBars([&](Bar& bar) { bar.SetItems(items); });
    if (g_app.preview)
        g_app.preview->Refresh(ActiveBar().Items());
    const double t3 = ClockMs();
    if (g_app.start)
        g_app.start->Refresh();
    const double t4 = ClockMs();
    if (t4 - t0 > 20)
        Log(L"tasks: changes took %.0f ms (stage %.0f, preview %.0f, bar %.0f, start %.0f)", t4 - t0, t1 - t0, t2 - t1, t3 - t2, t4 - t3);
}

// Launchpad, the now-playing entry and the folder stack: theirs the bars' extra entries and popups.
void MakeExtras(HINSTANCE instance)
{
    g_app.extras = std::make_unique<ExtrasHost>(instance, *g_app.catalog, [](const std::function<void(Bar&)>& each) { ForBars(each); });
    g_app.extras->onPanelsChanged = [] { g_app.notes->PanelsChanged(); };
    g_app.extras->onStackDropLayoutChanged = [] { SyncDesktopDropBars(); };
    g_app.extras->onOpenSettings = [](const wchar_t* page) { OpenSettings(page); };
    g_app.extras->SetAppMenu(ShowCatalogMenu, g_app.menu.get());
}

void BindNoteAndWidgetCallbacks()
{
    g_app.widgets->onStatusRequest = UpdateStatus;
    g_app.widgets->menu = g_app.menu.get();
    g_app.widgets->onAddWidgets = [] { OpenSettings(L"widgets"); };
    g_app.widgets->onCalendar = [] {
        if (!g_app.calendar->Visible())
            ToggleCalendar();
    };
    g_app.notes->bellRect = [] { return ActiveBar().EntryRect(L"#notify"); };
    g_app.notes->barRect = [] { return ActiveBar().BarRect(); };
    g_app.notes->onUnread = [](int n) { ForBars([&](Bar& bar) { bar.SetUnread(n); }); };
    g_app.notes->onActivate = [](const Notice& n) { return RunNoticeAction(NoticeEnv(), n); };
    g_app.notes->quietIsOurs = g_app.control->quietIsOurs = [] { return g_app.chrome && g_app.chrome->QuietIsOurs(); };
    g_app.control->onDnd = [](bool on) { g_app.notes->SetDoNotDisturb(on), ForBars([on](Bar& bar) { bar.SetDoNotDisturb(on); }); };
    g_app.notes->held = BarPopupOpen;
}

void BindStartMenuCallbacks(Settings& settings)
{
    g_app.start->onOpenChanged = [](bool open) {
        if (g_app.winKey)
            g_app.winKey->SetStartMenuOpen(open);
    };
    g_app.start->onSize = [](const std::wstring& name) { g_app.server->Modify([&](Settings& s) { s.startSize = name; }); };
    g_app.start->onIcon = [](const std::wstring& name) { g_app.server->Modify([&](Settings& s) { s.startIcon = name; }); };
    if (settings.startSize.empty())
        g_app.start->onSize(g_app.start->SizeName());
    if (settings.startIcon.empty())
        g_app.start->onIcon(g_app.start->IconSizeName());
    g_app.start->onPin = [](const PinnedApp& pin) {
        if (g_app.server)
            g_app.server->Modify([&](Settings& s) {
                if (auto pins = s.pins.value_or(std::vector<PinnedApp>{}); AddUniquePin(pins, pin))
                    s.pins = std::move(pins);
            });
    };
}

void AbortStuckShutdown(HANDLE mutex, const wchar_t* reason)
{
    g_app.chrome.reset();
    Log(L"%s", reason);
    ReleaseMutex(mutex);
    ShutdownLog();
    TerminateProcess(GetCurrentProcess(), 0);
}

struct RemoteDropPayload {
    std::wstring key;
    std::vector<std::wstring> paths;
    uint64_t epoch = 0;
};

} // namespace

void EnsureDesktopAgentInitialized()
{
    if (g_app.desktopAgent || g_app.desktopAgentStopping.load())
        return;
    if (CurrentPrivilegeMode() != PrivilegeMode::ElevatedSplit)
        return;
    g_app.desktopAgentStopping.store(false);
    DesktopAgentCallbacks cb;
    cb.onAgentPidChanged = [](DWORD pid) {
        if (g_app.desktopAgentStopping.load())
            return;
        if (pid) {
            WriteAgentPid(pid);
        } else {
            ClearAgentPid();
            if (g_app.host)
                PostMessageW(g_app.host, WM_ATRIUM_AGENT_DRAG_LEAVE, 0, 0);
        }
    };
    cb.onTrayChanged = [] {
        if (!g_app.desktopAgentStopping.load() && g_app.tray)
            g_app.tray->NotifyRemoteChanged(false);
    };
    cb.onYieldChanged = [] {
        if (!g_app.desktopAgentStopping.load() && g_app.tray)
            g_app.tray->NotifyRemoteChanged(true);
    };
    cb.onDragOverEpoch = [](POINT pt, uint64_t epoch) -> AgentDragOverResult {
        if (g_app.desktopAgentStopping.load() || !g_app.desktopAgent || !g_app.desktopAgent->IsActiveEpoch(epoch))
            return {};
        HWND host = g_app.host;
        if (!host)
            return {};
        uint32_t seq = 0;
        {
            std::lock_guard g(g_app.remoteDragOver.mutex);
            seq = ++g_app.remoteDragOver.seq;
            if (seq == 0)
                seq = ++g_app.remoteDragOver.seq;
            g_app.remoteDragOver.epoch = epoch;
            g_app.remoteDragOver.pt = pt;
            g_app.remoteDragOver.done = false;
            g_app.remoteDragOver.allow = false;
            g_app.remoteDragOver.key.clear();
        }
        DWORD_PTR answer = 0;
        if (!SendMessageTimeoutW(host, WM_ATRIUM_AGENT_DRAG_OVER, static_cast<WPARAM>(seq), 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 250, &answer))
            return {};
        std::lock_guard g(g_app.remoteDragOver.mutex);
        if (seq != g_app.remoteDragOver.seq || !g_app.remoteDragOver.done || !g_app.desktopAgent || !g_app.desktopAgent->IsActiveEpoch(epoch))
            return {};
        return {g_app.remoteDragOver.allow, g_app.remoteDragOver.key};
    };
    cb.onDragLeaveEpoch = [](uint64_t epoch) {
        if (!g_app.desktopAgentStopping.load() && g_app.host && g_app.desktopAgent && g_app.desktopAgent->IsActiveEpoch(epoch))
            PostMessageW(g_app.host, WM_ATRIUM_AGENT_DRAG_LEAVE, static_cast<WPARAM>(epoch), 0);
    };
    cb.onDropFilesAcceptedEpoch = [](const std::wstring& key, const std::vector<std::wstring>& paths, uint64_t epoch) -> bool {
        if (g_app.desktopAgentStopping.load() || !g_app.host || key.empty() || paths.empty() || !g_app.desktopAgent ||
            !g_app.desktopAgent->IsActiveEpoch(epoch)) {
            return false;
        }
        return PostOwned(g_app.host, WM_ATRIUM_AGENT_DROP_FILES, 0, std::make_unique<RemoteDropPayload>(RemoteDropPayload{key, paths, epoch}));
    };
    DesktopAgentClientOptions opts;
    opts.corePid = GetCurrentProcessId();
    opts.generation = ActiveInstanceGeneration();
    g_app.desktopAgent = std::make_unique<DesktopAgentClient>(std::move(cb), std::move(opts));
    if (g_app.tray)
        g_app.tray->SetDesktopAgent(g_app.desktopAgent.get());
    if (g_app.displaysReady && g_app.bar)
        SyncDesktopDropBars();
}

AppState g_app;

AppState::AppState() = default;
AppState::~AppState() = default;

Bar& ActiveBar() { return *(g_app.activeBar ? g_app.activeBar : g_app.bar.get()); }

Bar* WinKeyBar() { return g_app.barOn.value_or(true) ? (g_app.activeBar ? g_app.activeBar : g_app.bar.get()) : nullptr; }

void AddTrayIcon()
{
    NOTIFYICONDATAW nid{sizeof(nid)};
    nid.hWnd = g_app.host;
    nid.uID = kTrayId;
    nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP | NIF_SHOWTIP;
    nid.uCallbackMessage = WM_TRAY;
    nid.hIcon = static_cast<HICON>(
        LoadImageW(g_app.instance, MAKEINTRESOURCEW(IDI_ATRIUM), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));
    wcscpy_s(nid.szTip, L"Atrium");
    g_app.trayAdded = Shell_NotifyIconW(NIM_ADD, &nid) != FALSE;
    const DWORD err = g_app.trayAdded ? 0 : GetLastError();
    DestroyIcon(nid.hIcon);
    static bool failLogged = false;
    static DWORD lastErr = 0;
    static HWND lastFirst = nullptr;
    if (!g_app.trayAdded) {
        HWND first = FindWindowW(L"Shell_TrayWnd", nullptr);
        if (!failLogged || err != lastErr || first != lastFirst) {
            failLogged = true;
            lastErr = err;
            lastFirst = first;
            const bool hosting = g_app.tray && g_app.tray->Hosting();
            const bool yielded = g_app.tray && g_app.tray->HostYielded();
            const auto reason = g_app.tray ? g_app.tray->HostYieldReason() : TrayHostYieldReason::None;
            Log(L"tray: could not add Atrium's notification icon (err=%lu first=0x%p host=%d yielded=%d reason=%s); will retry", err, static_cast<void*>(first),
                hosting ? 1 : 0, yielded ? 1 : 0, YieldReasonName(reason));
            LogShellTrayWindows();
        }
        return;
    }
    failLogged = false;
    nid.uVersion = NOTIFYICON_VERSION_4;
    if (!Shell_NotifyIconW(NIM_SETVERSION, &nid))
        Log(L"tray: could not set notification icon version");
    Log(L"tray: Atrium notification icon added");
}

void RemoveTrayIcon()
{
    NOTIFYICONDATAW nid{sizeof(nid)};
    nid.hWnd = g_app.host;
    nid.uID = kTrayId;
    Shell_NotifyIconW(NIM_DELETE, &nid);
    g_app.trayAdded = false;
}

// Win+<key> (or Win+Ctrl+<key>), a public system shortcut (D11).
// UIA and popup discovery run on the tray worker, including explicit fallback.
void OpenTray()
{
    if (g_app.tray)
        g_app.tray->OpenSystemTray();
}

void OpenSystem(const std::wstring& what)
{
    if (what == L"network" || what == L"volume" || what == L"battery") {
        g_app.control->Open(ActiveBar().EntryRect(L"#status"), ActiveBar().BarRect());
        g_app.notes->PanelsChanged();
        Log(L"start: system entry %s (control centre)", what.c_str());
        return;
    }
    if (what == L"lock") {
        LockWorkStation();
        return;
    }
    if (what == L"tray") {
        g_app.trayPanel->Open(ActiveBar().EntryRect(L"#tray"), ActiveBar().BarRect(), ActiveBar().PreviousForeground());
        g_app.notes->PanelsChanged();
        Log(L"start: system entry tray (tray panel)");
        return;
    }
    if (what == L"account") {
        LaunchRequest req;
        req.target = L"ms-settings:yourinfo";
        req.kind = LaunchTargetKind::Uri;
        req.privilege = LaunchPrivilege::ShellDefault;
        req.show = SW_SHOWNORMAL;
        ShellLaunchAsync(std::move(req));
    }
    Log(L"start: system entry %s", what.c_str());
}

void UpdateStatus()
{
    if (g_app.status)
        g_app.status->Refresh();
}

void ToggleTray(RECT)
{
    TogglePopup(*g_app.trayPanel, [] { g_app.trayPanel->Open(ActiveBar().EntryRect(L"#tray"), ActiveBar().BarRect(), ActiveBar().PreviousForeground()); });
}

void ToggleControl(RECT)
{
    TogglePopup(*g_app.control, [] { g_app.control->Open(ActiveBar().EntryRect(L"#status"), ActiveBar().BarRect()); });
}

void ToggleCalendar()
{
    TogglePopup(*g_app.calendar, [] { g_app.calendar->Open(ActiveBar().EntryRect(L"#clock"), ActiveBar().BarRect()); });
}

void ToggleStart(RECT)
{
    if (g_app.start->Visible()) {
        g_app.start->Close(false);
        return;
    }
    // A click on the logo while the menu is open first deactivates (closes) it;
    // that click must not open it again.
    if (GetTickCount64() - g_app.start->LastClosed() < 400 && g_app.start->LastClosed() > g_app.switchedBarAt)
        return;
    g_app.start->Open(ActiveBar().BarRect(), ActiveBar().EntryRect(L"#start"), ActiveBar().PreviousForeground());
    g_app.notes->PanelsChanged();
}

// The bar module on or off (its menu, the tray icon's). Off, its popups close and Windows' own
// taskbar and banners take over again (ApplySettings).
void SetBarModule(bool on)
{
    g_app.server->Modify([on](Settings& s) { s.bar = on; });
}

void SetWidgetsModule(bool on)
{
    g_app.server->Modify([on](Settings& s) { s.widgets = on; });
}

// Stage Manager from the bar (its menu, the control centre); the widgets keep their side and leave the strip room.
void SetStageManager(bool on)
{
    g_app.server->Modify([on](Settings& s) { s.stageManager = on; });
}

AppMenuEnv MenuEnv()
{
    return {
        g_app.host,
        g_app.menu.get(),
        g_app.tasks.get(),
        g_app.server.get(),
        g_app.stage.get(),
        []() -> Bar& { return ActiveBar(); },
        [](const wchar_t* page) { OpenSettings(page); },
        [] { return g_app.barOn.value_or(true); },
        [] { return g_app.widgetsOn; },
        SetBarModule,
        SetWidgetsModule,
        SetStageManager,
    };
}

NoticeActionEnv NoticeEnv()
{
    return {
        g_app.tray.get(),
        g_app.tasks.get(),
        g_app.wechat.get(),
        [](const wchar_t* page) { OpenSettings(page); },
    };
}

void ShowMenu(POINT pt) { ShowBarContextMenu(MenuEnv(), pt); }

void ShowStartMenu(POINT pt) { ShowStartContextMenu(MenuEnv(), pt); }

void ShowItemMenu(const std::wstring& key, POINT pt) { ShowTaskItemMenu(MenuEnv(), key, pt); }

void ShowCatalogMenu(const CatalogApp& app, POINT pt, std::function<void(bool)> done, std::vector<AppMenuExtra> extras)
{
    ShowCatalogAppMenu(MenuEnv(), app, pt, std::move(done), std::move(extras));
}

void ShowOverflow(const std::vector<std::wstring>& keys, RECT anchor) { ShowOverflowAppsMenu(MenuEnv(), keys, anchor); }

void Reorder(const std::wstring& key, int to) { ReorderBarTask(MenuEnv(), key, to); }

void InitializeSubsystems(HINSTANCE instance, Settings& settings)
{
    StartShellLaunch();
    wallpaper::RestoreIfEnabled();
    g_app.bar = std::make_unique<Bar>(instance, g_app.capturable);
    g_app.activeBar = g_app.bar.get();
    Surface::SetGlassHost(g_app.bar.get());
    Surface::SetCapturable(g_app.capturable);
    g_app.menu = std::make_unique<GlassMenu>(instance);
    StartJumpListIndex(settings.windowsContextMenu);
    g_app.tasks = std::make_unique<TaskModel>(g_app.host, OnTasksChanged, [](const std::wstring& exe) { return g_app.tray->OpenExisting(exe); });
    g_app.tasks->SetOnFlash([](HWND window) {
        DWORD pid = 0;
        GetWindowThreadProcessId(window, &pid);
        MessengerFlashed(ProgramOf(window), pid);
    });
    g_app.tasks->SetOnForeground([](HWND) {
        if (WithdrawForegroundMessenger(g_app.alerts, g_app.notes.get(), &g_app.messengerBadges, g_app.wechat.get(), g_app.tray.get(), g_app.tasks.get()) &&
            g_app.host)
            PostMessageW(g_app.host, WM_BADGES, 0, 0);
    });
    g_app.catalog = std::make_unique<AppCatalog>(g_app.host, WM_CATALOG);
    g_app.start = std::make_unique<StartMenu>(instance, *g_app.tasks, *g_app.catalog);
    MakeExtras(instance);
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY), &mi);
    g_app.catalog->PrefetchStartIcons(StartMenu::TileIconPx(PopupScale(mi.rcWork)));
    g_app.start->onSystem = OpenSystem, g_app.start->SetPowerNotify(g_app.host, WM_NOTICE);
    g_app.start->menu = g_app.menu.get();
    g_app.notes = std::make_unique<Notifications>(instance);
    g_app.notes->onUpdatePopupShown = [] {
        if (g_app.updates)
            g_app.updates->AcknowledgePreparedUpdate();
    };
    g_app.tray = std::make_unique<TrayModel>(g_app.host, WM_TRAY_ICONS, [] {
        std::vector<PinnedApp> names;
        for (const auto& app : g_app.catalog->Apps())
            names.push_back(AppCatalog::PinFor(app));
        return names;
    });
    EnsureDesktopAgentInitialized();
    g_app.trayPanel = std::make_unique<TrayPanel>(instance, *g_app.tray);
    g_app.trayPanel->onSystemTray = OpenTray;
    g_app.trayPanel->onBeforeActivate = [](const TrayIcon& icon) {
        if (!g_app.freezer)
            return;
        if (icon.pid > 4)
            g_app.freezer->ThawPid(icon.pid);
        if (!icon.exe.empty())
            g_app.freezer->ThawExe(icon.exe);
        if (g_app.stage)
            g_app.stage->InvalidateAll();
    };
    g_app.trayPanel->SetAttention(g_app.tasks->Snapshot(true));
    g_app.control = std::make_unique<ControlCenter>(instance);
    g_app.control->onChanged = UpdateStatus, g_app.control->onStage = SetStageManager;
    g_app.start->onStatusRequest = UpdateStatus;
    g_app.calendar = std::make_unique<CalendarPanel>(instance);
    InitializeMenuBar(instance);
    g_app.llmCli = std::make_unique<LlmCliManager>();
    g_app.translate = std::make_unique<TranslatePopup>(instance, g_app.host, g_app.llmCli.get());
    g_app.clipboard = std::make_unique<ClipboardStore>();
    g_app.clipboardPopup = std::make_unique<ClipboardPopup>(instance, g_app.host, g_app.clipboard.get());
    g_app.shelf = std::make_unique<FileShelfStore>();
    g_app.agentMonitor = std::make_unique<AgentMonitor>();
    g_app.mail = std::make_unique<MailManager>();
    g_app.mailCompose = std::make_unique<MailComposePopup>(instance, g_app.mail.get());
    g_app.pins = std::make_unique<PinManager>(instance);
    g_app.screenshot = std::make_unique<ScreenshotOverlay>(instance, g_app.host, g_app.pins.get());
    g_app.productivity = std::make_unique<ProductivityStore>();
    g_app.workspace = std::make_unique<WorkspacePopup>(instance, g_app.productivity.get());
    WindowEnhance::Callbacks enhanceCb;
    enhanceCb.onScreenshotAnnotate = [] {
        if (g_app.screenshot) g_app.screenshot->StartCapture(ScreenshotOverlay::CaptureMode::Annotate);
    };
    enhanceCb.onScreenshotPin = [] {
        if (g_app.screenshot) g_app.screenshot->StartCapture(ScreenshotOverlay::CaptureMode::QuickPin);
    };
    enhanceCb.onScreenshotOcr = [] {
        if (g_app.screenshot) g_app.screenshot->StartCapture(ScreenshotOverlay::CaptureMode::QuickOcr);
    };
    enhanceCb.onScreenshotTranslate = [] {
        if (g_app.screenshot) g_app.screenshot->StartCapture(ScreenshotOverlay::CaptureMode::QuickTranslate);
    };
    enhanceCb.onToggleIsland = [] {
        if (g_app.island) g_app.island->ToggleExpand();
    };
    enhanceCb.onOpenClipboard = [] {
        if (g_app.clipboardPopup) g_app.clipboardPopup->Toggle();
    };
    enhanceCb.onOpenTranslate = [] {
        if (g_app.translate) g_app.translate->Toggle(true);
    };
    enhanceCb.onOpenSettings = [] { OpenSettings(L"windowenhance"); };
    enhanceCb.queryExtraOccupiedRects = [] { return g_app.stage ? g_app.stage->VisibleStripRects() : std::vector<RECT>{}; };
    enhanceCb.onSnapLayoutCycled = [](const std::wstring& id) {
        if (g_app.server && !id.empty())
            g_app.server->Modify([id](Settings& s) { s.cwSnapZonesActiveLayoutId = id; });
    };
    g_app.windowEnhance = std::make_unique<WindowEnhance>(instance, g_app.host, std::move(enhanceCb));
    AddClipboardFormatListener(g_app.host);

    g_app.pins->onOcrReady = [](const std::wstring& txt, const std::wstring& err) {
        if (g_app.screenshot)
            g_app.screenshot->ShowOcrResult(txt, err);
    };
    g_app.pins->onSendToTranslate = [](const std::wstring& txt) {
        if (g_app.translate)
            g_app.translate->ShowWithText(txt, true);
    };
    g_app.pins->onTranslatePrompt = [](const std::wstring& prompt, PinManager::TranslateProgressFn onProgress) {
        if (!g_app.llmCli || !g_app.server) {
            onProgress(L"", true, false, L"Translator unavailable");
            return;
        }
        const Settings s = g_app.server->Current();
        TranslateRequest req;
        req.backend = s.islandTranslateCli;
        req.model = s.islandTranslateModel;
        req.effort = s.islandTranslateEffort;
        req.targetLang = s.islandTranslateTarget;
        req.usePrewarm = s.islandTranslatePrewarm;
        req.customPrompt = prompt;
        auto acc = std::make_shared<std::wstring>();
        g_app.llmCli->StartTranslate(req, [acc, cb = std::move(onProgress)](const TranslateUpdate& ev) {
            if (!ev.textChunk.empty())
                *acc += ev.textChunk;
            if (cb)
                cb(*acc, ev.done, ev.ok, ev.error);
        });
    };
    g_app.screenshot->onSendToTranslate = [](const std::wstring& txt) {
        if (g_app.translate)
            g_app.translate->ShowWithText(txt, true);
    };
    g_app.productivity->onChanged = [] {
        if (g_app.island && g_app.productivity)
            g_app.island->SetProductivityState(g_app.productivity->OpenTodoCount(), g_app.productivity->ActiveTimerSummary());
        if (g_app.host && g_app.productivity) {
            if (g_app.productivity->HasRunningTimer())
                SetTimer(g_app.host, kProductivityTimer, 1000, nullptr);
            else
                KillTimer(g_app.host, kProductivityTimer);
        KillTimer(g_app.host, kWallpaperBgmTimer);
        }
    };

    g_app.clipboard->onChanged = [host = g_app.host] {
        if (host)
            PostMessageW(host, WM_ATRIUM_CLIP_CHANGED, 0, 0);
    };
    g_app.shelf->onChanged = [] {
        if (g_app.island && g_app.shelf)
            g_app.island->SetShelfItems(g_app.shelf->List());
    };
    g_app.agentMonitor->onUpdated = [host = g_app.host] {
        if (host)
            PostMessageW(host, WM_ATRIUM_AGENT_UPDATE, 0, 0);
    };
    g_app.mail->onUpdated = [host = g_app.host] {
        if (host)
            PostMessageW(host, WM_ATRIUM_MAIL_UPDATE, 0, 0);
    };
    g_app.mail->onNewMail = [host = g_app.host](const MailMessage& msg) {
        if (host)
            PostOwned(host, WM_ATRIUM_MAIL_NOTICE, 0, std::make_unique<MailMessage>(msg));
    };

    g_app.island = std::make_unique<DynamicIsland>(instance);
    g_app.island->menuBarRect = [] { return (g_app.menuBar && g_app.menuBar->On()) ? g_app.menuBar->BarRect() : RECT{}; };
    g_app.island->menuBarHeightDip = [] { return g_app.menuBar ? g_app.menuBar->BarHeightDip() : 24.f; };
    g_app.island->onActivateNotice = [](const Notice& n) { return RunNoticeAction(NoticeEnv(), n); };
    g_app.island->onMediaCommand = [](MediaCommand cmd) {
        if (g_app.extras)
            g_app.extras->ControlMedia(cmd);
    };
    g_app.island->onWallpaperBgmCommand = [](const std::wstring& op) {
        std::wstring err;
        wallpaper::ExecuteMusicCommand(L"{\"op\":\"" + op + L"\"}", err);
    };
    if (g_app.host)
        SetTimer(g_app.host, kWallpaperBgmTimer, 1500, nullptr);
    g_app.island->onOpenTranslate = [] {
        if (g_app.translate)
            g_app.translate->Toggle(true);
    };
    g_app.island->onOpenClipboard = [] {
        if (g_app.clipboardPopup)
            g_app.clipboardPopup->Toggle();
    };
    g_app.island->onOpenScreenshot = [] {
        if (g_app.screenshot)
            g_app.screenshot->StartCapture();
    };
    g_app.island->onOpenWorkspace = [](int tabIdx) {
        if (g_app.workspace)
            g_app.workspace->Open(WorkspacePopup::Tab(std::clamp(tabIdx, 0, 2)));
    };
    g_app.island->onOpenSettings = [] { OpenSettings(L"notify"); };
    g_app.island->onPlacementChanged = [] { SyncDesktopDropBars(); };
    g_app.island->onShelfDropPaths = [](const std::vector<std::wstring>& paths) {
        if (g_app.shelf)
            g_app.shelf->AddPaths(paths);
    };
    g_app.island->onShelfPeers = [] {
        std::vector<DynamicIsland::ShelfPeer> result;
        if (!g_app.quickDrop)
            return result;
        for (const auto& peer : g_app.quickDrop->PeerList())
            result.push_back({peer.alias, peer.fingerprint, peer.detail});
        return result;
    };
    g_app.island->onShelfSend = [](const std::wstring& fingerprint, const std::vector<std::wstring>& paths) {
        if (g_app.quickDrop)
            g_app.quickDrop->SendTo(fingerprint, paths);
    };
    g_app.island->onShelfRemove = [](int64_t id) {
        if (g_app.shelf)
            g_app.shelf->Remove(id);
    };
    g_app.island->onShelfClear = [] {
        if (g_app.shelf)
            g_app.shelf->Clear();
    };
    g_app.island->onAgentResolve = [](uint64_t id, bool allow) {
        if (g_app.agentMonitor)
            g_app.agentMonitor->ResolveApproval(id, allow);
    };
    g_app.island->onQuickDropResolve = [](uint64_t id, bool allow) {
        if (g_app.quickDrop)
            g_app.quickDrop->ResolveApproval(id, allow);
    };
    g_app.island->onMailSync = [] {
        if (g_app.mail)
            g_app.mail->SyncNow();
    };
    g_app.island->onMailMarkRead = [](const std::wstring& accId, uint32_t uid) {
        if (g_app.mail)
            g_app.mail->MarkReadAsync(accId, uid);
    };
    g_app.island->onMailCompose = [](const std::wstring& accId, const std::wstring& to, const std::wstring& subj) {
        if (g_app.mailCompose)
            g_app.mailCompose->Open(accId, to, subj);
    };
    g_app.notes->onNoticePosted = [](const Notice& n, bool silent) {
        if (g_app.island)
            g_app.island->PostNotice(n, silent);
    };
    g_app.notes->onNoticeWithdrawn = [](const Notice& n) {
        if (g_app.island)
            g_app.island->WithdrawNotice(n);
    };
    g_app.extras->onMediaChanged = [](const MediaSnapshot& snap) {
        if (g_app.island)
            g_app.island->SetMedia(snap);
    };
    g_app.menuBar->onLayoutChanged = [] {
        if (g_app.island)
            g_app.island->SyncPlacement();
    };
    g_app.stats = std::make_unique<StatsOverlay>(instance, g_app.host, g_app.menu.get());
    g_app.stats->onMoved = [](int x, int y) {
        if (g_app.server)
            g_app.server->Modify([x, y](Settings& s) {
                s.statsCustomPos = true;
                s.statsPosX = x;
                s.statsPosY = y;
            });
    };
    g_app.stats->onResetPosition = [] {
        if (g_app.server)
            g_app.server->Modify([](Settings& s) {
                s.statsCustomPos = false;
                s.statsPosX = 0;
                s.statsPosY = 0;
            });
    };
    g_app.stats->onClickThroughChanged = [](bool on) {
        if (g_app.server)
            g_app.server->Modify([on](Settings& s) { s.statsClickThrough = on; });
    };
    g_app.stats->onShowVramChanged = [](bool on) {
        if (g_app.server)
            g_app.server->Modify([on](Settings& s) { s.statsShowVram = on; });
    };
    g_app.stats->onMenuBarStats = [](const std::wstring& full, const std::wstring& compact) {
        if (g_app.menuBar)
            g_app.menuBar->SetStats(full, compact);
    };
    g_app.stats->onPlacementChanged = [](const std::wstring& placement) {
        if (g_app.server)
            g_app.server->Modify([placement](Settings& s) {
                s.statsPlacement = placement;
                if (placement == L"menubar")
                    s.menuBar = true;
            });
    };
    g_app.stats->onOpenSettings = [] { OpenSettings(L"stats"); };
    g_app.stats->onOpenMemClean = [] {
        if (g_app.memClean)
            g_app.memClean->Open();
    };
    g_app.stats->onQuickMemClean = [] {
        if (g_app.memClean)
            g_app.memClean->TriggerCleanAsync(MemoryCleanMode::Smart, true);
    };
    auto queryAppMemoryWithFreezeState = [](bool sortByCommit) {
        AppMemorySnapshot snap = QueryAppMemorySnapshot(sortByCommit, 24);
        if (g_app.freezer) {
            for (AppMemoryGroup& app : snap.apps) {
                FreezeState fs = FreezeState::None;
                if (app.primaryPid > 4)
                    fs = g_app.freezer->GetPidFreezeState(app.primaryPid);
                if (fs == FreezeState::None && app.primaryHwnd && IsWindow(app.primaryHwnd))
                    fs = g_app.freezer->GetWindowFreezeState(app.primaryHwnd);
                app.isFrozen = (fs != FreezeState::None);
                app.isBreathing = (fs == FreezeState::FrozenBreathing);
            }
        }
        return snap;
    };
    auto toggleAppFreeze = [](DWORD pid, HWND hwnd, bool currentlyFrozen) {
        if (!g_app.freezer)
            return;
        if (currentlyFrozen) {
            if (pid > 4)
                g_app.freezer->ThawPid(pid);
            if (hwnd && IsWindow(hwnd))
                g_app.freezer->ThawWindow(hwnd);
        } else if (hwnd && IsWindow(hwnd)) {
            g_app.freezer->FreezeWindow(hwnd, false, {}, false);
        }
        if (g_app.stage)
            g_app.stage->InvalidateAll();
    };
    g_app.island->onOpenMemClean = [] {
        if (g_app.memClean)
            g_app.memClean->Open();
    };
    g_app.island->onQueryAppMemory = queryAppMemoryWithFreezeState;
    g_app.island->onQuickSmartClean = [] {
        if (g_app.memClean)
            g_app.memClean->TriggerCleanAsync(MemoryCleanMode::Smart, true);
    };
    g_app.island->onToggleAppFreeze = toggleAppFreeze;
    g_app.memClean = std::make_unique<MemoryCleanerPanel>(instance, g_app.host);
    g_app.memClean->onQueryAppMemory = queryAppMemoryWithFreezeState;
    g_app.memClean->onToggleAppFreeze = toggleAppFreeze;
    g_app.aiUsage = std::make_unique<AiUsageMonitor>();
    g_app.aiUsage->Start();
    g_app.quickDrop = std::make_unique<QuickDropService>();
    // The transfer thread must not touch the island: the shelf and the notification are host-thread work.
    g_app.quickDrop->onFilesReceived = [](const std::vector<std::wstring>& paths) {
        if (g_app.host && !paths.empty())
            PostOwned(g_app.host, WM_ATRIUM_QUICKDROP_FILES, 0, std::make_unique<std::vector<std::wstring>>(paths));
    };
    g_app.quickDrop->onTransferFinished = [](const std::wstring& alias, size_t files, const std::wstring& error) {
        if (!g_app.host)
            return;
        auto result = std::make_unique<QuickDropSendResult>();
        result->alias = alias;
        result->files = files;
        result->error = error;
        PostOwned(g_app.host, WM_ATRIUM_QUICKDROP_SENT, 0, std::move(result));
    };
    g_app.quickDrop->onApprovalsChanged = [] {
        if (g_app.host)
            PostMessageW(g_app.host, WM_ATRIUM_QUICKDROP_APPROVAL, 0, 0);
    };
    g_app.quickDrop->Apply(settings);
    g_app.memClean->onOpenSettings = [] { OpenSettings(L"memclean"); };
    g_app.memClean->onConfigEdited = [](const MemoryCleanerConfig& cfg) {
        if (g_app.server) {
            g_app.server->Modify([&cfg](Settings& s) {
                s.memCleanAutoEnabled = cfg.autoCleanEnabled;
                s.memCleanThresholdPercent = cfg.thresholdPercent;
                s.memCleanIntervalMinutes = cfg.intervalMinutes;
                s.memCleanPauseInGame = cfg.pauseInGame;
                s.memCleanOnGameExit = cfg.autoCleanOnGameExit;
                s.memCleanShowNotification = cfg.showNotification;
            });
        }
    };
    g_app.memClean->onNotify = [](const std::wstring& title, const std::wstring& body) {
        if (g_app.notes) {
            Notice n;
            n.source = L"system";
            n.app = Tr(L"Memory Cleaner");
            n.title = title;
            n.body = body;
            n.time = GetTickCount64();
            n.unread = true;
            g_app.notes->Post(n);
        }
    };
    g_app.widgets = std::make_unique<DesktopWidgets>(instance);
    g_app.widgets->ReloadLanguage();
    g_app.freezer = std::make_unique<ProcessFreezer>();
    g_app.freezer->RecoverFromDisk();
    g_app.freezer->onChanged = [host = g_app.host] {
        if (host)
            PostMessageW(host, WM_ATRIUM_FREEZE_CHANGED, 0, 0);
    };
    g_app.stage = std::make_unique<StageHost>(instance, *g_app.tasks);
    g_app.stage->SetFreezer(g_app.freezer.get());
    g_app.stage->isSnapZonesActive = [] { return g_app.windowEnhance && g_app.windowEnhance->IsSnapZonesActive(); };
    g_app.stage->onEdgeShelveHoverChanged = [](bool active) {
        if (g_app.windowEnhance)
            g_app.windowEnhance->SetEdgeShelveDockSuppress(active);
    };
    g_app.stage->onCoverSoon = [](HMONITOR monitor) {
        ForBars([&](Bar& bar) {
            if (bar.Monitor() == monitor)
                bar.ExpectCover(1200);
        });
    };
    g_app.genie = std::make_unique<GenieMinimize>(instance, GenieIconTarget, [](HWND window) { return g_app.stage && g_app.stage->OwnsMinimize(window); });
    g_app.genie->SetHardwareHost(g_app.bar.get());
    g_app.bar->onGenieScene = [](const GenieSceneSnapshot& scene, std::vector<RECT>& cutouts) {
        for (const auto& sec : g_app.secondaryBars) {
            if (!sec)
                continue;
            if (sec->ShownOnScreen())
                cutouts.push_back(sec->WindowRect());
            GenieSceneSnapshot secScene = scene;
            secScene.overlayHwnd = nullptr;
            secScene.cutoutRects.clear();
            secScene.primes.clear();
            sec->SubmitBarGenieOverlay(std::move(secScene));
        }
    };
    TaskModel::SetWindowSteps([](HWND w, std::function<void()> step) { return g_app.genie && g_app.genie->Minimize(w, std::move(step)); },
                              [](HWND w, std::function<void()> step) { return g_app.genie && g_app.genie->Restore(w, std::move(step)); });
    TaskModel::SetBeforeActivateWindow([](HWND w, bool onUiThread) {
        if (g_app.freezer)
            g_app.freezer->ThawWindow(w);
        if (onUiThread && g_app.stage)
            g_app.stage->PrepareExternalActivate(w);
    });
    TaskModel::SetBeforeLaunchExe([](const std::wstring& exe) {
        if (g_app.freezer && !exe.empty())
            g_app.freezer->ThawExe(exe);
    });
    g_app.status = std::make_unique<SystemStatusReader>(g_app.host, WM_STATUS, WM_VOLUME);
    g_app.usb = std::make_unique<UsbVolumeMonitor>([host = g_app.host] { PostMessageW(host, WM_USB, 0, 0); });
    BindNoteAndWidgetCallbacks();
    g_app.preview = std::make_unique<WindowPreview>(instance);
    g_app.ime = std::make_unique<ImeBubble>(instance);
    g_app.imeAssistant = std::make_unique<ImeAssistant>(instance, g_app.host, WM_ATRIUM_IME_CARET, WM_ATRIUM_IME_TRIGGER, [] {
        if (g_app.imeWatcher)
            g_app.imeWatcher->RequestRefresh();
    });
    g_app.imeAssistant->Initialize();
    ConfigureBar(*g_app.bar);
    g_app.displaysReady = true;
    WaitForShell();
    ApplySettings(settings);
    g_app.bar->SetItems(BarItems());
    g_app.updates = std::make_unique<UpdateChecker>(g_app.host, WM_UPDATE_READY, settings.autoUpdate);
    g_app.server = std::make_unique<SettingsServer>(g_app.host, settings, std::wstring{}, std::wstring{}, [](bool on) {
        if (g_app.updates)
            g_app.updates->SetAutoCheck(on);
    });
    g_app.server->onQueryCliModels = [](bool force) {
        return g_app.llmCli ? g_app.llmCli->ProbeAllModelsJson(force) : std::wstring(L"{\"op\":\"error\",\"message\":\"cli unavailable\"}");
    };
    g_app.server->onIslandRpc = [](const std::wstring& op, const winrt::Windows::Data::Json::JsonObject& req) -> std::wstring {
        namespace j = winrt::Windows::Data::Json;
        auto mkJson = [](const std::wstring& status, const std::wstring& msg) {
            j::JsonObject r;
            r.SetNamedValue(L"op", j::JsonValue::CreateStringValue(status));
            if (!msg.empty())
                r.SetNamedValue(L"message", j::JsonValue::CreateStringValue(msg));
            return std::wstring(r.Stringify());
        };
        auto parseAccount = [&req] {
            MailAccountInput in;
            in.id = std::wstring(req.GetNamedString(L"id", L""));
            in.provider = std::wstring(req.GetNamedString(L"provider", L"qq"));
            in.email = std::wstring(req.GetNamedString(L"email", L""));
            in.password = std::wstring(req.GetNamedString(L"password", L""));
            in.imapHost = std::wstring(req.GetNamedString(L"imapHost", L""));
            in.imapPort = req.HasKey(L"imapPort") ? int(req.GetNamedNumber(L"imapPort", 993)) : 993;
            in.smtpHost = std::wstring(req.GetNamedString(L"smtpHost", L""));
            in.smtpPort = req.HasKey(L"smtpPort") ? int(req.GetNamedNumber(L"smtpPort", 465)) : 465;
            in.useProxy = req.HasKey(L"useProxy") && req.GetNamedBoolean(L"useProxy");
            return in;
        };
        if (op == L"agent-status") {
            return g_app.agentMonitor ? g_app.agentMonitor->StatusJson() : mkJson(L"error", L"agent monitor unavailable");
        }
        if (op == L"agent-hooks") {
            if (!g_app.agentMonitor)
                return mkJson(L"error", L"agent monitor unavailable");
            const bool install = req.HasKey(L"install") && req.GetNamedBoolean(L"install");
            std::wstring msg;
            const bool ok = g_app.agentMonitor->SetClaudeHooks(install, msg);
            j::JsonObject r;
            r.SetNamedValue(L"op", j::JsonValue::CreateStringValue(ok ? L"ok" : L"error"));
            r.SetNamedValue(L"message", j::JsonValue::CreateStringValue(msg));
            r.SetNamedValue(L"claudeHooks", j::JsonValue::CreateBooleanValue(g_app.agentMonitor->IsClaudeHooksInstalled()));
            return std::wstring(r.Stringify());
        }
        if (op == L"cw-get-config") {
            return g_app.windowEnhance ? g_app.windowEnhance->ConfigJsonWithMonitors() : mkJson(L"error", L"window enhance unavailable");
        }
        if (op == L"cw-save-config") {
            if (!g_app.windowEnhance)
                return mkJson(L"error", L"window enhance unavailable");
            std::wstring err;
            const std::wstring cfgJson = req.HasKey(L"config") && req.GetNamedValue(L"config").ValueType() == j::JsonValueType::Object
                ? std::wstring(req.GetNamedObject(L"config").Stringify())
                : std::wstring(req.GetNamedString(L"configJson", L""));
            if (!g_app.windowEnhance->SaveConfigJson(cfgJson, err))
                return mkJson(L"error", err);
            return g_app.windowEnhance->ConfigJsonWithMonitors();
        }
        if (op == L"cw-layout-capture") {
            if (!g_app.windowEnhance)
                return mkJson(L"error", L"window enhance unavailable");
            return g_app.windowEnhance->CaptureLayoutJson(std::wstring(req.GetNamedString(L"name", L"")),
                                                        std::wstring(req.GetNamedString(L"hotkey", L"")));
        }
        if (op == L"cw-layout-restore") {
            if (!g_app.windowEnhance)
                return mkJson(L"error", L"window enhance unavailable");
            std::wstring err;
            if (!g_app.windowEnhance->RestoreLayoutById(std::wstring(req.GetNamedString(L"id", L"")), err))
                return mkJson(L"error", err);
            return mkJson(L"ok", L"");
        }
        if (op == L"cw-layout-delete") {
            if (!g_app.windowEnhance)
                return mkJson(L"error", L"window enhance unavailable");
            g_app.windowEnhance->DeleteLayoutById(std::wstring(req.GetNamedString(L"id", L"")));
            return g_app.windowEnhance->ConfigJsonWithMonitors();
        }
        if (op == L"cw-edge-restore-all") {
            if (g_app.windowEnhance)
                g_app.windowEnhance->RestoreAllEdgeHidden();
            return mkJson(L"ok", L"");
        }
        if (op == L"cw-unpin-all") {
            if (g_app.windowEnhance)
                g_app.windowEnhance->UnpinAllWindows();
            return mkJson(L"ok", L"");
        }
        if (op == L"memclean-status") {
            if (!g_app.memClean)
                return mkJson(L"error", L"memory cleaner unavailable");
            return g_app.memClean->StatusJson();
        }
        if (op == L"memclean-open") {
            PostMessageW(g_app.host, WM_ATRIUM_OPEN_MEMCLEAN, 0, 0);
            return mkJson(L"ok", L"");
        }
        if (op == L"memclean-run") {
            const bool deep = req.GetNamedString(L"mode", L"smart") == L"deep";
            PostMessageW(g_app.host, WM_ATRIUM_MEMCLEAN_RUN, deep ? 1 : 0, 0);
            return mkJson(L"ok", L"");
        }
        if (op == L"ime-get-config") {
            return g_app.imeAssistant ? g_app.imeAssistant->GetConfigJson() : mkJson(L"error", L"ime assistant unavailable");
        }
        if (op == L"ime-status") {
            return g_app.imeAssistant ? g_app.imeAssistant->StatusJson() : mkJson(L"error", L"ime assistant unavailable");
        }
        if (op == L"ime-list-assets") {
            return g_app.imeAssistant ? g_app.imeAssistant->AssetsJson() : mkJson(L"error", L"ime assistant unavailable");
        }
        if (op == L"ime-open-assets-dir") {
            if (!g_app.imeAssistant)
                return mkJson(L"error", L"ime assistant unavailable");
            return g_app.imeAssistant->OpenAssetsDir(std::wstring(req.GetNamedString(L"kind", L"cursors")));
        }
        if (op == L"ime-save-config") {
            if (!g_app.imeAssistant)
                return mkJson(L"error", L"ime assistant unavailable");
            const std::wstring cfgJson = req.HasKey(L"config") && req.GetNamedValue(L"config").ValueType() == j::JsonValueType::Object
                ? std::wstring(req.GetNamedObject(L"config").Stringify())
                : std::wstring(req.GetNamedString(L"configJson", L""));
            return g_app.imeAssistant->SaveConfigJson(cfgJson);
        }
        if (op == L"ime-toggle-picker") {
            return g_app.imeAssistant ? g_app.imeAssistant->TogglePicker() : mkJson(L"error", L"ime assistant unavailable");
        }
        if (op == L"ime-toggle-debug") {
            return g_app.imeAssistant ? g_app.imeAssistant->ToggleDebug() : mkJson(L"error", L"ime assistant unavailable");
        }
        if (op == L"ime-toggle-pause") {
            return g_app.imeAssistant ? g_app.imeAssistant->TogglePause() : mkJson(L"error", L"ime assistant unavailable");
        }
        if (op == L"ime-revert-cursor") {
            return g_app.imeAssistant ? g_app.imeAssistant->RevertCursors() : mkJson(L"error", L"ime assistant unavailable");
        }
        if (op == L"ime-test-state") {
            return g_app.imeAssistant ? g_app.imeAssistant->TestState(std::wstring(req.GetNamedString(L"state", L"CN")))
                                      : mkJson(L"error", L"ime assistant unavailable");
        }
        if (op == L"ime-reset-defaults") {
            return g_app.imeAssistant ? g_app.imeAssistant->ResetDefaults() : mkJson(L"error", L"ime assistant unavailable");
        }
        if (op == L"ai-summary") {
            return g_app.aiUsage
                ? g_app.aiUsage->SummaryJson(std::wstring(req.GetNamedString(L"period", L"today")),
                                              std::wstring(req.GetNamedString(L"app", L"all")))
                : mkJson(L"error", L"ai usage unavailable");
        }
        if (op == L"ai-logs") {
            return g_app.aiUsage
                ? g_app.aiUsage->LogsJson(
                      req.HasKey(L"page") ? int(req.GetNamedNumber(L"page", 1)) : 1,
                      req.HasKey(L"pageSize") ? int(req.GetNamedNumber(L"pageSize", 30)) : 30,
                      std::wstring(req.GetNamedString(L"app", L"all")),
                      std::wstring(req.GetNamedString(L"search", L"")),
                      std::wstring(req.GetNamedString(L"period", L"all")))
                : mkJson(L"error", L"ai usage unavailable");
        }
        if (op == L"ai-sync-now") {
            return g_app.aiUsage
                ? g_app.aiUsage->SyncNowJson(std::wstring(req.GetNamedString(L"period", L"today")),
                                              std::wstring(req.GetNamedString(L"app", L"all")))
                : mkJson(L"error", L"ai usage unavailable");
        }
        if (op == L"ai-quota-refresh") {
            return g_app.aiUsage
                ? g_app.aiUsage->RefreshQuotaJson(std::wstring(req.GetNamedString(L"target", L"all_safe")))
                : mkJson(L"error", L"ai usage unavailable");
        }
        if (op == L"ai-switch-provider") {
            return g_app.aiUsage
                ? g_app.aiUsage->SwitchClaudeProviderJson(std::wstring(req.GetNamedString(L"id", L"")))
                : mkJson(L"error", L"ai usage unavailable");
        }
        if (op == L"ai-save-settings") {
            const int agyKa = req.HasKey(L"agyKeepaliveEnabled")
                                  ? (req.GetNamedBoolean(L"agyKeepaliveEnabled", false) ? 1 : 0)
                                  : -1;
            const int cursorEst = req.HasKey(L"cursorEstEnabled")
                                      ? (req.GetNamedBoolean(L"cursorEstEnabled", true) ? 1 : 0)
                                      : -1;
            const std::wstring cursorCache = req.HasKey(L"cursorEstCachePct")
                                                 ? std::wstring(req.GetNamedString(L"cursorEstCachePct", L""))
                                                 : L"__UNCHANGED__";
            return g_app.aiUsage
                ? g_app.aiUsage->SaveSettingsJson(
                      std::wstring(req.GetNamedString(L"currency", L"CNY")),
                      req.HasKey(L"exchangeRate") ? req.GetNamedNumber(L"exchangeRate", 7.0) : 7.0,
                      std::wstring(req.GetNamedString(L"quotaDisplay", L"left")),
                      agyKa,
                      cursorEst,
                      cursorCache)
                : mkJson(L"error", L"ai usage unavailable");
        }
        if (op == L"ai-save-provider-balance") {
            return g_app.aiUsage
                ? g_app.aiUsage->SaveProviderBalanceJson(
                      std::wstring(req.GetNamedString(L"id", L"")),
                      std::wstring(req.GetNamedString(L"appType", L"claude")),
                      std::wstring(req.GetNamedString(L"template", L"none")),
                      std::wstring(req.GetNamedString(L"url", L"")),
                      std::wstring(req.GetNamedString(L"jsonPath", L"")),
                      std::wstring(req.GetNamedString(L"currency", L"USD")),
                      req.HasKey(L"divisor") ? req.GetNamedNumber(L"divisor", 1.0) : 1.0)
                : mkJson(L"error", L"ai usage unavailable");
        }
        if (op == L"ai-import-ccswitch") {
            return g_app.aiUsage ? g_app.aiUsage->ImportCcSwitchJson() : mkJson(L"error", L"ai usage unavailable");
        }
        if (op == L"ai-import-cursor-csv") {
            return g_app.aiUsage
                ? g_app.aiUsage->ImportCursorCsvJson(
                      std::wstring(req.GetNamedString(L"filePath", L"")),
                      req.HasKey(L"deleteAfter") ? req.GetNamedBoolean(L"deleteAfter", true) : true)
                : mkJson(L"error", L"ai usage unavailable");
        }
        if (op == L"ai-import-cursor-csv-text") {
            return g_app.aiUsage
                ? g_app.aiUsage->ImportCursorCsvTextJson(std::wstring(req.GetNamedString(L"csv", L"")))
                : mkJson(L"error", L"ai usage unavailable");
        }
        if (op == L"ai-sync-pricing") {
            return g_app.aiUsage ? g_app.aiUsage->SyncPricingJson(true) : mkJson(L"error", L"ai usage unavailable");
        }
        if (op == L"quick-drop-status") {
            return g_app.quickDrop ? g_app.quickDrop->StatusJson() : mkJson(L"error", L"quick drop unavailable");
        }
        if (op == L"quick-drop-peers") {
            return g_app.quickDrop ? g_app.quickDrop->PeersJson() : mkJson(L"error", L"quick drop unavailable");
        }
        if (op == L"quick-drop-announce") {
            return g_app.quickDrop ? g_app.quickDrop->AnnounceJson() : mkJson(L"error", L"quick drop unavailable");
        }
        if (op == L"quick-drop-probe") {
            return g_app.quickDrop ? g_app.quickDrop->ProbeJson(std::wstring(req.GetNamedString(L"host", L"")))
                                   : mkJson(L"error", L"quick drop unavailable");
        }
        if (op == L"quick-drop-transfers") {
            return g_app.quickDrop ? g_app.quickDrop->TransfersJson() : mkJson(L"error", L"quick drop unavailable");
        }
        if (op == L"quick-drop-cancel") {
            return g_app.quickDrop ? g_app.quickDrop->CancelSendJson(std::wstring(req.GetNamedString(L"id", L"")))
                                   : mkJson(L"error", L"quick drop unavailable");
        }
        if (op == L"quick-drop-send") {
            if (!g_app.quickDrop)
                return mkJson(L"error", L"quick drop unavailable");
            std::vector<std::wstring> paths;
            if (req.HasKey(L"paths") && req.GetNamedValue(L"paths").ValueType() == winrt::Windows::Data::Json::JsonValueType::Array)
                for (const auto& item : req.GetNamedArray(L"paths"))
                    if (item.ValueType() == winrt::Windows::Data::Json::JsonValueType::String)
                        paths.emplace_back(item.GetString());
            return g_app.quickDrop->SendJson(std::wstring(req.GetNamedString(L"target", L"")), paths);
        }
        if (op == L"stage-freeze-list") {
            return g_app.freezer ? g_app.freezer->StatusJson() : mkJson(L"error", L"process freezer unavailable");
        }
        if (op == L"stage-freeze-thaw") {
            if (!g_app.freezer)
                return mkJson(L"error", L"process freezer unavailable");
            const DWORD pid = req.HasKey(L"pid") ? static_cast<DWORD>(req.GetNamedNumber(L"pid", 0)) : 0;
            g_app.freezer->ThawPid(pid);
            return g_app.freezer->StatusJson();
        }
        if (op == L"stage-freeze-thaw-all") {
            if (!g_app.freezer)
                return mkJson(L"error", L"process freezer unavailable");
            g_app.freezer->ResumeAll();
            return g_app.freezer->StatusJson();
        }
        if (op == L"stage-freeze-toggle-breath") {
            if (!g_app.freezer)
                return mkJson(L"error", L"process freezer unavailable");
            const DWORD pid = req.HasKey(L"pid") ? static_cast<DWORD>(req.GetNamedNumber(L"pid", 0)) : 0;
            const bool autoBreath = req.HasKey(L"autoBreath") && req.GetNamedBoolean(L"autoBreath");
            g_app.freezer->SetAutoBreathByPid(pid, autoBreath);
            return g_app.freezer->StatusJson();
        }
        if (op == L"wallpaper-exec") {
            std::wstring err;
            const std::wstring action(req.GetNamedString(L"action", L""));
            const std::wstring path(req.GetNamedString(L"path", L""));
            const std::wstring values =
                req.HasKey(L"values") && req.GetNamedValue(L"values").ValueType() == j::JsonValueType::Object
                    ? std::wstring(req.GetNamedObject(L"values").Stringify())
                    : std::wstring(req.GetNamedString(L"values", L"{}"));
            const bool muted = req.GetNamedBoolean(L"muted", false);
            const bool spectrum = req.GetNamedBoolean(L"spectrum", false);
            const std::wstring musicFile(req.GetNamedString(L"musicFile", L""));
            const bool ok = atrium::wallpaper::ExecuteFromSettings(action, path, values, muted, spectrum, err, musicFile);
            return mkJson(ok ? L"ok" : L"error", ok ? L"" : err);
        }
        if (op == L"wallpaper-music-cmd") {
            std::wstring err;
            const std::wstring cmdJson =
                req.HasKey(L"cmd") && req.GetNamedValue(L"cmd").ValueType() == j::JsonValueType::Object
                    ? std::wstring(req.GetNamedObject(L"cmd").Stringify())
                    : std::wstring(req.GetNamedString(L"cmd", L""));
            const bool ok = atrium::wallpaper::ExecuteMusicCommand(cmdJson, err);
            return mkJson(ok ? L"ok" : L"error", ok ? L"" : err);
        }
        if (!g_app.mail)
            return mkJson(L"error", L"mail manager unavailable");
        if (op == L"mail-list")
            return g_app.mail->AccountsJson();
        if (op == L"mail-sync") {
            g_app.mail->SyncNow();
            return g_app.mail->AccountsJson();
        }
        if (op == L"mail-delete") {
            g_app.mail->DeleteAccount(std::wstring(req.GetNamedString(L"id", L"")));
            return g_app.mail->AccountsJson();
        }
        if (op == L"mail-save") {
            std::wstring err;
            if (!g_app.mail->SaveAccount(parseAccount(), err))
                return mkJson(L"error", err);
            return g_app.mail->AccountsJson();
        }
        if (op == L"mail-test") {
            std::wstring info, err;
            const bool ok = g_app.mail->TestConnection(parseAccount(), info, err);
            return mkJson(ok ? L"ok" : L"error", ok ? info : err);
        }
        return mkJson(L"error", L"unknown rpc");
    };
    g_app.onRestartStandard = [] {
        if (!CanDeElevateToShell(CurrentPrivilegeMode()))
            return false;
        const std::wstring exe = ModulePath();
        if (exe.empty())
            return false;
        LaunchRequest req;
        req.target = exe;
        req.parameters = L"--replace --no-elevate" + DataDirectoryArgs();
        req.kind = LaunchTargetKind::Executable;
        req.privilege = LaunchPrivilege::RequireMedium;
        req.show = SW_SHOWNORMAL;
        return ShellLaunch(req, kDefaultShellLaunchTimeoutMs).outcome == LaunchOutcome::Succeeded;
    };
    g_app.lifecycle = std::make_unique<LifecycleServer>(g_app.host, std::wstring{},
                                                        LifecycleCallbacks{
                                                            .onOpenSettings =
                                                                [](const std::wstring& page) {
                                                                    if (page.empty() && g_app.host)
                                                                        PostMessageW(g_app.host, WM_OPEN_SETTINGS, 0, 0);
                                                                    else
                                                                        OpenSettingsQuiet(page.empty() ? nullptr : page.c_str());
                                                                },
                                                            .onQuit =
                                                                [] {
                                                                    if (g_app.host)
                                                                        PostMessageW(g_app.host, WM_CLOSE, 0, 0);
                                                                },
                                                            .onRestartStandard = [] { return g_app.onRestartStandard ? g_app.onRestartStandard() : false; },
                                                            .onNotifyUpdateReady =
                                                                [host = g_app.host] {
                                                                    if (host)
                                                                        PostMessageW(host, WM_UPDATE_READY, 0, 0);
                                                                },
                                                        });
    BindStartMenuCallbacks(settings);
}

void HandleAgentDragOverMessage(WPARAM w)
{
    if (g_app.desktopAgentStopping.load() || !g_app.displaysReady || !g_app.bar)
        return;
    const auto seq = static_cast<uint32_t>(w);
    POINT pt{};
    uint64_t epoch = 0;
    {
        std::lock_guard g(g_app.remoteDragOver.mutex);
        if (seq != g_app.remoteDragOver.seq)
            return;
        pt = g_app.remoteDragOver.pt;
        epoch = g_app.remoteDragOver.epoch;
    }
    bool allow = false;
    std::wstring key;
    const bool ran = g_app.desktopAgent && g_app.desktopAgent->RunIfActiveEpoch(epoch, [&] {
        if (g_app.island) {
            const RECT ir = g_app.island->DropRect();
            if (g_app.displaySettings.islandFileShelfEnabled && !IsRectEmpty(&ir) && PtInRect(&ir, pt)) {
                allow = true;
                key = kIslandDropKey;
                g_app.island->OnOleDragHover(true);
                if (g_app.extras)
                    g_app.extras->ApplyStackFileDragLeave();
                ForBars([](Bar& bar) { bar.ApplyRemoteFileDragLeave(); });
                return;
            }
            g_app.island->OnOleDragHover(false);
        }
        if (g_app.extras && g_app.extras->StackDropContains(pt)) {
            allow = g_app.extras->ApplyStackFileDragOver(pt, key);
            ForBars([](Bar& bar) { bar.ApplyRemoteFileDragLeave(); });
            return;
        }
        if (g_app.extras)
            g_app.extras->ApplyStackFileDragLeave();
        Bar* hitBar = nullptr;
        ForBars([&](Bar& bar) {
            const RECT r = bar.DropBarRect();
            if (!hitBar && !IsRectEmpty(&r) && PtInRect(&r, pt))
                hitBar = &bar;
        });
        ForBars([&](Bar& bar) {
            if (&bar == hitBar)
                allow = bar.ApplyRemoteFileDragOver(pt, key);
            else
                bar.ApplyRemoteFileDragLeave();
        });
    });
    if (!ran) {
        allow = false, key.clear();
        if (g_app.island)
            g_app.island->OnOleDragHover(false);
    }
    std::lock_guard g(g_app.remoteDragOver.mutex);
    if (seq == g_app.remoteDragOver.seq) {
        g_app.remoteDragOver.allow = allow;
        g_app.remoteDragOver.key = std::move(key);
        g_app.remoteDragOver.done = true;
    }
}

void HandleAgentDragLeaveMessage(WPARAM w)
{
    if (g_app.desktopAgentStopping.load() || !g_app.bar)
        return;
    if (w == 0) {
        if (g_app.island)
            g_app.island->OnOleDragHover(false);
        if (g_app.extras)
            g_app.extras->ApplyStackFileDragLeave();
        ForBars([](Bar& bar) { bar.ApplyRemoteFileDragLeave(); });
        return;
    }
    if (g_app.desktopAgent) {
        g_app.desktopAgent->RunIfActiveEpoch(static_cast<uint64_t>(w), [] {
            if (g_app.island)
                g_app.island->OnOleDragHover(false);
            if (g_app.extras)
                g_app.extras->ApplyStackFileDragLeave();
            ForBars([](Bar& bar) { bar.ApplyRemoteFileDragLeave(); });
        });
    }
}

void HandleAgentDropFilesMessage(LPARAM l)
{
    const auto payload = TakePosted<RemoteDropPayload>(l);
    if (!payload || g_app.desktopAgentStopping.load() || !g_app.bar || !g_app.desktopAgent)
        return;
    g_app.desktopAgent->RunIfActiveEpoch(payload->epoch, [&] {
        if (payload->key == kIslandDropKey) {
            if (g_app.island) {
                g_app.island->OnOleDragHover(false);
                g_app.island->OnOleDropPaths(payload->paths);
            }
            return;
        }
        if (payload->key.starts_with(kStackFolderDropPrefix)) {
            if (g_app.extras)
                g_app.extras->ApplyStackDropFiles(payload->key, payload->paths);
            return;
        }
        Bar* target = nullptr;
        POINT cursor{};
        if (GetCursorPos(&cursor)) {
            ForBars([&](Bar& bar) {
                const RECT r = bar.DropBarRect();
                if (!target && !IsRectEmpty(&r) && PtInRect(&r, cursor))
                    target = &bar;
            });
        }
        if (!target)
            target = &ActiveBar();
        target->ApplyRemoteDropFiles(payload->key, payload->paths);
    });
}

void ShutdownApp(HANDLE mutex, std::thread& startupThread)
{
    wallpaper::StopForExit();
    g_app.desktopAgentStopping.store(true);
    g_app.displaysReady = false;
    if (g_app.tray)
        g_app.tray->SetDesktopAgent(nullptr);
    if (g_app.desktopAgent) {
        g_app.desktopAgent->Shutdown();
        g_app.desktopAgent.reset();
    }
    ClearAgentPid();
    if (g_app.chrome)
        g_app.chrome->RestoreForExit();
    if (g_app.freezer)
        g_app.freezer->Shutdown();
    g_app.stage->RestoreAll();
    g_app.stage->SignalSnapshotStop();
    if (g_app.genie) {
        g_app.genie->SetHardwareHost(nullptr);
        g_app.genie->SignalSnapshotStop();
    }
    g_app.winKey.reset(), g_app.imeWatcher.reset(), g_app.status.reset();
    if (g_app.imeAssistant)
        g_app.imeAssistant->Shutdown();
    if (g_app.host) {
        if (g_app.stageFreezeHotkeyRegistered) {
            UnregisterHotKey(g_app.host, kHotkeyStageFreeze);
            g_app.stageFreezeHotkeyRegistered = false;
        }
        KillTimer(g_app.host, kProductivityTimer);
        KillTimer(g_app.host, kWallpaperBgmTimer);
        RemoveClipboardFormatListener(g_app.host);
    }
    if (g_app.island)
        g_app.island->Shutdown();
    if (g_app.workspace)
        g_app.workspace->Shutdown();
    if (g_app.screenshot)
        g_app.screenshot->Shutdown();
    if (g_app.windowEnhance)
        g_app.windowEnhance->Shutdown();
    if (g_app.pins)
        g_app.pins->Shutdown();
    ShutdownOcrWorker();
    if (g_app.productivity)
        g_app.productivity->Shutdown();
    if (g_app.mailCompose)
        g_app.mailCompose->Shutdown();
    if (g_app.clipboardPopup)
        g_app.clipboardPopup->Shutdown();
    if (g_app.translate)
        g_app.translate->Shutdown();
    if (g_app.llmCli)
        g_app.llmCli->Shutdown();
    if (g_app.agentMonitor)
        g_app.agentMonitor->Shutdown();
    if (g_app.mail)
        g_app.mail->Shutdown();
    if (g_app.clipboard)
        g_app.clipboard->Shutdown();
    if (g_app.shelf)
        g_app.shelf->Shutdown();
    if (g_app.stats)
        g_app.stats->Shutdown();
    if (g_app.memClean)
        g_app.memClean->Shutdown();
    if (g_app.aiUsage)
        g_app.aiUsage->Shutdown();
    if (g_app.quickDrop)
        g_app.quickDrop->Shutdown();
    g_app.preview->Close();
    std::vector<Bar*> stopBars;
    ForBars([&](Bar& bar) { stopBars.push_back(&bar); });
    for (const auto& bar : g_app.drainingBars)
        stopBars.push_back(bar.get());
    const bool renderingStopped =
        StopWithinDeadline(stopBars, 3000, [](Bar* bar) { bar->SignalStopRendering(); }, [](Bar* bar, DWORD ms) { return bar->WaitStopRendering(ms); });
    if (!renderingStopped) {
        AbortStuckShutdown(mutex, L"core: exited (render thread stuck)");
        return;
    }
    g_app.lifecycle.reset(), g_app.server.reset(), g_app.updates.reset(), g_app.listener.reset();
    g_app.wechat.reset(), g_app.feishu.reset(), g_app.usb.reset();
    g_app.notes.reset(), g_app.widgets.reset(), g_app.calendar.reset(), g_app.control.reset();
    g_app.trayPanel.reset(), g_app.tray.reset(), g_app.start.reset();
    g_app.island.reset(), g_app.workspace.reset(), g_app.screenshot.reset(), g_app.pins.reset(), g_app.productivity.reset();
    g_app.memClean.reset();
    g_app.aiUsage.reset();
    g_app.quickDrop.reset();
    g_app.imeAssistant.reset();
    g_app.mailCompose.reset(), g_app.mail.reset(), g_app.agentMonitor.reset();
    g_app.shelf.reset(), g_app.clipboardPopup.reset(), g_app.clipboard.reset();
    g_app.translate.reset(), g_app.llmCli.reset();
    g_app.menuBar.reset(), g_app.stats.reset(), g_app.menu.reset(), g_app.preview.reset();
    TaskModel::SetWindowSteps({}, {});
    TaskModel::SetBeforeActivateWindow({});
    TaskModel::SetBeforeLaunchExe({});
    if (g_app.genie)
        g_app.genie->SetEnabled(false);
    const ULONGLONG snapshotDeadline = GetTickCount64() + 400;
    auto remainingSnapshotMs = [snapshotDeadline]() -> DWORD {
        const ULONGLONG now = GetTickCount64();
        return now < snapshotDeadline ? static_cast<DWORD>(snapshotDeadline - now) : 0;
    };
    if ((g_app.stage && !g_app.stage->WaitSnapshotStop(remainingSnapshotMs())) || (g_app.genie && !g_app.genie->WaitSnapshotStop(remainingSnapshotMs()))) {
        AbortStuckShutdown(mutex, L"core: exited (snapshot worker stuck)");
        return;
    }
    g_app.genie.reset();
    g_app.stage.reset(), g_app.ime.reset();
    Surface::SetGlassHost(nullptr);
    g_app.extras.reset(), g_app.catalog.reset();
    g_app.tasks.reset();
    g_app.drainingBars.clear(), g_app.secondaryBars.clear(), g_app.bar.reset();
    g_app.chrome.reset();
    StopShellLaunch();
    if (g_app.guard) {
        CloseHandle(g_app.guard);
        g_app.guard = nullptr;
    }
    if (startupThread.joinable())
        startupThread.join();
    Log(L"core: exited");
    ShutdownLog();
    ShutdownCrashHandlers();
    ReleaseMutex(mutex);
    CloseHandle(mutex);
}

} // namespace atrium
