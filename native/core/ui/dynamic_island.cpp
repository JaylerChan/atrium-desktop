#include "ui/dynamic_island.h"

#include "clock.h"
#include "localization.h"
#include "log.h"
#include "render/genie_mesh.h"
#include "shell/displays.h"
#include "shell/games.h"
#include "shell/ole_drag.h"
#include "ui/notifications.h"
#include "ui/popup_theme.h"
#include "ui/quad_sampling.h"

#include <dwmapi.h>
#include <ole2.h>
#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace atrium {

namespace {

constexpr UINT_PTR kBannerTimer = 0x6201;
constexpr UINT_PTR kHoverTimer = 0x6202;
constexpr UINT_PTR kLeaveTimer = 0x6203;
constexpr UINT_PTR kGuardTimer = 0x6204;
constexpr UINT_PTR kMemRefreshTimer = 0x6205;
constexpr UINT kMsgGenieSettle = WM_APP + 0x71;

constexpr UINT kHoverDelayMs = 260;
constexpr UINT kLeaveDelayMs = 420;
constexpr UINT kGuardMs = 1500;
constexpr UINT kMemRefreshMs = 2500;

double NowQpcMs()
{
    static const double freqInvMs = [] {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        return f.QuadPart > 0 ? (1000.0 / double(f.QuadPart)) : 1.0;
    }();
    LARGE_INTEGER c{};
    QueryPerformanceCounter(&c);
    return double(c.QuadPart) * freqInvMs;
}

bool ComputeHeckbertQuadMatrix(const std::array<D2D1_POINT_2F, 4>& quad, float srcW, float srcH, D2D1_MATRIX_4X4_F& out)
{
    if (srcW <= 0.f || srcH <= 0.f)
        return false;
    const float x0 = quad[0].x, y0 = quad[0].y;
    const float x1 = quad[1].x, y1 = quad[1].y;
    const float x2 = quad[2].x, y2 = quad[2].y;
    const float x3 = quad[3].x, y3 = quad[3].y;

    const float dx1 = x1 - x2, dx2 = x3 - x2, dx3 = x0 - x1 + x2 - x3;
    const float dy1 = y1 - y2, dy2 = y3 - y2, dy3 = y0 - y1 + y2 - y3;
    const float denom = dx1 * dy2 - dx2 * dy1;
    if (std::fabs(denom) < 1e-5f)
        return false;

    const float g = (dx3 * dy2 - dx2 * dy3) / denom;
    const float h = (dx1 * dy3 - dx3 * dy1) / denom;
    if (1.f + g <= 0.05f || 1.f + h <= 0.05f || 1.f + g + h <= 0.05f)
        return false;

    const float a = x1 - x0 + g * x1;
    const float bx = x3 - x0 + h * x3;
    const float d = y1 - y0 + g * y1;
    const float e = y3 - y0 + h * y3;
    out = D2D1::Matrix4x4F(
        a / srcW,  d / srcW,  0.f, g / srcW,
        bx / srcH, e / srcH,  0.f, h / srcH,
        0.f,       0.f,       1.f, 0.f,
        x0,        y0,        0.f, 1.f);
    return true;
}

bool PointIn(const D2D1_RECT_F& r, float x, float y) { return x >= r.left && x < r.right && y >= r.top && y < r.bottom; }

D2D1_COLOR_F Rgba(uint32_t rgb, float a) { return D2D1::ColorF(rgb, a); }

std::wstring FormatSizeBytes(int64_t bytes)
{
    if (bytes < 1024)
        return std::to_wstring(bytes) + L" B";
    if (bytes < 1024 * 1024)
        return std::to_wstring((bytes + 512) / 1024) + L" KB";
    wchar_t buf[32]{};
    swprintf_s(buf, L"%.1f MB", double(bytes) / (1024.0 * 1024.0));
    return buf;
}

struct IslandDropTarget : winrt::implements<IslandDropTarget, IDropTarget> {
    DynamicIsland* island = nullptr;
    bool acceptFiles = false;
    explicit IslandDropTarget(DynamicIsland* owner) : island(owner) {}

