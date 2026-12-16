// FancyZones-style Shift+Drag multi-window snap zones overlay and pure geometry helpers.
#pragma once

#include "shell/displays.h"
#include "shell/window_enhance_config.h"

#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>

#include <string>
#include <vector>

namespace atrium {

struct SnapHitResult {
    std::vector<size_t> zoneIndices;
    RECT unionRect{};
    bool valid = false;
};

// Pure testable geometry helpers.
RECT ComputeSnapWorkArea(const RECT& monitorBounds, const RECT& monitorWork, const std::vector<RECT>& occupiedAtriumRects);
std::vector<RECT> ComputeSnapZoneRects(const SnapZoneLayout& layout, const RECT& workArea, int gapPx);
SnapHitResult HitTestSnapZones(const SnapZoneLayout& layout, const RECT& workArea, int gapPx, POINT cursorPx, int mergeRadiusPx);
RECT ComputeDwmCompensatedWindowRect(const RECT& targetVisibleRect, const RECT& currentWindowRect, const RECT& currentExtendedFrame);

class SnapZonesOverlay {
public:
    SnapZonesOverlay(HINSTANCE instance, ID2D1Factory* d2dFactory, IDWriteFactory* dwFactory);
    ~SnapZonesOverlay();
    SnapZonesOverlay(const SnapZonesOverlay&) = delete;
    SnapZonesOverlay& operator=(const SnapZonesOverlay&) = delete;

    void Shutdown();

    void SetEnabled(bool enabled);
    bool Enabled() const { return enabled_; }
    void SetGapPx(int gapPx);
    void SetLayouts(const std::vector<SnapZoneLayout>& layouts, const std::wstring& activeId);
    const std::wstring& ActiveLayoutId() const { return activeLayoutId_; }

    // Called on EVENT_SYSTEM_MOVESIZESTART / END
    void OnMoveSizeStart(HWND hwnd);
    // Returns true if Snap Zones snapped the window on drop (so edge-hide skips it).
    bool OnMoveSizeEnd(HWND hwnd, const std::vector<DisplayInfo>& displays, const std::vector<RECT>& occupiedRects);
    // Called while dragging (every ~20ms) when draggingHwnd_ != nullptr.
    void PollDrag(const std::vector<DisplayInfo>& displays, const std::vector<RECT>& occupiedRects);
    // Returns the newly selected layout ID when mouse wheel cycles layouts during Shift-drag.
    std::wstring CycleLayout(int delta);

    bool IsDraggingWindow() const { return draggingHwnd_ != nullptr; }
    bool IsOverlayActive() const { return active_; }

private:
    const SnapZoneLayout* CurrentLayout() const;
    void HideOverlay();
    void PaintOverlay(const RECT& monitorBounds, const RECT& workArea, float scale, const SnapZoneLayout& layout,
                      const std::vector<RECT>& zoneRects, const SnapHitResult& hit);

    HINSTANCE instance_ = nullptr;
    ID2D1Factory* d2dFactory_ = nullptr;
    IDWriteFactory* dwFactory_ = nullptr;
    HWND overlayHwnd_ = nullptr;

    bool enabled_ = true;
    int gapPx_ = 8;
    std::vector<SnapZoneLayout> layouts_;
    std::wstring activeLayoutId_ = L"preset-3col";

    HWND draggingHwnd_ = nullptr;
    bool active_ = false;
    HMONITOR lastMonitor_ = nullptr;
    RECT lastWorkArea_{};
    std::wstring lastPaintedLayoutId_;
    std::vector<size_t> lastIndices_;
    bool shutdown_ = false;
};

} // namespace atrium
