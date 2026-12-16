// Pure helper logic for Stage Manager edge-reveal geometry and desktop-click vs. drag stowing.
#pragma once

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace atrium {

struct StageEdgeResult {
    bool atEdge = false;
    ULONGLONG dwellMs = 40;
};

inline StageEdgeResult EvaluateStageEdge(RECT monitorRect, RECT workRect, POINT cursor, bool onRight, bool adjacentAtPointerY, float scale, bool dragging,
                                         bool hasDragWindow, ULONGLONG outerDwellMs = 40, ULONGLONG seamDwellMs = 100, float seamDip = 14.0f)
{
    if ((dragging && !hasDragWindow) || !PtInRect(&monitorRect, cursor) || cursor.y >= workRect.bottom)
        return {false, outerDwellMs};
    if (adjacentAtPointerY) {
        const int bandPx = std::max(2, static_cast<int>(std::lround(seamDip * scale)));
        const bool hit = onRight ? (cursor.x >= monitorRect.right - bandPx) : (cursor.x < monitorRect.left + bandPx);
        return {hit, seamDwellMs};
    }
    const bool hit = onRight ? (cursor.x >= monitorRect.right - 2) : (cursor.x <= monitorRect.left + 1);
    return {hit, outerDwellMs};
}

enum class EdgeShelveZone { None = 0, Normal = 1, Freeze = 2, FreezeBreath = 3 };

// Evaluates which of the 3 pure-motion drag-to-edge shelve zones the cursor occupies,
// leaving a 48 DIP corner margin top/bottom so hot-corners stay unaffected, and yielding when
// Shift-drag Snap Zones is active.
inline EdgeShelveZone EvaluateStageEdgeShelveZone(RECT monitorRect, RECT workRect, POINT cursor, bool onRight, float scale, bool snapZonesActive)
{
    if (snapZonesActive || !PtInRect(&monitorRect, cursor))
        return EdgeShelveZone::None;
    const LONG marginPx = std::max<LONG>(48L, std::lround(48.0f * scale));
    const LONG top = workRect.top + marginPx;
    const LONG bottom = workRect.bottom - marginPx;
    if (bottom <= top + 60L || cursor.y < top || cursor.y >= bottom)
        return EdgeShelveZone::None;
    const LONG bandPx = std::max<LONG>(28L, std::lround(36.0f * scale));
    const bool inBand = onRight ? (cursor.x >= monitorRect.right - bandPx) : (cursor.x < monitorRect.left + bandPx);
    if (!inBand)
        return EdgeShelveZone::None;
    const LONG span = bottom - top;
    const LONG rel = cursor.y - top;
    if (rel * 3 < span)
        return EdgeShelveZone::Normal;
    if (rel * 3 < span * 2)
        return EdgeShelveZone::Freeze;
    return EdgeShelveZone::FreezeBreath;
}

struct StageDesktopStowState {
    ULONGLONG desktopSince = 0;
    bool onDesktop = false;
    bool buttonDown = false;
    bool dragMoved = false;
    bool suppressUntilNewClick = false;
    POINT pressPos{};
};

inline bool StepStageDesktopStow(StageDesktopStowState& state, bool atDesktop, bool buttonDownNow, POINT cursorPos, int dragThresholdX, int dragThresholdY,
                                 ULONGLONG now, ULONGLONG desktopMs)
{
    if (buttonDownNow && !state.buttonDown) {
        state.pressPos = cursorPos;
        state.dragMoved = false;
    } else if (buttonDownNow) {
        if (std::abs(cursorPos.x - state.pressPos.x) > dragThresholdX || std::abs(cursorPos.y - state.pressPos.y) > dragThresholdY)
            state.dragMoved = true;
    }
    const bool released = state.buttonDown && !buttonDownNow;
    state.buttonDown = buttonDownNow;

    if (!atDesktop) {
        state.desktopSince = 0;
        state.onDesktop = false;
        state.suppressUntilNewClick = false;
        return false;
    }
    if (buttonDownNow) {
        state.desktopSince = 0;
        if (state.dragMoved)
            state.suppressUntilNewClick = true;
        return false;
    }
    if (released) {
        if (state.dragMoved) {
            state.suppressUntilNewClick = true;
            state.desktopSince = 0;
            return false;
        }
        state.suppressUntilNewClick = false;
        state.onDesktop = false;
        state.desktopSince = now;
    }
    if (state.suppressUntilNewClick) {
        state.desktopSince = 0;
        return false;
    }
    if (state.desktopSince == 0)
        state.desktopSince = now;
    const bool desktop = now - state.desktopSince >= desktopMs;
    const bool trigger = desktop && !state.onDesktop;
    state.onDesktop = desktop;
    return trigger;
}

} // namespace atrium
