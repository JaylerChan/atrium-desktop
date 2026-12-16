// Floating GlassStats performance monitor overlay rendered on an Atrium Surface.
#pragma once

#include "settings.h"
#include "shell/fps_etw.h"
#include "shell/hardware_telemetry.h"
#include "ui/glass_menu.h"
#include "ui/surface.h"

#include <windows.h>
#include <dwrite_3.h>
#include <winrt/base.h>

#include <array>
#include <functional>
#include <map>
#include <string>

namespace atrium {

class StatsOverlay {
public:
    static constexpr int kHotkeyToggleVisible = 0x5301;
    static constexpr int kHotkeyToggleClickThrough = 0x5302;

    StatsOverlay(HINSTANCE instance, HWND hostHwnd, GlassMenu* menu);
    ~StatsOverlay();
    StatsOverlay(const StatsOverlay&) = delete;
    StatsOverlay& operator=(const StatsOverlay&) = delete;

    void Apply(const Settings& s);
    bool HandleHotkey(WPARAM hotkeyId);
    bool HandleHostTimer(WPARAM timerId);
    void OpenContextMenuAt(POINT screenPt) { ShowContextMenu(screenPt); }
    void RefreshDisplays();
    void OnThemeOrWorkAreaChanged();
    void ReloadLanguage();
    void Shutdown();

    std::function<void(int x, int y)> onMoved;
    std::function<void()> onResetPosition;
    std::function<void(bool clickThrough)> onClickThroughChanged;
    std::function<void(bool showVram)> onShowVramChanged;
    std::function<void(const std::wstring& placement)> onPlacementChanged;
    std::function<void(const std::wstring& full, const std::wstring& compact)> onMenuBarStats;
    std::function<void()> onOpenMemClean;
    std::function<void()> onQuickMemClean;
    std::function<void()> onOpenSettings;

private:
    enum MenuCmd : int {
        CmdClickThrough = 1,
        CmdShowVram,
        CmdSwitchPlacement,
        CmdResetPos,
        CmdQuickMemClean,
        CmdOpenMemClean,
        CmdOpenSettings,
        CmdHideOverlay,
    };

    static void CALLBACK WinEvent(HWINEVENTHOOK hook, DWORD event, HWND hwnd, LONG idObject, LONG idChild, DWORD thread, DWORD time);
    void SyncHooks();
    void UnhookEvents();
    void ScheduleTopmostCheck(const wchar_t* why);
    void GuardStacking(const wchar_t* why, bool force = false);
    void ForceRaiseTopmost(HWND cover);

    void ReconcileState(bool forceReposition);
    void SyncHotkeys();
    void UnregisterHotkeys();
    void SampleTelemetry();
    void PublishMenuBarStats(bool clear);
    void SampleAndPaint(bool repositionOnWidthChange);
    void ComputeLayoutDip();
    float MonitorScaleAt(int x, int y, HMONITOR* outMonitor = nullptr) const;
    RECT TargetRectPx(float& outScale) const;
    void ClampToWorkArea(HMONITOR monitor, int w, int h, int& x, int& y) const;
    void ShowContextMenu(POINT screenPt);
    bool HandleSurfaceMessage(UINT m, WPARAM w, LPARAM l, LRESULT& result);
    void UpdateSurroundingLuma(const RECT& pillRect, bool force = false);
    void Paint(Canvas& c);

    HWND hostHwnd_ = nullptr;
    GlassMenu* menu_ = nullptr;
    Surface surface_;
    TelemetryReader telemetry_;
    FpsEtwMonitor fps_;
    winrt::com_ptr<IDWriteFactory> dwrite_;

    bool enabled_ = false;
    bool hiddenByHotkey_ = false;
    bool clickThrough_ = true;
    std::wstring placement_ = L"floating"; // floating | menubar
    bool menuBarOn_ = false;
    std::wstring glassMode_ = L"crystal"; // liquid | crystal | frosted
    std::wstring theme_ = L"auto";        // auto | dark | light
    int scalePct_ = 150;
    int refreshMs_ = 1000;
    bool showVram_ = true;
    bool hotkeys_ = true;
    bool remoteVisible_ = false;
    bool surroundingLightBg_ = false;
    ULONGLONG lastLumaSampleMs_ = 0;
    HWND lastLumaFg_ = nullptr;
    bool customPos_ = false;
    int posX_ = 0;
    int posY_ = 0;

    bool telemetryReady_ = false;
    bool hotkeysRegistered_ = false;
    bool timerActive_ = false;
    bool hostTimerActive_ = false;
    bool shutdown_ = false;

    TelemetrySnapshot lastSnap_{};
    int lastFps_ = -1;
    bool lastEtwActive_ = false;
    bool hasSample_ = false;

    // Layout metrics in DIP.
    float segW_[4]{};
    float padX_ = 0.0f;
    float endPadX_ = 0.0f;
    float segGapX_ = 0.0f;
    float lblFontDip_ = 9.75f;
    float valFontDip_ = 12.0f;
    float contentWDip_ = 280.0f;
    float contentHDip_ = 51.0f;
    int lastMeasuredScalePct_ = -1;
    bool lastMeasuredShowVram_ = true;
    bool lastMeasuredGpuAvail_ = true;

    bool dragging_ = false;
    bool movedDuringDrag_ = false;
    POINT dragCursorStart_{};
    RECT dragStartRect_{};

    std::array<HWINEVENTHOOK, 4> hooks_{};
    std::map<HWND, std::pair<int, ULONGLONG>> raises_;
    HWND lastCover_ = nullptr;
    bool inTopmostBounce_ = false;
};

} // namespace atrium