    HRESULT __stdcall DragEnter(IDataObject* data, DWORD, POINTL, DWORD* effect) override
    {
        FORMATETC fe{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        acceptFiles = data && data->QueryGetData(&fe) == S_OK;
        if (effect)
            *effect = acceptFiles ? DROPEFFECT_LINK : DROPEFFECT_NONE;
        if (acceptFiles && island)
            island->OnOleDragHover(true);
        return S_OK;
    }

    HRESULT __stdcall DragOver(DWORD, POINTL, DWORD* effect) override
    {
        if (effect)
            *effect = acceptFiles ? DROPEFFECT_LINK : DROPEFFECT_NONE;
        return S_OK;
    }

    HRESULT __stdcall DragLeave() override
    {
        if (island)
            island->OnOleDragHover(false);
        acceptFiles = false;
        return S_OK;
    }

    HRESULT __stdcall Drop(IDataObject* data, DWORD, POINTL, DWORD* effect) override
    {
        if (effect)
            *effect = DROPEFFECT_NONE;
        if (island)
            island->OnOleDragHover(false);
        if (!acceptFiles || !data)
            return S_OK;
        FORMATETC fe{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        STGMEDIUM med{};
        if (SUCCEEDED(data->GetData(&fe, &med)) && med.tymed == TYMED_HGLOBAL && med.hGlobal) {
            const auto drop = static_cast<HDROP>(med.hGlobal);
            const UINT count = DragQueryFileW(drop, 0xFFFFFFFFu, nullptr, 0);
            std::vector<std::wstring> paths;
            for (UINT i = 0; i < count && i < 64; ++i) {
                const UINT len = DragQueryFileW(drop, i, nullptr, 0);
                if (len == 0 || len > 4096)
                    continue;
                std::wstring p(size_t(len) + 1, L'\0');
                DragQueryFileW(drop, i, p.data(), len + 1);
                p.resize(len);
                if (!p.empty())
                    paths.push_back(std::move(p));
            }
            ReleaseStgMedium(&med);
            if (!paths.empty() && island) {
                if (effect)
                    *effect = DROPEFFECT_LINK;
                island->OnOleDropPaths(paths);
            }
        }
        acceptFiles = false;
        return S_OK;
    }
};

} // namespace

DynamicIsland::DynamicIsland(HINSTANCE instance) : surface_(instance, L"Atrium Dynamic Island", false, 8.f)
{
    surface_.SetGlassless(true);
    surface_.paint = [this](Canvas& c) { Paint(c); };
    surface_.message = [this](UINT m, WPARAM w, LPARAM l, LRESULT& r) { return Message(m, w, l, r); };
    surface_.onDismiss = [this] {
        if (mode_ != Mode::Collapsed)
            SetMode(Mode::Collapsed);
    };
}

DynamicIsland::~DynamicIsland() { Shutdown(); }

void DynamicIsland::Shutdown()
{
    if (shutdown_)
        return;
    shutdown_ = true;
    if (surface_.Hwnd()) {
        KillTimer(surface_.Hwnd(), kBannerTimer);
        KillTimer(surface_.Hwnd(), kHoverTimer);
        KillTimer(surface_.Hwnd(), kLeaveTimer);
        KillTimer(surface_.Hwnd(), kGuardTimer);
        KillTimer(surface_.Hwnd(), kMemRefreshTimer);
        if (dropRegistered_) {
            RevokeDragDrop(surface_.Hwnd());
            dropRegistered_ = false;
        }
    }
    dropTarget_ = nullptr;
    genie_.active = false;
    genie_.bannerNotice.reset();
    genieBitmap_ = nullptr;
    genieBitmapCtx_ = nullptr;
    if (oleReady_) {
        OleUninitialize();
        oleReady_ = false;
    }
    surface_.Hide(false);
}

void DynamicIsland::EnsureDropRegistered()
{
    if (dropRegistered_ || !surface_.Hwnd())
        return;
    if (!oleReady_)
        oleReady_ = SUCCEEDED(OleInitialize(nullptr));
    if (!oleReady_)
        return;
    if (!dropTarget_)
        dropTarget_ = winrt::make<IslandDropTarget>(this);
    if (SUCCEEDED(RegisterDragDrop(surface_.Hwnd(), dropTarget_.get())))
        dropRegistered_ = true;
}

void DynamicIsland::OnOleDragHover(bool entering)
{
    if (dropHover_ == entering)
        return;
    dropHover_ = entering;
    oleDragOver_ = entering;
    // A file dragged over the island behaves like a plain mouse hover: use the same
    // delayed hover-expand path instead of an abrupt jump to the shelf tab.
    if (entering) {
        KillTimer(surface_.Hwnd(), kHoverTimer);
        if (enabled_ && hoverExpand_ && mode_ == Mode::Collapsed && !genie_.active && !hoverReentryRequired_)
            SetTimer(surface_.Hwnd(), kHoverTimer, kHoverDelayMs, nullptr);
    } else {
        KillTimer(surface_.Hwnd(), kHoverTimer);
    }
    if (surface_.Visible())
        surface_.Invalidate();
}

void DynamicIsland::OnOleDropPaths(const std::vector<std::wstring>& paths)
{
    if (paths.empty())
        return;
    if (fileShelfEnabled_ && onShelfDropPaths) {
        onShelfDropPaths(paths);
        tab_ = Tab::Shelf;
        SetMode(Mode::Expanded);
    }
}

void DynamicIsland::Apply(const Settings& s)
{
    if (shutdown_)
        return;
    enabled_ = s.islandEnabled;
    embedMenuBar_ = s.islandEmbedMenuBar;
    hoverExpand_ = s.islandHoverExpand;
    genieEffect_ = s.islandGenieEffect;
    genieSpeed_ = s.genieSpeed;
    const int nextFont = std::clamp(s.islandFontSize, 11, 20);
    if (fontSize_ != nextFont) {
        fontSize_ = nextFont;
        genie_.dirty = true;
    }
    previewSeconds_ = std::clamp(s.islandPreviewSeconds, 2, 15);
    if (!genieEffect_ && genie_.active) {
        genie_.active = false;
        genie_.bannerNotice.reset();
    }
    hideBody_ = s.notifyHideBody;
    notifyFullscreen_ = s.notifyFullscreen;
    translateEnabled_ = s.islandTranslateEnabled;
    translateBackend_ = s.islandTranslateCli;
    clipboardEnabled_ = s.islandClipboardEnabled;
    screenshotEnabled_ = s.islandScreenshotEnabled;
    fileShelfEnabled_ = s.islandFileShelfEnabled;
    agentEnabled_ = s.islandAgentEnabled;
    mailEnabled_ = s.islandMailEnabled;
    memCleanEnabled_ = s.memCleanEnabled;
    offWorkTime_ = s.islandOffWorkTime;
    screenshotHotkey_ = s.cwScreenshotHotkey.empty() ? L"Alt+Shift+A" : s.cwScreenshotHotkey;
    surface_.SetPrivate(hideBody_);

    if (!enabled_) {
        KillTimer(surface_.Hwnd(), kBannerTimer);
        KillTimer(surface_.Hwnd(), kHoverTimer);
        KillTimer(surface_.Hwnd(), kLeaveTimer);
        KillTimer(surface_.Hwnd(), kGuardTimer);
        KillTimer(surface_.Hwnd(), kMemRefreshTimer);
        genie_.active = false;
        genie_.bannerNotice.reset();
        mode_ = Mode::Collapsed;
        surface_.Hide(false);
        if (onPlacementChanged)
            onPlacementChanged();
        return;
    }

    UpdatePlacementAndShow(true);
    SetTimer(surface_.Hwnd(), kGuardTimer, kGuardMs, nullptr);
}

void DynamicIsland::SyncPlacement()
{
    if (enabled_ && !shutdown_)
        UpdatePlacementAndShow(true);
}

void DynamicIsland::RefreshDisplays()
{
    if (enabled_ && !shutdown_)
        UpdatePlacementAndShow(true);
}

void DynamicIsland::ReloadLanguage()
{
    if (enabled_ && surface_.Visible())
        surface_.Invalidate();
}

void DynamicIsland::ToggleExpand()
{
    if (enabled_ && !shutdown_)
        SetMode(mode_ == Mode::Expanded ? Mode::Collapsed : Mode::Expanded);
}

void DynamicIsland::SetWarmStatus(bool warmReady)
{
    warmReady_ = warmReady;
    if (enabled_ && surface_.Visible())
        surface_.Invalidate();
}

void DynamicIsland::SetMedia(const MediaSnapshot& snapshot)
{
    media_ = snapshot;
    if (!media_.artwork)
        surface_.ForgetImage(L"island-art");
    if (enabled_ && surface_.Visible()) {
        if (mode_ == Mode::Collapsed)
            UpdatePlacementAndShow(true);
        else
            surface_.Invalidate();
    }
}

void DynamicIsland::SetWallpaperBgm(const WallpaperBgmState& state)
{
    if (wallpaperBgm_ == state)
        return;
    wallpaperBgm_ = state;
    if (enabled_ && surface_.Visible()) {
        if (mode_ == Mode::Collapsed)
            UpdatePlacementAndShow(true);
        else
            surface_.Invalidate();
    }
}

void DynamicIsland::SetClipboardCount(int count)
{
    clipboardCount_ = count;
    if (enabled_ && surface_.Visible() && mode_ == Mode::Expanded && tab_ == Tab::Tools)
        surface_.Invalidate();
}

void DynamicIsland::SetProductivityState(int openTodos, const std::wstring& activeTimerLabel)
{
    const bool timerChanged = (activeTimerLabel_.empty() != activeTimerLabel.empty()) || activeTimerLabel_ != activeTimerLabel;
    openTodos_ = openTodos;
    activeTimerLabel_ = activeTimerLabel;
    if (enabled_ && surface_.Visible()) {
        if (mode_ == Mode::Collapsed && timerChanged)
            UpdatePlacementAndShow(true);
        else if (mode_ == Mode::Expanded && tab_ == Tab::Tools)
            surface_.Invalidate();
    }
}

void DynamicIsland::SetShelfItems(std::vector<ShelfItem> items)
{
    shelfItems_ = std::move(items);
    if (enabled_ && surface_.Visible() && mode_ == Mode::Expanded && tab_ == Tab::Shelf)
        surface_.Invalidate();
}

void DynamicIsland::SetAgentsState(std::vector<AgentSession> sessions, std::vector<AgentApproval> approvals)
{
    const bool hadApprovals = !agentApprovals_.empty() || !quickDropApprovals_.empty();
    agentSessions_ = std::move(sessions);
    agentApprovals_ = std::move(approvals);

    if (!enabled_)
        return;
    const bool hasApprovals = !agentApprovals_.empty() || !quickDropApprovals_.empty();
    if (hasApprovals && (!hadApprovals || mode_ == Mode::Collapsed)) {
        SetMode(Mode::Banner);
    } else if (!hasApprovals && hadApprovals && mode_ == Mode::Banner && !bannerNotice_) {
        SetMode(Mode::Collapsed);
    } else if (surface_.Visible()) {
        surface_.Invalidate();
    }
}

void DynamicIsland::SetQuickDropApprovals(std::vector<QuickDropApproval> approvals)
{
    const bool hadApprovals = !agentApprovals_.empty() || !quickDropApprovals_.empty();
    quickDropApprovals_ = std::move(approvals);

    if (!enabled_)
        return;
    const bool hasApprovals = !agentApprovals_.empty() || !quickDropApprovals_.empty();
    if (hasApprovals && (!hadApprovals || mode_ == Mode::Collapsed)) {
        SetMode(Mode::Banner);
    } else if (!hasApprovals && hadApprovals && mode_ == Mode::Banner && !bannerNotice_) {
        SetMode(Mode::Collapsed);
    } else if (surface_.Visible()) {
        surface_.Invalidate();
    }
}

void DynamicIsland::SetMailMessages(std::vector<MailMessage> messages, int unreadCount)
{
    mailMessages_ = std::move(messages);
    mailUnread_ = unreadCount;
    if (enabled_ && surface_.Visible()) {
        if (mode_ == Mode::Collapsed)
            UpdatePlacementAndShow(true);
        else
            surface_.Invalidate();
    }
}

int DynamicIsland::UnreadCount() const
{
    return int(std::ranges::count_if(notices_, &Notice::unread));
}

bool DynamicIsland::FullscreenBlocks(bool forBanner) const
{
    HMONITOR mon = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    if (!mon)
        return false;
    if (GameInFront(mon))
        return true;
    if (forBanner && notifyFullscreen_)
        return false;
    return FullScreenInFront(mon);
}

void DynamicIsland::ComputeLayoutSize(Mode mode, float barHDip, bool embedded, float& outWDip, float& outHDip) const
{
    const float ls = LayoutScale();
    if (mode == Mode::Collapsed) {
        const bool wpRich = !media_.active && wallpaperBgm_.active && wallpaperBgm_.playing && wallpaperBgm_.showInIsland;
        const bool rich = media_.active || wpRich || UnreadCount() > 0 || mailUnread_ > 0 || !agentApprovals_.empty() || !quickDropApprovals_.empty() ||
                          !activeTimerLabel_.empty();
        const float k = embedded ? std::clamp(barHDip / 24.f, 0.9f, 1.8f) : 1.0f;
        outWDip = (rich ? 256.f : 188.f) * std::min(k, 1.35f);
        outHDip = embedded ? std::max(18.f, barHDip - 4.f) : 30.f;
    } else if (mode == Mode::Banner) {
        const bool approvalMode = !agentApprovals_.empty() || !quickDropApprovals_.empty();
        outWDip = (approvalMode ? 430.f : 388.f) * ls;
        outHDip = (approvalMode ? 112.f : 74.f) * ls;
    } else {
        outWDip = 508.f * ls;
        outHDip = 338.f * ls;
    }
}

double DynamicIsland::GenieDurationMs() const
{
    if (genieSpeed_ == L"fastest")
        return 190.0;
    if (genieSpeed_ == L"fast")
        return 260.0;
    if (genieSpeed_ == L"slow")
        return 460.0;
    return 340.0;
}

float DynamicIsland::CurrentGenieT(double nowMs) const
{
    if (!genie_.active || genie_.durationMs <= 1.0)
        return 0.f;
    const float u = std::clamp(float((nowMs - genie_.startMs) / genie_.durationMs), 0.f, 1.f);
    return std::lerp(genie_.startT, genie_.endT, u);
}

void DynamicIsland::StartGenieTransition(Mode fromMode, Mode toMode)
{
    const bool toOpen = (fromMode == Mode::Collapsed) && (toMode == Mode::Expanded || toMode == Mode::Banner);
    const bool toClose = (fromMode == Mode::Expanded || fromMode == Mode::Banner) && (toMode == Mode::Collapsed);
    if (!genieEffect_ || (!toOpen && !toClose)) {
        genie_.active = false;
        genie_.bannerNotice.reset();
        return;
    }

    const Mode panelMode = toOpen ? toMode : fromMode;
    const double nowMs = NowQpcMs();
    float startT = toOpen ? 1.f : 0.f;
    if (genie_.active && genie_.panelMode == panelMode)
        startT = CurrentGenieT(nowMs);
    const float endT = toOpen ? 0.f : 1.f;
    const float span = std::abs(endT - startT);

    float pillW = 188.f, pillH = 22.f;
    ComputeLayoutSize(Mode::Collapsed, lastBarHDip_, embeddedActive_, pillW, pillH);
    float panelW = 508.f, panelH = 338.f;
    ComputeLayoutSize(panelMode, lastBarHDip_, embeddedActive_, panelW, panelH);

    genie_.active = span > 0.002f;
    genie_.dirty = true;
    genie_.panelMode = panelMode;
    genie_.startT = startT;
    genie_.endT = endT;
    genie_.startMs = nowMs;
    genie_.durationMs = std::max(70.0, GenieDurationMs() * double(span));
    genie_.wDip = panelW;
    genie_.hDip = panelH;
    genie_.pillWDip = pillW;
    if (toClose && fromMode == Mode::Banner && bannerNotice_)
        genie_.bannerNotice = bannerNotice_;
    else if (toOpen)
        genie_.bannerNotice.reset();
}

void DynamicIsland::SetMode(Mode mode)
{
    if (mode_ == mode) {
        if (mode == Mode::Banner) {
            if (genie_.active)
                genie_.dirty = true;
            UpdatePlacementAndShow(true);
        }
        return;
    }
    const Mode prevMode = mode_;
    mode_ = mode;
    hoverId_.clear();
    pressedId_.clear();
    dragCandidateId_.clear();
    if (mode == Mode::Collapsed)
        shelfSending_ = false;
    KillTimer(surface_.Hwnd(), kHoverTimer);
    KillTimer(surface_.Hwnd(), kLeaveTimer);
    if (mode == Mode::Collapsed) {
        POINT cur{};
        hoverReentryRequired_ = GetCursorPos(&cur) && PtInRect(&lastCollapsedRect_, cur);
    } else {
        hoverReentryRequired_ = false;
    }
    if (mode == Mode::Expanded && !agentApprovals_.empty())
        tab_ = Tab::Agents;
    else if (mode == Mode::Expanded && tab_ == Tab::Messages && UnreadCount() == 0 && media_.active)
        tab_ = Tab::Media;
    StartGenieTransition(prevMode, mode);
    if (mode != Mode::Banner) {
        KillTimer(surface_.Hwnd(), kBannerTimer);
        bannerNotice_.reset();
    }
    UpdatePlacementAndShow(true);
    SyncMemoryTimer();
}

void DynamicIsland::SyncMemoryTimer()
{
    if (!surface_.Hwnd())
        return;
    const bool active = enabled_ && !shutdown_ && mode_ == Mode::Expanded && tab_ == Tab::Memory;
    if (active) {
        SetTimer(surface_.Hwnd(), kMemRefreshTimer, kMemRefreshMs, nullptr);
        if (memSnapshot_.apps.empty() || (GetTickCount64() - memLastRefreshMs_) >= 1500ULL)
            RefreshMemoryNow();
    } else {
        KillTimer(surface_.Hwnd(), kMemRefreshTimer);
    }
}

void DynamicIsland::RefreshMemoryNow()
{
    if (!onQueryAppMemory)
        return;
    memSnapshot_ = onQueryAppMemory(memSortByCommit_);
    memLastRefreshMs_ = GetTickCount64();
    if (enabled_ && surface_.Visible() && mode_ == Mode::Expanded && tab_ == Tab::Memory)
        surface_.Invalidate();
}

void DynamicIsland::CollapseImmediate()
{
    mode_ = Mode::Collapsed;
    genie_.active = false;
    genie_.bannerNotice.reset();
    bannerNotice_.reset();
    hoverId_.clear();
    pressedId_.clear();
    dragCandidateId_.clear();
    KillTimer(surface_.Hwnd(), kBannerTimer);
    KillTimer(surface_.Hwnd(), kHoverTimer);
    KillTimer(surface_.Hwnd(), kLeaveTimer);
    KillTimer(surface_.Hwnd(), kMemRefreshTimer);
    POINT cur{};
    hoverReentryRequired_ = GetCursorPos(&cur) && PtInRect(&lastCollapsedRect_, cur);
    UpdatePlacementAndShow(true);
    DwmFlush();
}

void DynamicIsland::UpdatePlacementAndShow(bool forceReposition)
{
    if (!enabled_ || shutdown_)
        return;

    const Mode layoutMode = genie_.active ? genie_.panelMode : mode_;
    const bool isBanner = layoutMode == Mode::Banner;
    if (FullscreenBlocks(isBanner)) {
        genie_.active = false;
        genie_.bannerNotice.reset();
        if (surface_.Visible()) {
            surface_.Hide(false);
            if (onPlacementChanged)
                onPlacementChanged();
        }
        return;
    }

    HMONITOR mon = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{sizeof(mi)};
    if (!GetMonitorInfoW(mon, &mi))
        return;
    scale_ = PopupScale(mi.rcMonitor);

    const RECT bar = menuBarRect ? menuBarRect() : RECT{};
    const bool barVisible = !IsRectEmpty(&bar);
    embeddedActive_ = embedMenuBar_ && barVisible;

    float barHDip = menuBarHeightDip ? menuBarHeightDip() : 24.f;
    if (barHDip < 18.f)
        barHDip = 24.f;
    lastBarHDip_ = barHDip;

    float pillWDip = 188.f, pillHDip = 22.f;
    ComputeLayoutSize(Mode::Collapsed, barHDip, embeddedActive_, pillWDip, pillHDip);
    const int pillWPx = int(std::lround(pillWDip * scale_));
    const int pillHPx = int(std::lround(pillHDip * scale_));
    const int cx = (mi.rcMonitor.left + mi.rcMonitor.right) / 2;
    const int pillLeft = cx - pillWPx / 2;
    int pillTop = mi.rcMonitor.top + int(std::lround(6.f * scale_));
    if (embeddedActive_) {
        pillTop = bar.top + std::max(0L, ((bar.bottom - bar.top) - pillHPx) / 2);
    } else if (barVisible) {
        pillTop = bar.bottom + int(std::lround(6.f * scale_));
    }
    lastCollapsedRect_ = RECT{pillLeft, pillTop, pillLeft + pillWPx, pillTop + pillHPx};

    float wDip = pillWDip, hDip = pillHDip;
    ComputeLayoutSize(layoutMode, barHDip, embeddedActive_, wDip, hDip);
    if (genie_.active) {
        genie_.pillWDip = pillWDip;
        if (std::abs(genie_.wDip - wDip) > 0.5f || std::abs(genie_.hDip - hDip) > 0.5f) {
            genie_.wDip = wDip;
            genie_.hDip = hDip;
            genie_.dirty = true;
        }
    }

    contentW_ = wDip;
    contentH_ = hDip;

    const int wPx = int(std::lround(wDip * scale_));
    const int hPx = int(std::lround(hDip * scale_));
    const int left = cx - wPx / 2;
    // Plan B: Banner/Expanded grow seamlessly downward from the top pill origin with zero gap.
    const int top = pillTop;

    const RECT rc{left, top, left + wPx, top + hPx};
    if (!surface_.Visible()) {
        surface_.Show(rc, false, POINT{cx, top}, false, true);
        EnsureDropRegistered();
    } else if (forceReposition) {
        surface_.Move(rc, false);
        surface_.RaiseTopmost();
        surface_.Invalidate();
        EnsureDropRegistered();
    } else {
        surface_.Invalidate();
    }
    if (onPlacementChanged)
        onPlacementChanged();
}

void DynamicIsland::PostNotice(const Notice& n, bool silent)
{
    if (!n.unread) {
        WithdrawNotice(n);
        return;
    }
    for (auto it = notices_.begin(); it != notices_.end(); ++it) {
        if ((n.id && it->id == n.id) ||
            (it->source == n.source && it->app == n.app && it->title == n.title && n.time - it->time < 120000 && it->pid == n.pid)) {
            notices_.erase(it);
            break;
        }
    }
    notices_.insert(notices_.begin(), n);
    if (notices_.size() > 30)
        notices_.resize(30);

    if (!enabled_)
        return;

    if (!silent && mode_ != Mode::Expanded && agentApprovals_.empty() && !FullscreenBlocks(true)) {
        bannerNotice_ = n;
        if (genie_.active)
            genie_.dirty = true;
        SetMode(Mode::Banner);
        SetTimer(surface_.Hwnd(), kBannerTimer, UINT(previewSeconds_) * 1000u, nullptr);
    } else {
        if (genie_.active)
            genie_.dirty = true;
        UpdatePlacementAndShow(mode_ == Mode::Collapsed);
    }
}

void DynamicIsland::WithdrawNotice(const Notice& n)
{
    const size_t before = notices_.size();
    std::erase_if(notices_, [&](Notice& existing) { return notification::WithdrawNotice(existing, n); });
    if (bannerNotice_ && notification::WithdrawNotice(*bannerNotice_, n)) {
        bannerNotice_.reset();
        if (mode_ == Mode::Banner && agentApprovals_.empty())
            SetMode(Mode::Collapsed);
    }
    if (enabled_ && before != notices_.size()) {
        if (genie_.active)
            genie_.dirty = true;
        UpdatePlacementAndShow(mode_ == Mode::Collapsed);
    }
}

std::wstring DynamicIsland::OffWorkStatusText() const
{
    int targetH = 18, targetM = 0;
    if (offWorkTime_.size() == 5 && offWorkTime_[2] == L':') {
        targetH = std::clamp(_wtoi(offWorkTime_.substr(0, 2).c_str()), 0, 23);
        targetM = std::clamp(_wtoi(offWorkTime_.substr(3, 2).c_str()), 0, 59);
    }
    SYSTEMTIME st{};
    GetLocalTime(&st);
    const int nowMin = int(st.wHour) * 60 + int(st.wMinute);
    const int targetMin = targetH * 60 + targetM;
    const int diff = targetMin - nowMin;
    if (diff <= 0)
        return Tr(L"Off work time reached");
    if (diff >= 60)
        return TrFormat(L"Off work in %dh %dm", diff / 60, diff % 60);
    return TrFormat(L"Off work in %dm", diff);
}

bool DynamicIsland::EnsureGenieBitmap(Canvas& c, int bw, int bh)
{
    ID2D1DeviceContext* d2d = c.D2D();
    if (!d2d || bw <= 0 || bh <= 0)
        return false;
    const bool needCreate = !genieBitmap_ || genieBitmapCtx_ != d2d || genieBitmapW_ != bw || genieBitmapH_ != bh;
    if (needCreate) {
        const D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_TARGET,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
            96.f, 96.f);
        winrt::com_ptr<ID2D1Bitmap1> bmp;
        if (FAILED(d2d->CreateBitmap(D2D1::SizeU(uint32_t(bw), uint32_t(bh)), nullptr, 0, &props, bmp.put())))
            return false;
        genieBitmap_ = std::move(bmp);
        genieBitmapCtx_ = d2d;
        genieBitmapW_ = bw;
        genieBitmapH_ = bh;
        genie_.dirty = true;
    }
    if (!genie_.dirty)
        return true;

