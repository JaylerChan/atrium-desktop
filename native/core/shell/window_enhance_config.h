#pragma once

#include <windows.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace atrium {

inline constexpr size_t kMaxCustomGestures = 64;

struct ParsedHotkey {
    UINT modifiers = 0; // MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_WIN
    UINT vk = 0;
    bool valid = false;

    bool operator==(const ParsedHotkey&) const = default;
};

ParsedHotkey ParseHotkeyString(std::wstring_view text);
std::wstring FormatHotkeyString(UINT modifiers, UINT vk);
std::wstring NormalizeHotkeyString(std::wstring_view text);

// MacBook-style hot-zone trigger key: empty ("") means hover dwell without any key/modifier held;
// otherwise a modifier combination ("Shift", "Alt", "Ctrl+Shift") and/or key ("Shift+D", "Space").
struct ParsedTriggerKey {
    UINT modifiers = 0; // MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_WIN
    UINT vk = 0;        // Optional non-modifier virtual key (0 = modifier-only)
    bool valid = false; // True even for empty "" (hover-only)

    bool IsEmpty() const { return modifiers == 0 && vk == 0; }
    bool operator==(const ParsedTriggerKey&) const = default;
};

ParsedTriggerKey ParseTriggerKeyString(std::wstring_view text);
std::wstring NormalizeTriggerKeyString(std::wstring_view text);
bool TriggerKeyMatchesState(const ParsedTriggerKey& key, UINT heldModifiers, bool vkDown);

enum class HotZoneId {
    TopLeft = 0,
    TopEdge = 1,
    TopRight = 2,
    RightEdge = 3,
    BottomRight = 4,
    BottomEdge = 5,
    BottomLeft = 6,
    LeftEdge = 7,
};

struct HotZoneRule {
    std::wstring triggerKey; // "" = hover (no modifier/key held); e.g. "Shift", "Alt", "Ctrl+Shift", "Shift+D"
    std::wstring action = L"none";
    std::wstring arg;

    bool operator==(const HotZoneRule&) const = default;
};

struct HotZoneSlotConfig {
    std::vector<HotZoneRule> rules;
    std::wstring hoverAction = L"none";
    std::wstring hoverArg;
    std::wstring clickAction = L"none";
    std::wstring clickArg;
    std::wstring wheelUpAction = L"none";
    std::wstring wheelUpArg;
    std::wstring wheelDownAction = L"none";
    std::wstring wheelDownArg;
};

struct HotCornerMonitorConfig {
    std::wstring deviceName = L"default";
    std::vector<HotZoneSlotConfig> zones; // 8 elements indexed by HotZoneId
};

struct GesturePointF {
    float x = 0.0f;
    float y = 0.0f;
};

struct GestureBinding {
    std::wstring id;
    std::wstring name;
    bool enabled = true;
    std::wstring pattern; // Collapsed 4-way pattern e.g. "DR", "LU", "RL"
    std::vector<GesturePointF> templatePoints; // Optional normalized 32-pt stroke template
    std::wstring action = L"none";
    std::wstring actionArg;
};

struct LayoutWindowEntry {
    std::wstring processName;
    std::wstring titleHint;
    std::wstring monitorDevice;
    RECT rect{};
    UINT showCmd = SW_SHOWNORMAL;
    bool topmost = false;
};

struct WindowLayoutSnapshot {
    std::wstring id;
    std::wstring name;
    std::wstring hotkey;
    int64_t createdUtc = 0;
    std::wstring thumbnailPath;
    std::vector<LayoutWindowEntry> entries;
};

struct SnapZoneCell {
    float left = 0.0f;
    float top = 0.0f;
    float right = 1.0f;
    float bottom = 1.0f;

    bool operator==(const SnapZoneCell&) const = default;
};

struct SnapZoneLayout {
    std::wstring id;
    std::wstring name;
    bool isPreset = false;
    std::vector<SnapZoneCell> zones;

    bool operator==(const SnapZoneLayout&) const = default;
};

struct WindowEnhanceConfig {
    int version = 1;
    std::vector<HotCornerMonitorConfig> monitors;
    std::vector<GestureBinding> gestures;
    std::vector<WindowLayoutSnapshot> layouts;
    std::vector<SnapZoneLayout> snapLayouts;
    std::wstring activeSnapLayoutId = L"preset-3col";
};

// Creates default starter config (used on first launch or factory reset).
std::vector<SnapZoneLayout> DefaultSnapZoneLayouts();
WindowEnhanceConfig DefaultWindowEnhanceConfig();
HotCornerMonitorConfig DefaultHotCornerMonitorConfig(const std::wstring& deviceName);

std::wstring WindowEnhanceConfigPath();
std::wstring WindowEnhanceLayoutsDir();
WindowEnhanceConfig LoadWindowEnhanceConfig();
bool SaveWindowEnhanceConfig(const WindowEnhanceConfig& cfg);
bool WindowEnhanceConfigFromJson(const std::wstring& text, WindowEnhanceConfig& out);
std::wstring WindowEnhanceConfigToJson(const WindowEnhanceConfig& cfg);

// Gesture stroke math: direction sequence ("U"/"D"/"L"/"R") + normalized 32-pt unistroke template.
std::wstring ExtractGestureDirectionPattern(const std::vector<POINT>& rawPoints, int minStepPx = 18);
std::vector<GesturePointF> NormalizeGestureTemplate(const std::vector<POINT>& rawPoints, size_t sampleCount = 32);
float CompareGestureTemplates(const std::vector<GesturePointF>& a, const std::vector<GesturePointF>& b);
int MatchGestureBinding(const std::vector<GestureBinding>& bindings, const std::vector<POINT>& rawPoints, std::wstring& outPattern);

// Hot corner & 8-zone geometry hit test respecting Atrium's occupied screen areas.
struct HotZoneHit {
    bool hit = false;
    bool blockedByAtrium = false;
    int zoneIndex = -1; // 0..7 matching HotZoneId
    RECT zoneRect{};
};

HotZoneHit HotZoneHitTest(POINT cursorPx, const RECT& monitorRect, int zoneSizePx, const std::vector<RECT>& occupiedAtriumRects);

// Edge-hiding and Alt-drag/resize geometry helpers.
enum class DockHideSide { None = 0, Left = 1, Right = 2, Top = 3, Bottom = 4 };

RECT ComputeEdgeHideWindowRect(const RECT& originalRect, const RECT& workRect, DockHideSide side, bool hidden, int peekPx = 3);

enum class AltResizeAnchor { TopLeft = 0, TopRight = 1, BottomLeft = 2, BottomRight = 3, Move = 4 };

AltResizeAnchor PickAltResizeAnchor(const RECT& windowRect, POINT cursorPx);
RECT ComputeAltDragResizeRect(const RECT& startRect, int dx, int dy, AltResizeAnchor anchor, int minW = 140, int minH = 90);

} // namespace atrium
