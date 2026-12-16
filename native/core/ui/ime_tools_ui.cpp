#include "ui/ime_tools_ui.h"

#include "shell/displays.h"
#include "ui/popup_theme.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace atrium {

namespace {

void CopyTextToClipboard(HWND owner, const std::wstring& text)
{
    if (text.empty())
        return;
    if (!OpenClipboard(owner))
        return;
    EmptyClipboard();
    const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (mem) {
        void* dst = GlobalLock(mem);
        if (dst) {
            memcpy(dst, text.c_str(), bytes);
            GlobalUnlock(mem);
            SetClipboardData(CF_UNICODETEXT, mem);
        } else {
            GlobalFree(mem);
        }
    }
    CloseClipboard();
}

} // namespace

ImeWindowPicker::ImeWindowPicker(HINSTANCE instance) : instance_(instance) {}

ImeWindowPicker::~ImeWindowPicker()
{
    Hide();
    surface_.reset();
}

void ImeWindowPicker::EnsureSurface()
{
    if (surface_)
        return;
    surface_ = std::make_unique<Surface>(instance_, L"Atrium IME Window Picker", false, 12.f, false, false);
    surface_->SetRadius(18.f);
    surface_->paint = [this](Canvas& c) { Paint(c); };
    surface_->message = [this](UINT m, WPARAM w, LPARAM l, LRESULT& r) { return HandleMessage(m, w, l, r); };
}

void ImeWindowPicker::Toggle()
{
    if (Visible())
        Hide();
    else
        Show();
}

void ImeWindowPicker::Show()
{
    EnsureSurface();
    if (!surface_)
        return;
    const auto displays = ConnectedDisplays();
    RECT work{0, 0, 1920, 1080};
    for (const auto& d : displays) {
        if (d.primary) {
            work = d.work;
            break;
        }
    }
    const float scale = PopupScale(work);
    const int wPx = int(std::lround(390.f * scale));
    const int hPx = int(std::lround(264.f * scale));
    const int marginPx = int(std::lround(20.f * scale));
    const RECT rc{work.right - wPx - marginPx, work.top + marginPx, work.right - marginPx, work.top + marginPx + hPx};
    surface_->Show(rc, false, POINT{rc.right, rc.top}, true);
    surface_->Invalidate();
}

void ImeWindowPicker::Hide()
{
    if (surface_ && surface_->Visible())
        surface_->Hide(false);
}

void ImeWindowPicker::UpdateContext(const WindowContext& ctx)
{
    if (!ctx.hwnd || ctx.pid == GetCurrentProcessId())
        return;
    if (ctx.process == captured_.process && ctx.windowClass == captured_.windowClass && ctx.controlClass == captured_.controlClass &&
        ctx.title == captured_.title) {
        return;
    }
    captured_ = ctx;
    if (Visible())
        surface_->Invalidate();
}

void ImeWindowPicker::CopyField(int index)
{
    std::wstring val;
    switch (index) {
    case 0: val = captured_.process; break;
    case 1: val = captured_.windowClass; break;
    case 2: val = captured_.controlClass; break;
    case 3: val = captured_.title; break;
    case 4: val = captured_.processPath; break;
    default: return;
    }
    CopyTextToClipboard(surface_ ? surface_->Hwnd() : nullptr, val);
    copiedField_ = index;
    copiedTick_ = GetTickCount64();
    if (surface_)
        surface_->Invalidate();
}

bool ImeWindowPicker::HandleMessage(UINT m, WPARAM w, LPARAM l, LRESULT& r)
{
    (void)w;
    if (!surface_)
        return false;
    if (m == WM_MOUSEMOVE) {
        const float s = (std::max)(1.f, surface_->Scale());
        const float x = float(short(LOWORD(l))) / s;
        const float y = float(short(HIWORD(l))) / s;
        const float wDip = float(surface_->Rect().right - surface_->Rect().left) / s;
        const bool nextClose = x >= wDip - 34.f && y <= 34.f;
        int nextRow = -1;
        if (!nextClose && y >= 44.f && y < 252.f)
            nextRow = std::clamp(int((y - 44.f) / 41.f), 0, 4);
        if (nextClose != hoverClose_ || nextRow != hoverField_) {
            hoverClose_ = nextClose;
            hoverField_ = nextRow;
            surface_->Invalidate();
        }
        return true;
    }
    if (m == WM_LBUTTONUP) {
        const float s = (std::max)(1.f, surface_->Scale());
        const float x = float(short(LOWORD(l))) / s;
        const float y = float(short(HIWORD(l))) / s;
        const float wDip = float(surface_->Rect().right - surface_->Rect().left) / s;
        if (x >= wDip - 34.f && y <= 34.f) {
            Hide();
            r = 0;
            return true;
        }
        if (y >= 44.f && y < 252.f) {
            CopyField(std::clamp(int((y - 44.f) / 41.f), 0, 4));
            r = 0;
            return true;
        }
    }
    return false;
}