    winrt::com_ptr<ID2D1Image> prevTarget;
    D2D1_MATRIX_3X2_F prevTransform{};
    d2d->GetTarget(prevTarget.put());
    d2d->GetTransform(&prevTransform);

    d2d->SetTarget(genieBitmap_.get());
    d2d->SetTransform(D2D1::Matrix3x2F::Identity());
    d2d->Clear(D2D1::ColorF(0, 0, 0, 0));

    auto savedHits = std::move(hits_);
    hits_.clear();
    if (genie_.panelMode == Mode::Banner)
        PaintBanner(c, genie_.wDip, genie_.hDip);
    else
        PaintExpanded(c, genie_.wDip, genie_.hDip);
    hits_ = std::move(savedHits);

    d2d->SetTarget(prevTarget.get());
    d2d->SetTransform(prevTransform);
    genie_.dirty = false;
    return true;
}

void DynamicIsland::PaintGenieTransition(Canvas& c, float t)
{
    const float opacity = 1.f - GenieSmoothStep(0.86f, 1.f, t);
    if (opacity <= 0.002f)
        return;

    const int bw = std::max(1, int(std::lround(genie_.wDip * c.scale)));
    const int bh = std::max(1, int(std::lround(genie_.hDip * c.scale)));
    if (!EnsureGenieBitmap(c, bw, bh))
        return;

    ID2D1DeviceContext* d2d = c.D2D();
    if (!d2d || !genieBitmap_)
        return;

    const float pillPx = std::clamp(genie_.pillWDip * c.scale, 40.f, float(bw));
    const LONG pillLeft = std::lround((float(bw) - pillPx) * 0.5f);
    const LONG pillRight = pillLeft + std::max(4L, std::lround(pillPx));

    GenieMeshInput in;
    in.fromRect = RECT{0, 0, bw, bh};
    in.toRect = RECT{pillLeft, -1, pillRight, 1};
    constexpr int kRows = kGenieGridRows;
    const detail::GenieRowSlices s = detail::ComputeGenieRows(in, t, kRows);
    if (!s.valid)
        return;

    const float fw = float(bw), fh = float(bh);
    const float hair = 0.5f * c.scale;
    for (int i = 0; i < kRows; ++i) {
        const size_t idx = static_cast<size_t>(i);
        const float p0 = s.a[idx], p1 = s.a[idx + 1] + hair;
        if (p1 - p0 < 0.55f * c.scale)
            continue;
        const float lo0 = s.lo[idx], hi0 = s.hi[idx];
        const float lo1 = s.lo[idx + 1], hi1 = s.hi[idx + 1];
        const float y0 = s.sign * p0, y1 = s.sign * p1;
        const float v0 = float(i) / float(kRows), v1 = float(i + 1) / float(kRows);
        const float s0 = s.sign > 0.f ? v0 : 1.f - v1;
        const float s1 = s.sign > 0.f ? v1 : 1.f - v0;
        const std::array<D2D1_POINT_2F, 4> quad = s.sign > 0.f
            ? std::array{D2D1::Point2F(lo0, y0), D2D1::Point2F(hi0, y0), D2D1::Point2F(hi1, y1), D2D1::Point2F(lo1, y1)}
            : std::array{D2D1::Point2F(lo1, y1), D2D1::Point2F(hi1, y1), D2D1::Point2F(hi0, y0), D2D1::Point2F(lo0, y0)};
        const D2D1_RECT_F src = D2D1::RectF(0.f, s0 * fh, fw, s1 * fh);
        const float sw = src.right - src.left, sh = src.bottom - src.top;
        D2D1_MATRIX_4X4_F m{};
        if (!ComputeHeckbertQuadMatrix(quad, sw, sh, m))
            continue;
        const D2D1_RECT_F dest = D2D1::RectF(0.f, 0.f, sw, sh);
        const D2D1_INTERPOLATION_MODE mode = NeedsMultiSampleQuad(sw, sh, quad.data()) ? D2D1_INTERPOLATION_MODE_MULTI_SAMPLE_LINEAR : D2D1_INTERPOLATION_MODE_LINEAR;
        d2d->DrawBitmap(genieBitmap_.get(), &dest, opacity, mode, &src, &m);
    }
}

void DynamicIsland::Paint(Canvas& c)
{
    hits_.clear();
    if (genie_.active) {
        const double nowMs = NowQpcMs();
        const float u = genie_.durationMs > 1.0 ? std::clamp(float((nowMs - genie_.startMs) / genie_.durationMs), 0.f, 1.f) : 1.f;
        const float t = std::lerp(genie_.startT, genie_.endT, u);
        if (u >= 1.f) {
            const bool collapsedEnd = genie_.endT >= 0.999f;
            genie_.active = false;
            genie_.bannerNotice.reset();
            if (collapsedEnd) {
                if (surface_.Hwnd())
                    PostMessageW(surface_.Hwnd(), kMsgGenieSettle, 0, 0);
                return;
            }
        } else {
            PaintGenieTransition(c, t);
            c.Continue();
            return;
        }
    }
    if (mode_ == Mode::Collapsed)
        PaintCollapsed(c, contentW_, contentH_);
    else if (mode_ == Mode::Banner)
        PaintBanner(c, contentW_, contentH_);
    else
        PaintExpanded(c, contentW_, contentH_);
}

void DynamicIsland::PaintCollapsed(Canvas& c, float w, float h)
{
    const float r = h / 2.f;
    const D2D1_RECT_F pill = D2D1::RectF(0.5f, 0.5f, w - 0.5f, h - 0.5f);
    c.Fill(pill, r, Rgba(0x101218, 0.94f));
    c.Stroke(pill, r, dropHover_ ? Rgba(0x38BDF8, 0.95f) : (hoverId_.empty() ? Rgba(0xFFFFFF, 0.16f) : Rgba(0xFFFFFF, 0.30f)),
             dropHover_ ? 2.f : 1.f);

    const float pad = std::max(8.f, h * 0.45f);
    const float mid = h / 2.f;
    const float fontPx = std::clamp(h * 0.54f, 10.5f, 15.f);

    const int unread = UnreadCount();
    const bool showWpBgm = wallpaperBgm_.active && wallpaperBgm_.showInIsland;
    const bool playing = (media_.active && media_.state == MediaPlaybackState::Playing) || (!media_.active && showWpBgm && wallpaperBgm_.playing);
    const bool waitingAgent = !agentApprovals_.empty();
    const bool waitingQuickDrop = !quickDropApprovals_.empty();

    const float dotX = pad + 4.f;
    if (waitingAgent) {
        c.Circle(dotX, mid, 4.0f, Rgba(0xF59E0B, 1.f));
    } else if (waitingQuickDrop) {
        c.Circle(dotX, mid, 4.0f, Rgba(0x38BDF8, 1.f));
    } else if (playing) {
        const double t = c.now * 0.008;
        for (int i = 0; i < 3; ++i) {
            const float bh = (4.f + 3.5f * float(0.5 + 0.5 * std::sin(t + i * 1.6))) * std::min(h / 20.f, 1.3f);
            c.Capsule(dotX - 3.f + i * 4.f, mid - bh / 2.f, dotX - 3.f + i * 4.f, mid + bh / 2.f, Rgba(0x34D399, 0.95f), 2.2f);
        }
        c.Continue();
    } else if (unread > 0 || mailUnread_ > 0) {
        c.Circle(dotX, mid, 3.8f, Rgba(0x0A84FF, 0.95f));
    } else {
        c.Circle(dotX, mid, 3.2f, Rgba(0x34D399, 0.85f));
    }

    float rightLimit = w - pad;
    if (translateEnabled_) {
        const float btnW = std::max(24.f, h + 4.f);
        const D2D1_RECT_F tRect = D2D1::RectF(w - pad - btnW + 2.f, 2.f, w - 3.f, h - 2.f);
        if (hoverId_ == L"translate")
            c.Fill(tRect, (h - 4.f) / 2.f, Rgba(0xFFFFFF, 0.16f));
        c.Glyph(L"\uE8C1", tRect, fontPx * 0.95f, Rgba(0xE8ECF4, 0.95f));
        hits_.push_back({tRect, L"translate"});
        rightLimit = tRect.left - 4.f;
    }

    std::wstring label = L"Atrium";
    if (waitingAgent)
        label = Tr(L"Approval needed");
    else if (waitingQuickDrop)
        label = Tr(L"QuickDrop request");
    else if (!activeTimerLabel_.empty())
        label = activeTimerLabel_;
    else if (unread > 0)
        label = TrFormat(L"%d unread", unread);
    else if (media_.active && !media_.title.empty())
        label = media_.title;
    else if (showWpBgm && !wallpaperBgm_.title.empty())
        label = wallpaperBgm_.title;
    else if (mailUnread_ > 0)
        label = TrFormat(L"Mail · %d", mailUnread_);

    const D2D1_RECT_F textRect = D2D1::RectF(dotX + 12.f, 0.f, rightLimit, h);
    c.Text(label, textRect, fontPx, Rgba(0xF3F5FA, 0.95f), DWRITE_FONT_WEIGHT_MEDIUM, 1);
    hits_.push_back({pill, L"pill"});
}

void DynamicIsland::PaintBanner(Canvas& c, float w, float h)
{
    const float ls = LayoutScale();
    const D2D1_RECT_F box = D2D1::RectF(0.5f, 0.5f, w - 0.5f, h - 0.5f);
    c.Fill(box, 22.f * ls, Rgba(0x11131A, 0.96f));
    const bool hasAgent = !agentApprovals_.empty();
    const bool hasQuickDrop = !quickDropApprovals_.empty();
    const D2D1_COLOR_F borderCol = hasAgent ? Rgba(0xF59E0B, 0.65f) : (hasQuickDrop ? Rgba(0x38BDF8, 0.65f) : Rgba(0xFFFFFF, 0.20f));
    c.Stroke(box, 22.f * ls, borderCol, 1.2f);

    auto paintApproval = [&](const D2D1_COLOR_F& dotCol, const D2D1_COLOR_F& titleCol, const std::wstring& title, const std::wstring& body,
                             const std::wstring& denyId, const std::wstring& denyLabel, const std::wstring& allowId, const std::wstring& allowLabel) {
        c.Circle(20.f * ls, 22.f * ls, 4.2f * ls, dotCol);
        c.Text(title, D2D1::RectF(30.f * ls, 11.f * ls, w - 24.f * ls, 30.f * ls), UiFont(12.f), titleCol, DWRITE_FONT_WEIGHT_SEMI_BOLD);
        c.Text(body, D2D1::RectF(18.f * ls, 32.f * ls, w - 18.f * ls, 64.f * ls), UiFont(12.5f), Rgba(0xFFFFFF, 0.95f), DWRITE_FONT_WEIGHT_MEDIUM,
               0, true);

        const float bw = 96.f * ls;
        const float by = h - 38.f * ls;
        const D2D1_RECT_F denyBtn = D2D1::RectF(w - 18.f * ls - bw * 2 - 10.f * ls, by, w - 18.f * ls - bw - 10.f * ls, by + 28.f * ls);
        const D2D1_RECT_F allowBtn = D2D1::RectF(w - 18.f * ls - bw, by, w - 18.f * ls, by + 28.f * ls);
        c.Fill(denyBtn, 14.f * ls, hoverId_ == denyId ? Rgba(0xEF4444, 0.42f) : Rgba(0xEF4444, 0.25f));
        c.Stroke(denyBtn, 14.f * ls, Rgba(0xEF4444, 0.65f), 1.f);
        c.Text(denyLabel, denyBtn, UiFont(12.f), Rgba(0xFEE2E2, 0.98f), DWRITE_FONT_WEIGHT_SEMI_BOLD, 1);

        c.Fill(allowBtn, 14.f * ls, hoverId_ == allowId ? Rgba(0x10B981, 0.48f) : Rgba(0x10B981, 0.30f));
        c.Stroke(allowBtn, 14.f * ls, Rgba(0x10B981, 0.72f), 1.f);
        c.Text(allowLabel, allowBtn, UiFont(12.f), Rgba(0xD1FAE5, 0.98f), DWRITE_FONT_WEIGHT_SEMI_BOLD, 1);

        hits_.push_back({denyBtn, denyId});
        hits_.push_back({allowBtn, allowId});
    };

    if (hasAgent) {
        const AgentApproval& ap = agentApprovals_.front();
        paintApproval(Rgba(0xF59E0B, 1.f), Rgba(0xFDE68A, 0.96f), L"Claude Code · " + ap.toolName, ap.summary,
                      L"deny:" + std::to_wstring(ap.id), Tr(L"Deny"), L"approve:" + std::to_wstring(ap.id), Tr(L"Allow"));
        return;
    }
    if (hasQuickDrop) {
        const QuickDropApproval& qd = quickDropApprovals_.front();
        const std::wstring sizeStr = FormatSizeBytes(qd.totalBytes);
        const std::wstring body = qd.fileCount == 1
                                      ? TrFormat(L"%s (%s)", qd.firstFile.c_str(), sizeStr.c_str())
                                      : TrFormat(L"%d files (%s) · %s", int(qd.fileCount), sizeStr.c_str(), qd.firstFile.c_str());
        paintApproval(Rgba(0x38BDF8, 1.f), Rgba(0xBAE6FD, 0.98f), std::wstring(Tr(L"QuickDrop")) + L" · " + qd.alias, body,
                      L"qd-deny:" + std::to_wstring(qd.id), Tr(L"Decline"), L"qd-approve:" + std::to_wstring(qd.id), Tr(L"Accept"));
        return;
    }

    const std::optional<Notice>& activeNotice = bannerNotice_ ? bannerNotice_ : genie_.bannerNotice;
    if (!activeNotice)
        return;
    const Notice& n = *activeNotice;
    c.Circle(20.f * ls, 22.f * ls, 4.f * ls, Rgba(0x0A84FF, 1.f));
    c.Text(n.app.empty() ? L"Atrium" : n.app, D2D1::RectF(30.f * ls, 12.f * ls, w - 56.f * ls, 30.f * ls), UiFont(11.5f), Rgba(0xA6B0C3, 0.95f),
           DWRITE_FONT_WEIGHT_SEMI_BOLD);

    const D2D1_RECT_F closeRect = D2D1::RectF(w - 34.f * ls, 10.f * ls, w - 12.f * ls, 32.f * ls);
    if (hoverId_ == L"banner-close")
        c.Fill(closeRect, 11.f * ls, Rgba(0xFFFFFF, 0.16f));
    c.Glyph(L"\uE711", closeRect, UiFont(11.f), Rgba(0xC8D0DF, 0.9f));
    hits_.push_back({closeRect, L"banner-close"});

    c.Text(n.title, D2D1::RectF(18.f * ls, 30.f * ls, w - 18.f * ls, 49.f * ls), TitleFont(13.5f), Rgba(0xFFFFFF, 0.96f),
           DWRITE_FONT_WEIGHT_SEMI_BOLD);
    if (!hideBody_ && !n.body.empty())
        c.Text(n.body, D2D1::RectF(18.f * ls, 50.f * ls, w - 18.f * ls, h - 8.f * ls), UiFont(12.f), Rgba(0xCDD4E2, 0.88f),
               DWRITE_FONT_WEIGHT_NORMAL);

    hits_.push_back({box, L"banner-activate"});
}

void DynamicIsland::PaintExpanded(Canvas& c, float w, float h)
{
    const float ls = LayoutScale();
    const D2D1_RECT_F box = D2D1::RectF(0.5f, 0.5f, w - 0.5f, h - 0.5f);
    c.Fill(box, 24.f * ls, Rgba(0x11131A, 0.96f));
    c.Stroke(box, 24.f * ls, dropHover_ ? Rgba(0x38BDF8, 0.95f) : Rgba(0xFFFFFF, 0.18f), dropHover_ ? 2.f : 1.f);

    const float tabY = 12.f * ls, tabH = 26.f * ls;
    struct TabDef {
        Tab t;
        const wchar_t* id;
        std::wstring label;
    };
    const TabDef tabs[] = {
        {Tab::Messages, L"tab-messages", Tr(L"Messages")},
        {Tab::Media, L"tab-media", Tr(L"Media")},
        {Tab::Shelf, L"tab-shelf", Tr(L"Shelf")},
        {Tab::Agents, L"tab-agents", Tr(L"Agents")},
        {Tab::Mail, L"tab-mail", Tr(L"Mail")},
        {Tab::Tools, L"tab-tools", Tr(L"Tools")},
        {Tab::Memory, L"tab-memory", Tr(L"Memory")},
    };
    const float availTabW = (w - 74.f * ls) - 14.f * ls;
    float tabFont = UiFont(12.f);
    float padX = 16.f * ls;
    float gap = 4.f * ls;
    float minTabW = 44.f * ls;
    auto totalTabsWidth = [&](float f, float px, float g, float mn) {
        float sum = 0.f;
        for (const auto& td : tabs)
            sum += std::max(mn, c.TextWidth(td.label, f, DWRITE_FONT_WEIGHT_SEMI_BOLD) + px);
        return sum + g * 6.f;
    };
    if (totalTabsWidth(tabFont, padX, gap, minTabW) > availTabW) {
        padX = 10.f * ls;
        gap = 2.5f * ls;
        minTabW = 36.f * ls;
    }
    if (const float twNow = totalTabsWidth(tabFont, padX, gap, minTabW); twNow > availTabW && twNow > 1.f) {
        const float shrink = std::clamp(availTabW / twNow, 0.72f, 1.f);
        tabFont *= shrink;
        padX *= shrink;
        minTabW *= shrink;
    }
    float tx = 14.f * ls;
    for (const auto& td : tabs) {
        const float tw = std::max(minTabW, c.TextWidth(td.label, tabFont, DWRITE_FONT_WEIGHT_SEMI_BOLD) + padX);
        const D2D1_RECT_F tr = D2D1::RectF(tx, tabY, tx + tw, tabY + tabH);
        const bool active = tab_ == td.t;
        if (active)
            c.Fill(tr, tabH * 0.5f, Rgba(0x0A84FF, 0.28f));
        else if (hoverId_ == td.id)
            c.Fill(tr, tabH * 0.5f, Rgba(0xFFFFFF, 0.10f));
        c.Text(td.label, tr, tabFont, active ? Rgba(0xFFFFFF, 0.98f) : Rgba(0xBAC2D2, 0.88f), DWRITE_FONT_WEIGHT_SEMI_BOLD, 1);
        if (td.t == Tab::Agents && !agentApprovals_.empty())
            c.Circle(tr.right - 5.f * ls, tr.top + 6.f * ls, 3.0f * ls, Rgba(0xF59E0B, 1.f));
        else if (td.t == Tab::Mail && mailUnread_ > 0)
            c.Circle(tr.right - 5.f * ls, tr.top + 6.f * ls, 3.0f * ls, Rgba(0x38BDF8, 1.f));
        hits_.push_back({tr, td.id});
        tx += tw + gap;
    }

    const D2D1_RECT_F closeBtn = D2D1::RectF(w - 38.f * ls, tabY, w - 12.f * ls, tabY + tabH);
    if (hoverId_ == L"collapse")
        c.Fill(closeBtn, tabH * 0.5f, Rgba(0xFFFFFF, 0.14f));
    c.Glyph(L"\uE711", closeBtn, UiFont(11.5f), Rgba(0xD0D7E5, 0.92f));
    hits_.push_back({closeBtn, L"collapse"});

    const D2D1_RECT_F gearBtn = D2D1::RectF(w - 68.f * ls, tabY, w - 42.f * ls, tabY + tabH);
    if (hoverId_ == L"settings")
        c.Fill(gearBtn, tabH * 0.5f, Rgba(0xFFFFFF, 0.14f));
    c.Glyph(L"\uE713", gearBtn, UiFont(12.5f), Rgba(0xD0D7E5, 0.92f));
    hits_.push_back({gearBtn, L"settings"});

    c.Line(14.f * ls, 46.f * ls, w - 14.f * ls, 46.f * ls, Rgba(0xFFFFFF, 0.10f), 1.f);

    const float bodyTop = 54.f * ls;
    const float bodyBottom = h - 12.f * ls;

    switch (tab_) {
    case Tab::Messages: PaintMessagesTab(c, w, bodyTop, bodyBottom); break;
    case Tab::Media: PaintMediaTab(c, w, bodyTop, bodyBottom); break;
    case Tab::Shelf: PaintShelfTab(c, w, bodyTop, bodyBottom); break;
    case Tab::Agents: PaintAgentsTab(c, w, bodyTop, bodyBottom); break;
    case Tab::Mail: PaintMailTab(c, w, bodyTop, bodyBottom); break;
    case Tab::Tools: PaintToolsTab(c, w, bodyTop, bodyBottom); break;
    case Tab::Memory: PaintMemoryTab(c, w, bodyTop, bodyBottom); break;
    }
}

void DynamicIsland::PaintMessagesTab(Canvas& c, float w, float bodyTop, float bodyBottom)
{
    const float ls = LayoutScale();
    if (notices_.empty()) {
        c.Text(Tr(L"No messages yet"), D2D1::RectF(16.f * ls, bodyTop, w - 16.f * ls, bodyBottom - 16.f * ls), UiFont(13.f), Rgba(0x9AA3B5, 0.85f),
               DWRITE_FONT_WEIGHT_NORMAL, 1);
        return;
    }
    const D2D1_RECT_F clearBtn = D2D1::RectF(w - 84.f * ls, bodyTop, w - 16.f * ls, bodyTop + 24.f * ls);
    if (hoverId_ == L"clear-notices")
        c.Fill(clearBtn, 12.f * ls, Rgba(0xFFFFFF, 0.14f));
    c.Text(Tr(L"Clear all"), clearBtn, UiFont(11.5f), Rgba(0xA6B0C3, 0.95f), DWRITE_FONT_WEIGHT_MEDIUM, 1);
    hits_.push_back({clearBtn, L"clear-notices"});

    const float listTop = bodyTop + 28.f * ls;
    c.Clip(D2D1::RectF(12.f * ls, listTop, w - 12.f * ls, bodyBottom));
    float y = listTop - scrollMessages_;
    const float rowH = 56.f * ls;
    for (size_t i = 0; i < notices_.size(); ++i) {
        const Notice& n = notices_[i];
        const D2D1_RECT_F row = D2D1::RectF(14.f * ls, y, w - 14.f * ls, y + rowH - 6.f * ls);
        if (row.bottom >= listTop && row.top <= bodyBottom) {
            const std::wstring hid = L"notice:" + std::to_wstring(i);
            c.Fill(row, 14.f * ls, hoverId_ == hid ? Rgba(0xFFFFFF, 0.11f) : Rgba(0xFFFFFF, 0.06f));
            if (n.unread)
                c.Circle(row.left + 12.f * ls, row.top + 14.f * ls, 3.5f * ls, Rgba(0x0A84FF, 1.f));
            c.Text((n.app.empty() ? L"Atrium" : n.app) + L" · " + n.title,
                   D2D1::RectF(row.left + 22.f * ls, row.top + 5.f * ls, row.right - 10.f * ls, row.top + 25.f * ls), UiFont(12.5f),
                   Rgba(0xFFFFFF, 0.95f), DWRITE_FONT_WEIGHT_SEMI_BOLD);
            const std::wstring sub = hideBody_ ? L"" : n.body;
            c.Text(sub, D2D1::RectF(row.left + 22.f * ls, row.top + 25.f * ls, row.right - 10.f * ls, row.bottom - 4.f * ls), UiFont(11.5f),
                   Rgba(0xB9C2D4, 0.85f));
            hits_.push_back({row, hid});
        }
        y += rowH;
    }
    c.Unclip();
}

void DynamicIsland::PaintMediaTab(Canvas& c, float w, float bodyTop, float bodyBottom)
{
    const float ls = LayoutScale();
    const bool showWpBgm = wallpaperBgm_.active && wallpaperBgm_.showInIsland;
    if (!media_.active) {
        if (!showWpBgm) {
            c.Text(Tr(L"Nothing playing right now"), D2D1::RectF(16.f * ls, bodyTop, w - 16.f * ls, bodyBottom - 16.f * ls), UiFont(13.f),
                   Rgba(0x9AA3B5, 0.85f), DWRITE_FONT_WEIGHT_NORMAL, 1);
            return;
        }
        const D2D1_RECT_F art = D2D1::RectF(20.f * ls, bodyTop + 14.f * ls, 20.f * ls + 100.f * ls, bodyTop + 114.f * ls);
        c.Fill(art, 16.f * ls, Rgba(0x0A84FF, 0.14f));
        c.Stroke(art, 16.f * ls, Rgba(0x38BDF8, 0.35f), 1.f);
        c.Glyph(L"\uE8D6", art, 30.f * ls, Rgba(0xBAE6FD, 0.92f));

        const std::wstring wpTitle = wallpaperBgm_.title.empty() ? Tr(L"Wallpaper music") : wallpaperBgm_.title;
        c.Text(wpTitle, D2D1::RectF(136.f * ls, bodyTop + 20.f * ls, w - 20.f * ls, bodyTop + 50.f * ls), TitleFont(16.f),
               Rgba(0xFFFFFF, 0.98f), DWRITE_FONT_WEIGHT_SEMI_BOLD);
        std::wstring wpSub = Tr(L"Wallpaper BGM");
        if (!wallpaperBgm_.format.empty())
            wpSub += L" · " + wallpaperBgm_.format;
        if (!wallpaperBgm_.artist.empty())
            wpSub += L" · " + wallpaperBgm_.artist;
        c.Text(wpSub, D2D1::RectF(136.f * ls, bodyTop + 52.f * ls, w - 20.f * ls, bodyTop + 76.f * ls), UiFont(13.f),
               Rgba(0xB5C0D4, 0.9f));

        const float ctrlY = bodyTop + 150.f * ls;
        const float btnS = 48.f * ls;
        const float midX = w / 2.f;
        const struct {
            const wchar_t* id;
            const wchar_t* glyph;
            float cx;
        } btns[] = {
            {L"wp-bgm-prev", L"\uE892", midX - 78.f * ls},
            {L"wp-bgm-play", wallpaperBgm_.playing ? L"\uE769" : L"\uE768", midX},
            {L"wp-bgm-next", L"\uE893", midX + 78.f * ls},
        };
        for (const auto& b : btns) {
            const D2D1_RECT_F br = D2D1::RectF(b.cx - btnS / 2.f, ctrlY, b.cx + btnS / 2.f, ctrlY + btnS);
            const bool center = std::wstring(b.id) == L"wp-bgm-play";
            c.Fill(br, btnS / 2.f, hoverId_ == b.id ? Rgba(0xFFFFFF, center ? 0.26f : 0.16f) : Rgba(0xFFFFFF, center ? 0.16f : 0.08f));
            c.Glyph(b.glyph, br, (center ? 20.f : 16.f) * ls, Rgba(0xFFFFFF, 0.96f));
            hits_.push_back({br, b.id});
        }
        return;
    }
    const D2D1_RECT_F art = D2D1::RectF(20.f * ls, bodyTop + 14.f * ls, 20.f * ls + 100.f * ls, bodyTop + 114.f * ls);
    if (media_.artwork && !media_.artwork->Empty()) {
        c.Image(L"island-art|" + std::to_wstring(media_.artworkVersion), *media_.artwork, art);
    } else {
        c.Fill(art, 16.f * ls, Rgba(0xFFFFFF, 0.08f));
        c.Glyph(L"\uE8D6", art, 30.f * ls, Rgba(0xC5CEE0, 0.8f));
    }
    hits_.push_back({art, L"media-app"});

    c.Text(media_.title, D2D1::RectF(136.f * ls, bodyTop + 20.f * ls, w - 20.f * ls, bodyTop + 50.f * ls), TitleFont(16.f), Rgba(0xFFFFFF, 0.98f),
           DWRITE_FONT_WEIGHT_SEMI_BOLD);
    c.Text(media_.artist.empty() ? media_.appName : media_.artist,
           D2D1::RectF(136.f * ls, bodyTop + 52.f * ls, w - 20.f * ls, bodyTop + 76.f * ls), UiFont(13.f), Rgba(0xB5C0D4, 0.9f));

    const float ctrlY = showWpBgm ? (bodyTop + 132.f * ls) : (bodyTop + 150.f * ls);
    const float btnS = showWpBgm ? (42.f * ls) : (48.f * ls);
    const float midX = w / 2.f;
    const struct {
        const wchar_t* id;
        const wchar_t* glyph;
        float cx;
    } btns[] = {
        {L"media-prev", L"\uE892", midX - 78.f * ls},
        {L"media-play", media_.state == MediaPlaybackState::Playing ? L"\uE769" : L"\uE768", midX},
        {L"media-next", L"\uE893", midX + 78.f * ls},
    };
    for (const auto& b : btns) {
        const D2D1_RECT_F br = D2D1::RectF(b.cx - btnS / 2.f, ctrlY, b.cx + btnS / 2.f, ctrlY + btnS);
        const bool center = std::wstring(b.id) == L"media-play";
        c.Fill(br, btnS / 2.f, hoverId_ == b.id ? Rgba(0xFFFFFF, center ? 0.26f : 0.16f) : Rgba(0xFFFFFF, center ? 0.16f : 0.08f));
        c.Glyph(b.glyph, br, (center ? 20.f : 16.f) * ls, Rgba(0xFFFFFF, 0.96f));
        hits_.push_back({br, b.id});
    }

    if (showWpBgm) {
        const D2D1_RECT_F bar = D2D1::RectF(16.f * ls, bodyBottom - 40.f * ls, w - 16.f * ls, bodyBottom - 2.f * ls);
        c.Fill(bar, 12.f * ls, Rgba(0xFFFFFF, 0.06f));
        c.Stroke(bar, 12.f * ls, Rgba(0x38BDF8, 0.25f), 1.f);
        const std::wstring wpLine = std::wstring(Tr(L"Wallpaper BGM")) + L" · " + (wallpaperBgm_.title.empty() ? std::wstring(Tr(L"Active")) : wallpaperBgm_.title);
        c.Text(wpLine, D2D1::RectF(bar.left + 12.f * ls, bar.top, bar.right - 102.f * ls, bar.bottom), UiFont(11.5f), Rgba(0xD3E3FF, 0.95f),
               DWRITE_FONT_WEIGHT_MEDIUM, 0);
        const float mb = 26.f * ls;
        const float my = (bar.top + bar.bottom - mb) / 2.f;
        const struct {
            const wchar_t* id;
            const wchar_t* glyph;
            float x;
        } mbtns[] = {
            {L"wp-bgm-prev", L"\uE892", bar.right - 92.f * ls},
            {L"wp-bgm-play", wallpaperBgm_.playing ? L"\uE769" : L"\uE768", bar.right - 62.f * ls},
            {L"wp-bgm-next", L"\uE893", bar.right - 32.f * ls},
        };
        for (const auto& mbBtn : mbtns) {
            const D2D1_RECT_F r = D2D1::RectF(mbBtn.x, my, mbBtn.x + mb, my + mb);
            if (hoverId_ == mbBtn.id)
                c.Fill(r, mb * 0.5f, Rgba(0xFFFFFF, 0.16f));
            c.Glyph(mbBtn.glyph, r, 12.f * ls, Rgba(0xFFFFFF, 0.94f));
            hits_.push_back({r, mbBtn.id});
        }
    }
}

void DynamicIsland::PaintShelfTab(Canvas& c, float w, float bodyTop, float bodyBottom)
{
    const float ls = LayoutScale();

    if (shelfSending_) {
        const D2D1_RECT_F back = D2D1::RectF(16.f * ls, bodyTop, 78.f * ls, bodyTop + 24.f * ls);
        if (hoverId_ == L"shelf-send-back")
            c.Fill(back, 12.f * ls, Rgba(0xFFFFFF, 0.14f));
        c.Text(Tr(L"Back"), back, UiFont(11.5f), Rgba(0xE0F2FE, 0.96f), DWRITE_FONT_WEIGHT_MEDIUM, 1);
        hits_.push_back({back, L"shelf-send-back"});
        c.Text(Tr(L"Send to a nearby device"), D2D1::RectF(88.f * ls, bodyTop, w - 16.f * ls, bodyTop + 24.f * ls),
               UiFont(12.f), Rgba(0xF3F4F6, 0.96f), DWRITE_FONT_WEIGHT_SEMI_BOLD, 1);

        const float listTop = bodyTop + 32.f * ls;
        if (shelfPeers_.empty()) {
            c.Text(Tr(L"No nearby devices. Open LocalSend on the phone and use the same Wi-Fi."),
                   D2D1::RectF(18.f * ls, listTop, w - 18.f * ls, listTop + 52.f * ls),
                   UiFont(11.5f), Rgba(0x9AA3B5, 0.88f), DWRITE_FONT_WEIGHT_NORMAL, 1, true);
            return;
        }
        c.Clip(D2D1::RectF(12.f * ls, listTop, w - 12.f * ls, bodyBottom));
        float y = listTop;
        for (size_t i = 0; i < shelfPeers_.size(); ++i) {
            const ShelfPeer& peer = shelfPeers_[i];
            const D2D1_RECT_F row = D2D1::RectF(14.f * ls, y, w - 14.f * ls, y + 46.f * ls);
            if (row.bottom >= listTop && row.top <= bodyBottom) {
                const std::wstring rowId = L"shelf-send-to:" + std::to_wstring(i);
                c.Fill(row, 12.f * ls, hoverId_ == rowId ? Rgba(0x0A84FF, 0.30f) : Rgba(0xFFFFFF, 0.06f));
                c.Glyph(L"\uE8C6", D2D1::RectF(row.left + 8.f * ls, row.top, row.left + 32.f * ls, row.bottom),
                        UiFont(14.f), Rgba(0x38BDF8, 0.92f));
                c.Text(peer.alias, D2D1::RectF(row.left + 36.f * ls, row.top + 4.f * ls, row.right - 12.f * ls, row.top + 22.f * ls),
                       UiFont(12.5f), Rgba(0xFFFFFF, 0.95f), DWRITE_FONT_WEIGHT_MEDIUM);
                c.Text(peer.detail, D2D1::RectF(row.left + 36.f * ls, row.top + 22.f * ls, row.right - 12.f * ls, row.bottom - 2.f * ls),
                       UiFont(10.5f), Rgba(0x9AA3B5, 0.85f));
                hits_.push_back({row, rowId});
            }
            y += 46.f * ls;
        }
        c.Unclip();
        return;
    }

    const float hintMaxX = shelfItems_.empty() ? (w - 16.f * ls) : (w - 260.f * ls);
    c.Text(Tr(L"Drop files onto the island · drag items out anytime"), D2D1::RectF(16.f * ls, bodyTop, hintMaxX, bodyTop + 24.f * ls),
           UiFont(11.5f), Rgba(0xA6B0C3, 0.9f));

    if (!shelfItems_.empty()) {
        const D2D1_RECT_F send = D2D1::RectF(w - 252.f * ls, bodyTop, w - 178.f * ls, bodyTop + 24.f * ls);
        if (hoverId_ == L"shelf-send")
            c.Fill(send, 12.f * ls, Rgba(0x0A84FF, 0.34f));
        c.Text(Tr(L"QuickDrop"), send, UiFont(11.5f), Rgba(0xE0F2FE, 0.96f), DWRITE_FONT_WEIGHT_SEMI_BOLD, 1);
        hits_.push_back({send, L"shelf-send"});

        const D2D1_RECT_F dragAll = D2D1::RectF(w - 172.f * ls, bodyTop, w - 98.f * ls, bodyTop + 24.f * ls);
        c.Fill(dragAll, 12.f * ls, hoverId_ == L"shelf-drag-all" ? Rgba(0x0A84FF, 0.34f) : Rgba(0x0A84FF, 0.20f));
        c.Text(Tr(L"Drag all"), dragAll, UiFont(11.5f), Rgba(0xE0F2FE, 0.96f), DWRITE_FONT_WEIGHT_SEMI_BOLD, 1);
        hits_.push_back({dragAll, L"shelf-drag-all"});

        const D2D1_RECT_F clr = D2D1::RectF(w - 92.f * ls, bodyTop, w - 16.f * ls, bodyTop + 24.f * ls);
        if (hoverId_ == L"shelf-clear")
            c.Fill(clr, 12.f * ls, Rgba(0xFFFFFF, 0.14f));
        c.Text(Tr(L"Clear all"), clr, UiFont(11.5f), Rgba(0xA6B0C3, 0.95f), DWRITE_FONT_WEIGHT_MEDIUM, 1);
        hits_.push_back({clr, L"shelf-clear"});
    }

    if (shelfItems_.empty()) {
        const D2D1_RECT_F zone = D2D1::RectF(18.f * ls, bodyTop + 34.f * ls, w - 18.f * ls, bodyBottom - 10.f * ls);
        c.Fill(zone, 16.f * ls, dropHover_ ? Rgba(0x0A84FF, 0.18f) : Rgba(0xFFFFFF, 0.04f));
        c.Stroke(zone, 16.f * ls, dropHover_ ? Rgba(0x38BDF8, 0.9f) : Rgba(0xFFFFFF, 0.12f), 1.f);
        c.Text(Tr(L"File transit shelf is empty\nDrop files or folders here without copying"), zone, UiFont(12.5f), Rgba(0x9AA3B5, 0.88f),
               DWRITE_FONT_WEIGHT_NORMAL, 1, true);
        return;
    }

    const float listTop = bodyTop + 30.f * ls;
    c.Clip(D2D1::RectF(12.f * ls, listTop, w - 12.f * ls, bodyBottom));
    float y = listTop - scrollShelf_;
    const float rowH = 44.f * ls;
    for (size_t i = 0; i < shelfItems_.size(); ++i) {
        const ShelfItem& it = shelfItems_[i];
        const D2D1_RECT_F row = D2D1::RectF(14.f * ls, y, w - 14.f * ls, y + rowH - 5.f * ls);
        if (row.bottom >= listTop && row.top <= bodyBottom) {
            const std::wstring rowId = L"shelf-row:" + std::to_wstring(i);
            const std::wstring delId = L"shelf-del:" + std::to_wstring(it.id);
            c.Fill(row, 12.f * ls, hoverId_ == rowId ? Rgba(0xFFFFFF, 0.12f) : Rgba(0xFFFFFF, 0.06f));
            c.Glyph(it.isDir ? L"\uE8B7" : L"\uE8A5", D2D1::RectF(row.left + 8.f * ls, row.top, row.left + 32.f * ls, row.bottom),
                    UiFont(14.f), Rgba(0x38BDF8, 0.92f));
            c.Text(it.name, D2D1::RectF(row.left + 36.f * ls, row.top + 3.f * ls, row.right - 96.f * ls, row.top + 21.f * ls), UiFont(12.5f),
                   it.exists ? Rgba(0xFFFFFF, 0.95f) : Rgba(0xFCA5A5, 0.9f), DWRITE_FONT_WEIGHT_MEDIUM);
            c.Text(it.path, D2D1::RectF(row.left + 36.f * ls, row.top + 21.f * ls, row.right - 96.f * ls, row.bottom - 3.f * ls), UiFont(10.5f),
                   Rgba(0x9AA3B5, 0.85f));

            const std::wstring meta = it.isDir ? Tr(L"Folder") : FormatSizeBytes(it.sizeBytes);
            c.Text(meta, D2D1::RectF(row.right - 94.f * ls, row.top, row.right - 34.f * ls, row.bottom), UiFont(10.5f), Rgba(0x9AA3B5, 0.85f),
                   DWRITE_FONT_WEIGHT_NORMAL, 2);

            const D2D1_RECT_F delR = D2D1::RectF(row.right - 28.f * ls, row.top + 7.f * ls, row.right - 6.f * ls, row.bottom - 7.f * ls);
            if (hoverId_ == delId)
                c.Fill(delR, 8.f * ls, Rgba(0xEF4444, 0.25f));
            c.Glyph(L"\uE711", delR, UiFont(9.5f), Rgba(0xCBD5E1, 0.9f));
            hits_.push_back({delR, delId});
            hits_.push_back({row, rowId});
        }
        y += rowH;
    }
    c.Unclip();
}

void DynamicIsland::PaintAgentsTab(Canvas& c, float w, float bodyTop, float bodyBottom)
{
    const float ls = LayoutScale();
    c.Clip(D2D1::RectF(12.f * ls, bodyTop, w - 12.f * ls, bodyBottom));
    float y = bodyTop - scrollAgents_;

    for (const auto& ap : agentApprovals_) {
        const D2D1_RECT_F card = D2D1::RectF(14.f * ls, y, w - 14.f * ls, y + 72.f * ls);
        if (card.bottom >= bodyTop && card.top <= bodyBottom) {
            c.Fill(card, 14.f * ls, Rgba(0xF59E0B, 0.14f));
            c.Stroke(card, 14.f * ls, Rgba(0xF59E0B, 0.55f), 1.f);
            c.Text(L"Claude Code · " + ap.toolName,
                   D2D1::RectF(card.left + 12.f * ls, card.top + 6.f * ls, card.right - 150.f * ls, card.top + 24.f * ls), UiFont(12.f),
                   Rgba(0xFDE68A, 0.98f), DWRITE_FONT_WEIGHT_SEMI_BOLD);
            c.Text(ap.summary, D2D1::RectF(card.left + 12.f * ls, card.top + 25.f * ls, card.right - 12.f * ls, card.bottom - 6.f * ls),
                   UiFont(11.5f), Rgba(0xFFFFFF, 0.94f), DWRITE_FONT_WEIGHT_NORMAL, 0, true);

            const D2D1_RECT_F denyBtn = D2D1::RectF(card.right - 134.f * ls, card.top + 6.f * ls, card.right - 74.f * ls, card.top + 28.f * ls);
            const D2D1_RECT_F allowBtn = D2D1::RectF(card.right - 68.f * ls, card.top + 6.f * ls, card.right - 8.f * ls, card.top + 28.f * ls);
            const std::wstring denyId = L"deny:" + std::to_wstring(ap.id);
            const std::wstring allowId = L"approve:" + std::to_wstring(ap.id);
            c.Fill(denyBtn, 11.f * ls, hoverId_ == denyId ? Rgba(0xEF4444, 0.45f) : Rgba(0xEF4444, 0.25f));
            c.Text(Tr(L"Deny"), denyBtn, UiFont(11.f), Rgba(0xFEE2E2, 0.98f), DWRITE_FONT_WEIGHT_SEMI_BOLD, 1);
            c.Fill(allowBtn, 11.f * ls, hoverId_ == allowId ? Rgba(0x10B981, 0.50f) : Rgba(0x10B981, 0.30f));
            c.Text(Tr(L"Allow"), allowBtn, UiFont(11.f), Rgba(0xD1FAE5, 0.98f), DWRITE_FONT_WEIGHT_SEMI_BOLD, 1);
            hits_.push_back({denyBtn, denyId});
            hits_.push_back({allowBtn, allowId});
        }
        y += 78.f * ls;
    }

    if (agentSessions_.empty() && agentApprovals_.empty()) {
        c.Text(Tr(L"No active AI Agent sessions detected\nSupports Claude Code, CodeBuddy, Codex, Antigravity & WorkBuddy"),
               D2D1::RectF(18.f * ls, bodyTop + 10.f * ls, w - 18.f * ls, bodyBottom - 16.f * ls), UiFont(12.5f), Rgba(0x9AA3B5, 0.88f),
               DWRITE_FONT_WEIGHT_NORMAL, 1, true);
    } else {
        for (const auto& s : agentSessions_) {
            const D2D1_RECT_F row = D2D1::RectF(14.f * ls, y, w - 14.f * ls, y + 48.f * ls);
            if (row.bottom >= bodyTop && row.top <= bodyBottom) {
                c.Fill(row, 12.f * ls, Rgba(0xFFFFFF, 0.06f));
                const D2D1_COLOR_F dotCol = s.status == L"waiting" ? Rgba(0xF59E0B, 1.f)
                                            : s.status == L"running" ? Rgba(0x34D399, 1.f)
                                                                     : Rgba(0x94A3B8, 0.8f);
                c.Circle(row.left + 14.f * ls, row.top + 16.f * ls, 4.f * ls, dotCol);
                const std::wstring head = s.displayName + (s.version.empty() ? L"" : L" · v" + s.version);
                c.Text(head, D2D1::RectF(row.left + 26.f * ls, row.top + 6.f * ls, row.right - 96.f * ls, row.top + 24.f * ls), UiFont(12.5f),
                       Rgba(0xFFFFFF, 0.95f), DWRITE_FONT_WEIGHT_SEMI_BOLD);
                const std::wstring badge = s.supportsHooks ? Tr(L"Hooks") : Tr(L"Read-only");
                c.Text(badge, D2D1::RectF(row.right - 92.f * ls, row.top + 6.f * ls, row.right - 10.f * ls, row.top + 24.f * ls), UiFont(10.5f),
                       s.supportsHooks ? Rgba(0x38BDF8, 0.9f) : Rgba(0x9AA3B5, 0.85f), DWRITE_FONT_WEIGHT_MEDIUM, 2);
                c.Text(s.detail.empty() ? L"Running" : s.detail,
                       D2D1::RectF(row.left + 26.f * ls, row.top + 25.f * ls, row.right - 12.f * ls, row.bottom - 4.f * ls), UiFont(11.f),
                       Rgba(0xB9C2D4, 0.85f));
            }
            y += 54.f * ls;
        }
    }
    c.Unclip();
}

void DynamicIsland::PaintMailTab(Canvas& c, float w, float bodyTop, float bodyBottom)
{
    const float ls = LayoutScale();
    const D2D1_RECT_F compBtn = D2D1::RectF(w - 166.f * ls, bodyTop, w - 88.f * ls, bodyTop + 24.f * ls);
    c.Fill(compBtn, 12.f * ls, hoverId_ == L"mail-compose" ? Rgba(0x0A84FF, 0.34f) : Rgba(0x0A84FF, 0.22f));
    c.Text(Tr(L"Compose"), compBtn, UiFont(11.5f), Rgba(0xE0F2FE, 0.96f), DWRITE_FONT_WEIGHT_SEMI_BOLD, 1);
    hits_.push_back({compBtn, L"mail-compose"});

    const D2D1_RECT_F syncBtn = D2D1::RectF(w - 82.f * ls, bodyTop, w - 16.f * ls, bodyTop + 24.f * ls);
    if (hoverId_ == L"mail-sync")
        c.Fill(syncBtn, 12.f * ls, Rgba(0xFFFFFF, 0.14f));
    c.Text(Tr(L"Refresh"), syncBtn, UiFont(11.5f), Rgba(0xA6B0C3, 0.95f), DWRITE_FONT_WEIGHT_MEDIUM, 1);
    hits_.push_back({syncBtn, L"mail-sync"});

    c.Text(TrFormat(L"%d unread", mailUnread_), D2D1::RectF(16.f * ls, bodyTop, w - 175.f * ls, bodyTop + 24.f * ls), UiFont(11.5f),
           Rgba(0xA6B0C3, 0.9f));

    if (mailMessages_.empty()) {
        const std::wstring emptyMsg = mailEnabled_ ? Tr(L"No emails fetched yet\nAdd QQ / 163 / Gmail accounts in settings")
                                                   : Tr(L"Direct mail is disabled\nEnable it in Notifications & Island settings");
        c.Text(emptyMsg, D2D1::RectF(18.f * ls, bodyTop + 34.f * ls, w - 18.f * ls, bodyBottom - 16.f * ls), UiFont(12.5f), Rgba(0x9AA3B5, 0.88f),
               DWRITE_FONT_WEIGHT_NORMAL, 1, true);
        return;
    }

    const float listTop = bodyTop + 30.f * ls;
    c.Clip(D2D1::RectF(12.f * ls, listTop, w - 12.f * ls, bodyBottom));
    float y = listTop - scrollMail_;
    const float rowH = 54.f * ls;
    for (size_t i = 0; i < mailMessages_.size(); ++i) {
        const MailMessage& m = mailMessages_[i];
        const D2D1_RECT_F row = D2D1::RectF(14.f * ls, y, w - 14.f * ls, y + rowH - 5.f * ls);
        if (row.bottom >= listTop && row.top <= bodyBottom) {
            const std::wstring hid = L"mail:" + std::to_wstring(i);
            c.Fill(row, 12.f * ls, hoverId_ == hid ? Rgba(0xFFFFFF, 0.11f) : Rgba(0xFFFFFF, 0.06f));
            if (m.unread)
                c.Circle(row.left + 12.f * ls, row.top + 14.f * ls, 3.5f * ls, Rgba(0x38BDF8, 1.f));
            c.Text(m.fromName + L" · " + m.accountEmail,
                   D2D1::RectF(row.left + 22.f * ls, row.top + 4.f * ls, row.right - 56.f * ls, row.top + 22.f * ls), UiFont(11.5f),
                   Rgba(0x9AA3B5, 0.92f));
            c.Text(m.subject, D2D1::RectF(row.left + 22.f * ls, row.top + 23.f * ls, row.right - 56.f * ls, row.bottom - 4.f * ls), UiFont(12.5f),
                   Rgba(0xFFFFFF, 0.96f), m.unread ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_NORMAL);

            const std::wstring repId = L"mail-reply:" + std::to_wstring(i);
            const D2D1_RECT_F repR = D2D1::RectF(row.right - 52.f * ls, row.top + 11.f * ls, row.right - 8.f * ls, row.bottom - 11.f * ls);
            if (hoverId_ == repId)
                c.Fill(repR, 9.f * ls, Rgba(0x0A84FF, 0.25f));
            c.Text(Tr(L"Reply"), repR, UiFont(11.f), Rgba(0x93C5FD, 0.95f), DWRITE_FONT_WEIGHT_MEDIUM, 1);
            hits_.push_back({repR, repId});
            hits_.push_back({row, hid});
        }
        y += rowH;
    }
    c.Unclip();
}

void DynamicIsland::PaintToolsTab(Canvas& c, float w, float bodyTop, float bodyBottom)
{
    (void)bodyBottom;
    const float ls = LayoutScale();
    const float halfW = (w - 40.f * ls) / 2.f;
    const float cardH1 = 60.f * ls;
    const float cardH3 = 54.f * ls;

    // Row 1: Quick Translate + Clipboard History
    const D2D1_RECT_F trCard = D2D1::RectF(16.f * ls, bodyTop + 2.f * ls, 16.f * ls + halfW, bodyTop + 2.f * ls + cardH1);
    c.Fill(trCard, 16.f * ls, hoverId_ == L"open-translate" ? Rgba(0x0A84FF, 0.30f) : Rgba(0x0A84FF, 0.18f));
    c.Stroke(trCard, 16.f * ls, Rgba(0x0A84FF, 0.45f), 1.f);
    c.Glyph(L"\uE8C1", D2D1::RectF(trCard.left + 10.f * ls, trCard.top, trCard.left + 38.f * ls, trCard.bottom), TitleFont(17.f),
            Rgba(0xFFFFFF, 0.95f));
    c.Text(Tr(L"Quick translate (Alt+T)"), D2D1::RectF(trCard.left + 42.f * ls, trCard.top + 10.f * ls, trCard.right - 10.f * ls, trCard.top + 30.f * ls),
           TitleFont(13.f), Rgba(0xFFFFFF, 0.98f), DWRITE_FONT_WEIGHT_SEMI_BOLD);
    const std::wstring cliLine = translateBackend_ + (warmReady_ ? L" · ACP warm" : L" · CLI");
    c.Text(cliLine, D2D1::RectF(trCard.left + 42.f * ls, trCard.top + 32.f * ls, trCard.right - 10.f * ls, trCard.bottom - 8.f * ls), UiFont(11.f),
           Rgba(0xD3E3FF, 0.9f));
    hits_.push_back({trCard, L"open-translate"});

    const D2D1_RECT_F cbCard = D2D1::RectF(24.f * ls + halfW, bodyTop + 2.f * ls, w - 16.f * ls, bodyTop + 2.f * ls + cardH1);
    c.Fill(cbCard, 16.f * ls, hoverId_ == L"open-clipboard" ? Rgba(0x10B981, 0.28f) : Rgba(0x10B981, 0.16f));
    c.Stroke(cbCard, 16.f * ls, Rgba(0x10B981, 0.42f), 1.f);
    c.Glyph(L"\uE77F", D2D1::RectF(cbCard.left + 10.f * ls, cbCard.top, cbCard.left + 38.f * ls, cbCard.bottom), TitleFont(17.f),
            Rgba(0xFFFFFF, 0.95f));
    c.Text(Tr(L"Clipboard (Ctrl+Shift+V)"), D2D1::RectF(cbCard.left + 42.f * ls, cbCard.top + 10.f * ls, cbCard.right - 10.f * ls, cbCard.top + 30.f * ls),
           TitleFont(13.f), Rgba(0xFFFFFF, 0.98f), DWRITE_FONT_WEIGHT_SEMI_BOLD);
    c.Text(TrFormat(L"%d items", clipboardCount_), D2D1::RectF(cbCard.left + 42.f * ls, cbCard.top + 32.f * ls, cbCard.right - 10.f * ls, cbCard.bottom - 8.f * ls),
           UiFont(11.f), Rgba(0xD1FAE5, 0.9f));
    hits_.push_back({cbCard, L"open-clipboard"});

    // Row 2: Screenshot & Offline OCR + Productivity Workspace (Todo / Notes / Timers)
    const float y2 = bodyTop + 72.f * ls;
    const D2D1_RECT_F capCard = D2D1::RectF(16.f * ls, y2, 16.f * ls + halfW, y2 + cardH1);
    c.Fill(capCard, 16.f * ls, hoverId_ == L"open-screenshot" ? Rgba(0xA855F7, 0.28f) : Rgba(0xA855F7, 0.16f));
    c.Stroke(capCard, 16.f * ls, Rgba(0xA855F7, 0.42f), 1.f);
    c.Glyph(L"\uE722", D2D1::RectF(capCard.left + 10.f * ls, capCard.top, capCard.left + 38.f * ls, capCard.bottom), TitleFont(17.f),
            Rgba(0xFFFFFF, 0.95f));
    c.Text(Tr(L"Screenshot · OCR"), D2D1::RectF(capCard.left + 42.f * ls, capCard.top + 10.f * ls, capCard.right - 10.f * ls, capCard.top + 30.f * ls),
           TitleFont(13.f), Rgba(0xFFFFFF, 0.98f), DWRITE_FONT_WEIGHT_SEMI_BOLD);
    c.Text(screenshotHotkey_, D2D1::RectF(capCard.left + 42.f * ls, capCard.top + 32.f * ls, capCard.right - 10.f * ls, capCard.bottom - 8.f * ls),
           UiFont(11.f), Rgba(0xE9D5FF, 0.9f));
    hits_.push_back({capCard, L"open-screenshot"});

    const D2D1_RECT_F wsCard = D2D1::RectF(24.f * ls + halfW, y2, w - 16.f * ls, y2 + cardH1);
    c.Fill(wsCard, 16.f * ls, hoverId_ == L"open-workspace" ? Rgba(0xF59E0B, 0.28f) : Rgba(0xF59E0B, 0.16f));
    c.Stroke(wsCard, 16.f * ls, Rgba(0xF59E0B, 0.42f), 1.f);
    c.Glyph(L"\uE762", D2D1::RectF(wsCard.left + 10.f * ls, wsCard.top, wsCard.left + 38.f * ls, wsCard.bottom), TitleFont(17.f),
            Rgba(0xFFFFFF, 0.95f));
    c.Text(Tr(L"Todos · Notes · Timers"), D2D1::RectF(wsCard.left + 42.f * ls, wsCard.top + 10.f * ls, wsCard.right - 10.f * ls, wsCard.top + 30.f * ls),
           TitleFont(13.f), Rgba(0xFFFFFF, 0.98f), DWRITE_FONT_WEIGHT_SEMI_BOLD);
    const std::wstring wsSub = activeTimerLabel_.empty() ? TrFormat(L"%d open", openTodos_) : activeTimerLabel_;
    c.Text(wsSub, D2D1::RectF(wsCard.left + 42.f * ls, wsCard.top + 32.f * ls, wsCard.right - 10.f * ls, wsCard.bottom - 8.f * ls), UiFont(11.f),
           Rgba(0xFEF3C7, 0.92f));
    hits_.push_back({wsCard, L"open-workspace"});

    // Row 3: Off-work countdown + Settings
    const float y3 = y2 + 72.f * ls;
    const D2D1_RECT_F offCard = D2D1::RectF(16.f * ls, y3, 16.f * ls + halfW, y3 + cardH3);
    c.Fill(offCard, 14.f * ls, hoverId_ == L"tool-offwork" ? Rgba(0xFFFFFF, 0.14f) : Rgba(0xFFFFFF, 0.07f));
    c.Text(Tr(L"Off-work countdown"), D2D1::RectF(offCard.left + 12.f * ls, offCard.top + 8.f * ls, offCard.right - 10.f * ls, offCard.top + 26.f * ls),
           UiFont(11.5f), Rgba(0xA6B0C3, 0.92f));
    c.Text(OffWorkStatusText(), D2D1::RectF(offCard.left + 12.f * ls, offCard.top + 27.f * ls, offCard.right - 10.f * ls, offCard.bottom - 6.f * ls),
           TitleFont(13.f), Rgba(0xFFFFFF, 0.96f), DWRITE_FONT_WEIGHT_SEMI_BOLD);
    hits_.push_back({offCard, L"tool-offwork"});

    const D2D1_RECT_F setCard = D2D1::RectF(24.f * ls + halfW, y3, w - 16.f * ls, y3 + cardH3);
    c.Fill(setCard, 14.f * ls, hoverId_ == L"settings" ? Rgba(0xFFFFFF, 0.14f) : Rgba(0xFFFFFF, 0.07f));
    c.Text(Tr(L"Notifications & Island settings"),
           D2D1::RectF(setCard.left + 12.f * ls, setCard.top + 8.f * ls, setCard.right - 10.f * ls, setCard.bottom - 8.f * ls), TitleFont(12.5f),
           Rgba(0xFFFFFF, 0.95f), DWRITE_FONT_WEIGHT_SEMI_BOLD, 0, true);
    hits_.push_back({setCard, L"settings"});

    // Compact bottom status pills
    const float y4 = y3 + 64.f * ls;
    const struct {
        const wchar_t* label;
        bool on;
        const wchar_t* id;
    } mods[] = {
        {L"File shelf", fileShelfEnabled_, L"pill-shelf"},
        {L"AI Agents", agentEnabled_, L"pill-agents"},
        {L"Direct mail", mailEnabled_, L"pill-mail"},
        {L"Screenshot", screenshotEnabled_, L"pill-screenshot"},
        {L"Memory", memCleanEnabled_, L"pill-memclean"},
    };
    const float qw = (w - 48.f * ls) / 5.f;
    for (int idx = 0; idx < 5; ++idx) {
        const D2D1_RECT_F mr = D2D1::RectF(16.f * ls + idx * (qw + 4.f * ls), y4, 16.f * ls + idx * (qw + 4.f * ls) + qw, y4 + 34.f * ls);
        c.Fill(mr, 10.f * ls, hoverId_ == mods[idx].id ? Rgba(0xFFFFFF, 0.13f) : Rgba(0xFFFFFF, 0.05f));
        c.Circle(mr.left + 9.f * ls, (mr.top + mr.bottom) / 2.f, 3.0f * ls, mods[idx].on ? Rgba(0x34D399, 0.95f) : Rgba(0x64748B, 0.7f));
        c.Text(Tr(mods[idx].label), D2D1::RectF(mr.left + 16.f * ls, mr.top, mr.right - 4.f * ls, mr.bottom), UiFont(10.2f),
               Rgba(0xD2DAE8, 0.92f));
        hits_.push_back({mr, mods[idx].id});
    }
}

void DynamicIsland::PaintMemoryTab(Canvas& c, float w, float bodyTop, float bodyBottom)
{
    const float ls = LayoutScale();
    auto fmtGiB = [](uint64_t bytes) -> std::wstring {
        wchar_t buf[32]{};
        swprintf_s(buf, L"%.1f GiB", static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0));
        return buf;
    };

