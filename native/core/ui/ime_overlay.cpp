#include "ui/ime_overlay.h"

#include "shell/displays.h"
#include "ui/popup_theme.h"

#include <algorithm>
#include <cmath>

namespace atrium {

namespace {

constexpr UINT_PTR kHideOverlayTimer = 1;

} // namespace

ImeOverlay::ImeOverlay(HINSTANCE instance) : instance_(instance) {}

ImeOverlay::~ImeOverlay() { Shutdown(); }

void ImeOverlay::Shutdown()
{
    Hide();
    slots_.clear();
}

void ImeOverlay::Hide()
{
    for (auto& slot : slots_) {
        if (slot.surface) {
            if (HWND hwnd = slot.surface->Hwnd())
                KillTimer(hwnd, kHideOverlayTimer);
            slot.surface->Hide(activeCfg_.animation != 0);
        }
    }
}

void ImeOverlay::EnsureSurfaces(const ImeOverlayConfig& cfg)
{
    const auto displays = ConnectedDisplays();
    if (displays.size() == slots_.size()) {
        bool same = true;
        for (size_t i = 0; i < displays.size(); ++i) {
            if (slots_[i].monitor != displays[i].monitor || !EqualRect(&slots_[i].bounds, &displays[i].bounds) ||
                !EqualRect(&slots_[i].work, &displays[i].work)) {
                same = false;
                break;
            }
        }
        if (same)
            return;
    }

    Hide();
    slots_.clear();
    for (size_t i = 0; i < displays.size(); ++i) {
        MonitorOverlay slot;
        slot.monitor = displays[i].monitor;
        slot.bounds = displays[i].bounds;
        slot.work = displays[i].work;
        auto surf = std::make_unique<Surface>(instance_, L"Atrium IME Overlay", false, cfg.liquidGlass ? 12.f : 4.f, false, true);
        const size_t idx = i;
        surf->paint = [this, idx](Canvas& c) {
            if (idx < slots_.size())
                PaintSurface(c, slots_[idx]);
        };
        surf->message = [this](UINT m, WPARAM w, LPARAM, LRESULT&) {
            if (m == WM_TIMER && w == kHideOverlayTimer) {
                Hide();
                return true;
            }
            return false;
        };
        slot.surface = std::move(surf);
        slots_.push_back(std::move(slot));
    }
}

RECT ImeOverlay::ComputeRectFor(const MonitorOverlay& slot, const WindowContext& ctx, const ImeStateOverlayStyle& style, bool glass) const
{
    const float scale = PopupScale(slot.work);
    const float fontDip = float((std::max)(12, style.size)) + 2.f;
    const float wDip = std::clamp(float(style.text.size()) * fontDip * 0.85f + (glass ? 54.f : 28.f), 84.f, 460.f);
    const float hDip = std::clamp(fontDip * 1.8f + (glass ? 16.f : 12.f), 36.f, 160.f);
    const int wPx = int(std::lround(wDip * scale));
    const int hPx = int(std::lround(hDip * scale));
    const int ox = int(std::lround(float(style.offsetX) * scale));
    const int oy = int(std::lround(float(style.offsetY) * scale));

    const bool winAnchor = style.basePosition.find(L"Window") != std::wstring::npos;
    const RECT ref = winAnchor && !IsRectEmpty(&ctx.windowRect) ? ctx.windowRect : slot.bounds;
    const RECT wa = slot.work;

    int x = ref.left + ((ref.right - ref.left) - wPx) / 2;
    int y = ref.top + ((ref.bottom - ref.top) - hPx) / 2;

    if (style.basePosition == L"top" || style.basePosition == L"topWindow") {
        y = ref.top;
    } else if (style.basePosition == L"bottom" || style.basePosition == L"bottomWindow") {
        y = ref.bottom - hPx;
    } else if (style.basePosition == L"left" || style.basePosition == L"leftWindow") {
        x = ref.left;
    } else if (style.basePosition == L"right" || style.basePosition == L"rightWindow") {
        x = ref.right - wPx;
    } else if (style.basePosition == L"topLeft" || style.basePosition == L"topLeftWindow") {
        x = ref.left;
        y = ref.top;
    } else if (style.basePosition == L"topRight" || style.basePosition == L"topRightWindow") {
        x = ref.right - wPx;
        y = ref.top;
    } else if (style.basePosition == L"bottomLeft" || style.basePosition == L"bottomLeftWindow") {
        x = ref.left;
        y = ref.bottom - hPx;
    } else if (style.basePosition == L"bottomRight" || style.basePosition == L"bottomRightWindow") {
        x = ref.right - wPx;
        y = ref.bottom - hPx;
    } else if (style.basePosition == L"bottomWorkArea") {
        x = wa.left + ((wa.right - wa.left) - wPx) / 2;
        y = wa.bottom - hPx;
    } else if (style.basePosition == L"bottomLeftWorkArea") {
        x = wa.left;
        y = wa.bottom - hPx;
    } else if (style.basePosition == L"bottomRightWorkArea") {
        x = wa.right - wPx;
        y = wa.bottom - hPx;
    }

    return RECT{x + ox, y + oy, x + ox + wPx, y + oy + hPx};
}

void ImeOverlay::PaintSurface(Canvas& c, const MonitorOverlay& slot)
{
    const auto& style = activeCfg_.stateStyles[ImeStateIndex(activeState_)];
    const float wDip = float(slot.surface->Rect().right - slot.surface->Rect().left) / (std::max)(1.f, c.scale);
    const float hDip = float(slot.surface->Rect().bottom - slot.surface->Rect().top) / (std::max)(1.f, c.scale);
    const D2D1_RECT_F full{0, 0, wDip, hDip};
    const float opacity = std::clamp(float(style.opacity) / 255.f, 0.1f, 1.f);
    const float radius = activeCfg_.cornerPreference == 1 ? 0.f : (activeCfg_.cornerPreference == 3 ? 6.f : (activeCfg_.liquidGlass ? hDip * 0.5f : 12.f));
    const D2D1_COLOR_F accent = ParseHexColorF(style.bgColor, opacity);

    if (activeCfg_.liquidGlass) {
        c.Fill(full, radius, D2D1::ColorF(accent.r, accent.g, accent.b, 0.14f * opacity));
        c.Stroke(D2D1::RectF(0.75f, 0.75f, wDip - 0.75f, hDip - 0.75f), (std::max)(0.f, radius - 0.75f),
                 D2D1::ColorF(1.f, 1.f, 1.f, 0.30f * opacity), 1.0f);
        const float dotR = 4.5f;
        c.Circle(16.f, hDip * 0.5f, dotR, accent);
        const D2D1_RECT_F textRc{26.f, 0.f, wDip - 10.f, hDip};
        c.Text(style.text, textRc, float(style.size), c.theme.text, DWRITE_FONT_WEIGHT(style.weight), 1);
    } else {
        c.Fill(full, radius, accent);
        const D2D1_COLOR_F fg = ParseHexColorF(style.textColor, opacity, D2D1::ColorF(1, 1, 1, opacity));
        c.halo = false;
        c.Text(style.text, full, float(style.size), fg, DWRITE_FONT_WEIGHT(style.weight), 1);
    }
}

void ImeOverlay::ShowOrUpdate(const WindowContext& ctx, const std::wstring& state, const ImeOverlayConfig& cfg, bool stateChanged,
                              bool processChanged, bool classChanged, bool titleChanged)
{
    activeCfg_ = cfg;
    activeState_ = state;
    if (!cfg.enabled) {
        Hide();
        lastShownState_.clear();
        return;
    }

    const bool reshow = stateChanged || state != lastShownState_ || (cfg.reshowOnProcess && processChanged) ||
                        (cfg.reshowOnClass && classChanged) || (cfg.reshowOnTitle && titleChanged);
    if (!reshow)
        return;

    const auto& style = cfg.stateStyles[ImeStateIndex(state)];
    if (style.text.empty()) {
        Hide();
        return;
    }

    const bool normal = !ctx.isMaximized && !ctx.isFullscreen;
    if ((normal && !cfg.showOnNormal) || (ctx.isMaximized && !cfg.showOnMaximized) || (ctx.isFullscreen && !cfg.showOnFullscreen)) {
        Hide();
        return;
    }

    const bool isSelf = (ctx.pid == GetCurrentProcessId());
    if (!isSelf) {
        if (cfg.showMode == L"blacklist") {
            if (MatchFilterRules(cfg.blacklistRules, ctx)) {
                Hide();
                return;
            }
        } else if (!MatchFilterRules(cfg.whitelistRules, ctx)) {
            Hide();
            return;
        }
    }

    EnsureSurfaces(cfg);
    HMONITOR focusMonitor = ctx.hwnd ? MonitorFromWindow(ctx.hwnd, MONITOR_DEFAULTTONEAREST) : nullptr;
    const bool animate = cfg.animation != 0;

    for (auto& slot : slots_) {
        if (!slot.surface)
            continue;
        if (cfg.onlyFocusScreen && focusMonitor && slot.monitor != focusMonitor) {
            slot.surface->Hide(false);
            continue;
        }
        slot.surface->SetGlassless(!cfg.liquidGlass);
        const RECT rect = ComputeRectFor(slot, ctx, style, cfg.liquidGlass);
        const float hDip = float(rect.bottom - rect.top) / (std::max)(1.f, slot.surface->Scale());
        const float radius = cfg.cornerPreference == 1 ? 0.f : (cfg.cornerPreference == 3 ? 6.f : (cfg.liquidGlass ? hDip * 0.5f : 12.f));
        slot.surface->SetRadius(radius);

        if (slot.surface->Visible())
            slot.surface->Move(rect);
        else
            slot.surface->Show(rect, false, POINT{(rect.left + rect.right) / 2, (rect.top + rect.bottom) / 2}, animate);
        slot.surface->Invalidate();

        if (HWND hwnd = slot.surface->Hwnd()) {
            KillTimer(hwnd, kHideOverlayTimer);
            if (cfg.hideDelayMs > 0)
                SetTimer(hwnd, kHideOverlayTimer, UINT((std::max)(150, cfg.hideDelayMs)), nullptr);
        }
    }
    lastShownState_ = state;
}

} // namespace atrium
