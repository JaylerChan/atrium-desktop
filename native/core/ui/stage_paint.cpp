// Stage Manager's strip and flight rendering (perspective cards, icons, fade-out blur, and window flights).
#include "ui/stage_manager.h"

#include "clock.h"
#include "render/genie_mesh.h"
#include "ui/stage_fade.h"

#include <dwmapi.h>

#include <algorithm>
#include <array>
#include <cmath>

namespace atrium {

namespace {

constexpr float kHoverTilt = 0.7f, kDepth = 340, kComeTilt = 34, kKeystone = 0.45f;
constexpr float kStackDx = 9, kStackDy = 8, kStackZ = 26;
constexpr float kShadowDrop = 6, kShadowAlpha = 0.5f;
constexpr double kFlightHoldMs = 150, kFlightFadeMs = 150, kFlightStepMs = 34;
constexpr float kRestoreAt = 0.86f;
constexpr UINT kFlightIdleMs = 8000;
constexpr float kCloseR = 11; // DIP

D2D1::Matrix4x4F Tilt(float cx, float cy, float ox, float oy, float angle, float depth, float z)
{
    using M = D2D1::Matrix4x4F;
    return M::Translation(-cx, -cy, 0) * M::RotationY(angle) * M::Translation(cx - ox, cy - oy, z) * M::PerspectiveProjection(depth) *
           M::Translation(ox, oy, 0);
}

float EaseInOut(float t) { return t < 0.5f ? 4 * t * t * t : 1 - std::pow(-2 * t + 2, 3.f) / 2; }
float Lerp(float a, float b, float t) { return a + (b - a) * t; }

D2D1_POINT_2F Project(const D2D1_MATRIX_4X4_F& m, float x, float y)
{
    const float px = x * m._11 + y * m._21 + m._41, py = x * m._12 + y * m._22 + m._42, pw = x * m._14 + y * m._24 + m._44;
    return D2D1::Point2F(px / pw, py / pw);
}

float SmoothStep(float a, float b, float x)
{
    const float t = std::clamp((x - a) / (b - a), 0.f, 1.f);
    return t * t * (3 - 2 * t);
}

void DrawSnowflakeVector(Canvas& c, float cx, float cy, float r, D2D1_COLOR_F col, float width)
{
    for (int arm = 0; arm < 3; ++arm) {
        const float ang = float(arm) * 1.04719755f; // pi / 3
        const float dx = std::cos(ang) * r;
        const float dy = std::sin(ang) * r;
        c.Capsule(cx - dx, cy - dy, cx + dx, cy + dy, col, width);
    }
}

void DrawBreathWaveVector(Canvas& c, float cx, float cy, float w, float h, D2D1_COLOR_F col, float width)
{
    const D2D1_POINT_2F p0{cx - w, cy};
    const D2D1_POINT_2F p1{cx - w * 0.48f, cy};
    const D2D1_POINT_2F p2{cx - w * 0.18f, cy - h};
    const D2D1_POINT_2F p3{cx + w * 0.18f, cy + h};
    const D2D1_POINT_2F p4{cx + w * 0.48f, cy};
    const D2D1_POINT_2F p5{cx + w, cy};
    c.Capsule(p0.x, p0.y, p1.x, p1.y, col, width);
    c.Capsule(p1.x, p1.y, p2.x, p2.y, col, width);
    c.Capsule(p2.x, p2.y, p3.x, p3.y, col, width);
    c.Capsule(p3.x, p3.y, p4.x, p4.y, col, width);
    c.Capsule(p4.x, p4.y, p5.x, p5.y, col, width);
}

} // namespace

StageManager::Pose StageManager::PoseOf(const Entry& e, size_t j, const WindowPicture& p, float angle) const
{
    const float dir = onRight_ ? -1.f : 1.f;
    const D2D1_RECT_F box = Box(e);
    Pose pose;
    pose.cx = pose.ox = (box.left + box.right) / 2;
    pose.cy = (box.top + box.bottom) / 2;
    pose.oy = pose.cy + kKeystone * (size_.height / 2 - pose.cy);
    pose.angle = angle;
    pose.z = -kStackZ * float(j);
    const float f = std::min(kBoxW / float(p.width), kBoxH / float(p.height)) * std::pow(0.93f, float(j)); // DIP per picture px
    const float w = float(p.width) * f, h = float(p.height) * f;
    const float x = pose.cx - w / 2 + dir * kStackDx * float(j), y = pose.cy - h / 2 - kStackDy * float(j);
    pose.rect = D2D1::RectF(x, y, x + w, y + h);
    return pose;
}

D2D1_POINT_2F StageManager::StripOffset() const
{
    const MONITORINFO mi = MonitorInfo();
    const float s = PopupScale(mi.rcWork);
    return D2D1::Point2F(float(rect_.left - mi.rcMonitor.left) / s, float(rect_.top - mi.rcMonitor.top) / s);
}

bool StageManager::StripPose(HWND window, Pose& pose)
{
    if (!shown_)
        return false;
    for (const Entry& e : entries_) {
        auto at = std::ranges::find(e.windows, window);
        if (at == e.windows.end())
            continue;
        auto parked = parked_.find(window);
        std::wstring key;
        auto p = PictureOf(window, parked != parked_.end() ? parked->second.key : e.keys.front(), key);
        if (!p || !p->ok)
            return false;
        Entry rest = e;
        rest.y = rest.targetY;
        pose = PoseOf(rest, size_t(at - e.windows.begin()), *p, (onRight_ ? -1.f : 1.f) * kTilt);
        const D2D1_POINT_2F o = StripOffset();
        pose.rect = D2D1::RectF(pose.rect.left + o.x, pose.rect.top + o.y, pose.rect.right + o.x, pose.rect.bottom + o.y);
        pose.cx += o.x, pose.ox += o.x, pose.cy += o.y, pose.oy += o.y;
        return true;
    }
    return false;
}

StageManager::Pose StageManager::PlacePose(const RECT& frame) const
{
    const MONITORINFO mi = MonitorInfo();
    const float s = PopupScale(mi.rcWork);
    Pose pose;
    pose.rect = D2D1::RectF(float(frame.left - mi.rcMonitor.left) / s, float(frame.top - mi.rcMonitor.top) / s, float(frame.right - mi.rcMonitor.left) / s,
                            float(frame.bottom - mi.rcMonitor.top) / s);
    pose.cx = pose.ox = (pose.rect.left + pose.rect.right) / 2;
    pose.cy = pose.oy = (pose.rect.top + pose.rect.bottom) / 2;
    return pose;
}

void StageManager::DrawPicture(Canvas& c, const WindowPicture& p, const std::wstring& key, const Pose& pose, float opacity, float shadow, bool image, int fade)
{
    if (!p.ok || p.width <= 0 || p.height <= 0 || opacity < 0.004f)
        return;
    const float s = c.scale;
    const D2D1::Matrix4x4F m = Tilt(pose.cx * s, pose.cy * s, pose.ox * s, pose.oy * s, pose.angle, kDepth * s, pose.z * s);
    if (fade != 0) {
        DrawFaded(c, p, key, pose, m, opacity, shadow, fade);
        return;
    }
    const D2D1_RECT_F& r = pose.rect;
    const float f = (r.right - r.left) / float(p.width), sp = float(kShadowPad) * f, pp = float(kPicturePad) * f;
    if (shadow > 0.004f && !p.shadow.Empty())
        c.ImagePerspective(key + L"|s", p.shadow, D2D1::RectF(r.left - sp, r.top - sp, r.right + sp, r.bottom + sp),
                           m * D2D1::Matrix4x4F::Translation(0, kShadowDrop * s, 0), kShadowAlpha * opacity * shadow);
    if (image)
        c.ImagePerspective(key, p.image, D2D1::RectF(r.left - pp, r.top - pp, r.right + pp, r.bottom + pp), m, opacity);
}

// An end card's picture and shadow faded away (stage_fade.h): made once a picture, in its own px,
// so they turn with the card. `fade` 1: away down (the last card), -1: away up (the first).
void StageManager::DrawFaded(Canvas& c, const WindowPicture& p, const std::wstring& key, const Pose& pose, const D2D1::Matrix4x4F& m, float opacity,
                             float shadow, int fade)
{
    const D2D1_RECT_F& r = pose.rect;
    const float f = (r.right - r.left) / float(p.width), sp = float(kShadowPad) * f;
    const bool up = fade < 0;
    const std::wstring faded = key + (up ? L"|fu" : L"|fd");
    if (shadow > 0.004f && !p.shadow.Empty()) {
        const float k = float(p.shadow.height) / float(p.height + 2 * kShadowPad); // shadow px a picture px
        const StageFade plain{p.shadow.width, 0, 0};
        const IconImage made = c.Cached(faded + L"|s") ? IconImage{} : FadeAway(p.shadow, float(kShadowPad) * k, float(kShadowPad + p.height) * k, plain, up);
        c.ImagePerspective(faded + L"|s", made, D2D1::RectF(r.left - sp, r.top - sp, r.right + sp, r.bottom + sp),
                           m * D2D1::Matrix4x4F::Translation(0, kShadowDrop * c.scale, 0), kShadowAlpha * opacity * shadow);
    }
    const StageFade sf = StageFadeFor(p.image.width, kBoxW * c.scale);
    const IconImage made = c.Cached(faded) ? IconImage{} : FadeAway(p.image, float(kPicturePad), float(kPicturePad + p.height), sf, up);
    const float pp = (float(kPicturePad) + sf.margin) * f;
    c.ImagePerspective(faded, made, D2D1::RectF(r.left - pp, r.top - pp, r.right + pp, r.bottom + pp), m, opacity);
}

void StageManager::PaintClose(Canvas& c, Entry& e, int index, D2D1_POINT_2F corner, D2D1_POINT_2F at, float shown)
{
    e.closeAt = at;
    if (!closeButton_ || shown < 0.01f)
        return;
    const bool hot = index == cardBtnHotIdx_ && cardBtnHotKind_ == CardBtnKind::Close;
    const bool down = index == cardBtnPressedIdx_ && cardBtnPressedKind_ == CardBtnKind::Close;
    const float a = std::clamp(shown, 0.f, 1.f);
    // White, as macOS's close buttons over pictures: a soft shadow under it, the cross dark; greyer pressed.
    const float face = down ? 0.84f : hot ? 0.93f : 1.f;
    c.Circle(corner.x, corner.y + 1, kCloseR + 1.5f, D2D1::ColorF(0, 0, 0, 0.16f * a));
    c.Circle(corner.x, corner.y, kCloseR, D2D1::ColorF(face, face, face, 0.97f * a));
    const bool halo = c.halo;
    c.halo = false;
    c.Glyph(L"\uE711", D2D1::RectF(corner.x - kCloseR, corner.y - kCloseR, corner.x + kCloseR, corner.y + kCloseR), 9,
            D2D1::ColorF(0.11f, 0.11f, 0.13f, 0.9f * a));
    c.halo = halo;
}

void StageManager::PaintEntryIcons(Canvas& c, Entry& e, const Pose& front, D2D1_RECT_F box, float slide, float k, float hv, int index, bool live, bool icons)
{
    const float s = c.scale, dir = onRight_ ? -1.f : 1.f;
    const float cx = (box.left + box.right) / 2, cy = (box.top + box.bottom) / 2;
    const D2D1::Matrix4x4F m = Tilt(front.cx * s, front.cy * s, front.ox * s, front.oy * s, front.angle, kDepth * s, front.z * s);
    const float outer = onRight_ ? front.rect.right : front.rect.left;
    const float bottom = Project(m, outer * s, front.rect.bottom * s).y / s;
    const int iconPx = int(std::lround(kIcon * s));
    static const IconImage kShadow = SoftShadow(96, 96);
    std::vector<std::wstring> apps; // one icon an app, though several of its windows are in the set
    for (const std::wstring& key : e.keys)
        if (icons && !HasKey(apps, AppKeyOf(key)) && apps.size() < 3)
            apps.push_back(AppKeyOf(key));
    for (size_t j = apps.size(); j-- > 0;) {
        IconImage icon = tasks_.Icon(apps[j], iconPx);
        if (icon.Empty())
            continue;
        const float ix = (onRight_ ? box.right : box.left) + dir * (10 + 24 * float(j)), iy = bottom - 6;
        const D2D1_RECT_F ir = D2D1::RectF(ix - kIcon / 2, iy - kIcon / 2, ix + kIcon / 2, iy + kIcon / 2);
        const float sp = kIcon * float(kShadowPad) / 96;
        c.Image(L"stage|shadow", kShadow, D2D1::RectF(ir.left - sp, ir.top - sp + 2, ir.right + sp, ir.bottom + sp + 2), 0.45f);
        c.Image(L"stage|" + apps[j] + L"|" + std::to_wstring(iconPx), icon, ir);
    }

    const FreezeState fs = (freezer_ && !e.windows.empty()) ? freezer_->GetWindowFreezeState(e.windows.front()) : FreezeState::None;
    if (fs != FreezeState::None && icons) {
        // Persistent glacier-blue snowflake badge at inner corner when this card's window is frozen.
        const float bx = (onRight_ ? box.left + 12.f : box.right - 12.f);
        const float by = bottom - 10.f;
        c.Circle(bx, by + 1.f, 11.f, D2D1::ColorF(0, 0, 0, 0.22f));
        c.Circle(bx, by, 10.f, D2D1::ColorF(0.16f, 0.68f, 0.98f, 0.95f));
        DrawSnowflakeVector(c, bx, by, 5.4f, D2D1::ColorF(0.97f, 0.99f, 1.0f, 0.98f), 1.35f);
        if (fs == FreezeState::FrozenBreathing) {
            c.Circle(bx + 7.5f, by - 7.5f, 3.6f, D2D1::ColorF(0.18f, 0.88f, 0.72f, 0.98f));
        }
    }

    const D2D1_POINT_2F corner = Project(m, front.rect.right * s, front.rect.top * s);
    const D2D1_POINT_2F at{corner.x / s, corner.y / s};
    PaintClose(c, e, index, at, D2D1::Point2F(cx + (at.x - cx) * k + slide, cy + (at.y - cy) * k), live ? hv : 0.f);

    if (freezer_) {
        const float step1 = closeButton_ ? 26.f : 0.f;
        const float step2 = closeButton_ ? 52.f : 26.f;
        const D2D1_POINT_2F fcRaw = Project(m, (front.rect.right - step1) * s, front.rect.top * s);
        const D2D1_POINT_2F bcRaw = Project(m, (front.rect.right - step2) * s, front.rect.top * s);
        const D2D1_POINT_2F fc{fcRaw.x / s, fcRaw.y / s};
        const D2D1_POINT_2F bc{bcRaw.x / s, bcRaw.y / s};
        e.freezeAt = D2D1::Point2F(cx + (fc.x - cx) * k + slide, cy + (fc.y - cy) * k);
        e.breathAt = D2D1::Point2F(cx + (bc.x - cx) * k + slide, cy + (bc.y - cy) * k);
        const float shown = live ? hv : 0.f;
        if (shown >= 0.01f) {
            const float a = std::clamp(shown, 0.f, 1.f);
            const bool fHot = index == cardBtnHotIdx_ && cardBtnHotKind_ == CardBtnKind::Freeze;
            const bool fDown = index == cardBtnPressedIdx_ && cardBtnPressedKind_ == CardBtnKind::Freeze;
            const bool isFrozen = fs != FreezeState::None;
            c.Circle(fc.x, fc.y + 1.f, kCloseR + 1.5f, D2D1::ColorF(0, 0, 0, 0.16f * a));
            const D2D1_COLOR_F fBg = isFrozen
                ? D2D1::ColorF(fDown ? 0.10f : fHot ? 0.24f : 0.16f, fDown ? 0.54f : fHot ? 0.78f : 0.68f, 0.98f, 0.97f * a)
                : D2D1::ColorF(fDown ? 0.84f : fHot ? 0.93f : 1.0f, fDown ? 0.84f : fHot ? 0.93f : 1.0f, fDown ? 0.84f : fHot ? 0.93f : 1.0f, 0.97f * a);
            c.Circle(fc.x, fc.y, kCloseR, fBg);
            DrawSnowflakeVector(c, fc.x, fc.y, 5.4f, isFrozen ? D2D1::ColorF(1.f, 1.f, 1.f, 0.98f * a) : D2D1::ColorF(0.10f, 0.45f, 0.78f, 0.92f * a), 1.3f);

            const bool bHot = index == cardBtnHotIdx_ && cardBtnHotKind_ == CardBtnKind::Breath;
            const bool bDown = index == cardBtnPressedIdx_ && cardBtnPressedKind_ == CardBtnKind::Breath;
            const bool isBreath = fs == FreezeState::FrozenBreathing;
            c.Circle(bc.x, bc.y + 1.f, kCloseR + 1.5f, D2D1::ColorF(0, 0, 0, 0.16f * a));
            const D2D1_COLOR_F bBg = isBreath
                ? D2D1::ColorF(bDown ? 0.12f : bHot ? 0.22f : 0.16f, bDown ? 0.68f : bHot ? 0.88f : 0.80f, bDown ? 0.56f : bHot ? 0.74f : 0.68f, 0.97f * a)
                : D2D1::ColorF(bDown ? 0.84f : bHot ? 0.93f : 1.0f, bDown ? 0.84f : bHot ? 0.93f : 1.0f, bDown ? 0.84f : bHot ? 0.93f : 1.0f, 0.97f * a);
            c.Circle(bc.x, bc.y, kCloseR, bBg);
            DrawBreathWaveVector(c, bc.x, bc.y, 5.6f, 3.6f, isBreath ? D2D1::ColorF(1.f, 1.f, 1.f, 0.98f * a) : D2D1::ColorF(0.11f, 0.52f, 0.45f, 0.92f * a), 1.3f);
        }
    }
}

void StageManager::PaintEntry(Canvas& c, Entry& e, int index, bool live, int fade)
{
    const float dir = onRight_ ? -1.f : 1.f;
    const float hv = e.hover.Step(live && (index == hover_ || index == dragHover_), c.now);
    const float into = e.drop.Step(live && index == dragHover_, c.now);
    if (e.hover.moving || e.drop.moving)
        c.Continue();
    const float rv = Reveal(std::max(index, 0), c.now);
    const float opacity = e.appear * std::clamp(rv * 1.6f, 0.f, 1.f);
    // A card whose pictures are all on their way in (or out) shows once they are there.
    if (opacity < 0.004f || std::ranges::all_of(e.windows, [&](HWND h) { return Flying(h); }))
        return;
    const D2D1_RECT_F box = Box(e);
    const float cx = (box.left + box.right) / 2, cy = (box.top + box.bottom) / 2;
    const float k = (0.9f + 0.1f * e.appear) * (1 + 0.06f * hv + 0.04f * into) * (live && index == pressed_ ? 0.96f : 1.f);
    // Out of the screen's edge, turning to the eye as it comes.
    const float slide = onRight_ ? (size_.width - box.left + 24) * (1 - rv) : -(box.right + 24) * (1 - rv);
    const float angle = dir * (kTilt * (1 - kHoverTilt * hv) + kComeTilt * (1 - rv));
    c.BeginGroup(opacity, k, cx, cy, slide, 0);
    if (into > 0.004f) {
        const D2D1_RECT_F ring = D2D1::RectF(box.left - 10, box.top - 10, box.right + 10, box.bottom + 10);
        c.Fill(ring, 14, D2D1::ColorF(c.theme.accent.r, c.theme.accent.g, c.theme.accent.b, 0.14f * into));
        c.Stroke(ring, 14, D2D1::ColorF(c.theme.accent.r, c.theme.accent.g, c.theme.accent.b, 0.85f * into), 2.f);
    } else if (freezer_ && !e.windows.empty() && freezer_->GetWindowFreezeState(e.windows.front()) != FreezeState::None) {
        const D2D1_RECT_F iceRing = D2D1::RectF(box.left - 5, box.top - 5, box.right + 5, box.bottom + 5);
        c.Stroke(iceRing, 12, D2D1::ColorF(0.32f, 0.78f, 1.0f, 0.42f), 1.5f);
    }
    // Back to front: the windows behind the most recent one a step inwards, up and away.
    Pose front{};
    bool hasFront = false;
    for (size_t j = e.windows.size(); j-- > 0;) {
        HWND h = e.windows[j];
        if (Flying(h))
            continue;
        auto parked = parked_.find(h);
        std::wstring key;
        auto p = PictureOf(h, parked != parked_.end() ? parked->second.key : e.keys.front(), key);
        if (!p || !p->ok || p->width <= 0 || p->height <= 0)
            continue;
        const Pose pose = PoseOf(e, j, *p, angle);
        DrawPicture(c, *p, key, pose, 1, 1, true, fade);
        if (!hasFront || j == 0)
            front = pose, hasFront = true;
    }
    if (hasFront)
        PaintEntryIcons(c, e, front, box, slide, k, hv, index, live, fade <= 0); // the last card's would sit in its fade
    c.EndGroup();
}

bool StageManager::StepFlight(Canvas& c, Flight& f)
{
    const float dir = onRight_ ? -1.f : 1.f;
    // Frame by frame, at most kFlightStepMs a frame: while windows go down or come up the screen
    // may not be composed for a moment; the picture waits rather than jumps.
    if (f.last > 0)
        f.elapsed += std::clamp(c.now - f.last, 0.0, kFlightStepMs);
    f.last = c.now;
    const float t = float(std::clamp(f.elapsed / kFlightMs, 0.0, 1.0)), e = EaseInOut(t);
    Pose a = f.toStrip ? f.place : f.from, b = f.toStrip ? Pose{} : f.place;
    float opacity = 1;
    if (f.toStrip && !StripPose(f.window, b)) {
        // The strip is not out: into the screen's edge.
        const D2D1_SIZE_F screen =
            D2D1::SizeF(float(flight_.Rect().right - flight_.Rect().left) / c.scale, float(flight_.Rect().bottom - flight_.Rect().top) / c.scale);
        const float x = onRight_ ? screen.width + kBoxW / 2 : -kBoxW / 2, y = StripOffset().y + size_.height / 2;
        b.rect = D2D1::RectF(x - kBoxW / 2, y - kBoxH / 2, x + kBoxW / 2, y + kBoxH / 2);
        b.cx = b.ox = x;
        b.cy = b.oy = y;
        b.angle = dir * kTilt;
        opacity = 1 - e * e;
    }
    if (!f.toStrip && t >= kRestoreAt && !f.restored) {
        f.restored = true;
        restoring_[f.window] = GetTickCount64();
        EnqueueAction({f.activate ? Action::Kind::Activate : Action::Kind::ShowQuietly, f.window});
    }
    const double over = f.elapsed - kFlightMs - kFlightHoldMs;
    if (!f.toStrip && over > 0)
        opacity = 1 - float(std::clamp(over / kFlightFadeMs, 0.0, 1.0));
    bool drewGenie = false;
    if (genieEffect_ && f.toStrip) {
        const WindowPicture* gpic = (f.large && f.large->ok) ? f.large.get() : f.picture.get();
        const std::wstring& gkey = (f.large && f.large->ok) ? f.largeKey : f.key;
        if (gpic && gpic->ok && gpic->width > 0 && gpic->height > 0) {
            drewGenie = true;
            const float genieOpacity = f.toStrip ? (1.0f - SmoothStep(0.84f, 1.0f, t)) * opacity : opacity;
            if (genieOpacity > 0.002f) {
                auto toPxRect = [scale = c.scale](const D2D1_RECT_F& r) -> RECT {
                    return RECT{std::lround(r.left * scale), std::lround(r.top * scale), std::lround(r.right * scale), std::lround(r.bottom * scale)};
                };
                GenieMeshInput in;
                in.fromRect = toPxRect(f.place.rect);
                in.toRect = toPxRect(f.toStrip ? b.rect : f.from.rect);
                in.direction = onRight_ ? GenieDirection::Right : GenieDirection::Left;
                in.inferDirection = false;
                const float tGenie = f.toStrip ? t : (1.0f - t);
                const detail::GenieRowSlices s = detail::ComputeGenieRows(in, tGenie, kGenieGridRows);
                if (s.valid) {
                    const float pw = float(gpic->width), ph = float(gpic->height), pad = float(kPicturePad), invS = 1.f / c.scale;
                    const float hair = 0.5f * c.scale;
                    for (int i = 0; i < kGenieGridRows; ++i) {
                        const auto rowIdx = static_cast<size_t>(i);
                        const float p0 = s.a[rowIdx], p1 = s.a[rowIdx + 1] + hair;
                        if (p1 - p0 < 0.55f * c.scale)
                            continue;
                        const float lo0 = s.lo[rowIdx] * invS, hi0 = s.hi[rowIdx] * invS;
                        const float lo1 = s.lo[rowIdx + 1] * invS, hi1 = s.hi[rowIdx + 1] * invS;
                        const float x0 = (s.sign * p0) * invS, x1 = (s.sign * p1) * invS;
                        const float v0 = float(i) / kGenieGridRows, v1 = float(i + 1) / kGenieGridRows;
                        const float s0 = s.sign > 0 ? v0 : 1.f - v1, s1 = s.sign > 0 ? v1 : 1.f - v0;
                        const std::array<D2D1_POINT_2F, 4> quad = s.sign > 0
                            ? std::array{D2D1::Point2F(x0, lo0), D2D1::Point2F(x1, lo1), D2D1::Point2F(x1, hi1), D2D1::Point2F(x0, hi0)}
                            : std::array{D2D1::Point2F(x1, lo1), D2D1::Point2F(x0, lo0), D2D1::Point2F(x0, hi0), D2D1::Point2F(x1, hi1)};
                        const D2D1_RECT_F src = D2D1::RectF(pad + s0 * pw, pad, pad + s1 * pw, pad + ph);
                        c.ImageQuad(gkey, gpic->image, src, quad, genieOpacity);
                    }
                }
            }
        }
    }
    if (!drewGenie) {
        Pose p;
        p.rect = D2D1::RectF(Lerp(a.rect.left, b.rect.left, e), Lerp(a.rect.top, b.rect.top, e), Lerp(a.rect.right, b.rect.right, e),
                             Lerp(a.rect.bottom, b.rect.bottom, e));
        p.cx = Lerp(a.cx, b.cx, e), p.cy = Lerp(a.cy, b.cy, e), p.ox = Lerp(a.ox, b.ox, e), p.oy = Lerp(a.oy, b.oy, e);
        p.angle = Lerp(a.angle, b.angle, e), p.z = Lerp(a.z, b.z, e);
        const float toPlace = f.toStrip ? 1 - e : e;
        const float large = f.large ? SmoothStep(0.15f, 0.8f, toPlace) : 0.f;
        // Once the window is up under it (kRestoreAt), the picture's shadow fades as the window's own
        // takes over, gone by the landing: cut at once it was a shadow that vanished; kept while the
        // picture fades it would darken the window under it for a moment.
        const float shade = f.toStrip ? 1.f : 1.f - SmoothStep(kRestoreAt - 0.04f, 1.f, t);
        DrawPicture(c, *f.picture, f.key, p, opacity, shade, large < 0.999f);
        if (large > 0)
            DrawPicture(c, *f.large, f.largeKey, p, opacity * large, 0.f);
    }
    return f.toStrip ? t >= 1 : over >= kFlightFadeMs;
}

void StageManager::PaintEdgeShelveEffect(Canvas& c)
{
    const float dt = edgeAnimLastMs_ > 0.0 ? float(std::clamp((c.now - edgeAnimLastMs_) / 1000.0, 0.0, 0.05)) : 0.016f;
    edgeAnimLastMs_ = c.now;
    const float targetAlpha = (edgeShelveZone_ != EdgeShelveZone::None) ? 1.0f : 0.0f;
    const float rate = (targetAlpha > edgeGlowAlpha_) ? 6.5f : 5.2f;
    if (edgeGlowAlpha_ < targetAlpha)
        edgeGlowAlpha_ = std::min(targetAlpha, edgeGlowAlpha_ + rate * dt);
    else if (edgeGlowAlpha_ > targetAlpha)
        edgeGlowAlpha_ = std::max(targetAlpha, edgeGlowAlpha_ - rate * dt);

    if (edgeGlowAlpha_ <= 0.004f) {
        edgeGlowAlpha_ = 0.0f;
        snowParticles_.clear();
        return;
    }

    const MONITORINFO mi = MonitorInfo();
    const float s = std::max(1.0f, c.scale);
    const float monW = float(flight_.Rect().right - flight_.Rect().left) / s;
    const float workTop = std::max(0.0f, float(mi.rcWork.top - mi.rcMonitor.top) / s);
    const float workBot = std::max(workTop + 180.0f, float(mi.rcWork.bottom - mi.rcMonitor.top) / s);
    const float zoneTop = workTop + 48.0f;
    const float zoneBot = std::max(zoneTop + 90.0f, workBot - 48.0f);
    const float totalH = zoneBot - zoneTop;
    const float segH = totalH / 3.0f;
    const float gap = 6.0f;
    const float alpha = SmoothStep(0.0f, 1.0f, edgeGlowAlpha_);
    const EdgeShelveZone activeZone = (edgeShelveZone_ != EdgeShelveZone::None) ? edgeShelveZone_ : lastPaintedEdgeZone_;
    const int activeIdx = activeZone == EdgeShelveZone::Normal ? 0 : activeZone == EdgeShelveZone::Freeze ? 1 : 2;
    const float rawBreath = 0.5f - 0.5f * std::cos(float(c.now) * 0.00628f); // ~1.0s (~1Hz) natural breathing rhythm
    const float breathWave = std::pow(rawBreath, 1.30f);

    // 3-segment rail pills along the active screen edge (pure visual cues, no text).
    for (int i = 0; i < 3; ++i) {
        const float sy0 = zoneTop + float(i) * segH + (i == 0 ? 0.0f : gap * 0.5f);
        const float sy1 = zoneTop + float(i + 1) * segH - (i == 2 ? 0.0f : gap * 0.5f);
        const bool isActive = (i == activeIdx);
        const float pillW = (isActive && i == 2) ? (3.5f + 2.5f * breathWave) : (isActive && i == 1 ? 4.5f : 3.5f);
        const float rx = onRight_ ? (monW - 2.0f - pillW) : 2.0f;
        const D2D1_RECT_F pill = D2D1::RectF(rx, sy0, rx + pillW, sy1);
        D2D1_COLOR_F col = D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.20f * alpha);
        if (i == 1)
            col = D2D1::ColorF(0.46f, 0.90f, 1.0f, (isActive ? 0.98f : 0.34f) * alpha);
        else if (i == 2)
            col = isActive
                ? D2D1::ColorF(0.10f + 0.68f * breathWave, 0.52f + 0.48f * breathWave, 0.50f + 0.48f * breathWave,
                               (0.28f + 0.72f * breathWave) * alpha)
                : D2D1::ColorF(0.24f, 0.86f, 0.88f, 0.30f * alpha);
        else if (isActive)
            col = D2D1::ColorF(0.96f, 0.98f, 1.0f, 0.90f * alpha);
        c.Fill(pill, pillW * 0.5f, col);
    }