    const float hdrH = 38.f * ls;
    const D2D1_RECT_F hdrRc = D2D1::RectF(14.f * ls, bodyTop, w - 14.f * ls, bodyTop + hdrH);
    c.Fill(hdrRc, 12.f * ls, Rgba(0xFFFFFF, 0.06f));

    const std::wstring line1 = std::wstring(Tr(L"Free")) + L" " + fmtGiB(memSnapshot_.availPhysBytes) + L" / " + fmtGiB(memSnapshot_.totalPhysBytes) + L" · " +
                               Tr(L"Commit") + L" " + fmtGiB(memSnapshot_.committedBytes);
    const std::wstring line2 = std::wstring(Tr(L"Memory compression")) + L": " + FormatMemoryBytes(memSnapshot_.compressionBytes);
    const float btnsLeft = w - 208.f * ls;
    c.Text(line1, D2D1::RectF(24.f * ls, bodyTop + 3.f * ls, btnsLeft - 6.f * ls, bodyTop + 20.f * ls), TitleFont(11.5f), Rgba(0xFFFFFF, 0.96f),
           DWRITE_FONT_WEIGHT_SEMI_BOLD);
    c.Text(line2, D2D1::RectF(24.f * ls, bodyTop + 20.f * ls, btnsLeft - 6.f * ls, bodyTop + 35.f * ls), UiFont(10.5f), Rgba(0xA6B0C3, 0.90f));

