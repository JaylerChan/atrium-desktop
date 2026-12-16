// FancyZones-style Shift+Drag multi-window snap zones implementation.
#include "ui/snap_zones.h"

#include "localization.h"
#include "ui/popup_theme.h"

#include <dwmapi.h>
#include <winrt/base.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace atrium {

namespace {

constexpr wchar_t kSnapOverlayClass[] = L"Atrium.SnapZones.Overlay";

LRESULT CALLBACK SnapOverlayProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_MOUSEACTIVATE)
        return MA_NOACTIVATE;
    return DefWindowProcW(h, m, w, l);
}

struct SnapLayeredCanvas {
    HDC screenDc = nullptr;
    HDC memDc = nullptr;
    HBITMAP dib = nullptr;
    HGDIOBJ oldBmp = nullptr;
    winrt::com_ptr<ID2D1DCRenderTarget> rt;
    int width = 0;
    int height = 0;

    bool Begin(ID2D1Factory* factory, int w, int h)
    {
        if (!factory || w <= 0 || h <= 0)
            return false;
        width = w;
        height = h;
        screenDc = GetDC(nullptr);
        memDc = CreateCompatibleDC(screenDc);
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = w;
        bmi.bmiHeader.biHeight = -h;
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        dib = CreateDIBSection(screenDc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!dib || !bits) {
            End(nullptr, 0, 0);
            return false;
        }
        std::memset(bits, 0, static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
        oldBmp = SelectObject(memDc, dib);
        const D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_DEFAULT,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
        if (FAILED(factory->CreateDCRenderTarget(&props, rt.put()))) {
            End(nullptr, 0, 0);
            return false;
        }
        RECT rc{0, 0, w, h};
        if (FAILED(rt->BindDC(memDc, &rc))) {
            End(nullptr, 0, 0);
            return false;
        }
        rt->BeginDraw();
        rt->Clear(D2D1::ColorF(0.f, 0.f, 0.f, 0.f));
        return true;
    }

    void End(HWND hwnd, int dstX, int dstY)
    {
        if (rt) {
            rt->EndDraw();
            rt = nullptr;
        }
        if (hwnd && memDc) {
            POINT ptDst{dstX, dstY};
            SIZE sz{width, height};
            POINT ptSrc{0, 0};
            BLENDFUNCTION bf{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
            UpdateLayeredWindow(hwnd, screenDc, &ptDst, &sz, memDc, &ptSrc, 0, &bf, ULW_ALPHA);
        }
        if (memDc && oldBmp) {
            SelectObject(memDc, oldBmp);
            oldBmp = nullptr;
        }
        if (dib) {
            DeleteObject(dib);
            dib = nullptr;
        }
        if (memDc) {
            DeleteDC(memDc);
            memDc = nullptr;
        }
        if (screenDc) {
            ReleaseDC(nullptr, screenDc);
            screenDc = nullptr;
        }
    }
};

bool IsShiftHeld() { return (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0; }

bool IsMouseButtonDown()
{
    return ((GetAsyncKeyState(VK_LBUTTON) | GetAsyncKeyState(VK_RBUTTON)) & 0x8000) != 0;
}

} // namespace

RECT ComputeSnapWorkArea(const RECT& monitorBounds, const RECT& monitorWork, const std::vector<RECT>& occupiedAtriumRects)
{
    RECT work = monitorWork;
    const LONG monW = monitorBounds.right - monitorBounds.left;
    const LONG monH = monitorBounds.bottom - monitorBounds.top;
    if (monW < 200 || monH < 200)
        return work;

    for (const RECT& raw : occupiedAtriumRects) {
        RECT inter{};
        if (!IntersectRect(&inter, &raw, &monitorBounds))
            continue;
        const LONG iw = inter.right - inter.left;
        const LONG ih = inter.bottom - inter.top;
        if (iw <= 0 || ih <= 0)
            continue;

        if (inter.top <= monitorWork.top + 24 && inter.bottom - monitorBounds.top <= 160 && iw >= (monW * 2) / 3) {
            // Top bar (e.g. Atrium MenuBar)
            work.top = std::max(work.top, inter.bottom + 2);
        } else if (inter.bottom >= monitorWork.bottom - 40 && monitorBounds.bottom - inter.top <= 200 && iw >= monW / 4) {
            // Bottom bar (Atrium Dock)
            work.bottom = std::min(work.bottom, inter.top - 4);
        } else if (inter.left <= monitorWork.left + 24 && inter.right - monitorBounds.left <= 360 && ih >= monH / 4) {
            // Left bar / visible Stage Manager strip
            work.left = std::max(work.left, inter.right + 4);
        } else if (inter.right >= monitorWork.right - 24 && monitorBounds.right - inter.left <= 360 && ih >= monH / 4) {
            // Right bar / visible Stage Manager strip
            work.right = std::min(work.right, inter.left - 4);
        }
    }
    if (work.right - work.left < 200 || work.bottom - work.top < 200)
        return monitorWork;
    return work;
}

std::vector<RECT> ComputeSnapZoneRects(const SnapZoneLayout& layout, const RECT& workArea, int gapPx)
{
    std::vector<RECT> rects;
    const int gap = std::clamp(gapPx, 0, 32);
    const LONG ww = workArea.right - workArea.left;
    const LONG wh = workArea.bottom - workArea.top;
    if (ww <= 64 || wh <= 64)
        return rects;

    rects.reserve(layout.zones.size());
    const int halfA = gap / 2;
    const int halfB = gap - halfA;
    for (const SnapZoneCell& cell : layout.zones) {
        const float l = std::clamp(cell.left, 0.0f, 1.0f);
        const float t = std::clamp(cell.top, 0.0f, 1.0f);
        const float r = std::clamp(cell.right, l + 0.02f, 1.0f);
        const float b = std::clamp(cell.bottom, t + 0.02f, 1.0f);

        RECT px{
            workArea.left + static_cast<LONG>(std::lround(l * static_cast<float>(ww))),
            workArea.top + static_cast<LONG>(std::lround(t * static_cast<float>(wh))),
            workArea.left + static_cast<LONG>(std::lround(r * static_cast<float>(ww))),
            workArea.top + static_cast<LONG>(std::lround(b * static_cast<float>(wh))),
        };
        const LONG padL = (l <= 0.002f) ? gap : halfB;
        const LONG padT = (t <= 0.002f) ? gap : halfB;
        const LONG padR = (r >= 0.998f) ? gap : halfA;
        const LONG padB = (b >= 0.998f) ? gap : halfA;
        px.left += padL;
        px.top += padT;
        px.right -= padR;
        px.bottom -= padB;
        if (px.right < px.left + 32)
            px.right = px.left + 32;
        if (px.bottom < px.top + 32)
            px.bottom = px.top + 32;
        rects.push_back(px);
    }
    return rects;
}

SnapHitResult HitTestSnapZones(const SnapZoneLayout& layout, const RECT& workArea, int gapPx, POINT cursorPx, int mergeRadiusPx)
{
    SnapHitResult res;
    if (!PtInRect(&workArea, cursorPx) || layout.zones.empty())
        return res;
    const LONG ww = workArea.right - workArea.left;
    const LONG wh = workArea.bottom - workArea.top;
    if (ww <= 64 || wh <= 64)
        return res;

    const std::vector<RECT> gapped = ComputeSnapZoneRects(layout, workArea, gapPx);
    if (gapped.size() != layout.zones.size())
        return res;

    const int mergeR = std::clamp(mergeRadiusPx, 0, 64);
    for (size_t i = 0; i < layout.zones.size(); ++i) {
        const SnapZoneCell& c = layout.zones[i];
        RECT raw{
            workArea.left + static_cast<LONG>(std::lround(c.left * static_cast<float>(ww))),
            workArea.top + static_cast<LONG>(std::lround(c.top * static_cast<float>(wh))),
            workArea.left + static_cast<LONG>(std::lround(c.right * static_cast<float>(ww))),
            workArea.top + static_cast<LONG>(std::lround(c.bottom * static_cast<float>(wh))),
        };
        InflateRect(&raw, mergeR, mergeR);
        if (PtInRect(&raw, cursorPx))
            res.zoneIndices.push_back(i);
    }
    if (res.zoneIndices.empty()) {
        for (size_t i = 0; i < gapped.size(); ++i) {
            if (PtInRect(&gapped[i], cursorPx)) {
                res.zoneIndices.push_back(i);
                break;
            }
        }
    }
    if (res.zoneIndices.empty())
        return res;

    res.unionRect = gapped[res.zoneIndices.front()];
    for (size_t k = 1; k < res.zoneIndices.size(); ++k)
        UnionRect(&res.unionRect, &res.unionRect, &gapped[res.zoneIndices[k]]);
    res.valid = true;
    return res;
}

RECT ComputeDwmCompensatedWindowRect(const RECT& targetVisibleRect, const RECT& currentWindowRect, const RECT& currentExtendedFrame)
{
    auto validPad = [](LONG pad) -> LONG { return (pad >= 0 && pad <= 32) ? pad : 0L; };
    const LONG padL = validPad(currentExtendedFrame.left - currentWindowRect.left);
    const LONG padT = validPad(currentExtendedFrame.top - currentWindowRect.top);
    const LONG padR = validPad(currentWindowRect.right - currentExtendedFrame.right);
    const LONG padB = validPad(currentWindowRect.bottom - currentExtendedFrame.bottom);
    return RECT{
        targetVisibleRect.left - padL,
        targetVisibleRect.top - padT,
        targetVisibleRect.right + padR,
        targetVisibleRect.bottom + padB,
    };
}

SnapZonesOverlay::SnapZonesOverlay(HINSTANCE instance, ID2D1Factory* d2dFactory, IDWriteFactory* dwFactory)
    : instance_(instance), d2dFactory_(d2dFactory), dwFactory_(dwFactory)
{
    layouts_ = DefaultSnapZoneLayouts();
    static bool clsRegistered = false;
    if (!clsRegistered) {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.hInstance = instance_;
        wc.lpfnWndProc = SnapOverlayProc;
        wc.lpszClassName = kSnapOverlayClass;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        RegisterClassExW(&wc);
        clsRegistered = true;
    }
    overlayHwnd_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE,
                                   kSnapOverlayClass, L"Atrium SnapZones Overlay", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, instance_, nullptr);
}

SnapZonesOverlay::~SnapZonesOverlay() { Shutdown(); }

void SnapZonesOverlay::Shutdown()
{
    if (shutdown_)
        return;
    shutdown_ = true;
    HideOverlay();
    draggingHwnd_ = nullptr;
    if (overlayHwnd_) {
        DestroyWindow(overlayHwnd_);
        overlayHwnd_ = nullptr;
    }
}

void SnapZonesOverlay::SetEnabled(bool enabled)
{
    enabled_ = enabled;
    if (!enabled_) {
        draggingHwnd_ = nullptr;
        HideOverlay();
    }
}

void SnapZonesOverlay::SetGapPx(int gapPx)
{
    const int clamped = std::clamp(gapPx, 0, 32);
    if (gapPx_ == clamped)
        return;
    gapPx_ = clamped;
    lastPaintedLayoutId_.clear();
}

void SnapZonesOverlay::SetLayouts(const std::vector<SnapZoneLayout>& layouts, const std::wstring& activeId)
{
    layouts_ = layouts.empty() ? DefaultSnapZoneLayouts() : layouts;
    activeLayoutId_ = activeId.empty() ? L"preset-3col" : activeId;
    if (!CurrentLayout() && !layouts_.empty())
        activeLayoutId_ = layouts_.front().id;
    lastPaintedLayoutId_.clear();
}

const SnapZoneLayout* SnapZonesOverlay::CurrentLayout() const
{
    for (const auto& l : layouts_) {
        if (l.id == activeLayoutId_)
            return &l;
    }
    return layouts_.empty() ? nullptr : &layouts_.front();
}

void SnapZonesOverlay::HideOverlay()
{
    active_ = false;
    lastMonitor_ = nullptr;
    lastPaintedLayoutId_.clear();
    lastIndices_.clear();
    if (overlayHwnd_ && IsWindowVisible(overlayHwnd_))
        ShowWindow(overlayHwnd_, SW_HIDE);
}

void SnapZonesOverlay::OnMoveSizeStart(HWND hwnd)
{
    if (shutdown_ || !enabled_ || !hwnd || !IsWindow(hwnd))
        return;
    // Ignore edge resize drags; only activate Shift+Drag Snap Zones for window movement.
    CURSORINFO ci{sizeof(ci)};
    if (GetCursorInfo(&ci) && ci.hCursor) {
        for (PCWSTR id : {IDC_SIZEWE, IDC_SIZENS, IDC_SIZENWSE, IDC_SIZENESW}) {
            if (ci.hCursor == LoadCursorW(nullptr, id))
                return;
        }
    }
    draggingHwnd_ = hwnd;
    active_ = false;
}

std::wstring SnapZonesOverlay::CycleLayout(int delta)
{
    if (layouts_.empty())
        return activeLayoutId_;
    size_t idx = 0;
    for (size_t i = 0; i < layouts_.size(); ++i) {
        if (layouts_[i].id == activeLayoutId_) {
            idx = i;
            break;
        }
    }
    const size_t n = layouts_.size();
    const size_t nextIdx = (delta >= 0) ? ((idx + 1) % n) : ((idx + n - 1) % n);
    activeLayoutId_ = layouts_[nextIdx].id;
    lastPaintedLayoutId_.clear();
    return activeLayoutId_;
}

void SnapZonesOverlay::PollDrag(const std::vector<DisplayInfo>& displays, const std::vector<RECT>& occupiedRects)
{
    if (shutdown_ || !enabled_ || !draggingHwnd_) {
        if (active_)
            HideOverlay();
        return;
    }
    if (!IsWindow(draggingHwnd_) || IsIconic(draggingHwnd_) || !IsMouseButtonDown()) {
        draggingHwnd_ = nullptr;
        HideOverlay();
        return;
    }
    if (!IsShiftHeld()) {
        if (active_)
            HideOverlay();
        return;
    }

    const SnapZoneLayout* layout = CurrentLayout();
    if (!layout || layout->zones.empty()) {
        if (active_)
            HideOverlay();
        return;
    }

    POINT cursor{};
    GetCursorPos(&cursor);
    const DisplayInfo* disp = nullptr;
    for (const auto& d : displays) {
        if (PtInRect(&d.bounds, cursor)) {
            disp = &d;
            break;
        }
    }
    if (!disp || FullScreenInFront(disp->monitor)) {
        if (active_)
            HideOverlay();
        return;
    }

    const RECT workArea = ComputeSnapWorkArea(disp->bounds, disp->work, occupiedRects);
    const float scale = PopupScale(workArea);
    const int mergePx = std::max(14, static_cast<int>(std::lround(24.0f * scale)));
    const std::vector<RECT> zoneRects = ComputeSnapZoneRects(*layout, workArea, gapPx_);
    const SnapHitResult hit = HitTestSnapZones(*layout, workArea, gapPx_, cursor, mergePx);

    if (active_ && lastMonitor_ == disp->monitor && EqualRect(&lastWorkArea_, &workArea) && lastPaintedLayoutId_ == layout->id &&
        lastIndices_ == hit.zoneIndices) {
        return;
    }

    active_ = true;
    lastMonitor_ = disp->monitor;
    lastWorkArea_ = workArea;
    lastPaintedLayoutId_ = layout->id;
    lastIndices_ = hit.zoneIndices;
    PaintOverlay(disp->bounds, workArea, scale, *layout, zoneRects, hit);
}

bool SnapZonesOverlay::OnMoveSizeEnd(HWND hwnd, const std::vector<DisplayInfo>& displays, const std::vector<RECT>& occupiedRects)
{
    const bool wasThisDrag = (draggingHwnd_ != nullptr && draggingHwnd_ == hwnd);
    const bool wasActive = active_;
    draggingHwnd_ = nullptr;
    HideOverlay();

    if (shutdown_ || !enabled_ || !wasThisDrag || !wasActive || !IsShiftHeld() || (GetAsyncKeyState(VK_ESCAPE) & 0x8000))
        return false;
    if (!hwnd || !IsWindow(hwnd) || !IsWindowVisible(hwnd) || IsIconic(hwnd))
        return false;

    const SnapZoneLayout* layout = CurrentLayout();
    if (!layout || layout->zones.empty())
        return false;

    POINT cursor{};
    GetCursorPos(&cursor);
    const DisplayInfo* disp = nullptr;
    for (const auto& d : displays) {
        if (PtInRect(&d.bounds, cursor)) {
            disp = &d;
            break;
        }
    }
    if (!disp || FullScreenInFront(disp->monitor))
        return false;

    const RECT workArea = ComputeSnapWorkArea(disp->bounds, disp->work, occupiedRects);
    const float scale = PopupScale(workArea);
    const int mergePx = std::max(14, static_cast<int>(std::lround(24.0f * scale)));
    const SnapHitResult hit = HitTestSnapZones(*layout, workArea, gapPx_, cursor, mergePx);
    if (!hit.valid)
        return false;

    if (IsZoomed(hwnd))
        ShowWindow(hwnd, SW_RESTORE);

    RECT winRc{}, extRc{};
    GetWindowRect(hwnd, &winRc);
    if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &extRc, sizeof(extRc))))
        extRc = winRc;
    const RECT finalRect = ComputeDwmCompensatedWindowRect(hit.unionRect, winRc, extRc);
    SetWindowPos(hwnd, nullptr, finalRect.left, finalRect.top, finalRect.right - finalRect.left, finalRect.bottom - finalRect.top,
                 SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
    return true;
}

