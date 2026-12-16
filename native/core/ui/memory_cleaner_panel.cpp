#include "ui/memory_cleaner_panel.h"

#include "desktop_helpers.h"
#include "host_messages.h"
#include "localization.h"
#include "log.h"
#include "posted.h"
#include "shell/window_enhance_config.h"

#include <windowsx.h>
#include <winrt/Windows.Data.Json.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <utility>

namespace atrium {

namespace {

D2D1_COLOR_F Rgba(uint32_t rgb, float a)
{
    return D2D1::ColorF(float((rgb >> 16) & 0xFF) / 255.f, float((rgb >> 8) & 0xFF) / 255.f, float(rgb & 0xFF) / 255.f, a);
}

void DrawToggle(Canvas& c, D2D1_RECT_F r, bool on, bool hovered)
{
    const float h = r.bottom - r.top;
    const float rad = h * 0.5f;
    const D2D1_COLOR_F track = on ? Rgba(hovered ? 0x34D399u : 0x10B981u, 0.95f) : Rgba(hovered ? 0x475569u : 0x334155u, 0.85f);
    c.Fill(r, rad, track);
    c.Stroke(r, rad, Rgba(0xFFFFFFu, on ? 0.35f : 0.16f), 0.8f);
    const float knobR = rad - 2.8f;
    const float knobX = on ? (r.right - rad) : (r.left + rad);
    const float knobY = (r.top + r.bottom) * 0.5f;
    c.Circle(knobX, knobY, knobR, Rgba(0xF8FAFCu, 0.98f));
}

} // namespace

MemoryCleanerPanel::MemoryCleanerPanel(HINSTANCE instance, HWND hostHwnd)
    : hostHwnd_(hostHwnd), surface_(instance, L"Atrium Memory Cleaner", true)
{
    isAdmin_ = IsCurrentProcessAdmin();
    lastAutoCleanTick_ = GetTickCount64();
    snapshot_ = QueryMemorySnapshot();
    animatedPercent_ = static_cast<float>(snapshot_.loadPercent);

    surface_.paint = [this](Canvas& c) { Paint(c); };
    surface_.message = [this](UINT m, WPARAM w, LPARAM l, LRESULT& r) { return Message(m, w, l, r); };
    surface_.onDismiss = [this] { Close(); };
}

MemoryCleanerPanel::~MemoryCleanerPanel() { Shutdown(); }

void MemoryCleanerPanel::Shutdown()
{
    if (shutdown_)
        return;
    shutdown_ = true;
    UnregisterHotkey();
    if (bgTimerActive_ && hostHwnd_ && IsWindow(hostHwnd_)) {
        KillTimer(hostHwnd_, kHostGuardTimer);
        bgTimerActive_ = false;
    }
    if (surface_.Hwnd()) {
        KillTimer(surface_.Hwnd(), kUiRefreshTimer);
        KillTimer(surface_.Hwnd(), kAnimTimer);
    }
    Close();
    JoinWorker();
}

void MemoryCleanerPanel::JoinWorker()
{
    if (worker_.joinable())
        worker_.join();
}

void MemoryCleanerPanel::Apply(const Settings& s)
{
    if (shutdown_)
        return;
    config_.enabled = s.memCleanEnabled;
    config_.autoCleanEnabled = s.memCleanAutoEnabled;
    config_.thresholdPercent = s.memCleanThresholdPercent;
    config_.intervalMinutes = s.memCleanIntervalMinutes;
    config_.cooldownSeconds = s.memCleanCooldownSeconds;
    config_.pauseInGame = s.memCleanPauseInGame;
    config_.autoCleanOnGameExit = s.memCleanOnGameExit;
    config_.showNotification = s.memCleanShowNotification;
    config_.protectedProcesses = ParseMemoryProcessList(s.memCleanProtectedProcesses);
    config_.extraGameProcesses = ParseMemoryProcessList(s.memCleanExtraGameProcesses);

    hotkeyStr_ = s.memCleanHotkey;
    remoteVisible_ = s.remoteVisible;
    radius_ = std::clamp(static_cast<float>(s.cornerRadius), 14.0f, 28.0f);

    surface_.SetRadius(radius_);
    surface_.SetGlassless(remoteVisible_);

    if (!config_.enabled && Visible())
        Close();

    SyncHotkey();
    UpdateGuardTimer();
    if (Visible())
        surface_.Invalidate();
}

void MemoryCleanerPanel::SyncHotkey()
{
    UnregisterHotkey();
    if (shutdown_ || !config_.enabled || !hostHwnd_ || !IsWindow(hostHwnd_) || hotkeyStr_.empty())
        return;
    const ParsedHotkey hk = ParseHotkeyString(hotkeyStr_);
    if (!hk.valid)
        return;
    hotkeyRegistered_ = RegisterHotKey(hostHwnd_, kHotkeyOpenPanel, hk.modifiers | MOD_NOREPEAT, hk.vk) != FALSE;
}

void MemoryCleanerPanel::UnregisterHotkey()
{
    if (hotkeyRegistered_ && hostHwnd_ && IsWindow(hostHwnd_))
        UnregisterHotKey(hostHwnd_, kHotkeyOpenPanel);
    hotkeyRegistered_ = false;
}

void MemoryCleanerPanel::UpdateGuardTimer()
{
    if (!hostHwnd_ || !IsWindow(hostHwnd_))
        return;
    const bool want = config_.enabled && config_.autoCleanEnabled;
    if (want && !bgTimerActive_) {
        SetTimer(hostHwnd_, kHostGuardTimer, 5000, nullptr);
        bgTimerActive_ = true;
    } else if (!want && bgTimerActive_) {
        KillTimer(hostHwnd_, kHostGuardTimer);
        bgTimerActive_ = false;
    }
}

void MemoryCleanerPanel::ReloadLanguage()
{
    if (Visible())
        surface_.Invalidate();
}

void MemoryCleanerPanel::Open()
{
    if (shutdown_)
        return;
    if (!config_.enabled)
        config_.enabled = true;

    RefreshSnapshotAndGameState(true);
    animatedPercent_ = static_cast<float>(snapshot_.loadPercent);

    POINT cur{};
    GetCursorPos(&cur);
    HMONITOR mon = MonitorFromPoint(cur, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{sizeof(mi)};
    if (!GetMonitorInfoW(mon, &mi)) {
        mi.rcWork = RECT{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    }
    const float scale = PopupScale(mi.rcWork);
    const int wPx = static_cast<int>(std::lround(kPanelW * scale));
    const int hPx = static_cast<int>(std::lround(kPanelH * scale));
    const int x = mi.rcWork.left + (mi.rcWork.right - mi.rcWork.left - wPx) / 2;
    const int y = mi.rcWork.top + (mi.rcWork.bottom - mi.rcWork.top - hPx) / 2;
    const RECT target{x, y, x + wPx, y + hPx};
    const POINT anchor{x + wPx / 2, y + hPx / 2};

    hoverId_.clear();
    pressedId_.clear();
    openedTick_ = GetTickCount64();
    surface_.SetGlassless(remoteVisible_);
    surface_.Show(target, true, anchor, true, true);
    if (surface_.Hwnd())
        SetTimer(surface_.Hwnd(), kUiRefreshTimer, 2000, nullptr);
    ActivateTopmostPopup(surface_.Hwnd());
}

void MemoryCleanerPanel::Close()
{
    dragging_ = false;
    if (GetCapture() == surface_.Hwnd())
        ReleaseCapture();
    if (surface_.Hwnd()) {
        KillTimer(surface_.Hwnd(), kUiRefreshTimer);
        KillTimer(surface_.Hwnd(), kAnimTimer);
    }
    animTimerActive_ = false;
    if (surface_.Visible())
        surface_.Hide(true);
}

void MemoryCleanerPanel::Toggle()
{
    if (Visible())
        Close();
    else
        Open();
}

void MemoryCleanerPanel::RefreshSnapshotAndGameState(bool checkGame)
{
    snapshot_ = QueryMemorySnapshot();
    if (Visible() && onQueryAppMemory)
        appSnapshot_ = onQueryAppMemory(false);
    if (checkGame) {
        std::wstring reason;
        const bool inGame = IsGameOrFullscreenActive(config_, reason);
        wasInGame_ = inGame;
        gameActive_ = inGame;
        gameReason_ = std::move(reason);
    }
    if (Visible() && surface_.Hwnd()) {
        const float target = static_cast<float>(snapshot_.loadPercent);
        if (std::fabs(target - animatedPercent_) > 0.3f && !animTimerActive_) {
            animTimerActive_ = true;
            SetTimer(surface_.Hwnd(), kAnimTimer, 16, nullptr);
        }
        surface_.Invalidate();
    }
}

void MemoryCleanerPanel::TriggerCleanAsync(MemoryCleanMode mode, bool isManual)
{
    if (shutdown_ || cleaning_.exchange(true))
        return;

    JoinWorker();
    pendingNotify_.store(!isManual && config_.showNotification);
    if (Visible())
        surface_.Invalidate();

    const MemoryCleanerConfig cfgCopy = config_;
    const bool adminCopy = isAdmin_;
    const HWND hostCopy = hostHwnd_;
    worker_ = std::thread([mode, cfgCopy, adminCopy, hostCopy] {
        auto res = std::make_unique<MemoryCleanResult>(ExecuteMemoryClean(mode, cfgCopy, adminCopy));
        if (hostCopy && IsWindow(hostCopy))
            PostOwned(hostCopy, WM_ATRIUM_MEMCLEAN_DONE, 0, std::move(res));
    });
}

void MemoryCleanerPanel::HandleCleanDone(std::unique_ptr<MemoryCleanResult> res, bool shouldNotify)
{
    cleaning_.store(false);
    lastAutoCleanTick_ = GetTickCount64();
    if (res) {
        lastResult_ = std::move(*res);
        hasResult_ = true;
        Log(L"memclean: %s", lastResult_.summaryText.c_str());
    }
    RefreshSnapshotAndGameState(false);

    if ((shouldNotify || pendingNotify_.exchange(false)) && config_.showNotification && hasResult_ && !Visible() && onNotify)
        onNotify(Tr(L"Memory Cleaner"), lastResult_.summaryText);
}

bool MemoryCleanerPanel::HandleHostTimer(WPARAM timerId)
{
    if (timerId != kHostGuardTimer || shutdown_)
        return false;

    const bool checkGame = config_.pauseInGame || config_.autoCleanOnGameExit;
    std::wstring reason;
    const bool inGame = checkGame ? IsGameOrFullscreenActive(config_, reason) : false;
    const bool exitedGame = wasInGame_ && !inGame;
    wasInGame_ = inGame;
    gameActive_ = inGame;
    gameReason_ = std::move(reason);

    if (!cleaning_.load() && config_.enabled && config_.autoCleanEnabled) {
        snapshot_ = QueryMemorySnapshot();
        const ULONGLONG now = GetTickCount64();
        const AutoCleanTrigger trig = EvaluateAutoClean(config_, snapshot_.loadPercent, inGame, exitedGame, now, lastAutoCleanTick_);
        if (trig != AutoCleanTrigger::None)
            TriggerCleanAsync(MemoryCleanMode::Smart, false);
    }
    return true;
}

bool MemoryCleanerPanel::HandleHotkey(WPARAM hotkeyId)
{
    if (shutdown_ || !config_.enabled || hotkeyId != static_cast<WPARAM>(kHotkeyOpenPanel))
        return false;
    Toggle();
    return true;
}

std::wstring MemoryCleanerPanel::StatusJson() const
{
    namespace j = winrt::Windows::Data::Json;
    const MemorySnapshot snap = QueryMemorySnapshot();
    j::JsonObject o;
    o.SetNamedValue(L"op", j::JsonValue::CreateStringValue(L"ok"));
    o.SetNamedValue(L"isAdmin", j::JsonValue::CreateBooleanValue(isAdmin_));
    o.SetNamedValue(L"cleaning", j::JsonValue::CreateBooleanValue(cleaning_.load()));
    o.SetNamedValue(L"gameActive", j::JsonValue::CreateBooleanValue(gameActive_));
    o.SetNamedValue(L"totalBytes", j::JsonValue::CreateNumberValue(static_cast<double>(snap.totalPhys)));
    o.SetNamedValue(L"usedBytes", j::JsonValue::CreateNumberValue(static_cast<double>(snap.usedPhys)));
    o.SetNamedValue(L"availBytes", j::JsonValue::CreateNumberValue(static_cast<double>(snap.availPhys)));
    o.SetNamedValue(L"cacheBytes", j::JsonValue::CreateNumberValue(static_cast<double>(snap.systemCache)));
    o.SetNamedValue(L"loadPercent", j::JsonValue::CreateNumberValue(static_cast<double>(snap.loadPercent)));
    o.SetNamedValue(L"usedText", j::JsonValue::CreateStringValue(FormatMemoryBytes(snap.usedPhys)));
    o.SetNamedValue(L"totalText", j::JsonValue::CreateStringValue(FormatMemoryBytes(snap.totalPhys)));
    o.SetNamedValue(L"availText", j::JsonValue::CreateStringValue(FormatMemoryBytes(snap.availPhys)));
    o.SetNamedValue(L"cacheText", j::JsonValue::CreateStringValue(FormatMemoryBytes(snap.systemCache)));
    o.SetNamedValue(L"lastSummary", j::JsonValue::CreateStringValue(hasResult_ ? lastResult_.summaryText : L""));
    return std::wstring(o.Stringify());
}

void MemoryCleanerPanel::EmitConfigEdited()
{
    if (onConfigEdited)
        onConfigEdited(config_);
    UpdateGuardTimer();
    surface_.Invalidate();
}

void MemoryCleanerPanel::Paint(Canvas& c)
{
    hits_.clear();
    const D2D1_RECT_F card = D2D1::RectF(0.0f, 0.0f, kPanelW, kPanelH);
    const D2D1_RECT_F innerCard = D2D1::RectF(1.0f, 1.0f, kPanelW - 1.0f, kPanelH - 1.0f);

    if (remoteVisible_) {
        surface_.SetShapes({});
        c.Fill(card, radius_, Rgba(0x0E131Eu, 0.80f));
        c.Gradient(card, radius_, Rgba(0xFFFFFFu, 0.14f), Rgba(0xFFFFFFu, 0.01f), true);
        c.Stroke(card, radius_, Rgba(0xD0E2FFu, 0.44f), 1.2f);
        c.Stroke(innerCard, std::max(0.0f, radius_ - 1.0f), Rgba(0xFFFFFFu, 0.20f), 0.75f);
    } else {
        surface_.SetShapes({{card, radius_}});
        if (c.panel) {
            c.Fill(card, radius_, c.theme.panel);
            c.Stroke(card, radius_, c.theme.border, 1.0f);
        } else {
            // Subtle dark glass veil so Liquid Glass refracts cleanly while preserving crisp text contrast
            c.Fill(card, radius_, Rgba(0x0D131Fu, 0.56f));
            c.Gradient(card, radius_, Rgba(0xFFFFFFu, 0.10f), Rgba(0xFFFFFFu, 0.0f), true);
            c.Stroke(card, radius_, Rgba(0xFFFFFFu, 0.28f), 1.0f);
        }
    }

    const D2D1_COLOR_F inkPrimary = Rgba(0xF8FAFCu, 0.98f);
    const D2D1_COLOR_F inkMuted = Rgba(0x94A3B8u, 0.92f);
    const D2D1_COLOR_F subBg = Rgba(0x0F172Au, 0.52f);
    const D2D1_COLOR_F subBorder = Rgba(0xFFFFFFu, 0.14f);

    // 1. Header
    c.Text(Tr(L"Memory Cleaner"), D2D1::RectF(20.f, 16.f, 178.f, 44.f), 17.5f, inkPrimary, DWRITE_FONT_WEIGHT_SEMI_BOLD);

    const D2D1_RECT_F badgeRc = D2D1::RectF(176.f, 18.f, 342.f, 42.f);
    if (!isAdmin_) {
        c.Fill(badgeRc, 12.f, Rgba(0x78350Fu, 0.65f));
        c.Stroke(badgeRc, 12.f, Rgba(0xF59E0Bu, 0.75f), 0.9f);
        c.Text(Tr(L"Limited mode"), badgeRc, 11.f, Rgba(0xFDE68Au, 0.96f), DWRITE_FONT_WEIGHT_SEMI_BOLD, 1);
    } else if (config_.pauseInGame && gameActive_) {
        c.Fill(badgeRc, 12.f, Rgba(0x1E3A8Au, 0.65f));
        c.Stroke(badgeRc, 12.f, Rgba(0x60A5FAu, 0.65f), 0.9f);
        c.Text(Tr(L"Paused in game"), badgeRc, 11.f, Rgba(0xDBEAFEu, 0.96f), DWRITE_FONT_WEIGHT_SEMI_BOLD, 1);
    } else {
        c.Fill(badgeRc, 12.f, Rgba(0x064E3Bu, 0.68f));
        c.Stroke(badgeRc, 12.f, Rgba(0x10B981u, 0.60f), 0.9f);
        c.Text(Tr(L"Kernel guard ready"), badgeRc, 11.f, Rgba(0xA7F3D0u, 0.96f), DWRITE_FONT_WEIGHT_SEMI_BOLD, 1);
    }

    const D2D1_RECT_F gearRc = D2D1::RectF(350.f, 16.f, 376.f, 42.f);
    if (hoverId_ == L"settings")
        c.Fill(gearRc, 13.f, Rgba(0xFFFFFFu, 0.16f));
    c.Glyph(L"\uE713", gearRc, 13.f, inkPrimary);
    hits_.push_back({gearRc, L"settings"});

    const D2D1_RECT_F closeRc = D2D1::RectF(380.f, 16.f, 406.f, 42.f);
    if (hoverId_ == L"close")
        c.Fill(closeRc, 13.f, Rgba(0xEF4444u, 0.45f));
    c.Glyph(L"\uE711", closeRc, 11.f, inkPrimary);
    hits_.push_back({closeRc, L"close"});

    // 2. Hero Gauge Card
    const D2D1_RECT_F heroRc = D2D1::RectF(18.f, 54.f, kPanelW - 18.f, 198.f);
    c.Fill(heroRc, 16.f, subBg);
    c.Stroke(heroRc, 16.f, subBorder, 1.0f);

    const float gCx = 94.f;
    const float gCy = 128.f;
    const float gR = 48.f;
    c.Arc(gCx, gCy, gR, 135.f, 405.f, Rgba(0x334155u, 0.72f), 10.f);

    const bool isCleaning = cleaning_.load();
    uint32_t accentHex = 0x10B981u;
    if (isCleaning)
        accentHex = 0x6366F1u;
    else if (animatedPercent_ >= 85.f)
        accentHex = 0xEF4444u;
    else if (animatedPercent_ >= 70.f)
        accentHex = 0xF59E0Bu;
    const float sweep = std::clamp(animatedPercent_, 0.f, 100.f) * 2.7f;
    if (sweep >= 1.0f)
        c.Arc(gCx, gCy, gR, 135.f, 135.f + sweep, Rgba(accentHex, 0.98f), 10.f);

    wchar_t pctBuf[16]{};
    swprintf_s(pctBuf, L"%u%%", static_cast<uint32_t>(std::lround(animatedPercent_)));
    c.Text(pctBuf, D2D1::RectF(gCx - 44.f, gCy - 22.f, gCx + 44.f, gCy + 16.f), 28.f, inkPrimary, DWRITE_FONT_WEIGHT_BOLD, 1);
    c.Text(Tr(L"Physical memory"), D2D1::RectF(gCx - 52.f, gCy + 24.f, gCx + 52.f, gCy + 44.f), 11.f, inkMuted, DWRITE_FONT_WEIGHT_MEDIUM, 1);

    auto drawStat = [&](float y, const wchar_t* label, const std::wstring& val, uint32_t colHex) {
        c.Text(label, D2D1::RectF(172.f, y, 392.f, y + 16.f), 11.f, inkMuted, DWRITE_FONT_WEIGHT_NORMAL);
        c.Text(val, D2D1::RectF(172.f, y + 16.f, 392.f, y + 36.f), 13.5f, Rgba(colHex, 0.98f), DWRITE_FONT_WEIGHT_SEMI_BOLD);
    };
    drawStat(66.f, Tr(L"Used / Total"), FormatMemoryBytes(snapshot_.usedPhys) + L" / " + FormatMemoryBytes(snapshot_.totalPhys), 0xF1F5F9u);
    drawStat(108.f, Tr(L"Available"), FormatMemoryBytes(snapshot_.availPhys), 0x34D399u);
    drawStat(150.f, Tr(L"System cache"), FormatMemoryBytes(snapshot_.systemCache), 0x93C5FDu);

    // 3. Action Buttons
    auto drawActionBtn = [&](const wchar_t* id, float top, uint32_t fillHex, uint32_t hoverHex, uint32_t strokeHex, const wchar_t* glyph,
                             const wchar_t* title, const wchar_t* sub) {
        const D2D1_RECT_F rc = D2D1::RectF(18.f, top, kPanelW - 18.f, top + 58.f);
        const bool hov = (hoverId_ == id) && !isCleaning;
        const bool prs = (pressedId_ == id) && !isCleaning;
        const float a = isCleaning ? 0.45f : (prs ? 0.65f : (hov ? 0.72f : 0.56f));
        c.Fill(rc, 14.f, Rgba(hov ? hoverHex : fillHex, a));
        c.Stroke(rc, 14.f, Rgba(strokeHex, isCleaning ? 0.35f : 0.85f), 1.15f);
        const float cx = rc.left + 26.f;
        const float cy = (rc.top + rc.bottom) * 0.5f;
        c.Circle(cx, cy, 14.f, Rgba(0xFFFFFFu, 0.16f));
        c.Glyph(glyph, D2D1::RectF(cx - 12.f, cy - 12.f, cx + 12.f, cy + 12.f), 14.f, Rgba(0xFFFFFFu, isCleaning ? 0.6f : 0.98f));
        c.Text(title, D2D1::RectF(rc.left + 48.f, rc.top + 8.f, rc.right - 12.f, rc.top + 30.f), 13.5f, Rgba(0xFFFFFFu, isCleaning ? 0.7f : 0.98f),
               DWRITE_FONT_WEIGHT_SEMI_BOLD);
        c.Text(sub, D2D1::RectF(rc.left + 48.f, rc.top + 31.f, rc.right - 12.f, rc.bottom - 7.f), 11.f, Rgba(0xE2E8F0u, isCleaning ? 0.55f : 0.90f),
               DWRITE_FONT_WEIGHT_NORMAL);
        if (!isCleaning)
            hits_.push_back({rc, id});
    };

    drawActionBtn(L"clean-smart", 210.f, 0x059669u, 0x10B981u, 0x34D399u, L"\uE945",
                  isCleaning ? Tr(L"Cleaning memory...") : Tr(L"One-click Smart Clean"),
                  Tr(L"Trim inactive apps · protect foreground & whitelist"));
    drawActionBtn(L"clean-deep", 276.f, 0x1E293Bu, 0x312E81u, 0x818CF8u, L"\uEA38", Tr(L"Deep Memory Release"),
                  Tr(L"Flush modified pages · purge standby & file cache"));

    // 4. Status Banner
    const D2D1_RECT_F bannerRc = D2D1::RectF(18.f, 344.f, kPanelW - 18.f, 376.f);
    c.Fill(bannerRc, 10.f, Rgba(0x0F172Au, 0.48f));
    const std::wstring bannerTxt = hasResult_ ? lastResult_.summaryText : Tr(L"Click above to free memory or enable background guard below");
    const D2D1_COLOR_F bannerCol = hasResult_ ? (isAdmin_ ? Rgba(0x6EE7B7u, 0.96f) : Rgba(0xFBBF24u, 0.96f)) : inkMuted;
    c.Text(bannerTxt, D2D1::RectF(bannerRc.left + 10.f, bannerRc.top + 2.f, bannerRc.right - 10.f, bannerRc.bottom - 2.f), 11.f, bannerCol,
           DWRITE_FONT_WEIGHT_NORMAL, 0, true);

    // 5. Quick Settings Card
    const D2D1_RECT_F setRc = D2D1::RectF(18.f, 386.f, kPanelW - 18.f, 488.f);
    c.Fill(setRc, 16.f, subBg);
    c.Stroke(setRc, 16.f, subBorder, 1.0f);

    // Row 1: Auto Guard + Threshold Stepper
    c.Text(Tr(L"Auto memory guard"), D2D1::RectF(32.f, 394.f, 185.f, 418.f), 12.5f, inkPrimary);
    auto miniBtn = [&](const wchar_t* id, D2D1_RECT_F r, const wchar_t* label) {
        c.Fill(r, 6.f, Rgba(hoverId_ == id ? 0x334155u : 0x1E293Bu, 0.9f));
        c.Text(label, r, 12.f, inkPrimary, DWRITE_FONT_WEIGHT_BOLD, 1);
        hits_.push_back({r, id});
    };
    miniBtn(L"thresh-minus", D2D1::RectF(204.f, 395.f, 230.f, 417.f), L"-");
    wchar_t thBuf[16]{};
    swprintf_s(thBuf, L"%d%%", config_.thresholdPercent);
    c.Text(thBuf, D2D1::RectF(232.f, 395.f, 276.f, 417.f), 12.5f, Rgba(0x34D399u, 0.98f), DWRITE_FONT_WEIGHT_SEMI_BOLD, 1);
    miniBtn(L"thresh-plus", D2D1::RectF(278.f, 395.f, 304.f, 417.f), L"+");

    const D2D1_RECT_F togAutoRc = D2D1::RectF(346.f, 396.f, 388.f, 417.f);
    DrawToggle(c, togAutoRc, config_.autoCleanEnabled, hoverId_ == L"toggle-auto");
    hits_.push_back({togAutoRc, L"toggle-auto"});

    // Row 2: Periodic Cycle
    c.Text(Tr(L"Periodic clean"), D2D1::RectF(32.f, 426.f, 240.f, 450.f), 12.5f, inkPrimary);
    const D2D1_RECT_F intRc = D2D1::RectF(274.f, 426.f, 388.f, 450.f);
    const std::wstring intText = (config_.intervalMinutes == 0) ? Tr(L"Threshold only") : TrFormat(L"Every %d min", config_.intervalMinutes);
    c.Fill(intRc, 8.f, Rgba(hoverId_ == L"cycle-interval" ? 0x334155u : 0x1E293Bu, 0.9f));
    c.Text(intText, intRc, 11.5f, Rgba(0x93C5FDu, 0.98f), DWRITE_FONT_WEIGHT_SEMI_BOLD, 1);
    hits_.push_back({intRc, L"cycle-interval"});

    // Row 3: Game Guard
    c.Text(Tr(L"Pause in fullscreen / game"), D2D1::RectF(32.f, 457.f, 330.f, 481.f), 12.5f, inkPrimary);
    const D2D1_RECT_F togGameRc = D2D1::RectF(346.f, 458.f, 388.f, 479.f);
    DrawToggle(c, togGameRc, config_.pauseInGame, hoverId_ == L"toggle-game");
    hits_.push_back({togGameRc, L"toggle-game"});

    // 6. Top App Memory Card (when visible)
    const D2D1_RECT_F appsRc = D2D1::RectF(18.f, 496.f, kPanelW - 18.f, 626.f);
    c.Fill(appsRc, 16.f, subBg);
    c.Stroke(appsRc, 16.f, subBorder, 1.0f);
    c.Text(Tr(L"Top apps by private RAM"), D2D1::RectF(32.f, 501.f, 260.f, 519.f), 11.5f, inkMuted, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    c.Text(std::wstring(Tr(L"Compression")) + L": " + FormatMemoryBytes(appSnapshot_.compressionBytes), D2D1::RectF(230.f, 501.f, kPanelW - 30.f, 519.f), 10.5f,
           Rgba(0x93C5FDu, 0.90f), DWRITE_FONT_WEIGHT_NORMAL, 2);
    const size_t showN = (std::min)(appSnapshot_.apps.size(), size_t(4));
    for (size_t i = 0; i < showN; ++i) {
        const auto& app = appSnapshot_.apps[i];
        const float ry = 522.f + static_cast<float>(i) * 24.5f;
        const std::wstring nameTxt = app.processCount > 1 ? (app.appName + L" ×" + std::to_wstring(app.processCount)) : app.appName;
        c.Text(nameTxt, D2D1::RectF(32.f, ry, 212.f, ry + 22.f), 12.f, app.isFrozen ? Rgba(0xBAE6FDu, 0.98f) : inkPrimary);
        c.Text(FormatMemoryBytes(app.privateWorkingSetBytes), D2D1::RectF(214.f, ry, 326.f, ry + 22.f), 11.5f, Rgba(0x34D399u, 0.96f),
               DWRITE_FONT_WEIGHT_SEMI_BOLD, 2);
        const std::wstring fid = L"app-freeze:" + std::to_wstring(i);
        const D2D1_RECT_F fRc = D2D1::RectF(336.f, ry + 1.f, kPanelW - 30.f, ry + 21.f);
        if (app.canFreeze || app.isFrozen) {
            c.Fill(fRc, 7.f, app.isFrozen ? Rgba(0x0284C7u, 0.80f) : Rgba(hoverId_ == fid ? 0x334155u : 0x1E293Bu, 0.85f));
            c.Text(app.isFrozen ? Tr(L"Thaw") : Tr(L"Freeze"), fRc, 10.5f, app.isFrozen ? Rgba(0xFFFFFFu, 0.98f) : Rgba(0xBAE6FDu, 0.95f),
                   DWRITE_FONT_WEIGHT_SEMI_BOLD, 1);
            hits_.push_back({fRc, fid});
        }
    }

    // 7. Footer
    const D2D1_RECT_F footRc = D2D1::RectF(18.f, 632.f, kPanelW - 18.f, 656.f);
    c.Fill(footRc, 10.f, Rgba(hoverId_ == L"open-settings" ? 0x334155u : 0x1E293Bu, 0.55f));
    c.Text(Tr(L"All parameters, whitelist & hotkeys →"), footRc, 11.5f, inkMuted, DWRITE_FONT_WEIGHT_MEDIUM, 1);
    hits_.push_back({footRc, L"open-settings"});
}

std::wstring MemoryCleanerPanel::HitAt(POINT pt) const
{
    const float s = std::max(0.5f, surface_.Scale());
    const float x = static_cast<float>(pt.x) / s;
    const float y = static_cast<float>(pt.y) / s;
    for (const Hit& h : hits_) {
        if (x >= h.rect.left && x < h.rect.right && y >= h.rect.top && y < h.rect.bottom)
            return h.id;
    }
    return {};
}

void MemoryCleanerPanel::ActivateHit(const std::wstring& id)
{
    if (id == L"close") {
        Close();
        return;
    }
    if (id == L"settings" || id == L"open-settings") {
        Close();
        if (onOpenSettings)
            onOpenSettings();
        return;
    }
    if (id == L"clean-smart") {
        TriggerCleanAsync(MemoryCleanMode::Smart, true);
        return;
    }
    if (id == L"clean-deep") {
        TriggerCleanAsync(MemoryCleanMode::Deep, true);
        return;
    }
    if (id == L"toggle-auto") {
        config_.autoCleanEnabled = !config_.autoCleanEnabled;
        EmitConfigEdited();
        return;
    }
    if (id == L"thresh-minus") {
        config_.thresholdPercent = std::max(50, config_.thresholdPercent - 5);
        EmitConfigEdited();
        return;
    }
    if (id == L"thresh-plus") {
        config_.thresholdPercent = std::min(95, config_.thresholdPercent + 5);
        EmitConfigEdited();
        return;
    }
    if (id == L"cycle-interval") {
        static constexpr int kCycles[] = {0, 10, 15, 30, 60};
        int nextIdx = 0;
        for (int i = 0; i < 5; ++i) {
            if (config_.intervalMinutes == kCycles[i]) {
                nextIdx = (i + 1) % 5;
                break;
            }
        }
        config_.intervalMinutes = kCycles[nextIdx];
        EmitConfigEdited();
        return;
    }
    if (id == L"toggle-game") {
        config_.pauseInGame = !config_.pauseInGame;
        EmitConfigEdited();
        return;
    }
    if (id.starts_with(L"app-freeze:")) {
        const size_t idx = static_cast<size_t>(_wtoi(id.substr(11).c_str()));
        if (idx < appSnapshot_.apps.size() && onToggleAppFreeze) {
            const auto& app = appSnapshot_.apps[idx];
            if (app.canFreeze || app.isFrozen) {
                onToggleAppFreeze(app.primaryPid, app.primaryHwnd, app.isFrozen);
                RefreshSnapshotAndGameState(false);
            }
        }
        return;
    }
}

bool MemoryCleanerPanel::Message(UINT m, WPARAM w, LPARAM l, LRESULT& result)
{
    result = 0;
    const POINT pt{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
    switch (m) {
    case WM_ACTIVATE:
        if (LOWORD(w) == WA_INACTIVE && !dragging_ && Visible() && (GetTickCount64() - openedTick_) >= 250ULL)
            Close();
        return false;
    case WM_TIMER:
        if (w == kUiRefreshTimer) {
            RefreshSnapshotAndGameState(config_.pauseInGame);
            return true;
        }
        if (w == kAnimTimer) {
            const float target = static_cast<float>(snapshot_.loadPercent);
            const float diff = target - animatedPercent_;
            if (std::fabs(diff) <= 0.4f) {
                animatedPercent_ = target;
                animTimerActive_ = false;
                if (surface_.Hwnd())
                    KillTimer(surface_.Hwnd(), kAnimTimer);
            } else {
                animatedPercent_ += diff * 0.25f;
            }
            surface_.Invalidate();
            return true;
        }
        return false;
    case WM_MOUSEMOVE:
        if (dragging_) {
            POINT cur{};
            GetCursorPos(&cur);
            const int dx = cur.x - dragCursorStart_.x;
            const int dy = cur.y - dragCursorStart_.y;
            const int wPx = dragRectStart_.right - dragRectStart_.left;
            const int hPx = dragRectStart_.bottom - dragRectStart_.top;
            surface_.Move(RECT{dragRectStart_.left + dx, dragRectStart_.top + dy, dragRectStart_.left + dx + wPx, dragRectStart_.top + dy + hPx});
            return true;
        }
        if (!tracking_) {
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, surface_.Hwnd(), 0};
            tracking_ = TrackMouseEvent(&tme) != FALSE;
        }
        if (const std::wstring h = HitAt(pt); h != hoverId_) {
            hoverId_ = h;
            surface_.Invalidate();
        }
        return true;
    case WM_MOUSELEAVE:
        tracking_ = false;
        hoverId_.clear();
        if (!dragging_)
            pressedId_.clear();
        surface_.Invalidate();
        return true;
    case WM_LBUTTONDOWN: {
        const std::wstring h = HitAt(pt);
        pressedId_ = h;
        if (!h.empty()) {
            const float s = std::max(0.5f, surface_.Scale());
            surface_.Ripple(static_cast<float>(pt.x) / s, static_cast<float>(pt.y) / s);
            surface_.Invalidate();
        } else {
            dragging_ = true;
            GetCursorPos(&dragCursorStart_);
            dragRectStart_ = surface_.Rect();
            SetCapture(surface_.Hwnd());
        }
        return true;
    }
    case WM_LBUTTONUP: {
        if (dragging_) {
            dragging_ = false;
            if (GetCapture() == surface_.Hwnd())
                ReleaseCapture();
            return true;
        }
        const std::wstring h = HitAt(pt);
        const bool match = !h.empty() && h == pressedId_;
        pressedId_.clear();
        surface_.Invalidate();
        if (match)
            ActivateHit(h);
        return true;
    }
    case WM_CAPTURECHANGED:
        dragging_ = false;
        return false;
    case WM_KEYDOWN:
        if (w == VK_ESCAPE) {
            Close();
            return true;
        }
        return false;
    default: break;
    }
    return false;
}

} // namespace atrium
