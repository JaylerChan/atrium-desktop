#include "shell/ime_assistant.h"

#include "host_messages.h"
#include "settings.h"
#include "shell/keyboard_hook.h"
#include "win32_path.h"

#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>

#include <shellapi.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>

namespace atrium {

namespace json = winrt::Windows::Data::Json;

namespace {

constexpr UINT_PTR kTrackTimerId = 1;
constexpr UINT_PTR kSlowTimerId = 2;

uint64_t LastSystemInputTickMs()
{
    LASTINPUTINFO lii{sizeof(lii)};
    if (GetLastInputInfo(&lii))
        return uint64_t(lii.dwTime);
    return GetTickCount64();
}

} // namespace

ImeAssistant::ImeAssistant(HINSTANCE instance, HWND hostHwnd, UINT caretMsg, UINT triggerMsg, std::function<void()> onRequestRefresh)
    : instance_(instance),
      hostHwnd_(hostHwnd),
      caretMsg_(caretMsg),
      triggerMsg_(triggerMsg),
      onRequestRefresh_(std::move(onRequestRefresh)),
      cfg_(LoadImeAssistantConfig()),
      border_(instance),
      overlay_(instance),
      caretSymbol_(instance, ImeSymbolWindow::AnchorKind::Caret),
      cursorSymbol_(instance, ImeSymbolWindow::AnchorKind::Cursor),
      caretTracker_(hostHwnd, caretMsg),
      picker_(instance),
      debugFloat_(instance)
{
}

ImeAssistant::~ImeAssistant() { Shutdown(); }

void ImeAssistant::Initialize()
{
    if (initialized_)
        return;
    initialized_ = true;

    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = &ImeAssistant::TimerWndProc;
    wc.hInstance = instance_;
    wc.lpszClassName = L"AtriumImeAssistantTimer";
    timerClass_ = RegisterClassExW(&wc);
    const wchar_t* cls = timerClass_ ? reinterpret_cast<const wchar_t*>(MAKEINTATOM(timerClass_)) : L"AtriumImeAssistantTimer";
    timerHwnd_ = CreateWindowExW(0, cls, L"", WS_POPUP, 0, 0, 0, 0, HWND_MESSAGE, nullptr, instance_, this);

    LoadKeyStats();

    rulesEngine_.Initialize([this](const std::wstring& trig) {
        if (trig == L"__stat_key__") {
            RecordKeypress();
            return;
        }
        if (hostHwnd_ && triggerMsg_)
            PostMessageW(hostHwnd_, triggerMsg_, 0, reinterpret_cast<LPARAM>(new std::wstring(trig)));
    });
    rulesEngine_.UpdateConfig(cfg_);
    SyncTrackerAndTimerState();
}

void ImeAssistant::Shutdown()
{
    if (!initialized_)
        return;
    initialized_ = false;
    if (statsHookToken_) {
        KeyboardHook::Instance().Remove(statsHookToken_);
        statsHookToken_ = 0;
    }
    if (timerHwnd_) {
        KillTimer(timerHwnd_, kTrackTimerId);
        KillTimer(timerHwnd_, kSlowTimerId);
        DestroyWindow(timerHwnd_);
        timerHwnd_ = nullptr;
    }
    if (timerClass_) {
        UnregisterClassW(reinterpret_cast<const wchar_t*>(MAKEINTATOM(timerClass_)), instance_);
        timerClass_ = 0;
    }
    caretTracker_.Shutdown();
    rulesEngine_.Shutdown();
    cursorTheme_.Revert();
    border_.Shutdown();
    overlay_.Shutdown();
    caretSymbol_.Shutdown();
    cursorSymbol_.Shutdown();
    picker_.Hide();
    debugFloat_.Hide();
    FlushKeyStats(true);
}

LRESULT CALLBACK ImeAssistant::TimerWndProc(HWND hwnd, UINT msg, WPARAM w, LPARAM l)
{
    auto* self = reinterpret_cast<ImeAssistant*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(l);
        self = static_cast<ImeAssistant*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        return DefWindowProcW(hwnd, msg, w, l);
    }
    if (self && msg == WM_TIMER && (w == kTrackTimerId || w == kSlowTimerId)) {
        self->OnTick();
        return 0;
    }
    return DefWindowProcW(hwnd, msg, w, l);
}

