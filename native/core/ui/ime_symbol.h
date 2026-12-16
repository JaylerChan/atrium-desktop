// Click-through topmost IME state badge near the text caret or mouse pointer,
// supporting Picture, Shape, Text, and Atrium Liquid Glass capsule modes.
#pragma once

#include "icon_image.h"
#include "shell/ime_assistant_config.h"
#include "shell/ime_rules.h"
#include "ui/surface.h"

#include <windows.h>

#include <map>
#include <memory>
#include <string>

namespace atrium {

class ImeSymbolWindow {
public:
    enum class AnchorKind { Caret, Cursor };

    ImeSymbolWindow(HINSTANCE instance, AnchorKind kind);
    ~ImeSymbolWindow();

    ImeSymbolWindow(const ImeSymbolWindow&) = delete;
    ImeSymbolWindow& operator=(const ImeSymbolWindow&) = delete;

    void Update(const WindowContext& ctx, const std::wstring& state, const ImeSymbolConfig& cfg, bool hasAnchor, RECT anchorRect,
                const std::wstring& captureEngine, bool forceRepaint = false);
    void Hide();
    void Shutdown();
    void ClearImageCache();

private:
    void EnsureSurface();
    void Paint(Canvas& c);
    IconImage LoadOrCachePicture(const std::wstring& nameOrPath);
    D2D1_SIZE_F ComputeContentSizeDip(const ImeStateSymbolStyle& style, int type) const;

    HINSTANCE instance_ = nullptr;
    AnchorKind kind_;
    std::unique_ptr<Surface> surface_;

    ImeSymbolConfig activeCfg_;
    std::wstring activeState_ = L"EN";
    int lastMonitorIndex_ = 1;
    RECT lastPlacedRect_{};
    bool hasPlaced_ = false;
    std::map<std::wstring, IconImage> pictureCache_;
};

} // namespace atrium
