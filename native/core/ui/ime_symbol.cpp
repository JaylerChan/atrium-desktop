#include "ui/ime_symbol.h"

#include "shell/displays.h"
#include "shell/ime_caret_tracker.h"
#include "ui/popup_theme.h"

#include <wincodec.h>
#include <winrt/base.h>

#include <algorithm>
#include <cmath>

namespace atrium {

namespace {

IconImage DecodeImageFileWic(const std::wstring& path)
{
    if (path.empty())
        return {};
    winrt::com_ptr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(wic.put()))) || !wic)
        return {};
    winrt::com_ptr<IWICBitmapDecoder> decoder;
    if (FAILED(wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, decoder.put())) || !decoder)
        return {};
    winrt::com_ptr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, frame.put())) || !frame)
        return {};
    UINT w = 0, h = 0;
    if (FAILED(frame->GetSize(&w, &h)) || w == 0 || h == 0 || w > 512 || h > 512)
        return {};
    winrt::com_ptr<IWICFormatConverter> conv;
    if (FAILED(wic->CreateFormatConverter(conv.put())) || !conv)
        return {};
    if (FAILED(conv->Initialize(frame.get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom)))
        return {};
    std::vector<uint8_t> buf(size_t(w) * size_t(h) * 4u);
    if (FAILED(conv->CopyPixels(nullptr, w * 4u, UINT(buf.size()), buf.data())))
        return {};
    return IconImage::FromBgra(int(w), int(h), std::move(buf));
}

int MonitorIndexForPoint(POINT pt, HMONITOR& outMon, RECT& outWork)
{
    outMon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    const auto displays = ConnectedDisplays();
    for (size_t i = 0; i < displays.size(); ++i) {
        if (displays[i].monitor == outMon) {
            outWork = displays[i].work;
            return int(i + 1);
        }
    }
    if (!displays.empty()) {
        outWork = displays[0].work;
        return 1;
    }
    return 1;
}

} // namespace

ImeSymbolWindow::ImeSymbolWindow(HINSTANCE instance, AnchorKind kind) : instance_(instance), kind_(kind) {}

ImeSymbolWindow::~ImeSymbolWindow() { Shutdown(); }

void ImeSymbolWindow::ClearImageCache()
{
    pictureCache_.clear();
    if (surface_)
        surface_.reset();
}

void ImeSymbolWindow::Shutdown()
{
    Hide();
    surface_.reset();
    pictureCache_.clear();
}

void ImeSymbolWindow::Hide()
{
    if (surface_ && surface_->Visible())
        surface_->Hide(false);
    hasPlaced_ = false;
}

void ImeSymbolWindow::EnsureSurface()
{
    if (surface_)
        return;
    const wchar_t* title = kind_ == AnchorKind::Caret ? L"Atrium IME Caret Symbol" : L"Atrium IME Cursor Symbol";
    surface_ = std::make_unique<Surface>(instance_, title, false, 6.f, false, true);
    surface_->paint = [this](Canvas& c) { Paint(c); };
}

IconImage ImeSymbolWindow::LoadOrCachePicture(const std::wstring& nameOrPath)
{
    if (nameOrPath.empty())
        return {};
    auto it = pictureCache_.find(nameOrPath);
    if (it != pictureCache_.end())
        return it->second;
    const std::wstring resolved = ResolveSymbolImagePath(nameOrPath);
    IconImage img = DecodeImageFileWic(resolved);
    pictureCache_[nameOrPath] = img;
    return img;
}

D2D1_SIZE_F ImeSymbolWindow::ComputeContentSizeDip(const ImeStateSymbolStyle& style, int type) const
{
    switch (type) {
    case 1: return D2D1::SizeF(float(style.pictureW), float(style.pictureH));
    case 2: return D2D1::SizeF(float(style.shapeW), float(style.shapeH));
    case 3: {
        const float fontDip = float((std::max)(8, style.textSize));
        const float wDip = (std::max)(fontDip * float((std::max<size_t>)(1, style.textContent.size())) * 1.15f + 10.f, fontDip + 10.f);
        const float hDip = fontDip * 1.45f + 4.f;
        return D2D1::SizeF(wDip, hDip);
    }
    case 4: {
        const float fontDip = float((std::max)(8, style.textSize));
        const float wDip = (std::max)(fontDip * float((std::max<size_t>)(1, style.textContent.size())) * 1.1f + 22.f, 34.f);
        const float hDip = fontDip * 1.45f + 6.f;
        return D2D1::SizeF(wDip, hDip);
    }
    default: return D2D1::SizeF(12.f, 12.f);
    }
}

