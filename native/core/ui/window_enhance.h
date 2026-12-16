#pragma once

#include "settings.h"
#include "shell/window_enhance_config.h"
#include "ui/snap_zones.h"

#include <windows.h>

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace atrium {

inline constexpr int kHotkeyCwEdgeHide = 0x5401;
inline constexpr int kHotkeyCwEdgeRestoreAll = 0x5402;
inline constexpr int kHotkeyCwHotCornersToggle = 0x5403;
inline constexpr int kHotkeyCwGesturesToggle = 0x5404;
inline constexpr int kHotkeyCwLayoutSave = 0x5405;
inline constexpr int kHotkeyCwLayoutRestoreLast = 0x5406;
inline constexpr int kHotkeyCwPinTop = 0x5407;
inline constexpr int kHotkeyCwLayoutBase = 0x5420;
inline constexpr int kHotkeyCwLayoutMaxCount = 32;

class WindowEnhance {
public:
    struct Callbacks {
        std::function<void()> onScreenshotAnnotate;
        std::function<void()> onScreenshotPin;
        std::function<void()> onScreenshotOcr;
        std::function<void()> onScreenshotTranslate;
        std::function<void()> onToggleIsland;
        std::function<void()> onOpenClipboard;
        std::function<void()> onOpenTranslate;
        std::function<void()> onOpenSettings;
        std::function<std::vector<RECT>()> queryExtraOccupiedRects;
        std::function<void(const std::wstring&)> onSnapLayoutCycled;
    };

    WindowEnhance(HINSTANCE instance, HWND appHostHwnd, Callbacks callbacks);
    ~WindowEnhance();
    WindowEnhance(const WindowEnhance&) = delete;
    WindowEnhance& operator=(const WindowEnhance&) = delete;

    void Apply(const Settings& s);
    void SetOccupiedAtriumRects(const std::vector<RECT>& rects);
    void RefreshDisplays();
    void ReloadLanguage();
    bool HandleHotkey(WPARAM hotkeyId);
    bool IsSnapZonesActive() const;
    void SetEdgeShelveDockSuppress(bool on);
    void ShowToast(const std::wstring& text);
    void Shutdown();

    // RPC endpoints consumed by Atrium.Settings
    std::wstring ConfigJsonWithMonitors() const;
    bool SaveConfigJson(const std::wstring& json, std::wstring& err);
    std::wstring CaptureLayoutJson(const std::wstring& name, const std::wstring& hotkey);
    bool RestoreLayoutById(const std::wstring& id, std::wstring& err);
    bool DeleteLayoutById(const std::wstring& id);
    void RestoreAllEdgeHidden();
    void UnpinAllWindows();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace atrium
