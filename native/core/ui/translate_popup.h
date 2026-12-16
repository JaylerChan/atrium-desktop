// Floating quick-translation popup backed by Atrium's local CLI engine (Alt+T).
#pragma once

#include "settings.h"
#include "shell/llm_cli.h"

#include <windows.h>

#include <cstdint>
#include <string>

namespace atrium {

class TranslatePopup {
public:
    static constexpr int kHotkeyTranslate = 0x5401;

    TranslatePopup(HINSTANCE instance, HWND hostHwnd, LlmCliManager* cli);
    ~TranslatePopup();
    TranslatePopup(const TranslatePopup&) = delete;
    TranslatePopup& operator=(const TranslatePopup&) = delete;

    void Apply(const Settings& s);
    bool HandleHotkey(WPARAM hotkeyId);
    void Toggle(bool fillClipboard = true);
    void ShowWithText(const std::wstring& text, bool autoRun = false);
    void Hide();
    void ReloadLanguage();
    void RefreshDisplays();
    void Shutdown();

private:
    static LRESULT CALLBACK WindowProc(HWND hwnd, UINT m, WPARAM w, LPARAM l);
    static LRESULT CALLBACK EditSubclassProc(HWND hwnd, UINT m, WPARAM w, LPARAM l, UINT_PTR uid, DWORD_PTR data);

    void EnsureWindow();
    void SyncHotkey();
    void UnregisterHotkey();
    void ApplyThemeAndFonts();
    void LayoutControls();
    void UpdateHeaderTexts();
    void StartTranslation();
    void StopTranslation();
    void AppendOutput(const std::wstring& chunk);
    void SetStatusText(const std::wstring& status);
    void PasteClipboardIntoInput();
    void CopyOutputToClipboard();
    void CycleTarget();
    void PositionWindow();
    LRESULT HandleMessage(UINT m, WPARAM w, LPARAM l);

    HINSTANCE instance_ = nullptr;
    HWND hostHwnd_ = nullptr;
    LlmCliManager* cli_ = nullptr;

    HWND hwnd_ = nullptr;
    HWND titleLbl_ = nullptr;
    HWND modelBadge_ = nullptr;
    HWND targetBtn_ = nullptr;
    HWND closeBtn_ = nullptr;
    HWND inputEdit_ = nullptr;
    HWND runBtn_ = nullptr;
    HWND pasteBtn_ = nullptr;
    HWND copyBtn_ = nullptr;
    HWND clearBtn_ = nullptr;
    HWND statusLbl_ = nullptr;
    HWND outputEdit_ = nullptr;

    HFONT titleFont_ = nullptr;
    HFONT uiFont_ = nullptr;
    HFONT badgeFont_ = nullptr;
    HBRUSH bgBrush_ = nullptr;
    HBRUSH cardBrush_ = nullptr;
    bool dark_ = true;

    bool enabled_ = true;
    bool hotkeyRegistered_ = false;
    bool shutdown_ = false;
    std::wstring backend_ = L"codebuddy";
    std::wstring model_ = L"(default)";
    std::wstring effort_ = L"low";
    std::wstring target_ = L"auto";
    bool prewarm_ = true;
    int menuBarHeightPx_ = 0;

    uint64_t activeRequestId_ = 0;
    ULONGLONG requestStartMs_ = 0;
    float scale_ = 1.f;
};

} // namespace atrium