    const float btnY = bodyTop + 6.f * ls;
    const float btnH = 26.f * ls;
    const D2D1_RECT_F sortBtn = D2D1::RectF(btnsLeft, btnY, btnsLeft + 84.f * ls, btnY + btnH);
    c.Fill(sortBtn, 10.f * ls, hoverId_ == L"mem-sort" ? Rgba(0x3B82F6, 0.35f) : Rgba(0x3B82F6, 0.22f));
    c.Text(memSortByCommit_ ? Tr(L"By commit") : Tr(L"By private"), sortBtn, UiFont(10.8f), Rgba(0xDBEAFE, 0.98f), DWRITE_FONT_WEIGHT_SEMI_BOLD, 1);
    hits_.push_back({sortBtn, L"mem-sort"});

    const D2D1_RECT_F cleanBtn = D2D1::RectF(sortBtn.right + 5.f * ls, btnY, sortBtn.right + 63.f * ls, btnY + btnH);
    c.Fill(cleanBtn, 10.f * ls, hoverId_ == L"mem-clean" ? Rgba(0x10B981, 0.38f) : Rgba(0x10B981, 0.22f));
    c.Text(Tr(L"Clean"), cleanBtn, UiFont(10.8f), Rgba(0xD1FAE5, 0.98f), DWRITE_FONT_WEIGHT_SEMI_BOLD, 1);
    hits_.push_back({cleanBtn, L"mem-clean"});