void SnapZonesOverlay::PaintOverlay(const RECT& monitorBounds, const RECT& workArea, float scale, const SnapZoneLayout& layout,
                                    const std::vector<RECT>& zoneRects, const SnapHitResult& hit)
{
    if (!overlayHwnd_ || !d2dFactory_ || !dwFactory_)
        return;
    const int w = std::max(1, static_cast<int>(workArea.right - workArea.left));
    const int h = std::max(1, static_cast<int>(workArea.bottom - workArea.top));
    (void)monitorBounds;

    SnapLayeredCanvas dc;
    if (!dc.Begin(d2dFactory_, w, h))
        return;

    const float radius = 14.0f * scale;
    winrt::com_ptr<ID2D1SolidColorBrush> baseFill, baseStroke, hotFill, hotStroke, numBrush, pillBg, pillBorder, pillText;
    dc.rt->CreateSolidColorBrush(D2D1::ColorF(0.08f, 0.11f, 0.16f, 0.28f), baseFill.put());
    dc.rt->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.34f), baseStroke.put());
    dc.rt->CreateSolidColorBrush(D2D1::ColorF(0.14f, 0.62f, 0.98f, 0.42f), hotFill.put());
    dc.rt->CreateSolidColorBrush(D2D1::ColorF(0.42f, 0.85f, 1.0f, 0.96f), hotStroke.put());
    dc.rt->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.88f), numBrush.put());
    dc.rt->CreateSolidColorBrush(D2D1::ColorF(0.07f, 0.09f, 0.13f, 0.86f), pillBg.put());
    dc.rt->CreateSolidColorBrush(D2D1::ColorF(0.42f, 0.85f, 1.0f, 0.55f), pillBorder.put());
    dc.rt->CreateSolidColorBrush(D2D1::ColorF(0.96f, 0.98f, 1.0f, 0.96f), pillText.put());

    winrt::com_ptr<IDWriteTextFormat> numFmt, pillFmt;
    dwFactory_->CreateTextFormat(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                 22.0f * scale, L"", numFmt.put());
    if (numFmt) {
        numFmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        numFmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    }
    dwFactory_->CreateTextFormat(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                 12.5f * scale, L"", pillFmt.put());
    if (pillFmt) {
        pillFmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        pillFmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    }

    auto isSelected = [&](size_t idx) { return std::ranges::find(hit.zoneIndices, idx) != hit.zoneIndices.end(); };

    for (size_t i = 0; i < zoneRects.size(); ++i) {
        const RECT& zr = zoneRects[i];
        const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(
            D2D1::RectF(static_cast<float>(zr.left - workArea.left), static_cast<float>(zr.top - workArea.top),
                        static_cast<float>(zr.right - workArea.left), static_cast<float>(zr.bottom - workArea.top)),
            radius, radius);
        const bool sel = isSelected(i);
        dc.rt->FillRoundedRectangle(rr, sel ? hotFill.get() : baseFill.get());
        dc.rt->DrawRoundedRectangle(rr, sel ? hotStroke.get() : baseStroke.get(), sel ? 2.5f * scale : 1.25f * scale);
        if (numFmt) {
            const std::wstring label = std::to_wstring(i + 1);
            dc.rt->DrawText(label.c_str(), static_cast<UINT32>(label.size()), numFmt.get(), rr.rect, numBrush.get());
        }
    }

    // Highlight merged union outline smoothly when multiple adjacent zones merge.
    if (hit.valid && hit.zoneIndices.size() > 1) {
        const D2D1_ROUNDED_RECT ur = D2D1::RoundedRect(
            D2D1::RectF(static_cast<float>(hit.unionRect.left - workArea.left), static_cast<float>(hit.unionRect.top - workArea.top),
                        static_cast<float>(hit.unionRect.right - workArea.left), static_cast<float>(hit.unionRect.bottom - workArea.top)),
            radius, radius);
        dc.rt->DrawRoundedRectangle(ur, hotStroke.get(), 3.2f * scale);
    }

    // Compact layout pill at top center of work area.
    if (pillFmt) {
        const std::wstring pillLabel = std::wstring(Tr(layout.name.c_str())) + L"  ·  " + Tr(L"Scroll to switch");
        const float pw = std::clamp(static_cast<float>(pillLabel.size()) * 11.5f * scale + 32.0f * scale, 160.0f * scale, 420.0f * scale);
        const float ph = 30.0f * scale;
        const float px = std::max(8.0f, 0.5f * (static_cast<float>(w) - pw));
        const float py = 12.0f * scale;
        const D2D1_ROUNDED_RECT pr = D2D1::RoundedRect(D2D1::RectF(px, py, px + pw, py + ph), ph * 0.5f, ph * 0.5f);
        dc.rt->FillRoundedRectangle(pr, pillBg.get());
        dc.rt->DrawRoundedRectangle(pr, pillBorder.get(), 1.25f * scale);
        dc.rt->DrawText(pillLabel.c_str(), static_cast<UINT32>(pillLabel.size()), pillFmt.get(), pr.rect, pillText.get());
    }

    dc.End(overlayHwnd_, workArea.left, workArea.top);
    SetWindowPos(overlayHwnd_, HWND_TOPMOST, workArea.left, workArea.top, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

} // namespace atrium