bool ImeAssistant::NeedsWatcher() const
{
    std::lock_guard g(cfgMutex_);
    if (!masterEnabled_ || cfg_.detection.paused)
        return false;
    return cfg_.cursorTheme.enabled || cfg_.caretSymbol.type != 0 || cfg_.cursorSymbol.type != 0 || cfg_.overlay.enabled ||
           cfg_.border.enabled || cfg_.windowRulesEnabled || cfg_.detection.exportStateEnabled ||
           cfg_.detection.debugStateCodeEnabled || cfg_.detection.debugCaptureModeEnabled;
}

void ImeAssistant::ApplyMasterEnabled(bool enabled)
{
    masterEnabled_ = enabled;
    if (!enabled) {
        cursorTheme_.Revert();
        border_.Hide();
        overlay_.Hide();
        caretSymbol_.Hide();
        cursorSymbol_.Hide();
        debugFloat_.Hide();
    }
    SyncTrackerAndTimerState();
    if (enabled && onRequestRefresh_)
        onRequestRefresh_();
}

void ImeAssistant::ReloadConfigFromDisk(bool refresh)
{
    ImeAssistantConfig loaded = LoadImeAssistantConfig();
    {
        std::lock_guard g(cfgMutex_);
        cfg_ = std::move(loaded);
    }
    rulesEngine_.UpdateConfig(cfg_);
    SyncTrackerAndTimerState();
    if (refresh)
        RefreshVisuals(false, false, false, false, false);
}

void ImeAssistant::SyncTrackerAndTimerState()
{
    ImeAssistantConfig c;
    {
        std::lock_guard g(cfgMutex_);
        c = cfg_;
    }

    const bool active = masterEnabled_ && !c.detection.paused;
    const bool wantCaret = active && c.caretSymbol.type != 0;
    const bool wantCursorSym = active && c.cursorSymbol.type != 0;
    const bool wantFastTrack = wantCaret || wantCursorSym;
    const bool wantSlowTick =
        active && (c.windowRulesEnabled || c.keyStatsEnabled || c.detection.debugStateCodeEnabled ||
                   c.detection.debugCaptureModeEnabled || picker_.Visible());

    caretTracker_.SetActive(wantCaret);
    if (!wantCaret)
        caretSymbol_.Hide();
    if (!wantCursorSym)
        cursorSymbol_.Hide();
    if (!active || !c.cursorTheme.enabled)
        cursorTheme_.Revert();
    if (!active || !c.border.enabled)
        border_.Hide();
    if (!active || !c.overlay.enabled)
        overlay_.Hide();
    if (!active || (!c.detection.debugStateCodeEnabled && !c.detection.debugCaptureModeEnabled))
        debugFloat_.Hide();

    if (c.keyStatsEnabled && !statsHookToken_) {
        statsHookToken_ = KeyboardHook::Instance().Add([](void* ctx, DWORD vk, DWORD, bool, bool down, bool, ULONG_PTR extra) {
            if (auto* self = static_cast<ImeAssistant*>(ctx))
                self->HandleKeyboardStatsHook(vk, down, extra);
            return false;
        }, this);
    } else if (!c.keyStatsEnabled && statsHookToken_) {
        KeyboardHook::Instance().Remove(statsHookToken_);
        statsHookToken_ = 0;
    }

    if (timerHwnd_) {
        if (wantFastTrack && !trackTimerRunning_) {
            lastMouseInputTick_ = GetTickCount64();
            lastKeyboardInputTick_ = lastMouseInputTick_;
            SetTimer(timerHwnd_, kTrackTimerId, 33, nullptr);
            trackTimerRunning_ = true;
        } else if (!wantFastTrack && trackTimerRunning_) {
            KillTimer(timerHwnd_, kTrackTimerId);
            trackTimerRunning_ = false;
        }

        if (wantSlowTick && !slowTimerRunning_) {
            SetTimer(timerHwnd_, kSlowTimerId, 350, nullptr);
            slowTimerRunning_ = true;
        } else if (!wantSlowTick && slowTimerRunning_) {
            KillTimer(timerHwnd_, kSlowTimerId);
            slowTimerRunning_ = false;
        }
    }
}

void ImeAssistant::HandleKeyboardStatsHook(DWORD vk, bool down, ULONG_PTR extraInfo)
{
    if (!down || extraInfo == kAtriumSyntheticKey || vk == 0)
        return;
    RecordKeypress();
}

