#include "ui/ime_border.h"

#include <dwmapi.h>

#include <algorithm>

namespace atrium {

namespace {

constexpr UINT_PTR kHideBorderTimer = 1;
constexpr const wchar_t* kBorderStripClass = L"AtriumImeBorderStrip";

#ifndef DWMWA_BORDER_COLOR
#define DWMWA_BORDER_COLOR 34
#endif

} // namespace

ImeBorder::ImeBorder(HINSTANCE instance) : instance_(instance)
{
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = &ImeBorder::StripProc;
    wc.hInstance = instance_;
    wc.lpszClassName = kBorderStripClass;
    stripClass_ = RegisterClassExW(&wc);
}

ImeBorder::~ImeBorder() { Shutdown(); }

void ImeBorder::EnsureHelperWindow()
{
    if (helperHwnd_)
        return;
    const wchar_t* cls = stripClass_ ? reinterpret_cast<const wchar_t*>(MAKEINTATOM(stripClass_)) : kBorderStripClass;
    helperHwnd_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, cls, L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, instance_, this);
}

LRESULT CALLBACK ImeBorder::StripProc(HWND hwnd, UINT msg, WPARAM w, LPARAM l)
{
    auto* self = reinterpret_cast<ImeBorder*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(l);
        self = static_cast<ImeBorder*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        return DefWindowProcW(hwnd, msg, w, l);
    }
    if (!self)
        return DefWindowProcW(hwnd, msg, w, l);

    if (msg == WM_TIMER && w == kHideBorderTimer) {
        KillTimer(hwnd, kHideBorderTimer);
        self->Hide();
        return 0;
    }
    if (msg == WM_ERASEBKGND) {
        RECT rc{};
        GetClientRect(hwnd, &rc);
        HBRUSH br = CreateSolidBrush(self->stripColor_);
        FillRect(reinterpret_cast<HDC>(w), &rc, br);
        DeleteObject(br);
        return 1;
    }
    if (msg == WM_NCHITTEST)
        return HTTRANSPARENT;
    return DefWindowProcW(hwnd, msg, w, l);
}

void ImeBorder::ResetDwmBorder(HWND target)
{
    if (target && IsWindow(target)) {
        const DWORD defColor = 0xFFFFFFFF; // DWMWA_COLOR_DEFAULT
        DwmSetWindowAttribute(target, DWMWA_BORDER_COLOR, &defColor, sizeof(defColor));
    }
    if (lastDwmHwnd_ == target)
        lastDwmHwnd_ = nullptr;
}

void ImeBorder::HideStrips()
{
    for (HWND& strip : strips_) {
        if (strip)
            ShowWindow(strip, SW_HIDE);
    }
}

void ImeBorder::Hide()
{
    if (helperHwnd_)
        KillTimer(helperHwnd_, kHideBorderTimer);
    HideStrips();
    ResetDwmBorder(lastDwmHwnd_);
    lastFingerprint_.clear();
}

void ImeBorder::Shutdown()
{
    Hide();
    for (HWND& strip : strips_) {
        if (strip) {
            DestroyWindow(strip);
            strip = nullptr;
        }
    }
    if (helperHwnd_) {
        DestroyWindow(helperHwnd_);
        helperHwnd_ = nullptr;
    }
    if (stripClass_) {
        UnregisterClassW(reinterpret_cast<const wchar_t*>(MAKEINTATOM(stripClass_)), instance_);
        stripClass_ = 0;
    }
}

void ImeBorder::ShowStrips(const RECT& bounds, COLORREF color, int width, bool top, bool bottom, bool left, bool right)
{
    stripColor_ = color;
    const int w = bounds.right - bounds.left;
    const int h = bounds.bottom - bounds.top;
    const int t = std::clamp(width, 1, 24);
    const RECT rects[4] = {
        top ? RECT{bounds.left, bounds.top, bounds.right, bounds.top + t} : RECT{},
        bottom ? RECT{bounds.left, bounds.bottom - t, bounds.right, bounds.bottom} : RECT{},
        left ? RECT{bounds.left, bounds.top + (top ? t : 0), bounds.left + t, bounds.bottom - (bottom ? t : 0)} : RECT{},
        right ? RECT{bounds.right - t, bounds.top + (top ? t : 0), bounds.right, bounds.bottom - (bottom ? t : 0)} : RECT{},
    };
    const wchar_t* cls = stripClass_ ? reinterpret_cast<const wchar_t*>(MAKEINTATOM(stripClass_)) : kBorderStripClass;
    for (size_t i = 0; i < 4; ++i) {
        if (IsRectEmpty(&rects[i]) || w <= 0 || h <= 0) {
            if (strips_[i])
                ShowWindow(strips_[i], SW_HIDE);
            continue;
        }
        if (!strips_[i]) {
            strips_[i] = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST, cls, L"",
                                         WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, instance_, this);
            if (strips_[i])
                SetLayeredWindowAttributes(strips_[i], 0, 255, LWA_ALPHA);
        }
        if (strips_[i]) {
            const RECT& r = rects[i];
            SetWindowPos(strips_[i], HWND_TOPMOST, r.left, r.top, r.right - r.left, r.bottom - r.top,
                         SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_NOOWNERZORDER);
            InvalidateRect(strips_[i], nullptr, TRUE);
        }
    }
}

