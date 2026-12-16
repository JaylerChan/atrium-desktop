#pragma once
#include "web.h"

namespace atrium::wallpaper {
class DesktopInput {
public:
    ~DesktopInput() { Enable(nullptr); }
    void Enable(HWND target);
    void Handle(HRAWINPUT handle, const Desktop& desktop, const std::vector<std::shared_ptr<WebScreen>>& displays);

private:
    HWND target_{};
    std::weak_ptr<WebScreen> last_;
    ClickGesture gesture_;
    ClickSequence sequence_;
    ULONGLONG lastMove_ = 0;
};
} // namespace atrium::wallpaper