    // Active segment inward edge glow.
    const float ay0 = zoneTop + float(activeIdx) * segH + (activeIdx == 0 ? 0.0f : gap * 0.5f);
    const float ay1 = zoneTop + float(activeIdx + 1) * segH - (activeIdx == 2 ? 0.0f : gap * 0.5f);
    float glowWidth = 76.0f;
    D2D1_COLOR_F glowSolid = D2D1::ColorF(0.94f, 0.97f, 1.0f, 0.34f * alpha);
    if (activeIdx == 1) {
        glowWidth = 122.0f;
        glowSolid = D2D1::ColorF(0.40f, 0.86f, 1.0f, 0.62f * alpha);
    } else if (activeIdx == 2) {
        glowWidth = 68.0f + 86.0f * breathWave;
        glowSolid = D2D1::ColorF(0.08f + 0.48f * breathWave, 0.54f + 0.46f * breathWave, 0.54f + 0.42f * breathWave,
                                 (0.16f + 0.68f * breathWave) * alpha);
    }
    const D2D1_COLOR_F glowClear = D2D1::ColorF(glowSolid.r, glowSolid.g, glowSolid.b, 0.0f);
    const D2D1_RECT_F glowRect = onRight_ ? D2D1::RectF(monW - glowWidth, ay0, monW, ay1) : D2D1::RectF(0.0f, ay0, glowWidth, ay1);
    c.Gradient(glowRect, 14.0f, onRight_ ? glowClear : glowSolid, onRight_ ? glowSolid : glowClear, false);

