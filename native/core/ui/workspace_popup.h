// Native Win32 popup for Todo list, Daily Markdown notes (<DataDir>\notes\YYYY-MM-DD.md), and Multi-task Timers.
#pragma once

#include "shell/productivity_store.h"

#include <windows.h>

#include <cstdint>
#include <string>
#include <vector>

namespace atrium {

class WorkspacePopup {
public:
    enum class Tab { Todos = 0, Notes = 1, Timers = 2 };

    WorkspacePopup(HINSTANCE instance, ProductivityStore* store);
    ~WorkspacePopup();
    WorkspacePopup(const WorkspacePopup&) = delete;
    WorkspacePopup& operator=(const WorkspacePopup&) = delete;

    void Open(Tab tab = Tab::Todos);
    void RefreshIfVisible();
    void ReloadLanguage();
    void RefreshDisplays();
    void Shutdown();

private:
    struct BtnHit {
        RECT rc{};
        std::wstring id;
    };

    void EnsureWindow();
    void PositionWindow();
    void LayoutControls();
    void ApplyThemeAndFonts();
    void SwitchTab(Tab tab);
    void LoadDateNote(const std::wstring& dateStr);
    void SaveCurrentNote();
    void PaintClient(HDC hdc, const RECT& rc);

    static LRESULT CALLBACK WindowProc(HWND hwnd, UINT m, WPARAM w, LPARAM l);
    LRESULT HandleMessage(UINT m, WPARAM w, LPARAM l);

    HINSTANCE instance_ = nullptr;
    ProductivityStore* store_ = nullptr;
    bool shutdown_ = false;
    Tab tab_ = Tab::Todos;

    HWND hwnd_ = nullptr;
    HWND titleLbl_ = nullptr;
    HWND closeBtn_ = nullptr;
    HWND todoInput_ = nullptr;
    HWND todoAddBtn_ = nullptr;
    HWND todoClearBtn_ = nullptr;
    HWND notePrevBtn_ = nullptr;
    HWND noteDateLbl_ = nullptr;
    HWND noteNextBtn_ = nullptr;
    HWND noteTodayBtn_ = nullptr;
    HWND noteEdit_ = nullptr;
    HWND notePathLbl_ = nullptr;
    HWND timerLabelEdit_ = nullptr;
    HWND timerMinEdit_ = nullptr;
    HWND timerAddBtn_ = nullptr;
    HWND timerSwBtn_ = nullptr;

    HFONT titleFont_ = nullptr;
    HFONT uiFont_ = nullptr;
    HFONT smallFont_ = nullptr;
    HBRUSH bgBrush_ = nullptr;
    HBRUSH editBrush_ = nullptr;
    bool dark_ = true;
    float scale_ = 1.f;

    std::wstring currentDate_;
    bool loadingNote_ = false;
    std::vector<BtnHit> hits_;
    int scrollY_ = 0;
};

} // namespace atrium