    const D2D1_RECT_F refBtn = D2D1::RectF(cleanBtn.right + 5.f * ls, btnY, w - 20.f * ls, btnY + btnH);
    c.Fill(refBtn, 10.f * ls, hoverId_ == L"mem-refresh" ? Rgba(0xFFFFFF, 0.18f) : Rgba(0xFFFFFF, 0.10f));
    c.Glyph(L"\uE72C", refBtn, UiFont(11.5f), Rgba(0xE2E8F0, 0.95f));
    hits_.push_back({refBtn, L"mem-refresh"});

    const float listTop = bodyTop + hdrH + 6.f * ls;
    if (memSnapshot_.apps.empty()) {
        c.Text(Tr(L"Click refresh to sample app memory"), D2D1::RectF(20.f * ls, listTop + 30.f * ls, w - 20.f * ls, bodyBottom - 16.f * ls),
               UiFont(12.5f), Rgba(0xA6B0C3, 0.9f), DWRITE_FONT_WEIGHT_NORMAL, 1);
        return;
    }

    uint64_t peakVal = 1;
    for (const auto& a : memSnapshot_.apps) {
        const uint64_t v = memSortByCommit_ ? a.privateCommitBytes : a.privateWorkingSetBytes;
        if (v > peakVal)
            peakVal = v;
    }

