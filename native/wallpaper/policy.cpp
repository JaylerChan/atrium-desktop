#include "policy.h"
#include <algorithm>
#include <cstdlib>

namespace atrium::wallpaper {
int CoveredPercent(const RECT& area, const std::vector<RECT>& windows)
{
    if (windows.empty() || IsRectEmpty(&area))
        return 0;
    // Count the union, never the sum. Clip spanning windows independently on each screen.
    std::vector<RECT> clips;
    std::vector<LONG> xs;
    clips.reserve(windows.size());
    xs.reserve(windows.size() * 2);
    for (const auto& r : windows) {
        RECT c{};
        if (!IntersectRect(&c, &r, &area))
            continue;
        if (EqualRect(&c, &area))
            return 100;
        clips.push_back(c);
        xs.push_back(c.left);
        xs.push_back(c.right);
    }
    if (clips.empty())
        return 0;
    const long long full = static_cast<long long>(area.right - area.left) * (area.bottom - area.top);
    if (clips.size() == 1) {
        const auto& c = clips.front();
        return static_cast<int>(100LL * (c.right - c.left) * (c.bottom - c.top) / full);
    }
    std::ranges::sort(xs);
    std::ranges::sort(clips, {}, &RECT::top);
    long long pixels = 0;
    for (size_t i = 1; i < xs.size(); ++i) {
        if (xs[i] == xs[i - 1])
            continue;
        LONG last = area.top;
        for (const auto& r : clips) {
            if (r.left >= xs[i] || r.right <= xs[i - 1] || r.bottom <= last)
                continue;
            pixels += static_cast<long long>(xs[i] - xs[i - 1]) * (r.bottom - std::max(last, r.top));
            last = r.bottom;
        }
    }
    return static_cast<int>(100LL * pixels / full);
}

Schedule Policy::Update(int coverage, bool onAC, bool forcedPause, ULONGLONG now)
{
    const auto mode = onAC ? Mode::Immersive : Mode::Eco;
    if (forcedPause) {
        forced_ = true;
        pending_ = false;
        return {mode, 0, true};
    }
    const bool target = coverage >= 60;
    // Coming back from a lock, display-off or manual pause must not flash the wallpaper
    // for one polling interval under a still-covered desktop.
    if (forced_) {
        covered_ = target;
        forced_ = false;
    }
    if (covered_ == target) {
        pending_ = false;
    } else if (coverage >= 100 || coverage == 0 || (pending_ && now - since_ >= (target ? 700ULL : 250ULL))) {
        covered_ = target;
        pending_ = false;
    } else if (!pending_) {
        pending_ = true;
        since_ = now;
    }
    const unsigned fps = onAC ? (coverage < 30 ? 30u : 20u) : (coverage < 30 ? 12u : 8u);
    return {mode, covered_ ? 0U : fps, covered_};
}

int ClickSequence::Next(POINT pt, ULONGLONG now, UINT interval, LONG width, LONG height)
{
    const bool twice = pending && now - when <= interval && std::abs(pt.x - previous.x) <= width / 2 && std::abs(pt.y - previous.y) <= height / 2;
    pending = !twice;
    previous = pt;
    when = now;
    return twice ? 2 : 1;
}

void ClickGesture::Move(POINT point, LONG dx, LONG dy)
{
    if (pressed && (std::abs(point.x - start.x) >= dx || std::abs(point.y - start.y) >= dy))
        moved = true;
}
} // namespace atrium::wallpaper
