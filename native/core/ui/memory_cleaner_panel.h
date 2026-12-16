#pragma once

#include "settings.h"
#include "shell/memory_cleaner.h"
#include "ui/surface.h"

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace atrium {

class MemoryCleanerPanel {
public:
    MemoryCleanerPanel(HINSTANCE instance, HWND hostHwnd);
    ~MemoryCleanerPanel();
    MemoryCleanerPanel(const MemoryCleanerPanel&) = delete;
    MemoryCleanerPanel& operator=(const MemoryCleanerPanel&) = delete;

    void Apply(const Settings& s);
    void Open();
    void Close();
    void Toggle();
    bool Visible() const { return surface_.Visible(); }

    void TriggerCleanAsync(MemoryCleanMode mode, bool isManual);
    bool HandleHostTimer(WPARAM timerId);
    bool HandleHotkey(WPARAM hotkeyId);
    void HandleCleanDone(std::unique_ptr<MemoryCleanResult> res, bool shouldNotify);

    std::wstring StatusJson() const;
    void ReloadLanguage();
    void Shutdown();

    std::function<void(const MemoryCleanerConfig&)> onConfigEdited;
    std::function<void(const std::wstring& title, const std::wstring& body)> onNotify;
    std::function<void()> onOpenSettings;
    std::function<AppMemorySnapshot(bool sortByCommit)> onQueryAppMemory;
    std::function<void(DWORD pid, HWND hwnd, bool currentlyFrozen)> onToggleAppFreeze;

private:
    struct Hit {
        D2D1_RECT_F rect{};
        std::wstring id;
    };

    static constexpr float kPanelW = 420.0f;
    static constexpr float kPanelH = 664.0f;
    static constexpr float kCornerDip = 24.0f;
    static constexpr UINT_PTR kUiRefreshTimer = 0x5E22;
    static constexpr UINT_PTR kAnimTimer = 0x5E23;
    static constexpr UINT_PTR kHostGuardTimer = 0x5E21;
    static constexpr int kHotkeyOpenPanel = 0x5E20;

    void Paint(Canvas& c);
    bool Message(UINT m, WPARAM w, LPARAM l, LRESULT& result);
    std::wstring HitAt(POINT pt) const;
    void ActivateHit(const std::wstring& id);
    void SyncHotkey();
    void UnregisterHotkey();
    void UpdateGuardTimer();
    void RefreshSnapshotAndGameState(bool checkGame);
    void JoinWorker();
    void EmitConfigEdited();

    HWND hostHwnd_ = nullptr;
    Surface surface_;

    MemoryCleanerConfig config_;
    std::wstring hotkeyStr_ = L"Ctrl+Alt+M";
    bool hotkeyRegistered_ = false;
    bool bgTimerActive_ = false;
    bool shutdown_ = false;
    bool remoteVisible_ = false;
    float radius_ = kCornerDip;

    MemorySnapshot snapshot_{};
    AppMemorySnapshot appSnapshot_{};
    MemoryCleanResult lastResult_{};
    bool hasResult_ = false;
    bool isAdmin_ = false;
    bool gameActive_ = false;
    bool wasInGame_ = false;
    std::wstring gameReason_;
    ULONGLONG lastAutoCleanTick_ = 0;
    ULONGLONG openedTick_ = 0;

    std::atomic_bool cleaning_{false};
    std::atomic_bool pendingNotify_{false};
    std::thread worker_;

    float animatedPercent_ = 0.0f;
    bool animTimerActive_ = false;
    bool tracking_ = false;
    bool dragging_ = false;
    POINT dragCursorStart_{};
    RECT dragRectStart_{};
    std::wstring hoverId_;
    std::wstring pressedId_;
    std::vector<Hit> hits_;
};

} // namespace atrium
