// Top-level coordinator for Atrium's full InputTip integration:
// manages 6-state classifier, cursor theme, DWM/strip window borders, multi-monitor overlay,
// non-invasive caret/cursor symbols, window/hotkey rule automation, daily keystroke stats, and RPC state.
#pragma once

#include "shell/ime_assistant_config.h"
#include "shell/ime_caret_tracker.h"
#include "shell/ime_cursor_theme.h"
#include "shell/ime_engine.h"
#include "shell/ime_rules.h"
#include "shell/ime_status.h"
#include "ui/ime_border.h"
#include "ui/ime_overlay.h"
#include "ui/ime_symbol.h"
#include "ui/ime_tools_ui.h"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>

namespace atrium {

class ImeAssistant {
public:
    ImeAssistant(HINSTANCE instance, HWND hostHwnd, UINT caretMsg, UINT triggerMsg, std::function<void()> onRequestRefresh);
    ~ImeAssistant();

    ImeAssistant(const ImeAssistant&) = delete;
    ImeAssistant& operator=(const ImeAssistant&) = delete;

    void Initialize();
    void Shutdown();

    void ApplyMasterEnabled(bool enabled);
    bool NeedsWatcher() const;

    void OnImeSample(const ImeWatcher::Sample& sample);
    void OnCaretSample(const CaretSample& sample);
    void OnTrigger(const std::wstring& trigger);
    void HandleTriggerMessage(WPARAM w, LPARAM l);
    void HandleRpcSync();
    void OnDisplayChanged();
    int DetectionTimeoutMs() const;
    void ReloadConfigFromDisk(bool refresh = true);

    // JSON RPC handlers for Settings UI (thread-safe reads, UI mutations queued or guarded).
    std::wstring GetConfigJson();
    std::wstring StatusJson();
    std::wstring AssetsJson();
    std::wstring OpenAssetsDir(const std::wstring& kind);
    std::wstring SaveConfigJson(const std::wstring& jsonText);
    std::wstring TogglePicker();
    std::wstring ToggleDebug();
    std::wstring TogglePause();
    std::wstring RevertCursors();
    std::wstring TestState(const std::wstring& state);
    std::wstring ResetDefaults();

private:
    static LRESULT CALLBACK TimerWndProc(HWND hwnd, UINT msg, WPARAM w, LPARAM l);
    void OnTick();
    void SyncTrackerAndTimerState();
    void ExecuteTrigger(const std::wstring& trigger);
    void RefreshVisuals(bool stateChanged, bool windowChanged, bool processChanged, bool classChanged, bool titleChanged);
    void RefreshCaretOrCursorOnly(bool forceRepaint);
    void LoadKeyStats();
    void FlushKeyStats(bool force);
    void RecordKeypress();
    std::wstring TodayDateKey() const;
    void HandleKeyboardStatsHook(DWORD vk, bool down, ULONG_PTR extraInfo);

    HINSTANCE instance_ = nullptr;
    HWND hostHwnd_ = nullptr;
    UINT caretMsg_ = 0;
    UINT triggerMsg_ = 0;
    std::function<void()> onRequestRefresh_;

    bool initialized_ = false;
    bool masterEnabled_ = true;
    mutable std::mutex cfgMutex_;
    ImeAssistantConfig cfg_;

    ImeClassifier classifier_;
    ImeCursorTheme cursorTheme_;
    ImeBorder border_;
    ImeOverlay overlay_;
    ImeSymbolWindow caretSymbol_;
    ImeSymbolWindow cursorSymbol_;
    ImeCaretTracker caretTracker_;
    ImeRulesEngine rulesEngine_;
    ImeWindowPicker picker_;
    ImeDebugFloat debugFloat_;

    HWND timerHwnd_ = nullptr;
    ATOM timerClass_ = 0;
    bool trackTimerRunning_ = false;
    bool slowTimerRunning_ = false;

    WindowContext lastCtx_;
    ImeStatus lastImeStatus_;
    std::wstring currentState_ = L"EN";
    std::wstring lastExportedState_;

    bool hasCaret_ = false;
    RECT lastCaretRect_{};
    std::wstring lastCaretEngine_;
    POINT lastMousePt_{};
    bool hasMousePt_ = false;
    uint64_t lastKeyboardInputTick_ = 0;
    uint64_t lastMouseInputTick_ = 0;
    uint64_t lastCaretProbeTick_ = 0;
    uint64_t lastHwndPendingTick_ = 0;
    bool lastCaretHiddenForIdle_ = false;
    bool lastCursorHiddenForIdle_ = false;

    int statsHookToken_ = 0;
    std::atomic<uint64_t> todayKeyCount_{0};
    std::wstring todayDate_;
    std::map<std::wstring, uint64_t> statsHistory_;
    uint64_t lastStatsFlushTick_ = 0;
    std::mutex statsMutex_;
};

} // namespace atrium