void ImeAssistant::RecordKeypress()
{
    lastKeyboardInputTick_ = GetTickCount64();
    const std::wstring today = TodayDateKey();
    if (today != todayDate_) {
        std::lock_guard g(statsMutex_);
        if (today != todayDate_) {
            if (!todayDate_.empty())
                statsHistory_[todayDate_] = todayKeyCount_.load();
            todayDate_ = today;
            auto it = statsHistory_.find(today);
            todayKeyCount_.store(it != statsHistory_.end() ? it->second : 0);
        }
    }
    todayKeyCount_.fetch_add(1, std::memory_order_relaxed);
}

std::wstring ImeAssistant::TodayDateKey() const
{
    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t buf[16]{};
    swprintf_s(buf, L"%04u-%02u-%02u", st.wYear, st.wMonth, st.wDay);
    return buf;
}

void ImeAssistant::LoadKeyStats()
{
    const std::wstring text = ReadTextFile(ImeStatsPath());
    json::JsonObject o{nullptr};
    std::lock_guard g(statsMutex_);
    todayDate_ = TodayDateKey();
    if (!text.empty() && json::JsonObject::TryParse(text, o)) {
        for (const auto& kv : o) {
            const std::wstring ks(kv.Key());
            if (kv.Value().ValueType() == json::JsonValueType::Number) {
                const uint64_t val = uint64_t((std::max)(0.0, kv.Value().GetNumber()));
                statsHistory_[ks] = val;
            }
        }
    }
    auto it = statsHistory_.find(todayDate_);
    todayKeyCount_.store(it != statsHistory_.end() ? it->second : 0);
}

void ImeAssistant::FlushKeyStats(bool force)
{
    const uint64_t now = GetTickCount64();
    if (!force && now - lastStatsFlushTick_ < 60000)
        return;
    lastStatsFlushTick_ = now;
    std::lock_guard g(statsMutex_);
    if (!todayDate_.empty())
        statsHistory_[todayDate_] = todayKeyCount_.load();
    json::JsonObject o;
    for (const auto& [k, v] : statsHistory_) {
        o.SetNamedValue(k, json::JsonValue::CreateNumberValue(double(v)));
    }
    (void)WriteTextFile(ImeStatsPath(), std::wstring(o.Stringify()));
}

void ImeAssistant::OnImeSample(const ImeWatcher::Sample& sample)
{
    ImeAssistantConfig c;
    {
        std::lock_guard g(cfgMutex_);
        c = cfg_;
    }

    lastImeStatus_ = sample.status;
    WindowContext ctx = CaptureWindowContext(sample.foreground);
    if (sample.focus && !ctx.focusHwnd)
        ctx.focusHwnd = sample.focus;

    const bool processChanged = (ctx.process != lastCtx_.process);
    const bool classChanged = (ctx.windowClass != lastCtx_.windowClass || ctx.controlClass != lastCtx_.controlClass);
    const bool titleChanged = (ctx.title != lastCtx_.title);
    const bool windowChanged = (ctx.hwnd != lastCtx_.hwnd) || processChanged || classChanged || titleChanged;
    lastCtx_ = ctx;

    if (picker_.Visible())
        picker_.UpdateContext(ctx);

    if (!masterEnabled_ || c.detection.paused)
        return;

    const uint64_t now = GetTickCount64();
    const auto classified = classifier_.Classify(sample.status, ctx.hwnd, ctx.process, windowChanged, now, c.detection);
    const bool stateChanged = (classified.state != currentState_);
    currentState_ = classified.state;

    if (classified.hwndInitPending && now - lastHwndPendingTick_ > 150) {
        lastHwndPendingTick_ = now;
        if (onRequestRefresh_)
            onRequestRefresh_();
    }

    if (windowChanged) {
        rulesEngine_.OnWindowContextChanged(ctx);
        if (c.windowRulesEnabled) {
            const auto triggers = EvaluateWindowRuleTriggers(c.windowRules, ctx);
            for (const auto& t : triggers)
                ExecuteTrigger(t);
        }
    }

    if (classified.hwndInitPending)
        return;

    ExportImeStateFile(currentState_, c.detection, lastExportedState_);
    RefreshVisuals(stateChanged, windowChanged, processChanged, classChanged, titleChanged);
}