    // Falling snow particles inside Freeze (Middle 1/3) & Freeze + Auto-Breath (Bottom 1/3).
    if (activeIdx >= 1) {
        if (snowParticles_.empty()) {
            snowParticles_.resize(36);
            for (size_t i = 0; i < snowParticles_.size(); ++i) {
                SnowParticle& sp = snowParticles_[i];
                const float u = float((i * 37 + 11) % 36) / 36.0f;
                const float v = float((i * 53 + 7) % 37) / 37.0f;
                sp.x = 6.0f + u * 94.0f; // inward distance from edge (DIP)
                sp.y = zoneTop + segH + v * (segH * 2.0f);
                sp.vx = ((i % 3) == 0 ? 5.0f : -4.0f);
                sp.vy = 32.0f + float((i * 19) % 28);
                sp.radius = 1.5f + float(i % 4) * 0.60f;
                sp.alpha = 0.68f + float(i % 5) * 0.08f;
                sp.phase = float(i) * 0.85f;
            }
        }
        c.Clip(D2D1::RectF(onRight_ ? (monW - 140.0f) : 0.0f, ay0, onRight_ ? monW : 140.0f, ay1));
        for (SnowParticle& sp : snowParticles_) {
            sp.y += sp.vy * dt;
            const float sway = std::sin(float(c.now) * 0.0028f + sp.phase) * 9.0f;
            sp.x += sp.vx * 0.12f * dt;
            if (sp.y > ay1 + 8.0f || sp.y < ay0 - 8.0f)
                sp.y = ay0 + std::fmod(std::abs(sp.y - ay0), std::max(10.0f, ay1 - ay0));
            const float px = std::clamp(sp.x + sway, 4.0f, 118.0f);
            const float distFade = 1.0f - SmoothStep(24.0f, 116.0f, px);
            const float drawX = onRight_ ? (monW - px) : px;
            const float pAlpha = sp.alpha * alpha * distFade;
            if (pAlpha <= 0.01f)
                continue;
            c.Circle(drawX, sp.y, sp.radius * 2.2f, D2D1::ColorF(0.76f, 0.95f, 1.0f, 0.44f * pAlpha));
            c.Circle(drawX, sp.y, sp.radius, D2D1::ColorF(1.0f, 1.0f, 1.0f, (std::min)(1.0f, pAlpha * 1.15f)));
            if (sp.radius > 2.0f)
                DrawSnowflakeVector(c, drawX, sp.y, sp.radius * 1.55f, D2D1::ColorF(1.0f, 1.0f, 1.0f, (std::min)(1.0f, 0.92f * pAlpha)), 1.1f);
        }
        c.Unclip();
    }


}