void ImeSymbolWindow::Paint(Canvas& c)
{
    if (!surface_)
        return;
    const auto& style = activeCfg_.stateStyles[ImeStateIndex(activeState_)];
    const float wDip = float(surface_->Rect().right - surface_->Rect().left) / (std::max)(1.f, c.scale);
    const float hDip = float(surface_->Rect().bottom - surface_->Rect().top) / (std::max)(1.f, c.scale);
    const D2D1_RECT_F full{0, 0, wDip, hDip};

    if (activeCfg_.type == 1) {
        const IconImage img = LoadOrCachePicture(style.picturePath);
        if (!img.Empty()) {
            c.Image(L"sym_" + activeState_ + L"_" + style.picturePath, img, full, 1.0f);
        } else {
            const D2D1_COLOR_F accent = ParseHexColorF(style.shapeColor, 0.9f);
            c.Circle(wDip * 0.5f, hDip * 0.5f, (std::min)(wDip, hDip) * 0.42f, accent);
        }
        return;
    }

    if (activeCfg_.type == 2) {
        const float alpha = std::clamp(float(style.shapeOpacity) / 255.f, 0.1f, 1.f);
        const D2D1_COLOR_F color = ParseHexColorF(style.shapeColor, alpha);
        const float radius = activeCfg_.cornerPreference == 1 ? 0.f : (activeCfg_.cornerPreference == 3 ? 2.5f : (std::min)(wDip, hDip) * 0.5f);
        c.Fill(full, radius, color);
        return;
    }

    if (activeCfg_.type == 3) {
        const float alpha = std::clamp(float(style.textOpacity) / 255.f, 0.1f, 1.f);
        const D2D1_COLOR_F bg = ParseHexColorF(style.textBgColor, alpha);
        const D2D1_COLOR_F fg = ParseHexColorF(style.textColor, alpha, D2D1::ColorF(1, 1, 1, alpha));
        const float radius = activeCfg_.cornerPreference == 1 ? 0.f : (activeCfg_.cornerPreference == 3 ? 4.f : hDip * 0.5f);
        c.Fill(full, radius, bg);
        c.halo = false;
        c.Text(style.textContent, full, float(style.textSize), fg, DWRITE_FONT_WEIGHT(style.textWeight), 1);
        return;
    }

    // Mode 4: Atrium Liquid Glass capsule
    const float alpha = std::clamp(float(style.textOpacity) / 255.f, 0.2f, 1.f);
    const D2D1_COLOR_F accent = ParseHexColorF(style.textBgColor, alpha);
    const float radius = hDip * 0.5f;
    c.Fill(full, radius, D2D1::ColorF(accent.r, accent.g, accent.b, 0.16f * alpha));
    c.Stroke(D2D1::RectF(0.6f, 0.6f, wDip - 0.6f, hDip - 0.6f), (std::max)(0.f, radius - 0.6f),
             D2D1::ColorF(1.f, 1.f, 1.f, 0.34f * alpha), 0.9f);
    c.Circle(9.f, hDip * 0.5f, 3.2f, accent);
    c.Text(style.textContent, D2D1::RectF(14.f, 0.f, wDip - 4.f, hDip), float(style.textSize), c.theme.text,
           DWRITE_FONT_WEIGHT(style.textWeight), 1);
}

