// Top Dynamic Island surface: collapsed pill embedded in top MenuBar center (or floating),
// transient notification/approval banners, and 6-tab expanded panel (Messages/Media/Shelf/Agents/Mail/Tools).
#pragma once

#include "notice.h"
#include "settings.h"
#include "shell/agent_monitor.h"
#include "shell/file_shelf.h"
#include "shell/mail_client.h"
#include "shell/media_snapshot.h"
#include "shell/memory_cleaner.h"
#include "shell/quick_drop_service.h"
#include "ui/surface.h"

#include <d2d1_1.h>
#include <oleidl.h>
#include <winrt/base.h>
#include <windows.h>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace atrium {

class DynamicIsland {
public:
    explicit DynamicIsland(HINSTANCE instance);
    ~DynamicIsland();
    DynamicIsland(const DynamicIsland&) = delete;
    DynamicIsland& operator=(const DynamicIsland&) = delete;

    std::function<RECT()> menuBarRect;
    std::function<float()> menuBarHeightDip;
    std::function<void()> onPlacementChanged;
    std::function<bool(const Notice&)> onActivateNotice;
    std::function<void(MediaCommand)> onMediaCommand;
    std::function<void()> onOpenTranslate;
    std::function<void()> onOpenClipboard;
    std::function<void()> onOpenScreenshot;
    std::function<void(int tabIndex)> onOpenWorkspace;
    std::function<void()> onOpenMemClean;
    std::function<void()> onOpenSettings;
    // QuickDrop send from the shelf tab: list nearby devices and send the shelved files to one.
    struct ShelfPeer {
        std::wstring alias;
        std::wstring fingerprint;
        std::wstring detail;
    };
    std::function<std::vector<ShelfPeer>()> onShelfPeers;
    std::function<void(const std::wstring&, const std::vector<std::wstring>&)> onShelfSend;
    std::function<void(const std::vector<std::wstring>&)> onShelfDropPaths;
    std::function<void(int64_t)> onShelfRemove;
    std::function<void()> onShelfClear;
    std::function<void(uint64_t, bool)> onAgentResolve;
    std::function<void(uint64_t, bool)> onQuickDropResolve;
    std::function<void()> onMailSync;
    std::function<void(const std::wstring&, uint32_t)> onMailMarkRead;
    std::function<void(const std::wstring&, const std::wstring&, const std::wstring&)> onMailCompose;
    std::function<AppMemorySnapshot(bool sortByCommit)> onQueryAppMemory;
    std::function<void()> onQuickSmartClean;
    std::function<void(DWORD pid, HWND hwnd, bool currentlyFrozen)> onToggleAppFreeze;
    std::function<void(const std::wstring& op)> onWallpaperBgmCommand;

    struct WallpaperBgmState {
        bool active = false;
        bool playing = false;
        bool showInIsland = false;
        std::wstring title;
        std::wstring artist;
        std::wstring format;
        int trackIndex = 0;
        int trackCount = 0;
        bool operator==(const WallpaperBgmState&) const = default;
    };

    void Apply(const Settings& s);
    void SyncPlacement();
    void RefreshDisplays();
    void ReloadLanguage();
    void ToggleExpand();
    void Shutdown();

    void PostNotice(const Notice& n, bool silent);
    void WithdrawNotice(const Notice& n);
    void SetMedia(const MediaSnapshot& snapshot);
    void SetWallpaperBgm(const WallpaperBgmState& state);
    void SetWarmStatus(bool warmReady);
    void SetClipboardCount(int count);
    void SetProductivityState(int openTodos, const std::wstring& activeTimerLabel);
    void SetShelfItems(std::vector<ShelfItem> items);
    void SetAgentsState(std::vector<AgentSession> sessions, std::vector<AgentApproval> approvals);
    void SetQuickDropApprovals(std::vector<QuickDropApproval> approvals);
    void SetMailMessages(std::vector<MailMessage> messages, int unreadCount);
    void SetMemCleanEnabled(bool on) { memCleanEnabled_ = on; }

    // Used by IslandDropTarget and non-elevated DesktopAgent bridge
    RECT DropRect() const { return surface_.Visible() ? surface_.Rect() : RECT{}; }
    void OnOleDragHover(bool entering);
    void OnOleDropPaths(const std::vector<std::wstring>& paths);

private:
    enum class Mode { Collapsed, Banner, Expanded };
    enum class Tab { Messages, Media, Shelf, Agents, Mail, Tools, Memory };
    struct Hit {
        D2D1_RECT_F rect{};
        std::wstring id;
    };

    void EnsureDropRegistered();
    void UpdatePlacementAndShow(bool forceReposition = false);
    void SetMode(Mode mode);
    void CollapseImmediate();
    void ComputeLayoutSize(Mode mode, float barHDip, bool embedded, float& outWDip, float& outHDip) const;
    float FontScale() const { return float(std::clamp(fontSize_, 11, 20)) / 13.f; }
    float LayoutScale() const { return std::clamp(1.f + (FontScale() - 1.f) * 0.65f, 0.92f, 1.40f); }
    float UiFont(float base) const { return base * FontScale(); }
    float TitleFont(float base) const { return base * (1.f + (FontScale() - 1.f) * 0.35f); }
    double GenieDurationMs() const;
    float CurrentGenieT(double nowMs) const;
    void StartGenieTransition(Mode fromMode, Mode toMode);
    bool EnsureGenieBitmap(Canvas& c, int bw, int bh);
    void PaintGenieTransition(Canvas& c, float t);
    bool FullscreenBlocks(bool forBanner) const;
    int UnreadCount() const;
    std::wstring OffWorkStatusText() const;

