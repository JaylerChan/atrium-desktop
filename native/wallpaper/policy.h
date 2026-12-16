#pragma once
#include <windows.h>
#include <vector>

namespace atrium::wallpaper {
enum class Mode { Eco, Immersive };

struct Schedule {
    Mode mode{};
    unsigned fps = 0;
    bool suspended = false;
    bool operator==(const Schedule&) const = default;
};

int CoveredPercent(const RECT& area, const std::vector<RECT>& windows);
class Policy {
public:
    Schedule Update(int coverage, bool onAC, bool forcedPause, ULONGLONG now);

private:
    bool covered_ = false;
    bool forced_ = false;
    bool pending_ = false;
    ULONGLONG since_ = 0;
};
// Keep short task switches warm. A web runtime is shared across monitors.
class ReleaseDelay {
public:
    static constexpr ULONGLONG kDelayMs = 60000;
    bool Elapsed(bool allFrozen, ULONGLONG now)
    {
        if (!allFrozen) {
            Reset();
            return false;
        }
        if (!waiting_) {
            since_ = now;
            waiting_ = true;
        }
        return now - since_ >= kDelayMs;
    }
    void Reset() { waiting_ = false; }

private:
    ULONGLONG since_{};
    bool waiting_ = false;
};

struct ClickSequence {
    POINT previous{};
    ULONGLONG when{};
    bool pending = false;
    int Next(POINT pt, ULONGLONG now, UINT interval, LONG width, LONG height);
};
struct ClickGesture {
    bool pressed = false;
    bool moved = false;
    POINT start{};
    void Begin(POINT point)
    {
        pressed = true;
        moved = false;
        start = point;
    }
    void Move(POINT point, LONG dx, LONG dy);
    bool End(bool blank)
    {
        const bool click = pressed && blank && !moved;
        pressed = false;
        return click;
    }
};
} // namespace atrium::wallpaper