void ImeSymbolWindow::Update(const WindowContext& ctx, const std::wstring& state, const ImeSymbolConfig& cfg, bool hasAnchor, RECT anchorRect,
                             const std::wstring& captureEngine, bool forceRepaint)
{
    if (cfg.type == 0 || !hasAnchor) {
        Hide();
        return;
    }

    const bool isSelf = (ctx.pid != 0 && ctx.pid == GetCurrentProcessId());
    if (!isSelf && ctx.hwnd) {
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

    if (kind_ == AnchorKind::Caret && ctx.hwnd && !IsRectEmpty(&ctx.windowRect)) {
        if (anchorRect.top < ctx.windowRect.top - 48 || anchorRect.top > ctx.windowRect.bottom + 48) {
            Hide();
            return;
        }
    }

    const auto& style = cfg.stateStyles[ImeStateIndex(state)];
    if ((cfg.type == 3 || cfg.type == 4) && style.textContent.empty()) {
        Hide();
        return;
    }
    if (cfg.type == 2 && style.shapeColor.empty()) {
        Hide();
        return;
    }

    HMONITOR mon = nullptr;
    RECT work{};
    const int monIdx = MonitorIndexForPoint(POINT{anchorRect.left, anchorRect.top}, mon, work);
    const float scale = PopupScale(work);
    const D2D1_SIZE_F sizeDip = ComputeContentSizeDip(style, cfg.type);
    const int wPx = (std::max)(4, int(std::lround(sizeDip.width * scale)));
    const int hPx = (std::max)(4, int(std::lround(sizeDip.height * scale)));

    int baseX = anchorRect.left;
    int baseY = (kind_ == AnchorKind::Caret && cfg.originY == L"below") ? anchorRect.bottom : anchorRect.top;

    // 1. Type offset
    int offX = 0, offY = 0;
    if (cfg.type == 1) {
        offX = style.pictureOffsetX;
        offY = style.pictureOffsetY;
    } else if (cfg.type == 2) {
        offX = style.shapeOffsetX;
        offY = style.shapeOffsetY;
    } else {
        offX = style.textOffsetX;
        offY = style.textOffsetY;
    }

    // 2. Per-screen offset
    for (const auto& so : cfg.screenOffsets) {
        if (so.monitorIndex == monIdx) {
            offX += so.offsetX;
            offY += so.offsetY;
            break;
        }
    }

    // 3. Per-capture-engine offset
    if (kind_ == AnchorKind::Caret && !captureEngine.empty()) {
        const auto resolved = ResolveCaretChainForWindow(ctx, cfg);
        for (size_t i = 0; i < resolved.engines.size() && i < resolved.engineOffsets.size(); ++i) {
            if (resolved.engines[i] == captureEngine) {
                offX += resolved.engineOffsets[i].x;
                offY += resolved.engineOffsets[i].y;
                break;
            }
        }
    }

    // 4. Per-app window offset
    if (kind_ == AnchorKind::Caret) {
        for (const auto& wo : cfg.windowOffsets) {
            if (wo.monitorIndex != 0 && wo.monitorIndex != monIdx)
                continue;
            if (!wo.process.empty() && !SafeRegexMatch(ctx.process, wo.process))
                continue;
            if (MatchWindowCondition(wo.condition, wo.windowClass, wo.controlClass, wo.title, ctx)) {
                offX += wo.offsetX;
                offY += wo.offsetY;
            }
        }
    }

    const int x = baseX + int(std::lround(float(offX) * scale));
    const int y = baseY + int(std::lround(float(offY) * scale));
    const RECT targetRect{x, y, x + wPx, y + hPx};

    const bool stateChanged = (state != activeState_) || (cfg.type != activeCfg_.type);
    const bool rectChanged = !hasPlaced_ || !EqualRect(&targetRect, &lastPlacedRect_);
    activeCfg_ = cfg;
    activeState_ = state;
    lastMonitorIndex_ = monIdx;

    if (!stateChanged && !rectChanged && !forceRepaint && surface_ && surface_->Visible())
        return;

    EnsureSurface();
    if (!surface_)
        return;
    surface_->SetGlassless(cfg.type != 4);
    const float radius = cfg.type == 4 ? (sizeDip.height * 0.5f)
                                       : (cfg.cornerPreference == 1 ? 0.f : (cfg.cornerPreference == 3 ? 4.f : sizeDip.height * 0.5f));
    surface_->SetRadius(radius);

    lastPlacedRect_ = targetRect;
    hasPlaced_ = true;
    if (surface_->Visible()) {
        if (rectChanged)
            surface_->Move(targetRect);
        if (stateChanged || forceRepaint)
            surface_->Invalidate();
    } else {
        surface_->Show(targetRect, false, POINT{targetRect.left, targetRect.top}, false);
        surface_->Invalidate();
    }
}

} // namespace atrium