void ImeBorder::Update(const WindowContext& ctx, const std::wstring& state, const ImeBorderConfig& cfg, bool stateChanged, bool windowChanged)
{
    if (!cfg.enabled || !ctx.hwnd || !IsWindow(ctx.hwnd)) {
        Hide();
        return;
    }

    const bool isSelf = (ctx.pid == GetCurrentProcessId());
    const auto& style = cfg.stateStyles[ImeStateIndex(state)];
    std::wstring colorStr = ctx.isTopmost && !cfg.pinnedColor.empty() ? cfg.pinnedColor : style.color;
    int width = ctx.isTopmost && cfg.pinnedWidth > 0 ? cfg.pinnedWidth : style.width;
    if (colorStr.empty())
        colorStr = style.color;

    COLORREF rgb = 0;
    bool allowShow = ParseHexRgb(colorStr, rgb);
    if (allowShow && !ctx.isTopmost && !isSelf) {
        if (cfg.showMode == L"blacklist") {
            if (MatchFilterRules(cfg.blacklistRules, ctx))
                allowShow = false;
        } else {
            if (!MatchFilterRules(cfg.whitelistRules, ctx))
                allowShow = false;
        }
    }

    const bool normal = !ctx.isMaximized && !ctx.isFullscreen;
    if ((normal && !cfg.showOnNormal) || (ctx.isMaximized && !cfg.showOnMaximized) || (ctx.isFullscreen && !cfg.showOnFullscreen))
        allowShow = false;

    const std::wstring fp = colorStr + L"|" + std::to_wstring(width) + L"|" + (ctx.isMaximized ? L"M" : (ctx.isFullscreen ? L"F" : L"N")) +
                            L"|" + (allowShow ? L"1" : L"0") + L"|" + std::to_wstring(reinterpret_cast<uintptr_t>(ctx.hwnd));
    const bool reshowRequested =
        (cfg.reshowOnProcess && windowChanged) || (cfg.reshowOnClass && windowChanged) || (cfg.reshowOnTitle && windowChanged);
    if (fp == lastFingerprint_ && !stateChanged && !reshowRequested)
        return;
    lastFingerprint_ = fp;

    EnsureHelperWindow();
    if (helperHwnd_)
        KillTimer(helperHwnd_, kHideBorderTimer);

    if (!allowShow) {
        HideStrips();
        ResetDwmBorder(lastDwmHwnd_);
        return;
    }

    if (lastDwmHwnd_ && lastDwmHwnd_ != ctx.hwnd)
        ResetDwmBorder(lastDwmHwnd_);

    if (ctx.isFullscreen || ctx.isMaximized) {
        ResetDwmBorder(ctx.hwnd);
        HMONITOR mon = MonitorFromWindow(ctx.hwnd, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi{sizeof(mi)};
        if (mon && GetMonitorInfoW(mon, &mi)) {
            if (ctx.isFullscreen) {
                ShowStrips(mi.rcMonitor, rgb, width, cfg.fullTop, cfg.fullBottom, cfg.fullLeft, cfg.fullRight);
            } else {
                ShowStrips(mi.rcWork, rgb, width, cfg.maxTop, cfg.maxBottom, cfg.maxLeft, cfg.maxRight);
            }
        }
    } else {
        HideStrips();
        lastDwmHwnd_ = ctx.hwnd;
        const DWORD colorAttr = rgb;
        DwmSetWindowAttribute(ctx.hwnd, DWMWA_BORDER_COLOR, &colorAttr, sizeof(colorAttr));
    }

    if (cfg.hideDelayMs > 0 && helperHwnd_)
        SetTimer(helperHwnd_, kHideBorderTimer, UINT((std::max)(50, cfg.hideDelayMs)), nullptr);
}

} // namespace atrium