    c.Clip(D2D1::RectF(12.f * ls, listTop, w - 12.f * ls, bodyBottom));
    const float rowH = 38.f * ls;
    const float rowStep = 42.f * ls;
    float y = listTop - scrollMemory_;
    for (size_t i = 0; i < memSnapshot_.apps.size(); ++i) {
        const auto& app = memSnapshot_.apps[i];
        if (y + rowH < listTop) {
            y += rowStep;
            continue;
        }
        if (y > bodyBottom)
            break;

        const D2D1_RECT_F rr = D2D1::RectF(14.f * ls, y, w - 14.f * ls, y + rowH);
        const std::wstring freezeId = L"mem-freeze:" + std::to_wstring(i);
        const bool rowHovered = (hoverId_ == freezeId);
        if (app.isFrozen) {
            c.Fill(rr, 12.f * ls, rowHovered ? Rgba(0x0284C7, 0.30f) : Rgba(0x0284C7, 0.20f));
            c.Stroke(rr, 12.f * ls, Rgba(0x38BDF8, 0.55f), 1.f);
        } else {
            c.Fill(rr, 12.f * ls, Rgba(0xFFFFFF, 0.06f));
        }

        const std::wstring title = app.processCount > 1 ? (app.appName + L" ×" + std::to_wstring(app.processCount)) : app.appName;
        const float nameRight = w - 162.f * ls;
        c.Text(title, D2D1::RectF(24.f * ls, y + 4.f * ls, nameRight, y + 22.f * ls), TitleFont(12.f),
               app.isFrozen ? Rgba(0xBAE6FD, 0.98f) : Rgba(0xFFFFFF, 0.96f), DWRITE_FONT_WEIGHT_SEMI_BOLD);

        const uint64_t primaryVal = memSortByCommit_ ? app.privateCommitBytes : app.privateWorkingSetBytes;
        const uint64_t secondaryVal = memSortByCommit_ ? app.privateWorkingSetBytes : app.privateCommitBytes;
        const float ratio = std::clamp(static_cast<float>(static_cast<double>(primaryVal) / static_cast<double>(peakVal)), 0.03f, 1.0f);
        const float barLeft = 24.f * ls;
        const float barMaxW = (std::max)(40.f * ls, nameRight - barLeft - 8.f * ls);
        const D2D1_RECT_F trackRc = D2D1::RectF(barLeft, y + 27.f * ls, barLeft + barMaxW, y + 30.f * ls);
        const D2D1_RECT_F fillRc = D2D1::RectF(barLeft, y + 27.f * ls, barLeft + barMaxW * ratio, y + 30.f * ls);
        c.Fill(trackRc, 1.5f * ls, Rgba(0xFFFFFF, 0.10f));
        c.Fill(fillRc, 1.5f * ls, app.isFrozen ? Rgba(0x38BDF8, 0.92f) : (memSortByCommit_ ? Rgba(0x60A5FA, 0.90f) : Rgba(0x34D399, 0.90f)));

        c.Text(FormatMemoryBytes(primaryVal), D2D1::RectF(nameRight + 4.f * ls, y + 4.f * ls, w - 68.f * ls, y + 21.f * ls), TitleFont(11.8f),
               Rgba(0xFFFFFF, 0.95f), DWRITE_FONT_WEIGHT_SEMI_BOLD, 2);
        const std::wstring subTxt = std::wstring(memSortByCommit_ ? Tr(L"Priv ") : Tr(L"Commit ")) + FormatMemoryBytes(secondaryVal);
        c.Text(subTxt, D2D1::RectF(nameRight + 4.f * ls, y + 21.f * ls, w - 68.f * ls, y + 35.f * ls), UiFont(9.8f), Rgba(0xA6B0C3, 0.88f),
               DWRITE_FONT_WEIGHT_NORMAL, 2);

        const D2D1_RECT_F fBtn = D2D1::RectF(w - 62.f * ls, y + 7.f * ls, w - 20.f * ls, y + rowH - 7.f * ls);
        if (app.canFreeze || app.isFrozen) {
            const D2D1_COLOR_F fBg = app.isFrozen
                ? (rowHovered ? Rgba(0x0EA5E9, 0.85f) : Rgba(0x0284C7, 0.72f))
                : (rowHovered ? Rgba(0x38BDF8, 0.34f) : Rgba(0xFFFFFF, 0.12f));
            c.Fill(fBtn, 9.f * ls, fBg);
            c.Text(app.isFrozen ? Tr(L"Thaw") : Tr(L"Freeze"), fBtn, UiFont(10.5f),
                   app.isFrozen ? Rgba(0xFFFFFF, 0.98f) : Rgba(0xBAE6FD, 0.95f), DWRITE_FONT_WEIGHT_SEMI_BOLD, 1);
            hits_.push_back({fBtn, freezeId});
        } else {
            c.Text(L"—", fBtn, UiFont(10.5f), Rgba(0x64748B, 0.6f), DWRITE_FONT_WEIGHT_NORMAL, 1);
        }
        y += rowStep;
    }
    c.Unclip();
}

std::wstring DynamicIsland::HitAt(POINT pt) const
{
    const float x = float(pt.x) / scale_;
    const float y = float(pt.y) / scale_;
    for (const Hit& h : hits_) {
        if (PointIn(h.rect, x, y))
            return h.id;
    }
    return {};
}

