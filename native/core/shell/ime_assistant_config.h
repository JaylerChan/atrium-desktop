// Extended IME Assistant configuration (InputTip 3.6.12 full feature port) stored in
// %LOCALAPPDATA%\Atrium\ime_assistant.json alongside daily keystroke stats.
#pragma once

#include <d2d1.h>
#include <windows.h>

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace atrium {

inline constexpr std::array<const wchar_t*, 6> kImeStateKeys = {L"CN", L"EN", L"Caps", L"US", L"JP", L"KR"};

inline int ImeStateIndex(std::wstring_view state)
{
    for (int i = 0; i < int(kImeStateKeys.size()); ++i) {
        if (state == kImeStateKeys[i])
            return i;
    }
    return 1; // default "EN"
}

struct ImeCustomDetectionRule {
    std::wstring openRule; // "" | "oddNum" | "evenNum" | "0/1"
    std::wstring convRule; // "" | "oddNum" | "evenNum" | "0/1025"
    std::wstring state = L"CN";

    bool operator==(const ImeCustomDetectionRule&) const = default;
};

struct ImeWindowFilterRule {
    std::wstring process;
    std::wstring condition; // "" | "title" | "class" | "classAndTitle"
    std::wstring windowClass;
    std::wstring controlClass;
    std::wstring title;

    bool operator==(const ImeWindowFilterRule&) const = default;
};

struct ImeWindowOffsetRule {
    std::wstring process;
    std::wstring condition;
    std::wstring windowClass;
    std::wstring controlClass;
    std::wstring title;
    int monitorIndex = 0; // 0 = all monitors, 1..N = 1-based screen
    int offsetX = 0;
    int offsetY = 0;

    bool operator==(const ImeWindowOffsetRule&) const = default;
};

struct ImeMonitorOffset {
    int monitorIndex = 1;
    int offsetX = 0;
    int offsetY = 0;

    bool operator==(const ImeMonitorOffset&) const = default;
};

struct ImeCaretCaptureRule {
    std::wstring process;
    std::wstring chain = L"GUI>UIA>MSAA"; // GUI | UIA | WPF | MSAA | ACC | JAB
    std::wstring chainOffsets;             // e.g. "0/0>0/0>0/0"

    bool operator==(const ImeCaretCaptureRule&) const = default;
};

struct ImeStateSymbolStyle {
    std::wstring picturePath;
    int pictureW = 18;
    int pictureH = 18;
    int pictureOffsetX = 0;
    int pictureOffsetY = 0;

    std::wstring shapeColor = L"0x0000FF";
    int shapeW = 10;
    int shapeH = 10;
    int shapeOffsetX = 0;
    int shapeOffsetY = 10;
    int shapeOpacity = 222;

    std::wstring textContent = L"英";
    std::wstring textFont = L"Microsoft YaHei";
    int textSize = 14;
    int textWeight = 600;
    std::wstring textColor = L"0xFFFFFF";
    std::wstring textBgColor = L"0x0000FF";
    int textOffsetX = 0;
    int textOffsetY = 10;
    int textOpacity = 222;

    bool operator==(const ImeStateSymbolStyle&) const = default;
};

struct ImeSymbolConfig {
    // 0 = Off, 1 = Picture, 2 = Shape, 3 = Text, 4 = LiquidGlass
    int type = 0;
    std::wstring originY = L"below"; // "below" | "above"
    int hideDelayMs = 0;
    int cornerPreference = 3; // 0=Default/Sharp, 1=Sharp, 2=Round, 3=RoundSmall
    int edgeStyle = 0;        // 0=None, 1=Modal, 2=Client, 3=Static
    std::wstring showMode = L"blacklist"; // "blacklist" | "whitelist"
    bool jabEnabled = false;
    std::array<ImeStateSymbolStyle, 6> stateStyles;
    std::vector<ImeWindowFilterRule> blacklistRules;
    std::vector<ImeWindowFilterRule> whitelistRules;
    std::vector<ImeWindowOffsetRule> windowOffsets;
    std::vector<ImeMonitorOffset> screenOffsets;
    std::vector<ImeCaretCaptureRule> captureRules;

    bool operator==(const ImeSymbolConfig&) const = default;
};

struct ImeStateOverlayStyle {
    std::wstring text = L"英文状态";
    std::wstring font = L"Microsoft YaHei";
    int size = 18;
    int weight = 700;
    std::wstring textColor = L"0xFFFFFF";
    std::wstring bgColor = L"0x0000FF";
    int opacity = 222;
    std::wstring basePosition = L"center"; // 21 InputTip anchor names
    int offsetX = 0;
    int offsetY = 0;

    bool operator==(const ImeStateOverlayStyle&) const = default;
};

struct ImeOverlayConfig {
    bool enabled = false;
    bool liquidGlass = true;
    bool onlyFocusScreen = true;
    int cornerPreference = 2;
    int edgeStyle = 0;
    int animation = 1; // 0=None, 1=Fade, 2=Slide
    int hideDelayMs = 1800;
    bool reshowOnProcess = false;
    bool reshowOnTitle = false;
    bool reshowOnClass = false;
    bool showOnNormal = true;
    bool showOnMaximized = true;
    bool showOnFullscreen = true;
    std::wstring showMode = L"blacklist";
    std::array<ImeStateOverlayStyle, 6> stateStyles;
    std::vector<ImeWindowFilterRule> blacklistRules;
    std::vector<ImeWindowFilterRule> whitelistRules;

    bool operator==(const ImeOverlayConfig&) const = default;
};

struct ImeStateBorderStyle {
    std::wstring color = L"0x0000FF";
    int width = 3;

    bool operator==(const ImeStateBorderStyle&) const = default;
};

struct ImeBorderConfig {
    bool enabled = false;
    int hideDelayMs = 0;
    bool reshowOnProcess = false;
    bool reshowOnTitle = false;
    bool reshowOnClass = false;
    bool showOnNormal = true;
    bool showOnMaximized = true;
    bool showOnFullscreen = true;
    bool maxTop = true, maxBottom = true, maxLeft = true, maxRight = true;
    bool fullTop = true, fullBottom = true, fullLeft = true, fullRight = true;
    std::wstring showMode = L"blacklist";
    std::wstring pinnedColor = L"0x00CCCC";
    int pinnedWidth = 3;
    std::array<ImeStateBorderStyle, 6> stateStyles;
    std::vector<ImeWindowFilterRule> blacklistRules;
    std::vector<ImeWindowFilterRule> whitelistRules;

    bool operator==(const ImeBorderConfig&) const = default;
};

struct ImeCursorThemeConfig {
    bool enabled = false;
    bool onlyIBeam = false;
    std::array<std::wstring, 6> packs; // indexed by kImeStateKeys

    bool operator==(const ImeCursorThemeConfig&) const = default;
};

struct ImeDetectionConfig {
    std::wstring mode = L"general";        // "general" | "custom"
    std::wstring baseState = L"EN";        // "EN" | "CN"
    int timeoutMs = 200;                   // 30..2000 ms SendMessageTimeout
    bool keepCapsLockWhenStateSwitch = false;
    bool keepCapsLockWhenKeyboardSwitch = false;
    std::wstring defaultSwitchMethod = L"IME"; // "IME" | "LShift" | "RShift" | "CtrlSpace"
    bool exportStateEnabled = false;
    std::wstring exportStatePath;
    bool debugStateCodeEnabled = false;
    bool debugCaptureModeEnabled = false;
    bool paused = false;
    std::vector<ImeCustomDetectionRule> customRules;

    bool operator==(const ImeDetectionConfig&) const = default;
};

struct ImeWindowRule {
    std::wstring id;
    bool enabled = true;
    std::wstring process;
    std::wstring condition; // "" | "title" | "class" | "classAndTitle" | "idleTimer" | "textMonitor" | "hotkeyMonitor"
    std::wstring windowClass;
    std::wstring controlClass;
    std::wstring title;
    std::wstring trigger = L"switchStateEN-IME";
    int idleTimerMs = 0;
    std::wstring textMonitorRegex;
    std::wstring hotkeyMonitorSeq;
    int priority = 0;

    bool operator==(const ImeWindowRule&) const = default;
};

struct ImeHotkeyRule {
    std::wstring id;
    bool enabled = true;
    std::wstring hotkey; // e.g. "Ctrl+Alt+I", "LShift Up", "RShift Up"
    std::wstring trigger = L"switchStateCN/EN-IME";
    std::wstring process; // empty = global
    std::wstring condition;
    std::wstring windowClass;
    std::wstring controlClass;
    std::wstring title;

    bool operator==(const ImeHotkeyRule&) const = default;
};

struct ImeAssistantConfig {
    int version = 1;
    ImeDetectionConfig detection;
    ImeCursorThemeConfig cursorTheme;
    ImeSymbolConfig caretSymbol;
    ImeSymbolConfig cursorSymbol;
    ImeOverlayConfig overlay;
    ImeBorderConfig border;
    bool windowRulesEnabled = false;
    bool hotkeyRulesEnabled = false;
    std::vector<ImeWindowRule> windowRules;
    std::vector<ImeHotkeyRule> hotkeyRules;
    bool keyStatsEnabled = false;

    bool operator==(const ImeAssistantConfig&) const = default;
};

ImeAssistantConfig DefaultImeAssistantConfig();
void ClampImeAssistantConfig(ImeAssistantConfig& cfg);

std::wstring ImeAssistantConfigPath();
std::wstring ImeStatsPath();
std::wstring UserImeCursorsDir();
std::wstring UserImeSymbolsDir();
std::wstring BundledImeCursorsDir();
std::wstring BundledImeSymbolsDir();
std::wstring DefaultImeExportStatePath();

ImeAssistantConfig LoadImeAssistantConfig();
bool SaveImeAssistantConfig(const ImeAssistantConfig& cfg);
bool ImeAssistantConfigFromJson(const std::wstring& text, ImeAssistantConfig& out);
std::wstring ImeAssistantConfigToJson(const ImeAssistantConfig& cfg);

std::vector<std::wstring> ListCursorPacks();
std::vector<std::wstring> ListSymbolImages();
std::wstring ResolveCursorPackDir(const std::wstring& packName);
std::wstring ResolveSymbolImagePath(const std::wstring& imageName);

bool ParseHexRgb(std::wstring_view text, COLORREF& outRgb);
D2D1_COLOR_F ParseHexColorF(std::wstring_view text, float alpha = 1.0f, D2D1_COLOR_F fallback = {0.f, 0.48f, 1.f, 1.f});

} // namespace atrium