void ImeWindowPicker::Paint(Canvas& c)
{
    const float w = float(surface_->Rect().right - surface_->Rect().left) / (std::max)(1.f, c.scale);
    const float h = float(surface_->Rect().bottom - surface_->Rect().top) / (std::max)(1.f, c.scale);
    c.Fill(D2D1::RectF(0, 0, w, h), 18.f, D2D1::ColorF(c.theme.panel.r, c.theme.panel.g, c.theme.panel.b, 0.35f));
    c.Text(Tr(L"Window & Control Picker (click row to copy)"), D2D1::RectF(14.f, 10.f, w - 40.f, 34.f), 13.f, c.theme.text,
           DWRITE_FONT_WEIGHT_SEMI_BOLD);

    const D2D1_RECT_F closeRc{w - 32.f, 8.f, w - 10.f, 30.f};
    if (hoverClose_)
        c.Fill(closeRc, 11.f, c.theme.hover);
    c.Text(L"✕", closeRc, 12.f, c.theme.subtext, DWRITE_FONT_WEIGHT_MEDIUM, 1);

    const wchar_t* labels[5] = {
        Tr(L"Process"),
        Tr(L"Window class"),
        Tr(L"Control class"),
        Tr(L"Window title"),
        Tr(L"Process path"),
    };
    const std::wstring vals[5] = {
        captured_.process,
        captured_.windowClass,
        captured_.controlClass,
        captured_.title,
        captured_.processPath,
    };
    const bool showCopied = (GetTickCount64() - copiedTick_) < 1400;

    for (int i = 0; i < 5; ++i) {
        const float y = 44.f + float(i) * 41.f;
        const D2D1_RECT_F rowRc{10.f, y, w - 10.f, y + 36.f};
        c.Fill(rowRc, 9.f, hoverField_ == i ? c.theme.cardHot : c.theme.card);
        c.Text(labels[i], D2D1::RectF(18.f, y + 3.f, 120.f, y + 18.f), 11.f, c.theme.subtext, DWRITE_FONT_WEIGHT_MEDIUM);
        if (showCopied && copiedField_ == i)
            c.Text(Tr(L"Copied"), D2D1::RectF(w - 90.f, y + 3.f, w - 18.f, y + 18.f), 11.f, c.theme.accent, DWRITE_FONT_WEIGHT_SEMI_BOLD, 2);
        const std::wstring& shown = vals[i].empty() ? L"—" : vals[i];
        c.Text(shown, D2D1::RectF(18.f, y + 17.f, w - 18.f, y + 34.f), 12.f, c.theme.text, DWRITE_FONT_WEIGHT_NORMAL);
    }
}

ImeDebugFloat::ImeDebugFloat(HINSTANCE instance) : instance_(instance) {}

ImeDebugFloat::~ImeDebugFloat()
{
    Hide();
    surface_.reset();
}

void ImeDebugFloat::EnsureSurface()
{
    if (surface_)
        return;
    surface_ = std::make_unique<Surface>(instance_, L"Atrium IME Debug", false, 8.f, false, true);
    surface_->SetRadius(12.f);
    surface_->paint = [this](Canvas& c) { Paint(c); };
}

void ImeDebugFloat::Hide()
{
    if (surface_ && surface_->Visible())
        surface_->Hide(false);
}

void ImeDebugFloat::Update(bool showStateCode, bool showCaptureMode, const std::wstring& state, DWORD openRaw, DWORD convRaw, DWORD layout,
                           const std::wstring& captureEngine, bool hasCaret, RECT caretRect)
{
    if (!showStateCode && !showCaptureMode) {
        Hide();
        return;
    }

    if (showStateCode) {
        wchar_t buf[160]{};
        swprintf_s(buf, L"IME [%s]  open=%lu  conv=%lu  hkl=%08lX", state.c_str(), openRaw, convRaw, layout);
        line1_ = buf;
    } else {
        line1_.clear();
    }

    if (showCaptureMode) {
        wchar_t buf[160]{};
        if (hasCaret)
            swprintf_s(buf, L"Caret: %s  (%ld, %ld)", captureEngine.empty() ? L"-" : captureEngine.c_str(), caretRect.left, caretRect.bottom);
        else
            swprintf_s(buf, L"Caret: unavailable");
        line2_ = buf;
    } else {
        line2_.clear();
    }

    EnsureSurface();
    if (!surface_)
        return;

    const auto displays = ConnectedDisplays();
    RECT work{0, 0, 1920, 1080};
    for (const auto& d : displays) {
        if (d.primary) {
            work = d.work;
            break;
        }
    }
    const float scale = PopupScale(work);
    const int lines = (!line1_.empty() ? 1 : 0) + (!line2_.empty() ? 1 : 0);
    const int wPx = int(std::lround(310.f * scale));
    const int hPx = int(std::lround((lines == 2 ? 52.f : 32.f) * scale));
    const int mPx = int(std::lround(14.f * scale));
    const RECT rc{work.left + mPx, work.top + mPx, work.left + mPx + wPx, work.top + mPx + hPx};
    if (surface_->Visible()) {
        surface_->Move(rc);
        surface_->Invalidate();
    } else {
        surface_->Show(rc, false, POINT{rc.left, rc.top}, false);
        surface_->Invalidate();
    }
}

void ImeDebugFloat::Paint(Canvas& c)
{
    const float w = float(surface_->Rect().right - surface_->Rect().left) / (std::max)(1.f, c.scale);
    const float h = float(surface_->Rect().bottom - surface_->Rect().top) / (std::max)(1.f, c.scale);
    c.Fill(D2D1::RectF(0, 0, w, h), 12.f, D2D1::ColorF(c.theme.panel.r, c.theme.panel.g, c.theme.panel.b, 0.28f));
    float y = 6.f;
    if (!line1_.empty()) {
        c.Text(line1_, D2D1::RectF(12.f, y, w - 12.f, y + 19.f), 11.5f, c.theme.text, DWRITE_FONT_WEIGHT_SEMI_BOLD);
        y += 20.f;
    }
    if (!line2_.empty())
        c.Text(line2_, D2D1::RectF(12.f, y, w - 12.f, y + 19.f), 11.5f, c.theme.subtext, DWRITE_FONT_WEIGHT_MEDIUM);
}

} // namespace atrium