void ImeAssistant::OnCaretSample(const CaretSample& sample)
{
    if (!masterEnabled_)
        return;
    ImeAssistantConfig c;
    {
        std::lock_guard g(cfgMutex_);
        c = cfg_;
    }
    if (c.detection.paused)
        return;

    hasCaret_ = sample.valid;
    if (sample.valid) {
        lastCaretRect_ = sample.rect;
        lastCaretEngine_ = sample.engine;
    }

    if (!lastCaretHiddenForIdle_ && c.caretSymbol.type != 0)
        caretSymbol_.Update(lastCtx_, currentState_, c.caretSymbol, hasCaret_, lastCaretRect_, lastCaretEngine_);
}

void ImeAssistant::RefreshVisuals(bool stateChanged, bool windowChanged, bool processChanged, bool classChanged, bool titleChanged)
{
    ImeAssistantConfig c;
    {
        std::lock_guard g(cfgMutex_);
        c = cfg_;
    }
    if (!masterEnabled_ || c.detection.paused)
        return;

    if (c.cursorTheme.enabled)
        cursorTheme_.ApplyState(currentState_, c.cursorTheme);
    else
        cursorTheme_.Revert();

    if (c.border.enabled)
        border_.Update(lastCtx_, currentState_, c.border, stateChanged, windowChanged);
    else
        border_.Hide();

    if (c.overlay.enabled)
        overlay_.ShowOrUpdate(lastCtx_, currentState_, c.overlay, stateChanged, processChanged, classChanged, titleChanged);
    else
        overlay_.Hide();

    if (c.caretSymbol.type != 0 && lastCtx_.hwnd)
        caretTracker_.RequestProbe(lastCtx_, c.caretSymbol);
    else
        caretSymbol_.Hide();

    RefreshCaretOrCursorOnly(stateChanged);

    if (c.detection.debugStateCodeEnabled || c.detection.debugCaptureModeEnabled) {
        debugFloat_.Update(c.detection.debugStateCodeEnabled, c.detection.debugCaptureModeEnabled, currentState_, lastImeStatus_.openStatusRaw,
                           lastImeStatus_.conversionModeRaw, lastImeStatus_.layout, lastCaretEngine_, hasCaret_, lastCaretRect_);
    } else {
        debugFloat_.Hide();
    }
}

void ImeAssistant::RefreshCaretOrCursorOnly(bool forceRepaint)
{
    ImeAssistantConfig c;
    {
        std::lock_guard g(cfgMutex_);
        c = cfg_;
    }
    if (!masterEnabled_ || c.detection.paused)
        return;

    if (c.caretSymbol.type != 0 && !lastCaretHiddenForIdle_)
        caretSymbol_.Update(lastCtx_, currentState_, c.caretSymbol, hasCaret_, lastCaretRect_, lastCaretEngine_, forceRepaint);

    if (c.cursorSymbol.type != 0 && !lastCursorHiddenForIdle_) {
        POINT pt{};
        if (GetCursorPos(&pt)) {
            RECT r{pt.x, pt.y, pt.x, pt.y};
            cursorSymbol_.Update(lastCtx_, currentState_, c.cursorSymbol, true, r, {}, forceRepaint);
        }
    }
}

