#include "ui/stage_manager.h"

#include "log.h"
#include "shell/games.h"

#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <ranges>
#include <unordered_map>
#include <utility>

namespace atrium {

namespace {

constexpr UINT WM_STAGE_PICTURE = WM_APP + 0x5C; // a window's picture was taken
constexpr float kCloseHitR = 14;                 // DIP

bool KeyMatchesWindow(const std::wstring& key, const std::wstring& suffix) { return key.size() > suffix.size() && key.ends_with(suffix); }

} // namespace

StageManager::StageManager(HINSTANCE instance, TaskModel& tasks, std::wstring displayId)
    : tasks_(tasks),
      surface_(instance, L"Atrium Stage Manager", false),
      flight_(instance, L"Atrium Stage Flight", false, 0, false, true),
      snapshots_(surface_.Hwnd(), WM_STAGE_PICTURE),
      displayId_(std::move(displayId)),
      actionWorker_([this] { ActionWorker(); })
{
    surface_.SetGlassless(true);
    flight_.SetGlassless(true);
    flight_.paint = [this](Canvas& c) { PaintFlights(c); };
    flight_.message = [this](UINT m, WPARAM w, LPARAM, LRESULT&) {
        if (m != WM_TIMER || w != kFlightTimer)
            return false;
        KillTimer(flight_.Hwnd(), kFlightTimer);
        if (flights_.empty() && edgeGlowAlpha_ <= 0.004f && edgeShelveZone_ == EdgeShelveZone::None) {
            flight_.Hide(false); // idle for a while: its buffers go
            PruneSurfaceCaches();
        }
        SyncWatchTimer(GetTickCount64());
        return true;
    };
    surface_.paint = [this](Canvas& c) { Paint(c); };
    surface_.message = [this](UINT m, WPARAM w, LPARAM l, LRESULT& r) { return Message(m, w, l, r); };
    if (FAILED(CoCreateInstance(CLSID_VirtualDesktopManager, nullptr, CLSCTX_ALL, IID_PPV_ARGS(desktops_.put()))))
        desktops_ = nullptr;
}

StageManager::~StageManager()
{
    SetEdgeShelveZone(EdgeShelveZone::None);
    std::unique_lock lk(actionLock_);
    actionStop_ = true;
    lk.unlock();
    actionCv_.notify_all();
    if (actionWorker_.joinable())
        actionWorker_.join();
}

// ---- the stage ---------------------------------------------------------------------------------

void StageManager::ReleaseExcludedUpWindows()
{
    if (up_.empty())
        return;
    const std::vector<TaskItem> snapshot = tasks_.Snapshot(true);
    std::unordered_set<HWND> excludedHwnds;
    for (const TaskItem& t : snapshot)
        if (StageAppExcluded(excluded_, t.key))
            excludedHwnds.insert(t.windows.begin(), t.windows.end());
    for (auto it = up_.begin(); it != up_.end();) {
        if (excludedHwnds.contains(it->first)) {
            SetTransitions(it->first, true);
            it = up_.erase(it);
        } else {
            ++it;
        }
    }
}

void StageManager::SetExcluded(std::vector<std::wstring> apps)
{
    const bool changed = apps != excluded_;
    if (changed)
        excluded_ = std::move(apps);
    // Anything an excluded app already put away comes back and leaves the stage model. The sweep
    // also runs when the list did not change, since saved state may hold entries from before.
    bool touched = false;
    Set release;
    for (const auto& [h, p] : parked_)
        if (StageAppExcluded(excluded_, p.key) && !HasKey(release, p.key))
            release.push_back(p.key);
    if (!release.empty()) {
        Unpark(release, nullptr, false, nullptr, false);
        touched = true;
    }
    touched |= std::erase_if(stage_, [&](const std::wstring& key) { return StageAppExcluded(excluded_, key); }) > 0;
    for (Set& set : recent_)
        touched |= std::erase_if(set, [&](const std::wstring& key) { return StageAppExcluded(excluded_, key); }) > 0;
    touched |= std::erase_if(recent_, [](const Set& set) { return set.empty(); }) > 0;
    touched |= std::erase_if(pending_, [&](const std::wstring& key) { return StageAppExcluded(excluded_, key); }) > 0;
    const size_t beforeUp = up_.size();
    ReleaseExcludedUpWindows();
    touched |= up_.size() != beforeUp;
    if (!changed && !touched)
        return;
    openIntent_.Cancel();
    NotifyStateChanged();
    Update(tasks_.Snapshot(true));
    Rebuild();
}

void StageManager::SetEnabled(bool on)
{
    if (on == enabled_ && applied_)
        return;
    applied_ = true;
    enabled_ = on;
    openIntent_.Cancel();
    pressed_ = -1;
    if (!on)
        SetEdgeShelveZone(EdgeShelveZone::None);
    if (!on && (dragWindow_ || dragHover_ >= 0))
        CancelDrag();
    if (on) {
        stage_.clear();
        pending_.clear();
        watchMs_ = 0;
        Log(L"stage: on (%s, %s), %zu window(s) waiting from before", onRight_ ? L"right" : L"left", autoHide_ ? L"auto-hidden" : L"always shown",
            parked_.size());
        Update(tasks_.Snapshot(true));
        SyncWatchTimer(GetTickCount64());
    } else {
        KillTimer(surface_.Hwnd(), kWatchTimer);
        watchMs_ = 0;
        size_t n = parked_.size();
        HWND front = GetForegroundWindow();
        RestoreAll();
        // The windows coming back must not cover the one in front.
        if (n && front) {
            raise_ = front;
            raiseActivate_ = false;
            SetTimer(surface_.Hwnd(), kRaiseTimer, kRaiseMs, nullptr);
        }
        Log(L"stage: off, %zu window(s) back", n);
    }
}

void StageManager::SetOnRight(bool onRight)
{
    if (onRight == onRight_)
        return;
    onRight_ = onRight;
    // It comes out again on the other side.
    shown_ = peek_ = false;
    surface_.Hide(false);
    Rebuild();
}

void StageManager::SetBarEdge(BarEdge edge)
{
    if (edge == barEdge_)
        return;
    barEdge_ = edge;
    coveredAt_ = 0;
    Rebuild();
}

void StageManager::SetAutoHide(bool autoHide)
{
    if (autoHide == autoHide_)
        return;
    autoHide_ = autoHide;
    peek_ = false;
    Log(L"stage: %s", autoHide ? L"auto-hidden" : L"always shown");
    if (enabled_)
        Watch();
}

void StageManager::SetScrollWrap(bool on)
{
    if (on == scrollWrap_)
        return;
    scrollWrap_ = on;
    scroll_.SetWrap(on);
    scroll_.Fit(scrollCount_, size_t(Capacity()));
    Rebuild(false);
}

void StageManager::SetMinimizeToStrip(bool on)
{
    if (on == minimizeToStrip_)
        return;
    minimizeToStrip_ = on;
    ReleaseUp();
    Log(L"stage: minimized windows %s", on ? L"go to the strip" : L"stay minimized");
}

void StageManager::SetMonitor(HMONITOR monitor, bool refresh)
{
    const bool changed = monitor != monitor_;
    if (!changed && !refresh)
        return;
    monitor_ = monitor;
    coveredAt_ = 0;
    if (changed && enabled_ && monitor_)
        Update(tasks_.Snapshot(true));
    Rebuild();
    if (changed && enabled_ && monitor_)
        Watch();
}

void StageManager::ReleaseWindow(HWND window)
{
    if (!window)
        return;
    bool changed = false;
    if (up_.erase(window) > 0) {
        SetTransitions(window, true);
        changed = true;
    }
    if (parked_.erase(window) > 0) {
        SetTransitions(window, true);
        changed = true;
    }
    pendingFreezes_.erase(window);
    if (freezer_)
        freezer_->ThawWindow(window);
    restoring_.erase(window);
    if (std::erase_if(flights_, [window](const Flight& f) { return f.window == window; }) > 0)
        changed = true;
    if (auto it = pictures_.find(window); it != pictures_.end()) {
        if (it->second.gen)
            ForgetImages(L"stage|w|" + std::to_wstring(reinterpret_cast<uintptr_t>(window)) + L"|" + std::to_wstring(it->second.gen), true);
        pictures_.erase(it);
    }
    if (dragWindow_ == window)
        CancelDrag();
    const std::wstring suffix = WindowKey(L"", window);
    auto matches = [&suffix](const std::wstring& key) { return KeyMatchesWindow(key, suffix); };
    changed |= std::erase_if(stage_, matches) > 0;
    changed |= std::erase_if(pending_, matches) > 0;
    for (Set& set : recent_)
        changed |= std::erase_if(set, matches) > 0;
    changed |= std::erase_if(recent_, [](const Set& set) { return set.empty(); }) > 0;
    if (!changed)
        return;
    Rebuild();
    NotifyStateChanged();
}

void StageManager::PrepareExternalActivate(HWND window)
{
    if (!window)
        return;
    pendingFreezes_.erase(window);
    if (freezer_)
        freezer_->ThawWindow(window);
    auto it = parked_.find(window);
    if (it == parked_.end())
        return;
    const std::wstring parkedKey = it->second.key;
    parked_.erase(it);
    SetTransitions(window, true);
    std::erase_if(flights_, [window](const Flight& f) { return f.window == window && f.toStrip; });
    restoring_[window] = GetTickCount64();
    if (!HasKey(stage_, parkedKey))
        stage_.push_back(parkedKey);
    RemoveKeysFromRecent({parkedKey});
    Rebuild();
    NotifyStateChanged();
}

void StageManager::ReleaseMovedOffWindows()
{
    if (!monitor_)
        return;
    std::vector<HWND> moved;
    auto collect = [&](HWND h) {
        if (h != dragWindow_ && IsWindow(h) && IsWindowVisible(h) && !IsIconic(h) && !OnMonitor(h, monitor_) && std::ranges::find(moved, h) == moved.end())
            moved.push_back(h);
    };
    for (const auto& [h, frame] : up_)
        collect(h);
    for (const TaskItem& t : items_)
        if (HasKey(stage_, t.key))
            for (HWND h : t.windows)
                collect(h);
    for (HWND h : moved)
        ReleaseWindow(h);
}

void StageManager::ProcessOpenIntent()
{
    Set opened, openedApps;
    for (const TaskItem& t : items_) {
        if (!openIntent_.Matches(AppKeyOf(t.key), GetTickCount64()))
            continue;
        for (HWND h : t.windows) {
            BOOL here = TRUE;
            if (IsWindow(h) && IsWindowVisible(h) && OnMonitor(h, monitor_) && !Transient(h) &&
                (!desktops_ || FAILED(desktops_->IsWindowOnCurrentVirtualDesktop(h, &here)) || here)) {
                opened.push_back(t.key);
                if (!HasKey(openedApps, AppKeyOf(t.key)))
                    openedApps.push_back(AppKeyOf(t.key));
            }
        }
    }
    if (opened.empty())
        return;
    // Only these launches are done: another app added meanwhile still waits for its window.
    for (const std::wstring& app : openedApps)
        openIntent_.Done(app);
    pending_ = opened;
    pendingUntil_ = GetTickCount64() + kPendingMs;
    Stage(opened, true, nullptr, false);
}

void StageManager::BuildTaskItems(const std::vector<TaskItem>& items, HWND root)
{
    // Window by window: each its own item, as each has its own card. Excluded apps never
    // enter the stage model at all.
    items_.clear();
    excludedWindows_.clear();
    size_t totalWindows = 0;
    for (const TaskItem& t : items)
        totalWindows += t.windows.size();
    items_.reserve(totalWindows);
    for (const TaskItem& t : items) {
        // Games too: their windows stay on the screen, whatever opens.
        if (StageAppExcluded(excluded_, t.key) || std::ranges::any_of(t.windows, IsGameWindow)) {
            // Never put away, but still a window the strip keeps out of the way of.
            excludedWindows_.insert(excludedWindows_.end(), t.windows.begin(), t.windows.end());
            continue;
        }
        const bool rootHere = std::ranges::find(t.windows, root) != t.windows.end();
        const TaskItem base{L"", t.name, t.pinned, t.pinIndex, {}, false, t.attention, t.badge, t.iconVersion, false};
        for (HWND h : t.windows) {
            if (IsHigherIntegrity(h, t.key) || IsAuxiliaryUpdaterWindow(h)) {
                excludedWindows_.push_back(h);
                continue;
            }
            TaskItem w = base;
            w.key = WindowKey(t.key, h);
            w.windows.push_back(h);
            // In front: the window itself, or the app's most recent one when what is in front is not one of them.
            w.active = t.active && (rootHere ? h == root : h == t.windows.front());
            items_.push_back(std::move(w));
        }
    }
}

void StageManager::Update(const std::vector<TaskItem>& items)
{
    if (!enabled_)
        return;
    HWND fg = GetForegroundWindow();
    HWND root = fg ? GetAncestor(fg, GA_ROOTOWNER) : nullptr;
    if (freezer_ && root && freezer_->GetWindowFreezeState(root) != FreezeState::None)
        freezer_->ThawWindow(root);
    UpdateIconVersions(items);
    BuildTaskItems(items, root);
    coveredAt_ = 0; // windows moved: look again
    Prune();
    ReleaseMovedOffWindows();
    ProcessOpenIntent();
    AdoptMinimized();
    if (!pending_.empty() && GetTickCount64() > pendingUntil_)
        pending_.clear();
    if (manualShelve_) {
        // Multi-window manual coexistence: keep all non-parked visible windows in `stage_`,
        // never auto-shelving other windows when foreground changes.
        stage_.clear();
        for (const TaskItem& t : items_) {
            if (t.windows.empty())
                continue;
            HWND h = t.windows.front();
            if (!parked_.contains(h) && IsWindowVisible(h) && !IsIconic(h) && OnMonitor(h, monitor_) && !Transient(h)) {
                if (!HasKey(stage_, t.key))
                    stage_.push_back(t.key);
            }
        }
        RemoveKeysFromRecent(stage_);
        if (root && !pending_.empty()) {
            for (const TaskItem& t : items_) {
                if (std::ranges::find(t.windows, root) != t.windows.end() && HasKey(pending_, t.key)) {
                    pending_.clear();
                    break;
                }
            }
        }
    } else {
        auto active = std::ranges::find_if(items_, [](const TaskItem& t) { return t.active; });
        // A window in front, on this screen, of an app not on the stage: its set takes the stage. Not
        // while a set picked in the strip is on its way to the front.
        if (active != items_.end() && root && root != dragWindow_ && !IsIconic(root) && OnMonitor(root, monitor_) && !Transient(root)) {
            if (pending_.empty() || HasKey(pending_, active->key)) {
                pending_.clear();
                if (!HasKey(stage_, active->key)) {
                    // Another window of an app on the stage (a chat opened from the main window) joins
                    // it; the app's other windows stay up.
                    const std::wstring app = AppKeyOf(active->key);
                    const bool sameApp = std::ranges::any_of(stage_, [&](const std::wstring& k) { return AppKeyOf(k) == app; });
                    Stage(sameApp ? Set{active->key} : SetOf(active->key), sameApp, root, false);
                    MoveBeside(root); // a window taking the stage over the strip moves beside it
                }
            }
        }
    }
    AdoptMinimized(); // the stage's windows as they are now, ready to be minimized
    Rebuild();
}

void StageManager::Pick(const Set& keys, bool add, HWND front)
{
    pending_ = keys;
    pendingUntil_ = GetTickCount64() + kPendingMs;
    hover_ = pressed_ = -1;
    // Where the card's pictures are now: they fly from there.
    std::unordered_map<HWND, Pose> from;
    for (const Entry& e : entries_)
        if (e.keys == keys)
            for (HWND h : e.windows) {
                Pose pose;
                if (StripPose(h, pose))
                    from[h] = pose;
            }
    pendingUntil_ += ULONGLONG(kFlightMs);
    Stage(keys, add, front, true, &from);
    Rebuild();
}

void StageManager::OpenInCurrentGroup(const std::wstring& app, const std::function<void()>& launch)
{
    if (!enabled_ || app.empty() || StageAppExcluded(excluded_, app))
        return; // excluded apps are left where they are (their own open command still works)
    Update(tasks_.Snapshot(true)); // the menu's snapshot may already be out of date
    Set keys;
    HWND front = nullptr;
    for (const TaskItem& t : items_)
        if (AppKeyOf(t.key) == app)
            for (HWND h : t.windows) {
                BOOL here = TRUE;
                if (!IsWindow(h) || !IsWindowVisible(h) || !OnMonitor(h, monitor_) || Transient(h) ||
                    (desktops_ && SUCCEEDED(desktops_->IsWindowOnCurrentVirtualDesktop(h, &here)) && !here))
                    continue;
                keys.push_back(t.key);
                if (!front)
                    front = h;
            }
    if (!keys.empty())
        Pick(keys, true, front);
    else {
        openIntent_.Arm(app, GetTickCount64());
        launch ? launch() : tasks_.Launch(app);
    }
}

// Minimized on the stage (setting stageMinimize): a window on the stage that is down now (it was up
// at the last look) leaves the stage and waits at the top of the strip, put away as if Atrium had
// (a pick there brings it back, where it was).
void StageManager::Minimized(HWND window)
{
    if (minimizeToStrip_ && enabled_ && (up_.contains(window) || InStage(window)) && AdoptMinimized())
        Rebuild();
}

std::vector<HWND> StageManager::ParkedInOrder() const
{
    std::vector<std::pair<uint64_t, HWND>> bySeq;
    bySeq.reserve(parked_.size());
    for (const auto& [h, p] : parked_)
        bySeq.emplace_back(p.seq, h);
    std::ranges::sort(bySeq);
    std::vector<HWND> out;
    out.reserve(bySeq.size());
    for (const auto& [seq, h] : bySeq)
        out.push_back(h);
    return out;
}

void StageManager::NotifyStateChanged()
{
    if (onStateChanged)
        onStateChanged();
}

StageDisplaySavedState StageManager::ExportState() const
{
    StageDisplaySavedState state;
    for (HWND h : ParkedInOrder())
        state.parked.push_back({reinterpret_cast<uintptr_t>(h), parked_.at(h).key});
    state.sets = recent_;
    return state;
}

void StageManager::LoadState(const StageDisplaySavedState& state)
{
    for (const StageSavedWindow& w : state.parked) {
        HWND h = reinterpret_cast<HWND>(w.hwnd);
        if (!IsWindow(h) || !IsWindowVisible(h) || !IsIconic(h))
            continue;
        std::wstring key = w.key;
        if (key.find(L'|') == std::wstring::npos)
            key = WindowKey(key, h); // kept by an earlier version, by app
        parked_[h] = Parked{std::move(key), ++seq_, 0, true, {}};
    }
    for (const Set& raw : state.sets) {
        Set set;
        for (const std::wstring& key : raw) {
            for (const auto& [h, p] : parked_) {
                const bool matchesKey = p.key == key || (key.find(L'|') == std::wstring::npos && AppKeyOf(p.key) == key);
                const bool seen = HasKey(set, p.key) || std::ranges::any_of(recent_, [&](const Set& prev) { return HasKey(prev, p.key); });
                if (matchesKey && !seen)
                    set.push_back(p.key);
            }
        }
        if (!set.empty()) // grouped windows stay together on one card across restarts
            recent_.push_back(std::move(set));
    }
    for (const auto& [h, p] : parked_)
        if (std::ranges::none_of(recent_, [&](const Set& set) { return HasKey(set, p.key); }))
            recent_.push_back(Set{p.key});
    for (Set& set : recent_)
        std::erase_if(set, [&](const std::wstring& k) { return std::ranges::none_of(parked_, [&](const auto& kv) { return kv.second.key == k; }); });
    std::erase_if(recent_, [](const Set& set) { return set.empty(); });
}

bool StageManager::OnTimerMessage(WPARAM w)
{
    if (w == kWatchTimer) {
        Watch();
        return true;
    }
    if (w == kDownTimer) {
        KillTimer(surface_.Hwnd(), kDownTimer);
        std::vector<HWND> late;
        for (const auto& [h, p] : parked_)
            if (!p.down && GetTickCount64() - p.since >= kDownMs - 20)
                late.push_back(h);
        for (HWND h : late)
            PutDown(h, false); // no picture in time: it waits without one
        if (std::ranges::any_of(parked_, [](const auto& kv) { return !kv.second.down; }))
            SetTimer(surface_.Hwnd(), kDownTimer, kDownMs / 4, nullptr);
        SyncWatchTimer(GetTickCount64());
        return true;
    }
    if (w == kHideTimer) {
        KillTimer(surface_.Hwnd(), kHideTimer);
        if (shown_ && entries_.empty() && leaving_.empty()) {
            Hide(); // slides away, then comes back here
        } else if (!shown_) {
            surface_.Hide(false);
            PruneSurfaceCaches();
        }
        SyncWatchTimer(GetTickCount64());
        return true;
    }
    if (w == kRaiseTimer) {
        KillTimer(surface_.Hwnd(), kRaiseTimer);
        if (raise_ && IsWindow(raise_) && IsWindowVisible(raise_) && !IsIconic(raise_)) {
            if (raiseActivate_)
                TaskModel::ActivateWindowDirect(raise_);
            else
                SetWindowPos(raise_, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
        }
        raise_ = nullptr;
        raiseActivate_ = false;
        return true;
    }
    return false;
}

bool StageManager::Message(UINT m, WPARAM w, LPARAM l, LRESULT& result)
{
    (void)result;
    POINT pt{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
    switch (m) {
    case WM_STAGE_PICTURE: PictureTaken(); return true;
    case WM_TIMER: return OnTimerMessage(w);
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL: {
        // Wheel messages carry screen pixels, unlike the other Surface mouse messages.
        const POINT content = surface_.ScreenToContent(pt);
        if (!shown_ || EntryAt(content) < 0)
            return false;
        pressed_ = -1;
        if (scroll_.Wheel(GET_WHEEL_DELTA_WPARAM(w), m == WM_MOUSEHWHEEL, scrollCount_, size_t(Capacity())))
            hover_ = -1, Rebuild(false); // an explicit scroll changes the anchor; model-only rebuilds keep it
        surface_.Invalidate();
        SyncWatchTimer(GetTickCount64());
        return true;
    }
    case WM_MOUSEMOVE: {
        if (!tracking_) {
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, surface_.Hwnd(), 0};
            tracking_ = TrackMouseEvent(&tme) != FALSE;
        }
        if (!inside_)
            Foresee();
        inside_ = true;
        int i = shown_ ? EntryAt(pt) : -1;
        if (i != hover_) {
            hover_ = i;
            surface_.Invalidate();
        }
        CloseInput(m, pt);
        SyncWatchTimer(GetTickCount64());
        return true;
    }
    case WM_MOUSELEAVE:
        tracking_ = false, inside_ = false;
        hover_ = pressed_ = cardBtnHotIdx_ = cardBtnPressedIdx_ = -1;
        cardBtnHotKind_ = cardBtnPressedKind_ = CardBtnKind::None;
        surface_.Invalidate();
        SyncWatchTimer(GetTickCount64());
        return true;
    case WM_LBUTTONDOWN:
        if (CloseInput(m, pt)) {
            SyncWatchTimer(GetTickCount64());
            return true;
        }
        Foresee();
        pressed_ = shown_ ? EntryAt(pt) : -1;
        surface_.Invalidate();
        SyncWatchTimer(GetTickCount64());
        return true;
    case WM_LBUTTONUP: {
        if (CloseInput(m, pt)) {
            SyncWatchTimer(GetTickCount64());
            return true;
        }
        int i = EntryAt(pt);
        bool same = shown_ && i >= 0 && i == pressed_;
        pressed_ = -1;
        surface_.Invalidate();
        if (same) {
            Set keys = entries_[size_t(i)].keys;
            const bool addMode = manualShelve_ || ((w & MK_SHIFT) != 0);
            Log(L"stage: %s picked in the strip%s", keys.front().c_str(), addMode ? L" (added)" : L"");
            Pick(keys, addMode);
        }
        SyncWatchTimer(GetTickCount64());
        return true;
    }
    default: return false;
    }
}

// ---- drag-to-merge & 3-segment edge shelve -----------------------------------------------------

void StageManager::SetDragMerge(bool on)
{
    dragMerge_ = on;
    if (!dragMerge_ && !edgeShelve_ && (dragWindow_ || dragHover_ >= 0))
        CancelDrag();
}

void StageManager::SetManualShelve(bool on)
{
    if (on == manualShelve_)
        return;
    manualShelve_ = on;
    Log(L"stage: %s", on ? L"manual shelve (multi-window coexistence)" : L"classic auto-switch");
    if (enabled_)
        Update(tasks_.Snapshot(true));
}

void StageManager::SetEdgeShelve(bool on)
{
    if (on == edgeShelve_)
        return;
    edgeShelve_ = on;
    if (!edgeShelve_)
        SetEdgeShelveZone(EdgeShelveZone::None);
    if (!edgeShelve_ && !dragMerge_ && (dragWindow_ || dragHover_ >= 0))
        CancelDrag();
}

int StageManager::EntryAt(POINT pt) const
{
    std::vector<D2D1_RECT_F> boxes;
    boxes.reserve(entries_.size());
    for (const Entry& e : entries_)
        boxes.push_back(Box(e));
    const float s = surface_.Scale();
    return StageEntryAt(boxes, float(pt.x) / s, float(pt.y) / s);
}

void StageManager::BeginDrag(HWND window)
{
    CURSORINFO ci{sizeof(ci)};
    const PCWSTR resize[] = {IDC_SIZEWE, IDC_SIZENS, IDC_SIZENWSE, IDC_SIZENESW};
    if (!enabled_ || (!dragMerge_ && !edgeShelve_) || !IsWindow(window) || !IsWindowVisible(window) || IsIconic(window) || Transient(window) ||
        (GetCursorInfo(&ci) && ci.hCursor && std::ranges::any_of(resize, [&](PCWSTR id) { return ci.hCursor == LoadCursorW(nullptr, id); })))
        return;
    auto it = std::ranges::find_if(items_, [window](const TaskItem& t) { return std::ranges::find(t.windows, window) != t.windows.end(); });
    if (it == items_.end() || StageAppExcluded(excluded_, it->key))
        return;
    GetWindowRect(window, &dragStart_);
    dragWindow_ = window;
    dragKey_ = it->key;
    SetEdgeShelveZone(EdgeShelveZone::None);
    coveredAt_ = 0;
    Watch();
}

EdgeShelveZone StageManager::EdgeDropZoneAt(POINT screen) const
{
    if (!enabled_ || !edgeShelve_ || !dragWindow_ || !IsWindow(dragWindow_) || !IsWindowVisible(dragWindow_) || IsIconic(dragWindow_) ||
        StageAppExcluded(excluded_, dragKey_))
        return EdgeShelveZone::None;
    const bool snapActive = isSnapZonesActive && isSnapZonesActive();
    if (snapActive)
        return EdgeShelveZone::None;
    const MONITORINFO mi = MonitorInfo();
    return EvaluateStageEdgeShelveZone(mi.rcMonitor, mi.rcWork, screen, onRight_, PopupScale(mi.rcWork), false);
}

void StageManager::SetEdgeShelveZone(EdgeShelveZone next)
{
    const bool wasActive = (edgeShelveZone_ != EdgeShelveZone::None);
    const bool nowActive = (next != EdgeShelveZone::None);
    edgeShelveZone_ = next;
    if (nowActive)
        lastPaintedEdgeZone_ = next;
    if (wasActive != nowActive && onEdgeShelveHover)
        onEdgeShelveHover(nowActive);
}

void StageManager::StepDrag(POINT screen)
{
    if (!dragWindow_)
        return;
    if (!enabled_ || (!dragMerge_ && !edgeShelve_) || !IsWindow(dragWindow_) || !IsWindowVisible(dragWindow_) || IsIconic(dragWindow_) ||
        StageAppExcluded(excluded_, dragKey_)) {
        CancelDrag();
        return;
    }
    const bool snapActive = isSnapZonesActive && isSnapZonesActive();
    EdgeShelveZone nextZone = EdgeShelveZone::None;
    if (edgeShelve_) {
        const MONITORINFO mi = MonitorInfo();
        nextZone = EvaluateStageEdgeShelveZone(mi.rcMonitor, mi.rcWork, screen, onRight_, PopupScale(mi.rcWork), snapActive);
    }
    if (nextZone != EdgeShelveZone::None) {
        if (edgeShelveZone_ != nextZone)
            SetEdgeShelveZone(nextZone);
        if (std::exchange(dragHover_, -1) >= 0)
            surface_.Invalidate();
        Launch();
        return;
    }
    if (edgeShelveZone_ != EdgeShelveZone::None) {
        SetEdgeShelveZone(EdgeShelveZone::None);
        flight_.Invalidate();
    }
    const int hit = (dragMerge_ && !snapActive && shown_ && surface_.Visible()) ? EntryAt(surface_.ScreenToContent(screen)) : -1;
    if (hit == dragHover_)
        return;
    if (hit >= 0 && dragHover_ < 0)
        Foresee();
    dragHover_ = hit;
    surface_.Invalidate();
}

void StageManager::FinishDrag(HWND window)
{
    if (window != dragWindow_)
        return;
    POINT pt{};
    const bool hasCursor = GetCursorPos(&pt) != FALSE;
    EdgeShelveZone dropZone = edgeShelveZone_;
    if (dropZone == EdgeShelveZone::None && hasCursor)
        dropZone = EdgeDropZoneAt(pt);
    const std::wstring key = dragKey_;
    const RECT startRect = dragStart_;
    CancelDrag();
    RECT nowRect{};
    const bool snapActive = isSnapZonesActive && isSnapZonesActive();
    if (!enabled_ || !IsWindow(window) || !IsWindowVisible(window) || IsIconic(window) || !GetWindowRect(window, &nowRect) ||
        (GetAsyncKeyState(VK_ESCAPE) & 0x8000) || (dropZone == EdgeShelveZone::None && EqualRect(&nowRect, &startRect)))
        return;

    if (edgeShelve_ && dropZone != EdgeShelveZone::None && !snapActive) {
        if (onWindowClaimed)
            onWindowClaimed(window);
        std::erase(stage_, key);
        RemoveKeysFromRecent(Set{key});
        recent_.insert(recent_.begin(), Set{key});
        Park(window, key, &startRect);
        if (dropZone == EdgeShelveZone::Freeze || dropZone == EdgeShelveZone::FreezeBreath) {
            pendingFreezes_[window] = PendingFreeze{GetTickCount64(), dropZone == EdgeShelveZone::FreezeBreath, {window}};
        } else {
            pendingFreezes_.erase(window);
        }
        Log(L"stage: %s shelved at edge (zone=%d)", key.c_str(), int(dropZone));
        NotifyStateChanged();
        Rebuild();
        return;
    }

    if (!dragMerge_ || snapActive || !shown_ || !surface_.Visible() || !GetCursorPos(&pt))
        return;
    const int hit = EntryAt(surface_.ScreenToContent(pt));
    if (hit < 0 || size_t(hit) >= entries_.size())
        return;
    parked_.erase(window);
    Prune();
    Set nextStage = stage_;
    std::vector<Set> nextRecent = recent_;
    if (!StageMergeGroups(nextStage, nextRecent, excluded_, key, entries_[size_t(hit)].keys))
        return;
    std::unordered_map<HWND, Pose> from;
    for (HWND w : entries_[size_t(hit)].windows)
        if (Pose pose; StripPose(w, pose))
            from[w] = pose;
    if (onWindowClaimed)
        onWindowClaimed(window);
    if (!manualShelve_)
        MoveBeside(window, true);
    std::erase(stage_, key);
    pending_ = nextStage;
    pendingUntil_ = GetTickCount64() + kPendingMs + ULONGLONG(kFlightMs);
    hover_ = pressed_ = -1;
    Stage(nextStage, false, window, true, &from);
    if (!flights_.empty()) {
        raise_ = window;
        raiseActivate_ = true;
        SetTimer(surface_.Hwnd(), kRaiseTimer, UINT(kFlightMs) + 80, nullptr);
    }
    AdoptMinimized();
    Rebuild();
}

void StageManager::CancelDrag()
{
    SetEdgeShelveZone(EdgeShelveZone::None);
    dragWindow_ = nullptr;
    dragKey_.clear();
    coveredAt_ = 0;
    if (edgeGlowAlpha_ > 0.004f)
        flight_.Invalidate();
    if (std::exchange(dragHover_, -1) >= 0)
        surface_.Invalidate();
}

void StageManager::ProcessPendingFreezes(ULONGLONG now)
{
    if (pendingFreezes_.empty())
        return;
    bool changed = false;
    for (auto it = pendingFreezes_.begin(); it != pendingFreezes_.end();) {
        HWND hwnd = it->first;
        const PendingFreeze pf = it->second;
        auto parked = parked_.find(hwnd);
        if (!IsWindow(hwnd) || parked == parked_.end()) {
            it = pendingFreezes_.erase(it);
            continue;
        }
        const bool snapshotSettled = parked->second.down && (IsIconic(hwnd) || now - pf.queuedAt >= 450ULL) && (now - parked->second.since >= 140ULL);
        if (!snapshotSettled) {
            ++it;
            continue;
        }
        if (freezer_)
            static_cast<void>(freezer_->FreezeWindow(hwnd, pf.autoBreath, pf.groupWindows, true));
        it = pendingFreezes_.erase(it);
        changed = true;
    }
    if (changed)
        surface_.Invalidate();
}

// ---- card action buttons (Close / Freeze / Breath) ---------------------------------------------

void StageManager::SetCloseButton(bool on)
{
    if (on == closeButton_)
        return;
    closeButton_ = on;
    cardBtnHotIdx_ = cardBtnPressedIdx_ = -1;
    cardBtnHotKind_ = cardBtnPressedKind_ = CardBtnKind::None;
    surface_.Invalidate();
}

std::pair<int, StageManager::CardBtnKind> StageManager::CardButtonAt(POINT pt) const
{
    if (hover_ < 0 || hover_ >= int(entries_.size()))
        return {-1, CardBtnKind::None};
    const float s = surface_.Scale();
    const float px = float(pt.x) / s;
    const float py = float(pt.y) / s;
    const Entry& e = entries_[size_t(hover_)];
    if (closeButton_ && std::hypot(px - e.closeAt.x, py - e.closeAt.y) <= kCloseHitR)
        return {hover_, CardBtnKind::Close};
    if (freezer_) {
        if (std::hypot(px - e.freezeAt.x, py - e.freezeAt.y) <= kCloseHitR)
            return {hover_, CardBtnKind::Freeze};
        if (std::hypot(px - e.breathAt.x, py - e.breathAt.y) <= kCloseHitR)
            return {hover_, CardBtnKind::Breath};
    }
    return {-1, CardBtnKind::None};
}

// The pointer over a card action button: true when the message is handled by the button.
bool StageManager::CloseInput(UINT m, POINT pt)
{
    const auto [at, kind] = CardButtonAt(pt);
    if (m == WM_MOUSEMOVE) {
        if (at != cardBtnHotIdx_ || kind != cardBtnHotKind_) {
            cardBtnHotIdx_ = at;
            cardBtnHotKind_ = kind;
            surface_.Invalidate();
        }
        return at >= 0;
    }
    if (m == WM_LBUTTONDOWN && at >= 0) {
        cardBtnPressedIdx_ = at;
        cardBtnPressedKind_ = kind;
        pressed_ = -1;
        surface_.Invalidate();
        return true;
    }
    if (m == WM_LBUTTONUP && cardBtnPressedIdx_ >= 0) {
        const bool same = (at == cardBtnPressedIdx_ && kind == cardBtnPressedKind_);
        const CardBtnKind fireKind = cardBtnPressedKind_;
        const int fireIdx = cardBtnPressedIdx_;
        cardBtnPressedIdx_ = -1;
        cardBtnPressedKind_ = CardBtnKind::None;
        surface_.Invalidate();
        if (same) {
            if (fireKind == CardBtnKind::Close)
                CloseEntry(fireIdx);
            else if (fireKind == CardBtnKind::Freeze)
                ToggleEntryFreeze(fireIdx);
            else if (fireKind == CardBtnKind::Breath)
                ToggleEntryBreath(fireIdx);
        }
        return true;
    }
    return false;
}

void StageManager::ToggleEntryFreeze(int index)
{
    if (!freezer_ || index < 0 || index >= int(entries_.size()) || entries_[size_t(index)].windows.empty())
        return;
    const Entry& e = entries_[size_t(index)];
    HWND frontHwnd = e.windows.front();
    pendingFreezes_.erase(frontHwnd);
    if (freezer_->GetWindowFreezeState(frontHwnd) != FreezeState::None)
        freezer_->ThawWindow(frontHwnd);
    else
        static_cast<void>(freezer_->FreezeWindow(frontHwnd, false, e.windows, true));
    surface_.Invalidate();
}

void StageManager::ToggleEntryBreath(int index)
{
    if (!freezer_ || index < 0 || index >= int(entries_.size()) || entries_[size_t(index)].windows.empty())
        return;
    const Entry& e = entries_[size_t(index)];
    HWND frontHwnd = e.windows.front();
    pendingFreezes_.erase(frontHwnd);
    const FreezeState state = freezer_->GetWindowFreezeState(frontHwnd);
    if (state == FreezeState::None)
        static_cast<void>(freezer_->FreezeWindow(frontHwnd, true, e.windows, true));
    else
        freezer_->SetAutoBreathForWindow(frontHwnd, state != FreezeState::FrozenBreathing);
    surface_.Invalidate();
}

void StageManager::CloseEntry(int index)
{
    if (index < 0 || index >= int(entries_.size()))
        return;
    const Set keys = entries_[size_t(index)].keys;
    int closed = 0;
    for (const TaskItem& t : items_)
        if (std::ranges::find(keys, t.key) != keys.end())
            for (HWND h : t.windows) {
                pendingFreezes_.erase(h);
                if (freezer_)
                    freezer_->ThawWindow(h);
                closed += TaskModel::CloseWindow(h) ? 1 : 0;
            }
    Log(L"stage: %s closed from the strip (%d window(s))", keys.empty() ? L"" : keys.front().c_str(), closed);
    hover_ = cardBtnHotIdx_ = -1;
    cardBtnHotKind_ = CardBtnKind::None;
}

} // namespace atrium
