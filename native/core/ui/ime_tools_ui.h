// Built-in IME Assistant utility floats:
// 1. ImeWindowPicker: always-on-top Liquid Glass inspector showing target Process/Class/Control/Title/Path with click-to-copy.
// 2. ImeDebugFloat: click-through status readout showing live openStatus/conversionMode & caret capture engine.
#pragma once

#include "localization.h"
#include "shell/ime_rules.h"
#include "ui/surface.h"

#include <windows.h>

#include <cstdint>
#include <memory>
#include <string>

namespace atrium {

class ImeWindowPicker {
public:
    explicit ImeWindowPicker(HINSTANCE instance);
    ~ImeWindowPicker();

    ImeWindowPicker(const ImeWindowPicker&) = delete;
    ImeWindowPicker& operator=(const ImeWindowPicker&) = delete;

    void Toggle();
    void Show();
    void Hide();
    bool Visible() const { return surface_ && surface_->Visible(); }
    void UpdateContext(const WindowContext& ctx);
    const WindowContext& LastPickedContext() const { return captured_; }

private:
    void EnsureSurface();
    void Paint(Canvas& c);
    bool HandleMessage(UINT m, WPARAM w, LPARAM l, LRESULT& r);
    void CopyField(int index);

    HINSTANCE instance_ = nullptr;
    std::unique_ptr<Surface> surface_;
    WindowContext captured_;
    int copiedField_ = -1;
    uint64_t copiedTick_ = 0;
    int hoverField_ = -1;
    bool hoverClose_ = false;
};

class ImeDebugFloat {
public:
    explicit ImeDebugFloat(HINSTANCE instance);
    ~ImeDebugFloat();

    ImeDebugFloat(const ImeDebugFloat&) = delete;
    ImeDebugFloat& operator=(const ImeDebugFloat&) = delete;

    void Update(bool showStateCode, bool showCaptureMode, const std::wstring& state, DWORD openRaw, DWORD convRaw, DWORD layout,
                const std::wstring& captureEngine, bool hasCaret, RECT caretRect);
    void Hide();

private:
    void EnsureSurface();
    void Paint(Canvas& c);

    HINSTANCE instance_ = nullptr;
    std::unique_ptr<Surface> surface_;
    std::wstring line1_;
    std::wstring line2_;
};

} // namespace atrium