void ImeAssistant::OnTick()
{
    ImeAssistantConfig c;
    {
        std::lock_guard g(cfgMutex_);
        c = cfg_;
    }
    if (!masterEnabled_)
        return;

    const uint64_t now = GetTickCount64();
    if (picker_.Visible()) {
        if (HWND fg = GetForegroundWindow())
            picker_.UpdateContext(CaptureWindowContext(fg));
    }

    if (c.detection.paused)
        return;

    if (c.keyStatsEnabled)
        FlushKeyStats(false);

    if (c.windowRulesEnabled) {
        const uint64_t kbIdle = (std::max)(lastKeyboardInputTick_, LastSystemInputTickMs());
        rulesEngine_.TickIdle(now, kbIdle);
    }

    // Track cursor movement when cursorSymbol is active
    POINT mousePt{};
    const bool gotMouse = GetCursorPos(&mousePt) != FALSE;
    const bool mouseMoved = gotMouse && (!hasMousePt_ || mousePt.x != lastMousePt_.x || mousePt.y != lastMousePt_.y);
    if (mouseMoved) {
        lastMousePt_ = mousePt;
        hasMousePt_ = true;
        lastMouseInputTick_ = now;
        lastCursorHiddenForIdle_ = false;
    }

    if (c.cursorSymbol.type != 0) {
        if (c.cursorSymbol.hideDelayMs > 0 && now - lastMouseInputTick_ >= uint64_t(c.cursorSymbol.hideDelayMs)) {
            if (!lastCursorHiddenForIdle_) {
                lastCursorHiddenForIdle_ = true;
                cursorSymbol_.Hide();
            }
        } else if (mouseMoved) {
            RECT r{mousePt.x, mousePt.y, mousePt.x, mousePt.y};
            cursorSymbol_.Update(lastCtx_, currentState_, c.cursorSymbol, true, r, {});
        }
    }

    if (c.caretSymbol.type != 0 && lastCtx_.hwnd) {
        // Fast GUI caret polling while typing/active + periodic UIA/MSAA refresh if needed
        RECT guiRc{};
        const HWND focus = lastCtx_.focusHwnd ? lastCtx_.focusHwnd : lastCtx_.hwnd;
        if (ImeCaretTracker::TryGuiCaret(focus, guiRc)) {
            if (!hasCaret_ || !EqualRect(&guiRc, &lastCaretRect_)) {
                hasCaret_ = true;
                lastCaretRect_ = guiRc;
                lastCaretEngine_ = L"GUI";
                lastKeyboardInputTick_ = now;
                lastCaretHiddenForIdle_ = false;
                caretSymbol_.Update(lastCtx_, currentState_, c.caretSymbol, true, lastCaretRect_, lastCaretEngine_);
            }
        } else {
            const uint64_t sysLast = LastSystemInputTickMs();
            const bool userRecentlyActive = (now - sysLast) < 700;
            if (userRecentlyActive && (now - lastCaretProbeTick_ >= 120)) {
                lastCaretProbeTick_ = now;
                caretTracker_.RequestProbe(lastCtx_, c.caretSymbol);
            }
        }

        if (c.caretSymbol.hideDelayMs > 0) {
            const uint64_t sysLast = LastSystemInputTickMs();
            const uint64_t kbLast = (std::max)(lastKeyboardInputTick_, sysLast);
            if ((GetKeyState(VK_LBUTTON) & 0x8000) == 0 && now - kbLast >= uint64_t(c.caretSymbol.hideDelayMs)) {
                if (!lastCaretHiddenForIdle_) {
                    lastCaretHiddenForIdle_ = true;
                    caretSymbol_.Hide();
                }
            } else if (lastCaretHiddenForIdle_ && now - sysLast < 120) {
                lastCaretHiddenForIdle_ = false;
                caretSymbol_.Update(lastCtx_, currentState_, c.caretSymbol, hasCaret_, lastCaretRect_, lastCaretEngine_, true);
            }
        }
    }
}

void ImeAssistant::OnTrigger(const std::wstring& trigger) { ExecuteTrigger(trigger); }

int ImeAssistant::DetectionTimeoutMs() const
{
    std::lock_guard g(cfgMutex_);
    return cfg_.detection.timeoutMs;
}

void ImeAssistant::HandleRpcSync()
{
    ImeAssistantConfig c;
    {
        std::lock_guard g(cfgMutex_);
        c = cfg_;
    }
    rulesEngine_.UpdateConfig(c);
    SyncTrackerAndTimerState();
    RefreshVisuals(false, true, false, false, false);
}

void ImeAssistant::HandleTriggerMessage(WPARAM w, LPARAM l)
{
    if (w == 1) {
        picker_.Toggle();
        SyncTrackerAndTimerState();
        return;
    }
    if (w == 2) {
        ExecuteTrigger(L"showStateCode");
        return;
    }
    if (w == 3) {
        ExecuteTrigger(L"toggle");
        return;
    }
    if (w == 4) {
        cursorTheme_.Revert();
        return;
    }
    if (w == 5) {
        std::unique_ptr<std::wstring> st(reinterpret_cast<std::wstring*>(l));
        if (st && !st->empty()) {
            currentState_ = *st;
            RefreshVisuals(true, false, false, false, false);
        }
        return;
    }
    std::unique_ptr<std::wstring> trig(reinterpret_cast<std::wstring*>(l));
    if (trig)
        ExecuteTrigger(*trig);
}

std::wstring ImeAssistant::OpenAssetsDir(const std::wstring& kind)
{
    const std::wstring dir = (kind == L"symbols") ? UserImeSymbolsDir() : UserImeCursorsDir();
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    json::JsonObject r;
    r.SetNamedValue(L"op", json::JsonValue::CreateStringValue(L"ok"));
    r.SetNamedValue(L"path", json::JsonValue::CreateStringValue(dir));
    return std::wstring(r.Stringify());
}

