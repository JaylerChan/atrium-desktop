#include "app_handlers.h"

#include <vector>

#include "app_launch.h"
#include "app_runtime.h"
#include "wallpaper/control.h"
#include <winrt/Windows.Data.Json.h>
#include <winrt/base.h>
#include "ui/memory_cleaner_panel.h"
#include "ui/window_enhance.h"
#include "bar.h"
#include "desktop_helpers.h"
#include "extras_host.h"
#include "guard_process.h"
#include "host_messages.h"
#include "localization.h"
#include "log.h"
#include "notice_actions.h"
#include "posted.h"
#include "settings_server.h"
#include "shell/agent_monitor.h"
#include "shell/clipboard_store.h"
#include "shell/displays.h"
#include "shell/feishu_source.h"
#include "shell/games.h"
#include "shell/ime_assistant.h"
#include "shell/ime_status.h"
#include "shell/mail_client.h"
#include "shell/notification_listener.h"
#include "shell/productivity_store.h"
#include "shell/process_freezer.h"
#include "shell/shell_taskbar.h"
#include "shell/system_chrome.h"
#include "shell/tray_model.h"
#include "shell/update_checker.h"
#include "shell/usb_volume.h"
#include "shell/wechat_source.h"
#include "shell/win_key.h"
#include "ui/clipboard_popup.h"
#include "ui/control_center.h"
#include "ui/desktop_widgets.h"
#include "ui/dynamic_island.h"
#include "ui/ime_bubble.h"
#include "ui/menu_bar.h"
#include "ui/notifications.h"
#include "ui/screenshot_overlay.h"
#include "ui/stage_host.h"
#include "ui/start_menu.h"
#include "ui/stats_overlay.h"
#include "ui/translate_popup.h"
#include "ui/tray_panel.h"
#include "ui/workspace_popup.h"
#include "win32_path.h"

#include <dbt.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <tuple>

