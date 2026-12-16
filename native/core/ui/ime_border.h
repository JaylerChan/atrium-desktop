// Active-window IME color border indicator: DWMWA_BORDER_COLOR on normal windows and
// click-through layered edge strips on maximized/fullscreen windows.
#pragma once

#include "shell/ime_assistant_config.h"
#include "shell/ime_rules.h"

#include <windows.h>

#include <array>
#include <string>

namespace atrium {

class ImeBorder {
public:
    explicit ImeBorder(HINSTANCE instance);
    ~ImeBorder();

    ImeBorder(const ImeBorder&) = delete;
    ImeBorder& operator=(const ImeBorder&) = delete;

    void Update(const WindowContext& ctx, const std::wstring& state, const ImeBorderConfig& cfg, bool stateChanged, bool windowChanged);
    void Hide();
    void Shutdown();

private:
    static LRESULT CALLBACK StripProc(HWND hwnd, UINT msg, WPARAM w, LPARAM l);
    void EnsureHelperWindow();
    void ShowStrips(const RECT& bounds, COLORREF color, int width, bool top, bool bottom, bool left, bool right);
    void HideStrips();
    void ResetDwmBorder(HWND target);

    HINSTANCE instance_ = nullptr;
    ATOM stripClass_ = 0;
    HWND helperHwnd_ = nullptr;
    HWND lastDwmHwnd_ = nullptr;
    std::array<HWND, 4> strips_{};
    COLORREF stripColor_ = 0;
    std::wstring lastFingerprint_;
};

} // namespace atrium