void DynamicIsland::ClickHit(const std::wstring& id)
{
    if (id.empty())
        return;
    Log(L"island: click id=%s", id.c_str());
    if (id == L"translate" || id == L"open-translate") {
        SetMode(Mode::Collapsed);
        if (onOpenTranslate)
            onOpenTranslate();
        return;
    }
    if (id == L"open-clipboard") {
        SetMode(Mode::Collapsed);
        if (onOpenClipboard)
            onOpenClipboard();
        return;
    }
    if (id == L"open-screenshot" || id == L"pill-screenshot") {
        CollapseImmediate();
        if (onOpenScreenshot)
            onOpenScreenshot();
        return;
    }
    if (id == L"pill-memclean") {
        CollapseImmediate();
        if (onOpenMemClean)
            onOpenMemClean();
        return;
    }
    if (id == L"open-workspace") {
        SetMode(Mode::Collapsed);
        if (onOpenWorkspace)
            onOpenWorkspace(0);
        return;
    }
    if (id == L"tool-offwork") {
        SetMode(Mode::Collapsed);
        if (onOpenSettings)
            onOpenSettings();
        return;
    }
    if (id == L"pill-shelf") {
        tab_ = Tab::Shelf;
        surface_.Invalidate();
        return;
    }
    if (id == L"pill-agents") {
        tab_ = Tab::Agents;
        surface_.Invalidate();
        return;
    }
    if (id == L"pill-mail") {
        tab_ = Tab::Mail;
        surface_.Invalidate();
        return;
    }
    if (id == L"pill") {
        SetMode(mode_ == Mode::Expanded ? Mode::Collapsed : Mode::Expanded);
        return;
    }
    if (id == L"collapse" || id == L"banner-close") {
        SetMode(Mode::Collapsed);
        return;
    }
    if (id == L"settings") {
        SetMode(Mode::Collapsed);
        if (onOpenSettings)
            onOpenSettings();
        return;
    }
    if (id.starts_with(L"approve:") || id.starts_with(L"deny:")) {
        const bool allow = id.starts_with(L"approve:");
        const uint64_t apId = _wcstoui64(id.substr(allow ? 8 : 5).c_str(), nullptr, 10);
        if (onAgentResolve)
            onAgentResolve(apId, allow);
        return;
    }
    if (id.starts_with(L"qd-approve:") || id.starts_with(L"qd-deny:")) {
        const bool allow = id.starts_with(L"qd-approve:");
        const uint64_t qdId = _wcstoui64(id.substr(allow ? 11 : 8).c_str(), nullptr, 10);
        if (onQuickDropResolve)
            onQuickDropResolve(qdId, allow);
        return;
    }
    if (id == L"banner-activate") {
        if (bannerNotice_) {
            Notice copy = *bannerNotice_;
            SetMode(Mode::Collapsed);
            if (onActivateNotice)
                onActivateNotice(copy);
        }
        return;
    }
    if (id == L"tab-messages")
        tab_ = Tab::Messages, SyncMemoryTimer(), surface_.Invalidate();
    else if (id == L"tab-media")
        tab_ = Tab::Media, SyncMemoryTimer(), surface_.Invalidate();
    else if (id == L"tab-shelf")
        tab_ = Tab::Shelf, SyncMemoryTimer(), surface_.Invalidate();
    else if (id == L"tab-agents")
        tab_ = Tab::Agents, SyncMemoryTimer(), surface_.Invalidate();
    else if (id == L"tab-mail")
        tab_ = Tab::Mail, SyncMemoryTimer(), surface_.Invalidate();
    else if (id == L"tab-tools")
        tab_ = Tab::Tools, SyncMemoryTimer(), surface_.Invalidate();
    else if (id == L"tab-memory")
        tab_ = Tab::Memory, SyncMemoryTimer(), surface_.Invalidate();
    else if (id == L"mem-sort") {
        memSortByCommit_ = !memSortByCommit_;
        scrollMemory_ = 0.f;
        RefreshMemoryNow();
    } else if (id == L"mem-refresh") {
        RefreshMemoryNow();
    } else if (id == L"mem-clean") {
        if (onQuickSmartClean)
            onQuickSmartClean();
        RefreshMemoryNow();
    } else if (id.starts_with(L"mem-freeze:")) {
        const size_t idx = size_t(_wtoi(id.substr(11).c_str()));
        if (idx < memSnapshot_.apps.size() && onToggleAppFreeze) {
            const auto& app = memSnapshot_.apps[idx];
            if (app.canFreeze || app.isFrozen) {
                onToggleAppFreeze(app.primaryPid, app.primaryHwnd, app.isFrozen);
                RefreshMemoryNow();
            }
        }
    } else if (id == L"clear-notices") {
        notices_.clear();
        scrollMessages_ = 0.f;
        surface_.Invalidate();
    } else if (id.starts_with(L"notice:")) {
        const size_t idx = size_t(_wtoi(id.substr(7).c_str()));
        if (idx < notices_.size()) {
            notices_[idx].unread = false;
            Notice copy = notices_[idx];
            SetMode(Mode::Collapsed);
            if (onActivateNotice)
                onActivateNotice(copy);
        }
    } else if (id == L"shelf-clear") {
        shelfSending_ = false;
        if (onShelfClear)
            onShelfClear();
    } else if (id == L"shelf-send") {
        shelfPeers_ = onShelfPeers ? onShelfPeers() : std::vector<ShelfPeer>{};
        shelfSending_ = true;
        surface_.Invalidate();
    } else if (id == L"shelf-send-back") {
        shelfSending_ = false;
        surface_.Invalidate();
    } else if (id.starts_with(L"shelf-send-to:")) {
        const size_t idx = size_t(_wtoi(id.substr(14).c_str()));
        if (idx < shelfPeers_.size() && onShelfSend) {
            std::vector<std::wstring> paths;
            for (const auto& item : shelfItems_)
                if (item.exists)
                    paths.push_back(item.path);
            if (!paths.empty()) {
                onShelfSend(shelfPeers_[idx].fingerprint, paths);
                shelfSending_ = false;
                SetMode(Mode::Collapsed);
            }
        }
    } else if (id.starts_with(L"shelf-del:")) {
        const int64_t itemId = _wtoi64(id.substr(10).c_str());
        if (onShelfRemove)
            onShelfRemove(itemId);
    } else if (id.starts_with(L"shelf-row:")) {
        const size_t idx = size_t(_wtoi(id.substr(10).c_str()));
        if (idx < shelfItems_.size() && shelfItems_[idx].exists) {
            const std::wstring args = L"/select,\"" + shelfItems_[idx].path + L"\"";
            ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
            SetMode(Mode::Collapsed);
        }
    } else if (id == L"mail-sync") {
        if (onMailSync)
            onMailSync();
    } else if (id == L"mail-compose") {
        SetMode(Mode::Collapsed);
        if (onMailCompose)
            onMailCompose(L"", L"", L"");
    } else if (id.starts_with(L"mail-reply:")) {
        const size_t idx = size_t(_wtoi(id.substr(11).c_str()));
        if (idx < mailMessages_.size() && onMailCompose) {
            const auto& m = mailMessages_[idx];
            SetMode(Mode::Collapsed);
            onMailCompose(m.accountId, m.fromAddr, L"Re: " + m.subject);
        }
    } else if (id.starts_with(L"mail:")) {
        const size_t idx = size_t(_wtoi(id.substr(5).c_str()));
        if (idx < mailMessages_.size() && onMailMarkRead) {
            onMailMarkRead(mailMessages_[idx].accountId, mailMessages_[idx].uid);
        }
    } else if (id == L"media-prev" && onMediaCommand) {
        onMediaCommand(MediaCommand::Previous);
    } else if (id == L"media-play" && onMediaCommand) {
        onMediaCommand(MediaCommand::PlayPause);
    } else if (id == L"media-next" && onMediaCommand) {
        onMediaCommand(MediaCommand::Next);
    } else if (id == L"media-app" && onMediaCommand) {
        SetMode(Mode::Collapsed);
        onMediaCommand(MediaCommand::ActivateApp);
    } else if (id == L"wp-bgm-prev" && onWallpaperBgmCommand) {
        onWallpaperBgmCommand(L"prev");
    } else if (id == L"wp-bgm-play" && onWallpaperBgmCommand) {
        onWallpaperBgmCommand(L"toggle");
    } else if (id == L"wp-bgm-next" && onWallpaperBgmCommand) {
        onWallpaperBgmCommand(L"next");
    }
}

bool DynamicIsland::Message(UINT m, WPARAM w, LPARAM l, LRESULT& result)
{
    result = 0;
    if (m == kMsgGenieSettle) {
        if (enabled_ && !shutdown_ && !genie_.active)
            UpdatePlacementAndShow(true);
        return true;
    }
    if (m == WM_TIMER)
        return HandleTimerMessage(w);
    if (m == WM_DISPLAYCHANGE || m == WM_DPICHANGED) {
        RefreshDisplays();
        return true;
    }
    return HandleMouseMessage(m, w, POINT{GET_X_LPARAM(l), GET_Y_LPARAM(l)});
}

bool DynamicIsland::HandleTimerMessage(WPARAM w)
{
    if (w == kBannerTimer) {
        KillTimer(surface_.Hwnd(), kBannerTimer);
        if (mode_ == Mode::Banner && agentApprovals_.empty() && quickDropApprovals_.empty())
            SetMode(Mode::Collapsed);
        return true;
    }
    if (w == kHoverTimer) {
        KillTimer(surface_.Hwnd(), kHoverTimer);
        // During an OLE drag the mouse messages go to the drag source, so tracking_
        // stays false; the drag-hover flag takes its place for that case.
        if (enabled_ && hoverExpand_ && mode_ == Mode::Collapsed && (tracking_ || oleDragOver_)) {
            // Hovering with a file lands on the transit shelf; a plain hover keeps the current tab.
            if (oleDragOver_)
                tab_ = Tab::Shelf;
            SetMode(Mode::Expanded);
        }
        return true;
    }
    if (w == kLeaveTimer) {
        KillTimer(surface_.Hwnd(), kLeaveTimer);
        if (enabled_ && mode_ == Mode::Expanded && dragCandidateId_.empty()) {
            POINT cur{};
            if (GetCursorPos(&cur)) {
                RECT safePanel = surface_.Rect();
                InflateRect(&safePanel, int(std::lround(6.f * scale_)), int(std::lround(6.f * scale_)));
                RECT safePill = lastCollapsedRect_;
                InflateRect(&safePill, int(std::lround(4.f * scale_)), int(std::lround(4.f * scale_)));
                if (PtInRect(&safePanel, cur) || PtInRect(&safePill, cur))
                    return true;
            }
            SetMode(Mode::Collapsed);
        }
        return true;
    }
    if (w == kGuardTimer) {
        if (!enabled_)
            return true;
        const bool blocked = FullscreenBlocks(mode_ == Mode::Banner);
        if (blocked && surface_.Visible())
            surface_.Hide(false);
        else if (!blocked && !surface_.Visible())
            UpdatePlacementAndShow(true);
        else if (!blocked && embeddedActive_ && surface_.Visible())
            surface_.RaiseTopmost();
        return true;
    }
    if (w == kMemRefreshTimer) {
        if (enabled_ && !shutdown_ && mode_ == Mode::Expanded && tab_ == Tab::Memory)
            RefreshMemoryNow();
        else
            KillTimer(surface_.Hwnd(), kMemRefreshTimer);
        return true;
    }
    return false;
}

bool DynamicIsland::HandleMouseMessage(UINT m, WPARAM w, POINT pt)
{
    switch (m) {
    case WM_MOUSEMOVE: {
        if (!dragCandidateId_.empty() && (w & MK_LBUTTON)) {
            if (std::abs(pt.x - dragStart_.x) >= 6 || std::abs(pt.y - dragStart_.y) >= 6) {
                const std::wstring did = std::move(dragCandidateId_);
                dragCandidateId_.clear();
                pressedId_.clear();
                std::vector<std::wstring> paths;
                if (did == L"shelf-drag-all") {
                    for (const auto& it : shelfItems_)
                        if (it.exists)
                            paths.push_back(it.path);
                } else if (did.starts_with(L"shelf-row:")) {
                    const size_t idx = size_t(_wtoi(did.substr(10).c_str()));
                    if (idx < shelfItems_.size() && shelfItems_[idx].exists)
                        paths.push_back(shelfItems_[idx].path);
                }
                if (!paths.empty())
                    StartFilesDrag(surface_.Hwnd(), paths);
                return true;
            }
        }
        if (!tracking_) {
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, surface_.Hwnd(), 0};
            tracking_ = TrackMouseEvent(&tme) != FALSE;
            KillTimer(surface_.Hwnd(), kLeaveTimer);
            if (hoverExpand_ && mode_ == Mode::Collapsed && !genie_.active && !hoverReentryRequired_)
                SetTimer(surface_.Hwnd(), kHoverTimer, kHoverDelayMs, nullptr);
        }
        const std::wstring hit = HitAt(pt);
        if (hit != hoverId_) {
            hoverId_ = hit;
            surface_.Invalidate();
        }
        return true;
    }
    case WM_MOUSELEAVE:
        tracking_ = false;
        hoverReentryRequired_ = false;
        KillTimer(surface_.Hwnd(), kHoverTimer);
        if (!hoverId_.empty() || !pressedId_.empty()) {
            hoverId_.clear();
            pressedId_.clear();
            surface_.Invalidate();
        }
        if (mode_ == Mode::Expanded && dragCandidateId_.empty())
            SetTimer(surface_.Hwnd(), kLeaveTimer, kLeaveDelayMs, nullptr);
        return true;
    case WM_LBUTTONDOWN:
        pressedId_ = HitAt(pt);
        if (pressedId_ == L"shelf-drag-all" || pressedId_.starts_with(L"shelf-row:")) {
            dragCandidateId_ = pressedId_;
            dragStart_ = pt;
            SetCapture(surface_.Hwnd());
        }
        return true;
    case WM_LBUTTONUP: {
        dragCandidateId_.clear();
        if (GetCapture() == surface_.Hwnd())
            ReleaseCapture();
        const std::wstring up = HitAt(pt);
        const bool same = !pressedId_.empty() && pressedId_ == up;
        pressedId_.clear();
        if (same)
            ClickHit(up);
        return true;
    }
    case WM_RBUTTONUP:
        if (mode_ == Mode::Banner || mode_ == Mode::Expanded) {
            if (agentApprovals_.empty())
                SetMode(Mode::Collapsed);
        }
        return true;
    case WM_MOUSEWHEEL: {
        if (mode_ != Mode::Expanded)
            return false;
        const float ls = LayoutScale();
        const float delta = float(GET_WHEEL_DELTA_WPARAM(w)) * 0.4f;
        if (tab_ == Tab::Messages && notices_.size() > 3) {
            const float maxScroll = std::max(0.f, float(notices_.size()) * 56.f * ls - 220.f * ls);
            scrollMessages_ = std::clamp(scrollMessages_ - delta, 0.f, maxScroll);
            surface_.Invalidate();
            return true;
        }
        if (tab_ == Tab::Shelf && shelfItems_.size() > 4) {
            const float maxScroll = std::max(0.f, float(shelfItems_.size()) * 44.f * ls - 210.f * ls);
            scrollShelf_ = std::clamp(scrollShelf_ - delta, 0.f, maxScroll);
            surface_.Invalidate();
            return true;
        }
        if (tab_ == Tab::Agents) {
            const float total = float(agentApprovals_.size()) * 78.f * ls + float(agentSessions_.size()) * 54.f * ls;
            const float maxScroll = std::max(0.f, total - 240.f * ls);
            scrollAgents_ = std::clamp(scrollAgents_ - delta, 0.f, maxScroll);
            surface_.Invalidate();
            return true;
        }
        if (tab_ == Tab::Mail && mailMessages_.size() > 4) {
            const float maxScroll = std::max(0.f, float(mailMessages_.size()) * 54.f * ls - 210.f * ls);
            scrollMail_ = std::clamp(scrollMail_ - delta, 0.f, maxScroll);
            surface_.Invalidate();
            return true;
        }
        if (tab_ == Tab::Memory && !memSnapshot_.apps.empty()) {
            const float viewH = std::max(60.f * ls, contentH_ - 104.f * ls);
            const float maxScroll = std::max(0.f, float(memSnapshot_.apps.size()) * 42.f * ls - viewH);
            scrollMemory_ = std::clamp(scrollMemory_ - delta, 0.f, maxScroll);
            surface_.Invalidate();
            return true;
        }
        return false;
    }
    default: return false;
    }
}

} // namespace atrium