    void Paint(Canvas& c);
    void PaintCollapsed(Canvas& c, float w, float h);
    void PaintBanner(Canvas& c, float w, float h);
    void PaintExpanded(Canvas& c, float w, float h);
    void PaintMessagesTab(Canvas& c, float w, float bodyTop, float bodyBottom);
    void PaintMediaTab(Canvas& c, float w, float bodyTop, float bodyBottom);
    void PaintShelfTab(Canvas& c, float w, float bodyTop, float bodyBottom);
    void PaintAgentsTab(Canvas& c, float w, float bodyTop, float bodyBottom);
    void PaintMailTab(Canvas& c, float w, float bodyTop, float bodyBottom);
    void PaintToolsTab(Canvas& c, float w, float bodyTop, float bodyBottom);
    void PaintMemoryTab(Canvas& c, float w, float bodyTop, float bodyBottom);
    void SyncMemoryTimer();
    void RefreshMemoryNow();

    bool Message(UINT m, WPARAM w, LPARAM l, LRESULT& result);
    bool HandleMouseMessage(UINT m, WPARAM w, POINT pt);
    bool HandleTimerMessage(WPARAM w);
    std::wstring HitAt(POINT pt) const;
    void ClickHit(const std::wstring& id);

    Surface surface_;
    bool enabled_ = true;
    bool embedMenuBar_ = true;
    bool hoverExpand_ = true;
    bool oleDragOver_ = false;
    bool shelfSending_ = false;
    std::vector<ShelfPeer> shelfPeers_;
    bool genieEffect_ = true;
    std::wstring genieSpeed_ = L"fast";
    int fontSize_ = 13;
    int previewSeconds_ = 5;
    bool hideBody_ = false;
    bool notifyFullscreen_ = false;
    bool translateEnabled_ = true;
    std::wstring translateBackend_ = L"codebuddy";
    bool warmReady_ = false;
    bool clipboardEnabled_ = true;
    int clipboardCount_ = 0;
    int openTodos_ = 0;
    std::wstring activeTimerLabel_;
    bool screenshotEnabled_ = true;
    bool fileShelfEnabled_ = true;
    bool agentEnabled_ = true;
    bool mailEnabled_ = false;
    bool memCleanEnabled_ = true;
    std::wstring offWorkTime_ = L"18:00";
    std::wstring screenshotHotkey_ = L"Alt+Shift+A";
    bool shutdown_ = false;

    Mode mode_ = Mode::Collapsed;
    Tab tab_ = Tab::Messages;
    std::vector<Notice> notices_;
    std::optional<Notice> bannerNotice_;
    MediaSnapshot media_;
    WallpaperBgmState wallpaperBgm_;
    std::vector<ShelfItem> shelfItems_;
    std::vector<AgentSession> agentSessions_;
    std::vector<AgentApproval> agentApprovals_;
    std::vector<QuickDropApproval> quickDropApprovals_;
    std::vector<MailMessage> mailMessages_;
    int mailUnread_ = 0;
    AppMemorySnapshot memSnapshot_;
    bool memSortByCommit_ = false;
    ULONGLONG memLastRefreshMs_ = 0;

    std::vector<Hit> hits_;
    std::wstring hoverId_;
    std::wstring pressedId_;
    bool tracking_ = false;
    bool hoverReentryRequired_ = false;
    bool dropHover_ = false;
    RECT lastCollapsedRect_{};
    bool oleReady_ = false;
    bool dropRegistered_ = false;
    winrt::com_ptr<IDropTarget> dropTarget_;
    POINT dragStart_{};
    std::wstring dragCandidateId_;

    float scrollMessages_ = 0.f;
    float scrollShelf_ = 0.f;
    float scrollAgents_ = 0.f;
    float scrollMail_ = 0.f;
    float scrollMemory_ = 0.f;

    float contentW_ = 180.f;
    float contentH_ = 22.f;
    float scale_ = 1.f;
    bool embeddedActive_ = false;
    float lastBarHDip_ = 24.f;

    struct GenieTransition {
        bool active = false;
        bool dirty = false;
        Mode panelMode = Mode::Expanded;
        float startT = 1.f;
        float endT = 0.f;
        double startMs = 0.0;
        double durationMs = 280.0;
        float wDip = 508.f;
        float hDip = 338.f;
        float pillWDip = 188.f;
        std::optional<Notice> bannerNotice;
    };
    GenieTransition genie_;
    winrt::com_ptr<ID2D1Bitmap1> genieBitmap_;
    ID2D1DeviceContext* genieBitmapCtx_ = nullptr;
    int genieBitmapW_ = 0;
    int genieBitmapH_ = 0;
};

} // namespace atrium