void ImeAssistant::ExecuteTrigger(const std::wstring& trigger)
{
    if (trigger.empty() || trigger == L"none")
        return;

    ImeAssistantConfig c;
    {
        std::lock_guard g(cfgMutex_);
        c = cfg_;
    }

    if (trigger == L"pause") {
        c.detection.paused = true;
        {
            std::lock_guard g(cfgMutex_);
            cfg_.detection.paused = true;
        }
        SaveImeAssistantConfig(c);
        SyncTrackerAndTimerState();
        return;
    }
    if (trigger == L"resume") {
        c.detection.paused = false;
        {
            std::lock_guard g(cfgMutex_);
            cfg_.detection.paused = false;
        }
        SaveImeAssistantConfig(c);
        SyncTrackerAndTimerState();
        if (onRequestRefresh_)
            onRequestRefresh_();
        return;
    }
    if (trigger == L"toggle") {
        ExecuteTrigger(c.detection.paused ? L"resume" : L"pause");
        return;
    }
    if (trigger == L"showStateCode") {
        c.detection.debugStateCodeEnabled = !c.detection.debugStateCodeEnabled;
        {
            std::lock_guard g(cfgMutex_);
            cfg_.detection.debugStateCodeEnabled = c.detection.debugStateCodeEnabled;
        }
        SaveImeAssistantConfig(c);
        SyncTrackerAndTimerState();
        RefreshVisuals(false, false, false, false, false);
        return;
    }
    if (trigger == L"showCaptureMode") {
        c.detection.debugCaptureModeEnabled = !c.detection.debugCaptureModeEnabled;
        {
            std::lock_guard g(cfgMutex_);
            cfg_.detection.debugCaptureModeEnabled = c.detection.debugCaptureModeEnabled;
        }
        SaveImeAssistantConfig(c);
        SyncTrackerAndTimerState();
        RefreshVisuals(false, false, false, false, false);
        return;
    }

    HWND fg = GetForegroundWindow();
    if (!fg)
        return;
    if (trigger == L"setWindowTop") {
        SetWindowPos(fg, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        return;
    }
    if (trigger == L"cancelWindowTop") {
        SetWindowPos(fg, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        return;
    }
    if (trigger == L"toggleWindowTop") {
        const bool isTop = (GetWindowLongPtrW(fg, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
        SetWindowPos(fg, isTop ? HWND_NOTOPMOST : HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        return;
    }

    if (trigger == L"switchStateCaps-CapsLock") {
        ImeSwitcher::SwitchState(fg, L"Caps", L"", classifier_, c.detection);
    } else if (trigger.starts_with(L"switchState")) {
        const size_t dash = trigger.find(L'-');
        const std::wstring target = trigger.substr(11, dash != std::wstring::npos ? dash - 11 : std::wstring::npos);
        const std::wstring method = dash != std::wstring::npos ? trigger.substr(dash + 1) : c.detection.defaultSwitchMethod;
        ImeSwitcher::SwitchState(fg, target, method, classifier_, c.detection);
    } else if (trigger == L"switchKeyboardCN") {
        ImeSwitcher::SwitchKeyboard(fg, L"CN", std::nullopt, std::nullopt, c.detection.keepCapsLockWhenKeyboardSwitch);
    } else if (trigger == L"switchKeyboardUS") {
        ImeSwitcher::SwitchKeyboard(fg, L"US", std::nullopt, std::nullopt, c.detection.keepCapsLockWhenKeyboardSwitch);
    } else if (trigger == L"switchKeyboardJP") {
        ImeSwitcher::SwitchKeyboard(fg, L"JP", std::nullopt, std::nullopt, c.detection.keepCapsLockWhenKeyboardSwitch);
    } else if (trigger == L"switchKeyboardJPHiragana") {
        ImeSwitcher::SwitchKeyboard(fg, L"JP", 1, 9, c.detection.keepCapsLockWhenKeyboardSwitch);
    } else if (trigger == L"switchKeyboardJPKatakana") {
        ImeSwitcher::SwitchKeyboard(fg, L"JP", 1, 11, c.detection.keepCapsLockWhenKeyboardSwitch);
    } else if (trigger == L"switchKeyboardJPHalfKana") {
        ImeSwitcher::SwitchKeyboard(fg, L"JP", 1, 3, c.detection.keepCapsLockWhenKeyboardSwitch);
    } else if (trigger == L"switchKeyboardJPFullAlpha") {
        ImeSwitcher::SwitchKeyboard(fg, L"JP", 1, 8, c.detection.keepCapsLockWhenKeyboardSwitch);
    } else if (trigger == L"switchKeyboardJPHalfAlpha") {
        ImeSwitcher::SwitchKeyboard(fg, L"JP", 0, 0, c.detection.keepCapsLockWhenKeyboardSwitch);
    } else if (trigger == L"switchKeyboardKR") {
        ImeSwitcher::SwitchKeyboard(fg, L"KR", std::nullopt, std::nullopt, c.detection.keepCapsLockWhenKeyboardSwitch);
    } else if (trigger == L"switchKeyboardKRHangul") {
        ImeSwitcher::SwitchKeyboard(fg, L"KR", 1, 1, c.detection.keepCapsLockWhenKeyboardSwitch);
    } else if (trigger == L"switchKeyboardKRAlpha") {
        ImeSwitcher::SwitchKeyboard(fg, L"KR", 1, 0, c.detection.keepCapsLockWhenKeyboardSwitch);
    }

    if (onRequestRefresh_)
        onRequestRefresh_();
}

void ImeAssistant::OnDisplayChanged()
{
    overlay_.Hide();
    RefreshVisuals(false, true, false, false, false);
}

std::wstring ImeAssistant::GetConfigJson()
{
    ImeAssistantConfig c;
    {
        std::lock_guard g(cfgMutex_);
        c = cfg_;
    }
    json::JsonObject r = json::JsonObject::Parse(StatusJson());
    r.SetNamedValue(L"config", json::JsonObject::Parse(ImeAssistantConfigToJson(c)));
    json::JsonArray packs;
    for (const auto& p : ListCursorPacks())
        packs.Append(json::JsonValue::CreateStringValue(p));
    r.SetNamedValue(L"cursorPacks", packs);

    json::JsonArray imgs;
    for (const auto& img : ListSymbolImages())
        imgs.Append(json::JsonValue::CreateStringValue(img));
    r.SetNamedValue(L"symbolImages", imgs);
    r.SetNamedValue(L"userCursorsDir", json::JsonValue::CreateStringValue(UserImeCursorsDir()));
    r.SetNamedValue(L"userSymbolsDir", json::JsonValue::CreateStringValue(UserImeSymbolsDir()));
    return std::wstring(r.Stringify());
}

std::wstring ImeAssistant::AssetsJson()
{
    json::JsonObject r;
    r.SetNamedValue(L"op", json::JsonValue::CreateStringValue(L"ok"));
    json::JsonArray packs;
    for (const auto& p : ListCursorPacks())
        packs.Append(json::JsonValue::CreateStringValue(p));
    r.SetNamedValue(L"cursorPacks", packs);

    json::JsonArray imgs;
    for (const auto& img : ListSymbolImages())
        imgs.Append(json::JsonValue::CreateStringValue(img));
    r.SetNamedValue(L"symbolImages", imgs);
    return std::wstring(r.Stringify());
}

std::wstring ImeAssistant::StatusJson()
{
    ImeAssistantConfig c;
    {
        std::lock_guard g(cfgMutex_);
        c = cfg_;
    }
    json::JsonObject r;
    r.SetNamedValue(L"op", json::JsonValue::CreateStringValue(L"ok"));
    r.SetNamedValue(L"masterEnabled", json::JsonValue::CreateBooleanValue(masterEnabled_));
    r.SetNamedValue(L"paused", json::JsonValue::CreateBooleanValue(c.detection.paused));
    r.SetNamedValue(L"state", json::JsonValue::CreateStringValue(currentState_));
    r.SetNamedValue(L"openStatus", json::JsonValue::CreateNumberValue(double(lastImeStatus_.openStatusRaw)));
    r.SetNamedValue(L"conversionMode", json::JsonValue::CreateNumberValue(double(lastImeStatus_.conversionModeRaw)));
    r.SetNamedValue(L"layout", json::JsonValue::CreateNumberValue(double(lastImeStatus_.layout)));
    r.SetNamedValue(L"captureMode", json::JsonValue::CreateStringValue(lastCaretEngine_));
    r.SetNamedValue(L"pickerVisible", json::JsonValue::CreateBooleanValue(picker_.Visible()));
    r.SetNamedValue(L"todayKeyCount", json::JsonValue::CreateNumberValue(double(todayKeyCount_.load())));

    json::JsonObject picked;
    const WindowContext& pCtx = picker_.Visible() ? picker_.LastPickedContext() : lastCtx_;
    picked.SetNamedValue(L"process", json::JsonValue::CreateStringValue(pCtx.process));
    picked.SetNamedValue(L"windowClass", json::JsonValue::CreateStringValue(pCtx.windowClass));
    picked.SetNamedValue(L"controlClass", json::JsonValue::CreateStringValue(pCtx.controlClass));
    picked.SetNamedValue(L"title", json::JsonValue::CreateStringValue(pCtx.title));
    picked.SetNamedValue(L"processPath", json::JsonValue::CreateStringValue(pCtx.processPath));
    r.SetNamedValue(L"pickedWindow", picked);

    json::JsonArray hist;
    {
        std::lock_guard g(statsMutex_);
        if (!todayDate_.empty())
            statsHistory_[todayDate_] = todayKeyCount_.load();
        int count = 0;
        for (auto it = statsHistory_.rbegin(); it != statsHistory_.rend() && count < 7; ++it, ++count) {
            json::JsonObject item;
            item.SetNamedValue(L"date", json::JsonValue::CreateStringValue(it->first));
            item.SetNamedValue(L"count", json::JsonValue::CreateNumberValue(double(it->second)));
            hist.Append(item);
        }
    }
    r.SetNamedValue(L"statsHistory", hist);
    return std::wstring(r.Stringify());
}

std::wstring ImeAssistant::SaveConfigJson(const std::wstring& jsonText)
{
    ImeAssistantConfig parsed;
    if (!ImeAssistantConfigFromJson(jsonText, parsed)) {
        json::JsonObject err;
        err.SetNamedValue(L"op", json::JsonValue::CreateStringValue(L"error"));
        err.SetNamedValue(L"message", json::JsonValue::CreateStringValue(L"invalid ime assistant config json"));
        return std::wstring(err.Stringify());
    }
    SaveImeAssistantConfig(parsed);
    {
        std::lock_guard g(cfgMutex_);
        cfg_ = parsed;
    }
    if (hostHwnd_)
        PostMessageW(hostHwnd_, WM_ATRIUM_IME_RPC_SYNC, 0, 0);
    return GetConfigJson();
}

std::wstring ImeAssistant::TogglePicker()
{
    if (hostHwnd_)
        PostMessageW(hostHwnd_, WM_ATRIUM_IME_TRIGGER, 1, 0);
    json::JsonObject r;
    r.SetNamedValue(L"op", json::JsonValue::CreateStringValue(L"ok"));
    return std::wstring(r.Stringify());
}

std::wstring ImeAssistant::ToggleDebug()
{
    if (hostHwnd_)
        PostMessageW(hostHwnd_, WM_ATRIUM_IME_TRIGGER, 2, 0);
    json::JsonObject r;
    r.SetNamedValue(L"op", json::JsonValue::CreateStringValue(L"ok"));
    return std::wstring(r.Stringify());
}

std::wstring ImeAssistant::TogglePause()
{
    if (hostHwnd_)
        PostMessageW(hostHwnd_, WM_ATRIUM_IME_TRIGGER, 3, 0);
    json::JsonObject r;
    r.SetNamedValue(L"op", json::JsonValue::CreateStringValue(L"ok"));
    return std::wstring(r.Stringify());
}

std::wstring ImeAssistant::RevertCursors()
{
    if (hostHwnd_)
        PostMessageW(hostHwnd_, WM_ATRIUM_IME_TRIGGER, 4, 0);
    json::JsonObject r;
    r.SetNamedValue(L"op", json::JsonValue::CreateStringValue(L"ok"));
    return std::wstring(r.Stringify());
}

std::wstring ImeAssistant::TestState(const std::wstring& state)
{
    if (hostHwnd_)
        PostMessageW(hostHwnd_, WM_ATRIUM_IME_TRIGGER, 5, reinterpret_cast<LPARAM>(new std::wstring(state)));
    json::JsonObject r;
    r.SetNamedValue(L"op", json::JsonValue::CreateStringValue(L"ok"));
    return std::wstring(r.Stringify());
}

std::wstring ImeAssistant::ResetDefaults()
{
    const ImeAssistantConfig def = DefaultImeAssistantConfig();
    SaveImeAssistantConfig(def);
    {
        std::lock_guard g(cfgMutex_);
        cfg_ = def;
    }
    if (hostHwnd_)
        PostMessageW(hostHwnd_, WM_ATRIUM_IME_RPC_SYNC, 0, 0);
    return GetConfigJson();
}

} // namespace atrium
