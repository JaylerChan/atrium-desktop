#include "host.h"
#include "wallpaper/control.h"
#include <WebView2EnvironmentOptions.h>
#include <algorithm>
#include <wtsapi32.h>
#include <powersetting.h>

namespace atrium::wallpaper {
namespace {
constexpr UINT_PTR kCheckTimer = 1;
constexpr UINT_PTR kRestoreTimer = 2;
constexpr UINT_PTR kProbeTimer = 3;
constexpr UINT_PTR kAudioTimer = 4;
auto String(std::wstring_view s) { return json::JsonValue::CreateStringValue(s); }
auto Number(double v) { return json::JsonValue::CreateNumberValue(v); }
auto Boolean(bool value) { return json::JsonValue::CreateBooleanValue(value); }
} // namespace

void Host::SaveState(const wchar_t* state, HRESULT hr)
{
    try {
        json::JsonObject obj;
        obj.SetNamedValue(L"state", String(state));
        obj.SetNamedValue(L"phase", String(phase_));
        obj.SetNamedValue(L"pid", Number(GetCurrentProcessId()));
        obj.SetNamedValue(L"error", Number(hr));
        obj.SetNamedValue(L"manual", Boolean(manual_));
        obj.SetNamedValue(L"spectrum", Boolean(project_ && project_->audio));
        obj.SetNamedValue(L"muted", Boolean(project_ && project_->muted));
        obj.SetNamedValue(L"audioActive", Boolean(audio_ && audio_->Ready()));
        obj.SetNamedValue(L"mounted", Boolean(desktop_.Valid() && !views_.empty()));
        if (project_)
            obj.SetNamedValue(L"source", String(project_->source.native()));
        {
            const PlaybackSnapshot ms = bgm_ ? bgm_->Snapshot() : PlaybackSnapshot{};
            json::JsonObject musicObj;
            musicObj.SetNamedValue(L"source", String(FormatMusicSource(project_ ? project_->music.source : ms.source)));
            musicObj.SetNamedValue(L"active", Boolean(ms.active));
            musicObj.SetNamedValue(L"playing", Boolean(ms.playing));
            musicObj.SetNamedValue(L"pausedByUser", Boolean(ms.pausedByUser));
            musicObj.SetNamedValue(L"pausedByPolicy", Boolean(ms.pausedByPolicy));
            musicObj.SetNamedValue(L"trackIndex", Number(ms.trackIndex));
            musicObj.SetNamedValue(L"trackCount", Number(ms.trackCount));
            musicObj.SetNamedValue(L"title", String(ms.title));
            musicObj.SetNamedValue(L"artist", String(ms.artist));
            musicObj.SetNamedValue(L"path", String(ms.path));
            musicObj.SetNamedValue(L"format", String(ms.format));
            musicObj.SetNamedValue(L"currentTime", Number(ms.currentTime));
            musicObj.SetNamedValue(L"duration", Number(ms.duration));
            musicObj.SetNamedValue(L"volume", Number(ms.volume));
            musicObj.SetNamedValue(L"loopMode", String(FormatLoopMode(ms.loopMode)));
            musicObj.SetNamedValue(L"playWhenCovered", Boolean(ms.playWhenCovered));
            musicObj.SetNamedValue(L"showInIsland", Boolean(ms.showInIsland));
            obj.SetNamedValue(L"music", musicObj);
        }
        json::JsonArray screens;
        for (auto& view : views_) {
            json::JsonObject monitor;
            monitor.SetNamedValue(L"ready", Boolean(view->ready));
            monitor.SetNamedValue(L"ac", Boolean(view->plan.mode == Mode::Immersive));
            monitor.SetNamedValue(L"fps", Number(view->plan.fps));
            monitor.SetNamedValue(L"coverage", Number(view->coverage));
            monitor.SetNamedValue(L"paused", Boolean(view->plan.suspended));
            monitor.SetNamedValue(L"frozen", Boolean(view->frozen));
            monitor.SetNamedValue(L"suspended", Boolean(view->suspended));
            monitor.SetNamedValue(L"released", Boolean(view->Released()));
            monitor.SetNamedValue(L"snapshotBytes", Number(static_cast<double>(view->SnapshotBytes())));
            monitor.SetNamedValue(L"width", Number(view->screen.bounds.right - view->screen.bounds.left));
            monitor.SetNamedValue(L"height", Number(view->screen.bounds.bottom - view->screen.bounds.top));
            json::JsonObject probe{nullptr};
            if (json::JsonObject::TryParse(view->diagnostics, probe))
                monitor.SetNamedValue(L"page", probe);
            screens.Append(monitor);
        }
        obj.SetNamedValue(L"screens", screens);
        std::wstring snapshot(obj.Stringify());
        if (snapshot == lastStatus_)
            return;
        SaveText(profile_ / L"status.json", snapshot, false);
        lastStatus_ = std::move(snapshot);
    } catch (...) {
        OutputDebugStringW(L"Atrium Wallpaper: status not writable\n");
    }
}

void Host::Change(const std::wstring& selection)
{
    auto next = std::make_shared<Project>(LoadSelection(selection));
    // Do not tear down a suspended browser (or wake it) when only properties changed.
    const bool samePage = active_ && project_ && project_->source == next->source && project_->entry == next->entry;
    selection_ = selection;
    project_ = std::move(next);
    resolvedTracks_ = ResolvePlaylist(project_->music, profile_);
    if (samePage) {
        for (const auto& view : views_)
            view->UpdateProject(project_);
        SyncBgm();
        SaveText(profile_ / L"selection.json", selection_);
        Tick();
        SaveState(L"active");
        return;
    }
    manual_ = false;
    started_ = GetTickCount64();
    SyncBgm();
    if (environment_)
        Recreate();
    else if (!views_.empty()) {
        Unload();
        BeginEnvironment();
    }
}

void Host::Unload()
{
    input_.Enable(nullptr);
    ConfigureAudio(false);
    release_.Reset();
    bgmRelease_.Reset();
    if (bgm_)
        bgm_->ReleaseRenderer();
    views_.clear();
    active_ = false;
    desktop_ = {};
}

bool Host::BgmAllowed() const
{
    if (!project_ || !project_->music.UsesHostPlayer() || resolvedTracks_.empty())
        return false;
    if (project_->muted || locked_ || off_ || manual_)
        return false;
    SYSTEM_POWER_STATUS status{};
    if (!GetSystemPowerStatus(&status) || status.ACLineStatus != 1)
        return false;
    const bool anyViewVisible = std::ranges::any_of(views_, [](const auto& v) { return !v->plan.suspended; });
    return anyViewVisible || project_->music.playWhenCovered;
}

void Host::SyncBgm()
{
    if (!bgm_ || !project_)
        return;
    const bool allowed = BgmAllowed();
    bgm_->Configure(project_->music, resolvedTracks_, allowed);
    if (!project_->music.UsesHostPlayer() || resolvedTracks_.empty()) {
        if (bgm_->ActiveController())
            bgm_->ReleaseRenderer();
        return;
    }
    if (environment_ && allowed && !bgm_->ActiveController() && !bgm_->PausedByUser())
        bgm_->Start(environment_.Get());
}

void Host::HandleMusicCommand()
{
    const fs::path cmdPath = profile_ / L"music_cmd.json";
    if (!fs::exists(cmdPath))
        return;
    try {
        const std::wstring raw = ReadText(cmdPath);
        json::JsonObject cmd{nullptr};
        if (!json::JsonObject::TryParse(raw, cmd) || !project_)
            return;
        const std::wstring op(cmd.GetNamedString(L"op", L""));
        if (op == L"reload-library") {
            resolvedTracks_ = ResolvePlaylist(project_->music, profile_);
            SyncBgm();
            Tick();
            SaveState(active_ ? L"active" : L"loading");
            return;
        }
        bool persist = false;
        if (op == L"volume") {
            project_->music.volume = std::clamp(cmd.GetNamedNumber(L"value", project_->music.volume), 0.0, 1.0);
            persist = true;
        } else if (op == L"loop") {
            if (cmd.HasKey(L"value") && cmd.GetNamedValue(L"value").ValueType() == json::JsonValueType::String) {
                project_->music.loopMode = ParseLoopMode(cmd.GetNamedString(L"value"));
            } else {
                project_->music.loopMode = project_->music.loopMode == LoopMode::List    ? LoopMode::One
                                           : project_->music.loopMode == LoopMode::One   ? LoopMode::Shuffle
                                                                                         : LoopMode::List;
            }
            persist = true;
        } else if (op == L"playWhenCovered") {
            project_->music.playWhenCovered = cmd.GetNamedBoolean(L"value", project_->music.playWhenCovered);
            persist = true;
        } else if (op == L"showInIsland") {
            project_->music.showInIsland = cmd.GetNamedBoolean(L"value", project_->music.showInIsland);
            persist = true;
        }
        if (persist) {
            json::JsonObject selObj{nullptr};
            if (json::JsonObject::TryParse(selection_, selObj)) {
                selObj.SetNamedValue(L"music", SerializeMusicConfig(project_->music));
                selection_ = std::wstring(selObj.Stringify());
                if (active_)
                    SaveText(profile_ / L"selection.json", selection_);
            }
        }
        if (bgm_) {
            if (op == L"playWhenCovered" || op == L"showInIsland")
                bgm_->Configure(project_->music, resolvedTracks_, BgmAllowed());
            else
                bgm_->HandleCommand(cmd);
        }
        Tick();
        SaveState(active_ ? L"active" : L"loading");
    } catch (...) {
        OutputDebugStringW(L"Atrium Wallpaper: invalid music command\n");
    }
}

void Host::BeginEnvironment()
{
    if (closing_ || creating_)
        return;
    creating_ = true;
    active_ = false;
    started_ = GetTickCount64();
    phase_ = L"environment";
    SaveState(L"starting");
    auto options = Microsoft::WRL::Make<CoreWebView2EnvironmentOptions>();
    if (options)
        options->put_AdditionalBrowserArguments(L"--autoplay-policy=no-user-gesture-required");
    const auto hr = CreateCoreWebView2EnvironmentWithOptions(
        nullptr, (profile_ / L"Runtime").c_str(), options.Get(),
        Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>([this](HRESULT result, ICoreWebView2Environment* env) -> HRESULT {
            if (!closing_) {
                creating_ = false;
                environment_ = env;
                if (SUCCEEDED(result) && env)
                    PostMessageW(control_, Rebuild, 0, 0);
                else
                    PostMessageW(control_, NotifyError, static_cast<WPARAM>(result), 0);
            }
            return S_OK;
        }).Get());
    if (FAILED(hr)) {
        creating_ = false;
        PostMessageW(control_, NotifyError, static_cast<WPARAM>(hr), 0);
    }
}

void Host::Recreate(bool wake)
{
    if (closing_ || creating_)
        return;
    if (!environment_) {
        Unload();
        BeginEnvironment();
        return;
    }
    const auto screens = Screens();
    const bool reuse =
        wake && desktop_.Valid() && std::ranges::equal(views_, screens, [](const auto& view, const Screen& screen) {
            const auto& old = view->screen;
            return view->Released() && view->Alive() && old.id == screen.id && EqualRect(&old.bounds, &screen.bounds) && EqualRect(&old.work, &screen.work);
        });
    if (!reuse) {
        Unload();
        phase_ = L"desktop";
        desktop_ = LocateDesktop();
        if (!desktop_.Valid() || screens.empty()) {
            SaveState(L"waiting");
            SetTimer(control_, kRestoreTimer, 1500, nullptr);
            return;
        }
        for (const auto& screen : screens)
            views_.push_back(std::make_shared<WebScreen>(control_, screen, project_));
    }
    bool startedAnyView = false;
    for (const auto& view : views_) {
        if (wake && reuse && view->plan.suspended)
            continue;
        startedAnyView = true;
        phase_ = L"attach";
        const HRESULT result = view->Start(desktop_, environment_.Get());
        if (FAILED(result)) {
            PostMessageW(control_, NotifyError, static_cast<WPARAM>(result), 0);
            return;
        }
    }
    SyncBgm();
    if (!startedAnyView && reuse) {
        active_ = true;
        phase_ = L"bgm-only";
        SaveState(L"active");
        return;
    }
    phase_ = L"web";
    SaveState(L"loading");
}

void Host::Tick()
{
    const auto now = GetTickCount64();
    if (!active_ && now - started_ > 30000) {
        PostMessageW(control_, NotifyError, static_cast<WPARAM>(HRESULT_FROM_WIN32(ERROR_TIMEOUT)), 0);
        return;
    }
    if (views_.empty())
        return;
    if (!desktop_.Valid() || std::ranges::any_of(views_, [](auto& v) { return !v->Alive(); })) {
        Unload();
        started_ = now;
        SetTimer(control_, kRestoreTimer, 750, nullptr);
        return;
    }
    if (GetParent(desktop_.icons) == desktop_.host) {
        HWND prev = desktop_.icons;
        for (const auto& view : views_) {
            HWND win = view->Window();
            if (win && GetWindow(prev, GW_HWNDNEXT) != win)
                SetWindowPos(win, prev, 0, 0, 0, 0, SWP_NOACTIVATE | SWP_NOSIZE | SWP_NOMOVE);
            if (win)
                prev = win;
        }
    }
    if (!active_)
        return;
    SYSTEM_POWER_STATUS status{};
    const bool ac = GetSystemPowerStatus(&status) && status.ACLineStatus == 1;
    const bool force = manual_ || locked_ || off_;
    const auto windows = (force || now < allowPauseAfter_) ? std::vector<RECT>{} : CoveringWindows();
    bool needMouse = false;
    for (const auto& view : views_) {
        view->ScheduleFrame(ac, force, windows);
        needMouse |= view->Interactive();
    }
    const bool needWakeViews = std::ranges::any_of(views_, [](const auto& v) { return v->Released() && !v->plan.suspended; });
    const bool hasHostTracks = project_ && project_->music.UsesHostPlayer() && !resolvedTracks_.empty();
    const bool bgmAllowed = BgmAllowed();
    const bool keepBgmAlive = bgmAllowed && (!bgm_ || !bgm_->PausedByUser());

    if (needWakeViews || (!environment_ && keepBgmAlive)) {
        if (!environment_)
            BeginEnvironment();
        else
            Recreate(true);
        return;
    }

    if (bgm_) {
        if (environment_ && hasHostTracks && bgmAllowed && !bgm_->ActiveController() && !bgm_->PausedByUser())
            bgm_->Start(environment_.Get());
        bgm_->SetPolicyAllowed(bgmAllowed);
    }

    if (!environment_) {
        if (std::ranges::any_of(views_, [](const auto& v) { return !v->plan.suspended; }))
            BeginEnvironment();
        return;
    }
    input_.Enable(needMouse ? control_ : nullptr);
    ConfigureAudio(needMouse && project_->audio && now >= allowPauseAfter_);

    // Retain the desktop HWNDs and compressed stills. Only the last closed controller
    // allows this profile's shared browser/GPU processes to exit.
    const bool allFrozen = std::ranges::all_of(views_, [](const auto& v) { return v->plan.suspended && v->frozen; });
    if (release_.Elapsed(allFrozen, now)) {
        release_.Reset();
        for (const auto& view : views_)
            view->ReleaseRenderer();
        if (!keepBgmAlive) {
            if (bgm_)
                bgm_->ReleaseRenderer();
            environment_.Reset();
            phase_ = L"released";
        } else {
            phase_ = L"bgm-only";
        }
        SaveState(L"active");
        return;
    }
    const bool allReleased = std::ranges::all_of(views_, [](const auto& v) { return v->Released(); });
    if (allReleased && !keepBgmAlive && bgmRelease_.Elapsed(true, now)) {
        bgmRelease_.Reset();
        if (bgm_)
            bgm_->ReleaseRenderer();
        environment_.Reset();
        phase_ = L"released";
        SaveState(L"active");
    } else if (!allReleased || keepBgmAlive) {
        bgmRelease_.Reset();
    }
}

void Host::ConfigureAudio(bool visible)
{
    if (visible == static_cast<bool>(audio_))
        return;
    if (visible) {
        audio_ = std::make_unique<PlaybackSpectrum>();
        SetTimer(control_, kAudioTimer, 50, nullptr);
    } else {
        KillTimer(control_, kAudioTimer);
        audio_.reset();
        for (const auto& view : views_)
            view->SendAudio(L"window.__atriumWall.audio(Array(128).fill(0))");
    }
}

void Host::DeliverAudio()
{
    if (!audio_)
        return;
    const bool wasReady = audio_->Ready();
    const auto bins = audio_->Poll();
    if (wasReady != audio_->Ready())
        SaveState(L"active");
    if (!bins)
        return;
    std::wstring script = L"window.__atriumWall.audio([";
    script.reserve(1300);
    for (float v : *bins) {
        script += std::to_wstring(v);
        script += L',';
    }
    script += L"])";
    for (const auto& view : views_)
        view->SendAudio(script);
}

void Host::Stop(int code)
{
    if (closing_)
        return;
    closing_ = true;
    Unload();
    if (!code)
        SaveState(L"off");
    if (displayNotification_)
        UnregisterPowerSettingNotification(displayNotification_);
    WTSUnRegisterSessionNotification(control_);
    DestroyWindow(control_);
    PostQuitMessage(code);
}

LRESULT Host::Handle(UINT msg, WPARAM w, LPARAM l)
{
    if (msg == shellRestart_ || msg == WM_DISPLAYCHANGE || msg == WM_DPICHANGED) {
        started_ = GetTickCount64();
        SetTimer(control_, kRestoreTimer, 800, nullptr);
        return 0;
    }
    switch (msg) {
    case WM_TIMER:
        if (w == kCheckTimer)
            Tick();
        if (w == kAudioTimer)
            DeliverAudio();
        if (w == kRestoreTimer) {
            KillTimer(control_, kRestoreTimer);
            Recreate();
        }
        if (w == kProbeTimer) {
            KillTimer(control_, kProbeTimer);
            for (auto& v : views_)
                v->CheckPage();
        }
        return 0;
    case WM_WTSSESSION_CHANGE:
        if (w == WTS_SESSION_LOCK || w == WTS_SESSION_UNLOCK) {
            locked_ = w == WTS_SESSION_LOCK;
            Tick();
        }
        return 0;
    case WM_POWERBROADCAST:
        if (w == PBT_POWERSETTINGCHANGE && l) {
            const auto* event = reinterpret_cast<const POWERBROADCAST_SETTING*>(l);
            if (event->PowerSetting == GUID_CONSOLE_DISPLAY_STATE && event->DataLength >= sizeof(DWORD))
                off_ = event->Data[0] == 0;
        }
        Tick();
        return TRUE;
    case WM_INPUT:
        if (w == RIM_INPUTSINK || w == RIM_INPUT)
            input_.Handle(reinterpret_cast<HRAWINPUT>(l), desktop_, views_);
        break;
    case NotifyError:
        SaveState(L"error", static_cast<HRESULT>(w));
        Stop(1);
        return 0;
    case Rebuild: Recreate(true); return 0;
    case Reload: try { Change(ReadText(profile_ / L"request.json"));
        } catch (...) {
            SaveState(L"invalid", winrt::to_hresult());
            return 0;
        }
        return 1;
    case Preview:
        if (!active_ || views_.empty())
            return 0;
        views_.front()->WritePreview(profile_ / L"preview.jpg");
        return 1;
    case Report:
        for (auto& v : views_)
            v->CheckPage();
        SaveState(active_ ? L"active" : L"loading");
        return 1;
    case NotifyState:
        if (views_.empty())
            return 0;
        if (!active_ && std::ranges::all_of(views_, [](auto& v) { return v->ready; })) {
            SaveText(profile_ / L"selection.json", selection_);
            SaveText(profile_ / L"enabled", L"1");
            phase_ = L"ready";
            active_ = true;
            // A resumed display already has a snapshot. Other monitors may still be covered.
            allowPauseAfter_ = views_.front()->frozen ? 0 : GetTickCount64() + 1400;
            SetTimer(control_, kProbeTimer, 900, nullptr);
            Tick();
        }
        SaveState(active_ ? L"active" : L"loading");
        return 0;
    case NotifyMusicState:
        SaveState(active_ ? L"active" : L"loading");
        return 0;
    case MusicAction:
        HandleMusicCommand();
        return 1;
    case Pause:
    case Resume:
        manual_ = msg == Pause;
        Tick();
        SaveState(active_ ? L"active" : L"loading");
        return 1;
    case Disable: DeleteFileW((profile_ / L"enabled").c_str()); [[fallthrough]];
    case Shutdown:
    case WM_CLOSE: Stop(0); return 1;
    case WM_ENDSESSION:
        if (w)
            Stop(0);
        return 0;
    }
    return DefWindowProcW(control_, msg, w, l);
}

LRESULT CALLBACK Host::Dispatch(HWND window, UINT msg, WPARAM w, LPARAM l)
{
    if (msg == WM_NCCREATE) {
        auto* host = static_cast<Host*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);
        host->control_ = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(host));
    }
    auto* self = reinterpret_cast<Host*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!self || self->closing_)
        return DefWindowProcW(window, msg, w, l);
    try {
        return self->Handle(msg, w, l);
    } catch (...) {
        PostMessageW(window, NotifyError, static_cast<WPARAM>(winrt::to_hresult()), 0);
        return 0;
    }
}