// The pictures in flight, over everything: into the strip (the card shows them once they land) or
// back to their windows' places (the windows come up under them, then they fade).
void StageManager::PaintFlights(Canvas& c)
{
    PaintEdgeShelveEffect(c);
    const bool drew = !flights_.empty();
    const bool animatingEdge = (edgeShelveZone_ != EdgeShelveZone::None) || (edgeGlowAlpha_ > 0.004f);
    bool ended = false;
    for (auto it = flights_.begin(); it != flights_.end();) {
        if (!StepFlight(c, *it)) {
            ++it;
            continue;
        }
        // Up again: its own animations back, unless minimizing it on the stage sends its picture
        // into the strip (then it stays without, and is looked at as the stage's from now).
        if (!it->toStrip && minimizeToStrip_ && enabled_ && !IsIconic(it->window)) {
            RECT r{};
            if (FAILED(DwmGetWindowAttribute(it->window, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof(r))))
                GetWindowRect(it->window, &r);
            up_[it->window] = r;
        } else if (!it->toStrip) {
            SetTransitions(it->window, true);
        }
        it = flights_.erase(it);
        ended = true;
        surface_.Invalidate(); // the card shows its picture now
    }
    if (ended && flights_.empty() && shrinkAfterFlight_)
        ScheduleOldLargeShrinks();
    if (!flights_.empty() || animatingEdge) {
        c.Continue();
    } else if (drew) {
        c.Continue();
    } else {
        edgeAnimLastMs_ = 0.0;
        // Clicks go through until the next flight; the layer goes if none comes for a while.
        HRGN none = CreateRectRgn(0, 0, 0, 0);
        if (!SetWindowRgn(flight_.Hwnd(), none, FALSE))
            DeleteObject(none);
        SetTimer(flight_.Hwnd(), kFlightTimer, kFlightIdleMs, nullptr);
    }
}

void StageManager::Paint(Canvas& c)
{
    const bool moving = Animate(c.now);
    for (Entry& e : leaving_)
        PaintEntry(c, e, -1, false);
    // More sets than the strip holds (the wheel pages through them): the last card blurs more and
    // more down to nothing, the first the same way up, so the strip reads as one that goes on (#112).
    // Not round, an end it is at has nothing past it, so its card stays clear.
    const bool more = scrollCount_ > entries_.size() && entries_.size() > 1;
    const bool wrap = scroll_.Wrap(), above = more && (wrap || scroll_.Offset() > 0),
               below = more && (wrap || scroll_.Offset() + entries_.size() < scrollCount_);
    for (size_t i = 0; i < entries_.size(); ++i)
        PaintEntry(c, entries_[i], int(i), true, below && i + 1 == entries_.size() ? 1 : above && i == 0 ? -1 : 0);
    UpdateRegion(moving);
    if (moving)
        c.Continue();
    else if (!shown_ || (entries_.empty() && leaving_.empty()))
        SetTimer(surface_.Hwnd(), kHideTimer, 1, nullptr); // back in the edge, or the last card gone: not from inside a paint
}

} // namespace atrium
