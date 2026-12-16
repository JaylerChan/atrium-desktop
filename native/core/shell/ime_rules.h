// Foreground window context, filter rules, priority-ranked window automation rules,
// hotkey matching (including LShift/RShift solo-release), and contextual monitors.
#pragma once

#include "shell/ime_assistant_config.h"

#include <windows.h>

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace atrium {

struct WindowContext {
    HWND hwnd = nullptr;
    HWND focusHwnd = nullptr;
    DWORD pid = 0;
    std::wstring process;     // e.g. "Code.exe"
    std::wstring processPath; // full path
    std::wstring windowClass;
    std::wstring controlClass;
    std::wstring title;
    RECT windowRect{};
    bool isMaximized = false;
    bool isFullscreen = false;
    bool isTopmost = false;
};

WindowContext CaptureWindowContext(HWND fg);

bool SafeRegexMatch(std::wstring_view haystack, std::wstring_view pattern);

bool MatchWindowCondition(std::wstring_view condition, std::wstring_view ruleWindowClass, std::wstring_view ruleControlClass,
                          std::wstring_view ruleTitle, const WindowContext& ctx);

bool MatchFilterRules(const std::vector<ImeWindowFilterRule>& rules, const WindowContext& ctx);

// Evaluates immediate (non-timer/non-monitor) matching window rules for `ctx`, resolving conflicts per group.
std::vector<std::wstring> EvaluateWindowRuleTriggers(const std::vector<ImeWindowRule>& rules, const WindowContext& ctx);

std::wstring ConflictGroupForTrigger(std::wstring_view trigger);

struct ParsedImeHotkey {
    UINT modifiers = 0; // MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_WIN
    UINT vk = 0;
    bool soloShiftUp = false; // true for "LShift Up", "RShift Up", "Shift Up"
    UINT shiftVk = 0;         // VK_LSHIFT, VK_RSHIFT, or VK_SHIFT
    bool valid = false;
};

ParsedImeHotkey ParseImeHotkeyString(std::wstring_view text);

// Tracks hotkey triggers, solo Shift-release triggers, text regex buffers, hotkey sequences, and idle timers.
class ImeRulesEngine {
public:
    using TriggerCallback = std::function<void(const std::wstring& trigger)>;

    ImeRulesEngine() = default;
    ~ImeRulesEngine();

    ImeRulesEngine(const ImeRulesEngine&) = delete;
    ImeRulesEngine& operator=(const ImeRulesEngine&) = delete;

    void Initialize(TriggerCallback onTrigger);
    void Shutdown();

    void UpdateConfig(const ImeAssistantConfig& cfg);
    void OnWindowContextChanged(const WindowContext& ctx);
    void TickIdle(uint64_t nowTickMs, uint64_t lastKeyboardInputTickMs);

    // Called from KeyboardHook thread (must be quick & non-blocking).
    bool HandleKey(DWORD vk, DWORD scan, bool down, bool injected, ULONG_PTR extraInfo);

    static std::wstring NormalizeKeyToken(DWORD vk);

private:
    struct HotkeyEntry {
        ImeHotkeyRule rule;
        ParsedImeHotkey parsed;
    };

    void RebuildActiveMonitors(const WindowContext& ctx);
    bool MatchesWindowScope(const ImeHotkeyRule& rule, const WindowContext& ctx) const;

    TriggerCallback onTrigger_;
    ImeAssistantConfig cfg_;
    WindowContext currentCtx_;

    std::vector<ImeWindowRule> activeIdleRules_;
    std::vector<ImeWindowRule> activeTextRules_;
    std::vector<ImeWindowRule> activeSeqRules_;
    uint64_t idleResetTick_ = 0;
    bool idleFiredForPause_ = false;

    std::wstring textBuffer_;
    std::vector<std::wstring> seqBuffer_;
    uint64_t seqLastTick_ = 0;
    size_t seqMaxLen_ = 0;

    std::vector<HotkeyEntry> compiledHotkeys_;
    bool lShiftSoloCandidate_ = false;
    bool rShiftSoloCandidate_ = false;
    bool lCtrlDown_ = false, rCtrlDown_ = false;
    bool lAltDown_ = false, rAltDown_ = false;
    bool lShiftDown_ = false, rShiftDown_ = false;
    bool lWinDown_ = false, rWinDown_ = false;
    int hookToken_ = 0;
};

} // namespace atrium