namespace atrium {

namespace {

// A settled change also shows in the bottom bubble, but only while the bar on
// that display is hidden — its input method entry already shows the glyph
// otherwise. A fullscreen window in front (a game, a video: it covers the
// screen, not just its work area) keeps the bubble quiet.
void ShowImeBubble(HWND foreground, const ImeStatus& status)
{
    if (!g_app.barOn.value_or(true) || !g_app.ime || !g_app.imeBubble)
        return; // the bar is off with Windows' taskbar back: it shows its own
    const HMONITOR monitor = MonitorFromWindow(foreground, MONITOR_DEFAULTTONEAREST);
    Bar* bar = g_app.bar && g_app.bar->Monitor() == monitor ? g_app.bar.get() : nullptr;
    if (!bar)
        for (const auto& secondary : g_app.secondaryBars)
            if (secondary->Monitor() == monitor) {
                bar = secondary.get();
                break;
            }
    if (bar && bar->ShownOnScreen())
        return;
    MONITORINFO info{sizeof(info)};
    if (!GetMonitorInfoW(monitor, &info))
        return;
    if (FullScreenInFront(monitor))
        return; // nothing is typed over a fullscreen window
    g_app.ime->Show(status, info.rcWork, int(info.rcMonitor.bottom));
    Log(L"ime: %s (layout %08lX) as the bubble", ImeGlyph(status).c_str(), status.layout);
}

void OnImeSample(ImeWatcher::Sample& sample)
{
    if (!g_app.imeWatcher)
        return;
    ImeStatus status = sample.status;
    status.caps = status.upper = g_app.imeWatcher->CapsLock();
    if (g_app.imeAssistant) {
        ImeWatcher::Sample enriched = sample;
        enriched.status = status;
        g_app.imeAssistant->OnImeSample(enriched);
    }
    if (!g_app.imeOn)
        return;
    const bool changed = g_app.imeWatch.Update(sample.foreground, status);
    const ImeStatus& shown = g_app.imeWatch.State();
    if (shown.Empty())
        return;
    const std::wstring glyph = ImeGlyph(shown);
    ForBars([&](Bar& bar) { bar.SetIme(glyph); });
    if (g_app.menuBar)
        g_app.menuBar->SetIme(glyph);
    if (changed) {
        Log(L"ime: %s (layout %08lX)", glyph.c_str(), shown.layout);
        ShowImeBubble(sample.foreground, shown);
    }
}

void HandleBadgesMessage()
{
    if (g_app.displaySettings.barBadges && g_app.tasks && g_app.bar) {
        const std::vector<TaskItem> items = BarItems();
        ForBars([&](Bar& bar) { bar.SetItems(items); });
    }
}

bool MessengerMainInForeground(Messenger m, DWORD pid)
{
    if (m == Messenger::None)
        return false;
    const HWND fg = GetForegroundWindow();
    const HWND root = fg ? GetAncestor(fg, GA_ROOT) : nullptr;
    if (!IsMessengerMainWindow(root, m) || MessengerOfProgram(ProgramOf(root)) != m)
        return false;
    DWORD fgPid = 0;
    GetWindowThreadProcessId(root, &fgPid);
    return pid == 0 || fgPid == pid || !HasOtherMessengerMainPid(m, fgPid, g_app.tray.get(), g_app.tasks.get(), g_app.wechat.get());
}

void PostMessengerCard(Messenger m, DWORD pid)
{
    if (!g_app.notes || !(g_app.barOn.value_or(true) || g_app.displaySettings.islandEnabled) || !MessengerOn(m))
        return;
    if (MessengerMainInForeground(m, pid))
        return;
    if (m == Messenger::WeChat && g_app.wechat && g_app.wechat->ReadingPid(pid))
        return;
    Log(L"notify: %s flashed (pid %lu) with no card: a plain one", InfoOf(m).key, pid);
    const auto it = g_app.messengerSources.find({m, pid});
    const MessengerSourceMeta meta = it != g_app.messengerSources.end() ? it->second : MessengerSourceMeta{};
    g_app.notes->Post(BuildMessengerCardNotice(m, pid, meta));
    if (g_app.displaySettings.barBadges && !MessengerMainInForeground(m, pid)) {
        g_app.messengerBadges.OnMessage(m, pid);
        HandleBadgesMessage();
    }
}

void HandleTrayCallback(WPARAM w, LPARAM l)
{
    switch (LOWORD(l)) {
    case WM_CONTEXTMENU:
    case WM_RBUTTONUP: {
        POINT at{GET_X_LPARAM(w), GET_Y_LPARAM(w)}, cursor;
        if (GetCursorPos(&cursor) && (std::abs(at.x - cursor.x) > 48 || std::abs(at.y - cursor.y) > 48))
            at = cursor;
        ShowMenu(at);
        return;
    }
    case NIN_SELECT:
    case NIN_KEYSELECT:
    case WM_LBUTTONDBLCLK: OpenSettings(); return;
    default: break;
    }
}

void HandleWinKeyMessage(WPARAM w)
{
    Bar* bar = WinKeyBar();
    if (!bar)
        return;
    if (w) {
        HWND fg = GetForegroundWindow();
        ForegroundAttach attach(fg);
        AllowSetForegroundWindow(ASFW_ANY);
        bar->ActivateIndex(int(w) - 1);
    } else if (g_app.start->Visible()) {
        g_app.start->Close(false);
    } else if (const RECT r = bar->BarRect(); GameInFront(MonitorFromRect(&r, MONITOR_DEFAULTTONEAREST)) && bar->RevealOverGame()) {
        Log(L"winkey: the bar over a game");
    } else {
        HWND fg = GetForegroundWindow();
        if (IsSystemStartMenuWindow(fg)) {
            Log(L"winkey: system start menu is foreground; not opening Atrium start");
            return;
        }
        g_app.activeBar = bar;
        {
            ForegroundAttach attach(fg);
            if (g_app.displaySettings.startWithBar)
                bar->Reveal();
            g_app.start->Open(bar->BarRect(), bar->EntryRect(L"#start"), fg);
        }
        g_app.notes->PanelsChanged();
        if (GetForegroundWindow() != g_app.start->Hwnd())
            Log(L"winkey: the start menu did not get the focus");
    }
}

NoticeSourceSettings CurrentNoticeSourceSettings()
{
    const Settings& s = g_app.displaySettings;
    return {g_app.barOn.value_or(true) || s.islandEnabled, s.notifyListener, s.notifyWeChat, s.notifyQQ, s.notifyFeishu, s.notifyWeCom,
            s.notifyDingTalk};
}

void HandleNoticeMessage(LPARAM l)
{
    if (auto n = TakePosted<Notice>(l)) {
        if (!n->unread) {
            if (g_app.notes)
                g_app.notes->Post(*n);
            return;
        }
        const Messenger messenger = MessengerOfNotice(n->source, n->app, n->appId);
        const bool sourceActive = n->source == L"wechat"  ? bool(g_app.wechat) :
                                  n->source == L"feishu"  ? bool(g_app.feishu) :
                                  n->source == L"windows" ? bool(g_app.listener) :
                                                            true;
        if (g_app.notes && sourceActive && NoticeSourceEnabled(n->source, messenger, CurrentNoticeSourceSettings())) {
            if (n->source == L"wechat" && n->unread && (n->title != Tr(L"New message") || !n->body.empty()))
                g_app.notes->Post(Notice{.source = L"wechat", .title = Tr(L"New message"), .unread = false, .pid = n->pid});
            g_app.notes->Post(*n);
            if (n->unread) {
                g_app.alerts.Noticed(messenger, GetTickCount64(), n->pid);
                const bool wechatTracked = messenger == Messenger::WeChat && g_app.wechat && g_app.wechat->ReadingPid(n->pid);
                if (g_app.displaySettings.barBadges && messenger != Messenger::None && !wechatTracked && !MessengerMainInForeground(messenger, n->pid)) {
                    g_app.messengerBadges.OnMessage(messenger, n->pid);
                    HandleBadgesMessage();
                }
            }
        }
    }
}

void HandleUpdateReadyMessage()
{
    if (g_app.updates && g_app.notes)
        g_app.updates->NotifyPrepared([](std::optional<Notice> card, bool silent) {
            return card ? g_app.notes->Post(std::move(*card), silent) : (g_app.notes->ClearPreparedUpdate(), true);
        });
}

void HandleStatusMessage(LPARAM l)
{
    auto status = TakePosted<SystemStatus>(l);
    status->brightness = g_app.brightness;
    g_app.lastStatus = *status;
    ForBars([&](Bar& bar) { bar.SetStatus(*status); });
    g_app.control->SetStatus(*status), g_app.start->SetStatus(*status), g_app.widgets->SetStatus(*status);
    if (g_app.menuBar)
        g_app.menuBar->SetStatus(*status);
}

LRESULT HandleAddWidgetMessage(WPARAM w, LPARAM l)
{
    const bool valid = w <= WPARAM(WidgetKind::Network) && l >= 0 && l <= LPARAM(WidgetSize::Large);
    return valid && g_app.widgetsOn && g_app.widgets->Add(WidgetKind(w), WidgetSize(l)) ? 1 : 0;
}

void HandleCatalogMessage(bool listChanged)
{
    if (listChanged && g_app.tasks)
        g_app.tasks->OnCatalogLoaded();
    if (g_app.start)
        g_app.start->Refresh(listChanged);
    if (g_app.extras)
        g_app.extras->OnCatalogChanged(listChanged);
}

void HandleTrayIconsMessage(HWND h, WPARAM w)
{
    if (w == 6) {
        if (g_app.trayPanel)
            g_app.trayPanel->YieldTopmostForPointerFallback();
        return;
    }
    if (w == 4 || w == 1) {
        SetTimer(h, kTrayFocusTimer, 600, nullptr);
        return;
    }
    if (w == 5) {
        if (g_app.trayPanel)
            g_app.trayPanel->Close();
        return;
    }
    if (w == 2 || w == 3) {
        KillTimer(h, kTrayFocusTimer);
        if (g_app.trayPanel)
            g_app.trayPanel->Close();
        static ULONGLONG lastTrayNotice = 0;
        const auto now = GetTickCount64();
        if (g_app.notes && (!lastTrayNotice || now - lastTrayNotice >= 30000)) {
            lastTrayNotice = now;
            Notice notice;
            notice.source = L"atrium";
            notice.app = L"Atrium";
            notice.title = Tr(w == 2 ? L"Use the Windows notification area" : L"Windows notification area is unavailable");
            notice.body = Tr(w == 2 ? L"Select the icon in the Windows hidden icons panel." :
                                      L"Temporarily turn off Hide system taskbar, open the hidden icons panel, and try again.");
            g_app.notes->Post(std::move(notice));
        }
        return;
    }
    if (g_app.trayPanel)
        g_app.trayPanel->Refresh();
    if (g_app.menuBar)
        g_app.menuBar->TrayChanged();
    struct FlashingKey {
        std::wstring hostKey;
        DWORD pid = 0;
        std::wstring exe;
        std::wstring tip;
        bool operator==(const FlashingKey&) const = default;
    };
    static std::vector<FlashingKey> lastFlashing;
    std::vector<FlashingKey> flashing;
    if (g_app.tray) {
        for (const FlashingTrayIcon& icon : g_app.tray->FlashingIcons())
            flashing.push_back({icon.hostKey, icon.pid, icon.exe, icon.tip});
    }
    std::ranges::sort(flashing,
                      [](const auto& a, const auto& b) { return std::tie(a.hostKey, a.pid, a.exe, a.tip) < std::tie(b.hostKey, b.pid, b.exe, b.tip); });
    if (flashing != lastFlashing && g_app.tasks) {
        for (const auto& icon : flashing)
            if (std::ranges::none_of(lastFlashing, [&](const auto& p) { return p == icon; }))
                MessengerFlashed(icon.exe, icon.pid, icon.hostKey);
        lastFlashing = std::move(flashing);
        const auto items = BarItems();
        ForBars([&](Bar& bar) { bar.SetItems(items); });
    }
}

void TrySignalReadyEvent(HWND h)
{
    if (g_app.readyEvent.empty()) {
        KillTimer(h, kReadyTimer);
        return;
    }
    if (!g_app.server || !g_app.server->Ready())
        return;
    HANDLE event = OpenEventW(EVENT_MODIFY_STATE, FALSE, g_app.readyEvent.c_str());
    if (event) {
        SetEvent(event);
        CloseHandle(event);
        Log(L"core: ready event signalled");
    } else {
        Log(L"core: OpenEventW failed for ready event (%lu)", GetLastError());
    }
    g_app.readyEvent.clear();
    KillTimer(h, kReadyTimer);
}

bool HandleDeviceBroadcast(WPARAM w, LPARAM l)
{
    if (!g_app.usb || (w != DBT_DEVICEARRIVAL && w != DBT_DEVICEREMOVEPENDING && w != DBT_DEVICEQUERYREMOVEFAILED && w != DBT_DEVICEREMOVECOMPLETE))
        return false;
    UsbVolumes::Event event;
    event.kind = UINT(w);
    if (const auto* header = reinterpret_cast<const DEV_BROADCAST_HDR*>(l); header && header->dbch_devicetype == DBT_DEVTYP_VOLUME) {
        event.unitmask = reinterpret_cast<const DEV_BROADCAST_VOLUME*>(l)->dbcv_unitmask;
    } else if (!header || header->dbch_devicetype != DBT_DEVTYP_DEVICEINTERFACE ||
               reinterpret_cast<const DEV_BROADCAST_DEVICEINTERFACE_W*>(l)->dbcc_classguid != kVolumeInterface) {
        return false;
    }
    g_app.usb->Changed(event);
    return true;
}

void HandleUsbMessage()
{
    if (!g_app.usb)
        return;
    const std::vector<RemovedVolume> removed = g_app.usb->TakeRemoved();
    if (removed.empty() || !g_app.notes || !g_app.barOn.value_or(true))
        return;
    std::vector<std::wstring> names;
    bool ejected = true;
    for (const auto& volume : removed) {
        names.push_back(VolumeName(volume.label, volume.letter));
        if (!volume.ejected)
            ejected = false;
    }
    Notice notice;
    notice.source = L"usb";
    notice.app = L"Atrium";
    const std::wstring list = JoinNames(names);
    if (ejected) {
        notice.title = Tr(L"Safe to remove hardware");
        notice.body = TrFormat(L"\"%s\" can now be safely unplugged.", list.c_str());
    } else {
        notice.title = Tr(L"USB device removed");
        notice.body = TrFormat(L"\"%s\" has been removed from the computer.", list.c_str());
    }
    g_app.notes->Post(std::move(notice));
}

bool HandleHostTimer(HWND h, WPARAM w)
{
    if (w == kReadyTimer)
        return TrySignalReadyEvent(h), true;
    if (w == kStatusTimer) {
        std::erase_if(g_app.drainingBars, [](const auto& bar) { return bar->WaitStopRendering(0); });
        if (!g_app.trayAdded)
            AddTrayIcon();
        if (g_app.guard && WaitForSingleObject(g_app.guard, 0) == WAIT_OBJECT_0) {
            Log(L"guard: it went away; started again");
            EnsureGuard(g_app.guard);
        }
        UpdateStatus();
        if (g_app.chrome)
            g_app.chrome->Enforce();
        return true;
    }
    if (w == kMessengerTimer) {
        KillTimer(h, kMessengerTimer);
        bool waiting = false;
        for (const auto& due : g_app.alerts.DueInstances(GetTickCount64(), &waiting))
            PostMessengerCard(due.messenger, due.pid);
        if (waiting)
            SetTimer(h, kMessengerTimer, 500, nullptr);
        return true;
    }
    if (w == kShellReadyTimer) {
        if (ShellTaskbarAgeMs() >= kShellSettledMs)
            ShellIsReady(L"its taskbar has been up a while");
        else if (GetTickCount64() - g_app.shellWaitAt >= kShellWaitMs)
            ShellIsReady(L"no answer within a minute");
        return true;
    }
    if (w == kDisplaySettleTimer) {
        KillTimer(h, kDisplaySettleTimer);
        if (g_app.displaysReady) {
            Log(L"core: displays settled: renderers set up again");
            SyncDisplayBars(g_app.displaySettings, true);
            UpdateDesktopMonitor(true);
        }
        return true;
    }
    if (w == kTrayFocusTimer) {
        if (g_app.trayPanel && g_app.trayPanel->MenuSessionActive())
            return SetTimer(h, kTrayFocusTimer, 150, nullptr), true;
        return KillTimer(h, kTrayFocusTimer), RestoreHiddenOverflowFocus(g_app.trayPanel ? g_app.trayPanel->Previous() : nullptr), true;
    }
    if (w == kProductivityTimer && g_app.productivity) {
        std::vector<std::wstring> finished;
        g_app.productivity->TickOneSecond(finished);
        if (g_app.workspace)
            g_app.workspace->RefreshIfVisible();
        for (const auto& lbl : finished) {
            MessageBeep(MB_ICONASTERISK);
            if (g_app.notes) {
                Notice n;
                n.source = L"timer";
                n.app = L"Atrium";
                n.title = Tr(L"Timer finished");
                n.body = lbl;
                n.time = GetTickCount64();
                n.unread = true;
                g_app.notes->Post(n);
            }
        }
        if (!g_app.productivity->HasRunningTimer())
            KillTimer(h, kProductivityTimer);
        return true;
    }
    if (w == kWallpaperBgmTimer) {
        if (!g_app.island)
            return true;
        const std::wstring dir = DataDirectory();
        if (dir.empty() || !wallpaper::Controller(dir)) {
            g_app.island->SetWallpaperBgm({});
            return true;
        }
        const std::wstring statusPath = dir + L"\\Wallpaper\\status.json";
        WIN32_FILE_ATTRIBUTE_DATA fad{};
        if (!GetFileAttributesExW(statusPath.c_str(), GetFileExInfoStandard, &fad)) {
            g_app.island->SetWallpaperBgm({});
            return true;
        }
        const uint64_t stamp = (uint64_t(fad.ftLastWriteTime.dwHighDateTime) << 32) | fad.ftLastWriteTime.dwLowDateTime;
        static uint64_t lastStamp = 0;
        if (stamp != lastStamp) {
            lastStamp = stamp;
            std::string raw;
            if (HANDLE f = CreateFileW(statusPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
                f != INVALID_HANDLE_VALUE) {
                DWORD sz = GetFileSize(f, nullptr);
                if (sz > 0 && sz <= 512 * 1024) {
                    raw.resize(sz);
                    DWORD rd = 0;
                    if (!ReadFile(f, raw.data(), sz, &rd, nullptr))
                        raw.clear();
                    else
                        raw.resize(rd);
                }
                CloseHandle(f);
            }
            DynamicIsland::WallpaperBgmState st;
            winrt::Windows::Data::Json::JsonObject root{nullptr};
            if (!raw.empty() && winrt::Windows::Data::Json::JsonObject::TryParse(winrt::to_hstring(raw), root) &&
                root.HasKey(L"music") && root.GetNamedValue(L"music").ValueType() == winrt::Windows::Data::Json::JsonValueType::Object) {
                const auto m = root.GetNamedObject(L"music");
                st.active = m.GetNamedBoolean(L"active", false);
                st.playing = m.GetNamedBoolean(L"playing", false);
                st.showInIsland = m.GetNamedBoolean(L"showInIsland", false);
                st.title = std::wstring(m.GetNamedString(L"title", L""));
                st.artist = std::wstring(m.GetNamedString(L"artist", L""));
                st.format = std::wstring(m.GetNamedString(L"format", L""));
                st.trackIndex = static_cast<int>(m.GetNamedNumber(L"trackIndex", 0));
                st.trackCount = static_cast<int>(m.GetNamedNumber(L"trackCount", 0));
            }
            g_app.island->SetWallpaperBgm(st);
        }
        return true;
    }
    if (g_app.stats && g_app.stats->HandleHostTimer(w))
        return true;
    if (g_app.memClean && g_app.memClean->HandleHostTimer(w))
        return true;
    return false;
}

void HandlePowerBroadcast(WPARAM w, LPARAM l)
{
    if ((w == PBT_APMRESUMEAUTOMATIC || w == PBT_APMRESUMESUSPEND) && g_app.updates)
        g_app.updates->OnPowerResume();
    else if (const auto* s = w == PBT_POWERSETTINGCHANGE ? reinterpret_cast<const POWERBROADCAST_SETTING*>(l) : nullptr;
             s && s->PowerSetting == kBrightnessSetting && s->DataLength == sizeof(DWORD)) {
        g_app.brightness = int(std::min<DWORD>(*reinterpret_cast<const DWORD*>(s->Data), 100));
        g_app.control->BrightnessChanged(g_app.brightness);
        UpdateStatus();
    }
}

void HandleDisplayOrDpiMessage(HWND h)
{
    if (!g_app.displaysReady)
        return;
    if (g_app.chrome)
        g_app.chrome->Enforce();
    SyncDisplayBars(g_app.displaySettings, true);
    if (g_app.menuBar)
        g_app.menuBar->RefreshDisplays();
    if (g_app.stats)
        g_app.stats->RefreshDisplays();
    if (g_app.island)
        g_app.island->RefreshDisplays();
    if (g_app.windowEnhance)
        g_app.windowEnhance->RefreshDisplays();
    if (g_app.translate)
        g_app.translate->RefreshDisplays();
    if (g_app.clipboardPopup)
        g_app.clipboardPopup->RefreshDisplays();
    if (g_app.workspace)
        g_app.workspace->RefreshDisplays();
    if (g_app.imeAssistant)
        g_app.imeAssistant->OnDisplayChanged();
    SetTimer(h, kDisplaySettleTimer, 2000, nullptr);
    UpdateDesktopMonitor(true);
}

void HandleSettingChangeMessage(WPARAM w)
{
    if (w == SPI_SETWORKAREA && g_app.displaysReady) {
        SyncDisplayBars(g_app.displaySettings, true, true);
        UpdateDesktopMonitor(false);
    }
    if (g_app.stats)
        g_app.stats->OnThemeOrWorkAreaChanged();
}

void HandleCloseMessage(HWND h)
{
    if (g_app.chrome)
        g_app.chrome->RestoreForExit();
    DestroyWindow(h);
}

void HandleEndSessionMessage(WPARAM w)
{
    if (w) {
        Log(L"core: session ending");
        if (g_app.freezer)
            g_app.freezer->ResumeAll();
        if (g_app.imeAssistant)
            g_app.imeAssistant->Shutdown();
        if (g_app.chrome)
            g_app.chrome->RestoreForExit();
    }
}

void HandleDestroyMessage()
{
    if (g_app.brightnessNotify)
        UnregisterPowerSettingNotification(g_app.brightnessNotify);
    if (g_app.usbNotify)
        UnregisterDeviceNotification(g_app.usbNotify);
    RemoveTrayIcon(), PostQuitMessage(0);
}

} // namespace

// The chat apps' own switches (Settings ▸ Notifications ▸ Sources); other apps' Windows
// notifications follow notifyListener.
bool MessengerOn(Messenger m) { return MessengerEnabled(m, CurrentNoticeSourceSettings()); }

void MessengerFlashed(const std::wstring& program, DWORD pid, const std::wstring& hostKey)
{
    const Messenger m = MessengerOfProgram(program);
    if (m == Messenger::None || !g_app.barOn.value_or(true) || !MessengerOn(m))
        return;
    auto& meta = g_app.messengerSources[{m, pid}];
    meta.program = FoldCase(program);
    if (!hostKey.empty())
        meta.hostKey = hostKey;
    if (m == Messenger::WeChat && g_app.wechat)
        g_app.wechat->Wake(pid);
    if (g_app.alerts.Flash(m, GetTickCount64(), pid))
        SetTimer(g_app.host, kMessengerTimer, UINT(MessengerAlerts::kWaitMs + 100), nullptr);
}

void WaitForShell()
{
    if (ShellTaskbarAgeMs() >= kShellSettledMs) {
        g_app.shellReady = true;
        return;
    }
    g_app.shellWaitAt = GetTickCount64();
    Log(L"core: Explorer is still starting; the tray host and the taskbar's hiding wait for it");
    SetTimer(g_app.host, kShellReadyTimer, 500, nullptr);
}

void ShellIsReady(const wchar_t* why)
{
    if (g_app.shellReady)
        return;
    g_app.shellReady = true;
    KillTimer(g_app.host, kShellReadyTimer);
    Log(L"core: Explorer ready (%s) after %llu ms; tray host and taskbar take over", why, GetTickCount64() - g_app.shellWaitAt);
    EnsureDesktopAgentInitialized();
    ApplyShellSettings(g_app.displaySettings);
}

void HandleTaskbarCreated()
{
    ShellIsReady(L"its taskbar is up");
    const bool hadAgent = g_app.desktopAgent != nullptr;
    EnsureDesktopAgentInitialized();
    if (!hadAgent && g_app.desktopAgent)
        ApplyShellSettings(g_app.displaySettings);
    g_app.trayAdded = false;
    AddTrayIcon();
    if (g_app.tray)
        g_app.tray->Refresh();
    if (g_app.chrome)
        g_app.chrome->OnShellRestart();
    if (g_app.widgets)
        g_app.widgets->OnShellRestart();
    if (g_app.menuBar)
        g_app.menuBar->OnTaskbarCreated();
    if (g_app.island)
        g_app.island->RefreshDisplays();
    if (g_app.windowEnhance)
        g_app.windowEnhance->RefreshDisplays();
}

bool HandleUiAndStatusMessage(HWND h, UINT m, WPARAM w, LPARAM l, LRESULT& result)
{
    result = 0;
    switch (m) {
    case WM_UPDATE_READY: HandleUpdateReadyMessage(); return true;
    case WM_TRAY: HandleTrayCallback(w, l); return true;
    case WM_OPEN_SETTINGS: OpenSettings(); return true;
    case WM_IME_STATE:
        if (auto sample = TakePosted<ImeWatcher::Sample>(l))
            OnImeSample(*sample);
        return true;
    case WM_WIN_KEY: HandleWinKeyMessage(w); return true;
    case WM_NOTICE: HandleNoticeMessage(l); return true;
    case WM_BADGES: HandleBadgesMessage(); return true;
    case WM_CATALOG: HandleCatalogMessage(w == 0); return true;
    case WM_VOLUME: UpdateStatus(); return true;
    case WM_STATUS: HandleStatusMessage(l); return true;
    case WM_TRAY_ICONS: HandleTrayIconsMessage(h, w); return true;
    case WM_ATRIUM_ADD_WIDGET: result = HandleAddWidgetMessage(w, l); return true;
    case WM_ATRIUM_PICK_APPS: PickAppsForSettings(uint64_t(w), PickPurpose(l)); return true;
    case WM_ATRIUM_SETTINGS: ApplySettings(g_app.server->Current()); return true;
    case WM_ATRIUM_SERVER_READY: TrySignalReadyEvent(h); return true;
    case WM_ATRIUM_AGENT_DRAG_OVER: HandleAgentDragOverMessage(w); return true;
    case WM_ATRIUM_AGENT_DRAG_LEAVE: HandleAgentDragLeaveMessage(w); return true;
    case WM_ATRIUM_AGENT_DROP_FILES: HandleAgentDropFilesMessage(l); return true;
    case WM_LISTENER_ACCESS: ApplyShellSettings(g_app.displaySettings); return true;
    case WM_ATRIUM_OPEN_TRANSLATE:
        if (g_app.translate)
            g_app.translate->Toggle(false);
        return true;
    case WM_ATRIUM_OPEN_CLIPBOARD:
        if (g_app.clipboardPopup)
            g_app.clipboardPopup->Toggle();
        return true;
    case WM_ATRIUM_OPEN_SCREENSHOT:
        if (g_app.screenshot)
            g_app.screenshot->StartCapture();
        return true;
    case WM_ATRIUM_OPEN_WORKSPACE:
        if (g_app.workspace)
            g_app.workspace->Open(WorkspacePopup::Tab::Todos);
        return true;
    case WM_ATRIUM_OPEN_MEMCLEAN:
        if (g_app.memClean)
            g_app.memClean->Open();
        return true;
    case WM_ATRIUM_MEMCLEAN_RUN:
        if (g_app.memClean)
            g_app.memClean->TriggerCleanAsync(w ? MemoryCleanMode::Deep : MemoryCleanMode::Smart, true);
        return true;
    case WM_ATRIUM_MEMCLEAN_DONE:
        if (auto res = TakePosted<MemoryCleanResult>(l); g_app.memClean)
            g_app.memClean->HandleCleanDone(std::move(res), w != 0);
        return true;
    case WM_ATRIUM_IME_CARET:
        if (auto cs = TakePosted<CaretSample>(l); cs && g_app.imeAssistant)
            g_app.imeAssistant->OnCaretSample(*cs);
        return true;
    case WM_ATRIUM_IME_TRIGGER:
        if (g_app.imeAssistant)
            g_app.imeAssistant->HandleTriggerMessage(w, l);
        return true;
    case WM_ATRIUM_IME_RPC_SYNC:
        if (g_app.imeAssistant) {
            g_app.imeAssistant->HandleRpcSync();
            ApplyImeSettings(g_app.displaySettings);
        }
        return true;
    case WM_ATRIUM_AGENT_UPDATE:
        if (g_app.island && g_app.agentMonitor)
            g_app.island->SetAgentsState(g_app.agentMonitor->Sessions(), g_app.agentMonitor->PendingApprovals());
        return true;
    case WM_ATRIUM_MAIL_UPDATE:
        if (g_app.island && g_app.mail)
            g_app.island->SetMailMessages(g_app.mail->RecentMessages(), g_app.mail->UnreadCount());
        return true;
    case WM_ATRIUM_MAIL_NOTICE:
        if (auto mailMsg = TakePosted<MailMessage>(l); mailMsg && g_app.notes) {
            Notice n;
            n.source = L"mail";
            n.app = mailMsg->provider == L"gmail" ? L"Gmail" : (mailMsg->provider == L"qq" ? L"QQ Mail" : mailMsg->accountEmail);
            n.title = mailMsg->fromName;
            n.body = mailMsg->subject;
            n.time = GetTickCount64();
            n.unread = true;
            g_app.notes->Post(n);
        }
        return true;
    case WM_ATRIUM_QUICKDROP_FILES:
        if (auto files = TakePosted<std::vector<std::wstring>>(l); files && !files->empty()) {
            if (g_app.shelf)
                g_app.shelf->AddPaths(*files);
            if (g_app.notes) {
                const size_t count = files->size();
                const size_t slash = files->front().find_last_of(L"\\/");
                std::wstring name = slash == std::wstring::npos ? files->front() : files->front().substr(slash + 1);
                if (count > 1)
                    name += L"  +" + std::to_wstring(count - 1);
                Notice n;
                n.source = L"system";
                n.app = Tr(L"QuickDrop");
                n.title = count == 1 ? std::wstring(Tr(L"1 file received")) : TrFormat(L"%d files received", int(count));
                n.body = name + L" · " + Tr(L"Added to the File Shelf");
                n.time = GetTickCount64();
                n.unread = true;
                g_app.notes->Post(n);
            }
        }
        return true;
    case WM_ATRIUM_QUICKDROP_SENT:
        if (auto sent = TakePosted<QuickDropSendResult>(l); sent && g_app.notes) {
            Notice n;
            n.source = L"system";
            n.app = Tr(L"QuickDrop");
            n.title = sent->error.empty()
                ? (sent->files == 1 ? TrFormat(L"Sent 1 file to %s", sent->alias.c_str()) : TrFormat(L"Sent %d files to %s", int(sent->files), sent->alias.c_str()))
                : Tr(L"QuickDrop could not send");
            n.body = sent->error.empty() ? Tr(L"Delivered over the local network") : sent->error;
            n.time = GetTickCount64();
            n.unread = true;
            g_app.notes->Post(n);
        }
        return true;
    case WM_ATRIUM_QUICKDROP_APPROVAL:
        if (g_app.island && g_app.quickDrop)
            g_app.island->SetQuickDropApprovals(g_app.quickDrop->PendingApprovals());
        return true;
    case WM_ATRIUM_FREEZE_CHANGED:
        if (g_app.stage)
            g_app.stage->InvalidateAll();
        return true;
    case WM_ATRIUM_CLIP_CHANGED:
        if (g_app.clipboardPopup)
            g_app.clipboardPopup->RefreshItems();
        if (g_app.island && g_app.clipboard)
            g_app.island->SetClipboardCount(g_app.clipboard->Count());
        return true;
    case WM_CLIPBOARDUPDATE:
        if (g_app.clipboard)
            g_app.clipboard->OnClipboardUpdate(h);
        return true;
    default: return false;
    }
}

bool HandleSystemAndLifecycleMessage(HWND h, UINT m, WPARAM w, LPARAM l, LRESULT& result)
{
    result = 0;
    switch (m) {
    case WM_POWERBROADCAST:
        HandlePowerBroadcast(w, l);
        result = TRUE;
        return true;
    case WM_DEVICECHANGE:
        if (HandleDeviceBroadcast(w, l)) {
            result = TRUE;
            return true;
        }
        return false;
    case WM_USB: HandleUsbMessage(); return true;
    case WM_TIMER: return HandleHostTimer(h, w);
    case WM_HOTKEY:
        if (w == kHotkeyStageFreeze && g_app.freezer) {
            HWND fg = GetForegroundWindow();
            bool nowFrozen = false;
            const FreezeOutcome res = g_app.freezer->ToggleWindowFreeze(fg, false, nowFrozen);
            if (g_app.windowEnhance) {
                if (res == FreezeOutcome::Frozen)
                    g_app.windowEnhance->ShowToast(Tr(nowFrozen ? L"Process frozen" : L"Process thawed"));
                else if (res == FreezeOutcome::ProtectedProcess)
                    g_app.windowEnhance->ShowToast(Tr(L"Protected system process"));
                else if (res == FreezeOutcome::AccessDenied)
                    g_app.windowEnhance->ShowToast(Tr(L"Could not freeze process"));
            }
            return true;
        }
        if ((g_app.stats && g_app.stats->HandleHotkey(w)) || (g_app.translate && g_app.translate->HandleHotkey(w)) ||
            (g_app.clipboardPopup && g_app.clipboardPopup->HandleHotkey(w)) || (g_app.screenshot && g_app.screenshot->HandleHotkey(w)) ||
            (g_app.windowEnhance && g_app.windowEnhance->HandleHotkey(w)) || (g_app.memClean && g_app.memClean->HandleHotkey(w)))
            return true;
        return false;
    case WM_DISPLAYCHANGE:
    case WM_DPICHANGED: HandleDisplayOrDpiMessage(h); return true;
    case WM_SETTINGCHANGE: HandleSettingChangeMessage(w); return true;
    case WM_CLOSE: HandleCloseMessage(h); return true;
    case WM_ENDSESSION: HandleEndSessionMessage(w); return true;
    case WM_DESTROY: HandleDestroyMessage(); return true;
    default: return false;
    }
}

} // namespace atrium
