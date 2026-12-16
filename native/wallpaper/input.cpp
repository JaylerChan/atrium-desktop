#include "input.h"
#include <algorithm>

namespace atrium::wallpaper {
void DesktopInput::Enable(HWND target)
{
    if (target == target_)
        return;
    RAWINPUTDEVICE mouse{1, 2, static_cast<DWORD>(target ? RIDEV_INPUTSINK : RIDEV_REMOVE), target};
    if (RegisterRawInputDevices(&mouse, 1, sizeof(mouse)))
        target_ = target;
    gesture_ = {};
    sequence_ = {};
    last_.reset();
}

void DesktopInput::Handle(HRAWINPUT handle, const Desktop& desktop, const std::vector<std::shared_ptr<WebScreen>>& displays)
{
    if (!target_)
        return;
    RAWINPUT raw{};
    UINT size = sizeof(raw);
    if (GetRawInputData(handle, RID_INPUT, &raw, &size, sizeof(RAWINPUTHEADER)) != sizeof(raw) || raw.header.dwType != RIM_TYPEMOUSE)
        return;
    const auto flags = raw.data.mouse.usButtonFlags;
    const auto now = GetTickCount64();
    if (flags == 0 && now - lastMove_ < 30)
        return;
    lastMove_ = now;
    POINT pt{};
    if (!GetCursorPos(&pt))
        return;
    auto hit = std::ranges::find_if(displays, [&](const auto& view) { return view->Interactive() && PtInRect(&view->screen.bounds, pt); });
    std::shared_ptr<WebScreen> current;
    if (hit != displays.end() && desktop.BlankAt(pt))
        current = *hit;
    if (auto old = last_.lock(); old != current) {
        if (old)
            old->SendInput(L"leave", pt);
        gesture_ = {};
        sequence_ = {};
        last_ = current;
    }
    if (!current)
        return;
    if (flags & RI_MOUSE_LEFT_BUTTON_DOWN) {
        gesture_.Begin(pt);
        current->SendInput(L"down", pt);
    }
    gesture_.Move(pt, GetSystemMetrics(SM_CXDRAG), GetSystemMetrics(SM_CYDRAG));
    if ((flags & RI_MOUSE_LEFT_BUTTON_UP) && gesture_.pressed) {
        if (gesture_.End(true)) {
            const auto clicks = sequence_.Next(pt, now, GetDoubleClickTime(), GetSystemMetrics(SM_CXDOUBLECLK), GetSystemMetrics(SM_CYDOUBLECLK));
            current->SendInput(L"click", pt, clicks);
        } else {
            sequence_ = {};
            current->SendInput(L"up", pt);
        }
    } else if (flags & RI_MOUSE_WHEEL) {
        current->SendInput(L"wheel", pt, static_cast<short>(raw.data.mouse.usButtonData));
    } else if (!flags) {
        current->SendInput(L"move", pt);
    }
}
} // namespace atrium::wallpaper
