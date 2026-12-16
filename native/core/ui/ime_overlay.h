// Multi-monitor floating IME status overlay supporting Liquid Glass pill and classic InputTip card styles.
#pragma once

#include "shell/ime_assistant_config.h"
#include "shell/ime_rules.h"
#include "ui/surface.h"

#include <windows.h>

#include <memory>
#include <string>
#include <vector>

namespace atrium {

class ImeOverlay {
public:
    explicit ImeOverlay(HINSTANCE instance);
    ~ImeOverlay();

    ImeOverlay(const ImeOverlay&) = delete;
    ImeOverlay& operator=(const ImeOverlay&) = delete;

    void ShowOrUpdate(const WindowContext& ctx, const std::wstring& state, const ImeOverlayConfig& cfg, bool stateChanged,
                      bool processChanged, bool classChanged, bool titleChanged);
    void Hide();
    void Shutdown();

private:
    struct MonitorOverlay {
        HMONITOR monitor = nullptr;
        RECT bounds{};
        RECT work{};
        std::unique_ptr<Surface> surface;
    };

    void EnsureSurfaces(const ImeOverlayConfig& cfg);
    void PaintSurface(Canvas& c, const MonitorOverlay& slot);
    RECT ComputeRectFor(const MonitorOverlay& slot, const WindowContext& ctx, const ImeStateOverlayStyle& style, bool glass) const;

    HINSTANCE instance_ = nullptr;
    std::vector<MonitorOverlay> slots_;
    ImeOverlayConfig activeCfg_;
    std::wstring activeState_ = L"EN";
    std::wstring lastShownState_;
};

} // namespace atrium
