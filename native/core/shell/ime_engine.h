// Six-state IME classification (General adaptive differential learning + custom rules),
// state/keyboard layout switching, and external state file export.
#pragma once

#include "shell/ime_assistant_config.h"
#include "shell/ime_status.h"

#include <windows.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace atrium {

class ImeClassifier {
public:
    struct Result {
        std::wstring state = L"EN"; // CN | EN | Caps | US | JP | KR
        bool hwndInitPending = false;
        DWORD openRaw = 0;
        DWORD convRaw = 0;
        DWORD layout = 0;
    };

    Result Classify(const ImeStatus& status, HWND fg, const std::wstring& processName, bool windowChanged, uint64_t nowTickMs,
                    const ImeDetectionConfig& cfg);

    void SyncLearnedBaseline(DWORD openRaw, DWORD convRaw);
    void Reset();

    int Strategy() const { return strategy_; }
    bool IsNonBinaryIme() const { return isNonBinaryIme_; }
    DWORD CnValue() const { return cnValue_; }
    DWORD EnValue() const { return enValue_; }
    const std::wstring& LastState() const { return lastState_; }

    static bool MatchRuleValue(DWORD value, std::wstring_view rule);

private:
    int strategy_ = 0; // 0=composite fallback, 1=openStatus, 2=conversionMode
    uint64_t lastChangedTick_ = 0;
    std::wstring pendingFeature_;
    HWND lastHwnd_ = nullptr;
    int64_t lastOpened_ = -1;
    int64_t lastConvMode_ = -1;
    bool isNonBinaryIme_ = false;
    DWORD cnValue_ = 0;
    DWORD enValue_ = 0;
    int64_t pendingNonBinary_ = -1;
    uint64_t nonBinaryTick_ = 0;
    uint64_t hwndChangedTick_ = 0;
    bool isHwndInitPending_ = false;
    std::wstring lastState_ = L"EN";
};

namespace ImeSwitcher {

bool SwitchState(HWND fg, const std::wstring& targetState, const std::wstring& method, ImeClassifier& cls, const ImeDetectionConfig& cfg);

bool SwitchKeyboard(HWND fg, const std::wstring& targetLang, std::optional<int> openStatus, std::optional<DWORD> convMode, bool keepCapsLock);

void SendCapsLockToggleIfActive();

} // namespace ImeSwitcher

bool ExportImeStateFile(const std::wstring& state, const ImeDetectionConfig& cfg, std::wstring& lastExported);

} // namespace atrium