int Host::Run(const std::wstring& selection)
{
    WNDCLASSW wc{};
    wc.lpfnWndProc = Dispatch;
    wc.lpszClassName = kControlClass;
    wc.hInstance = GetModuleHandleW(nullptr);
    shellRestart_ = RegisterWindowMessageW(L"TaskbarCreated");
    if (!RegisterClassW(&wc) || !CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, kControlClass, ChannelName(profile_.parent_path().native()).c_str(),
                                                 WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, wc.hInstance, this))
        return 3;
    bgm_ = std::make_shared<BgmPlayer>(control_);
    Change(selection);
    WTSRegisterSessionNotification(control_, NOTIFY_FOR_THIS_SESSION);
    displayNotification_ = RegisterPowerSettingNotification(control_, &GUID_CONSOLE_DISPLAY_STATE, DEVICE_NOTIFY_WINDOW_HANDLE);
    SetTimer(control_, kCheckTimer, 750, nullptr);
    fs::create_directories(profile_ / L"Runtime");
    phase_ = L"runtime";
    LPWSTR available = nullptr;
    const HRESULT versionHr = GetAvailableCoreWebView2BrowserVersionString(nullptr, &available);
    if (FAILED(versionHr)) {
        SaveState(L"error", versionHr);
        Stop(1);
        return 1;
    }
    CoTaskMemFree(available);
    BeginEnvironment();
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return static_cast<int>(msg.wParam);
}
} // namespace atrium::wallpaper
