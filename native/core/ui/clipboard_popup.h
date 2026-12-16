// Native Win32 Ctrl+Shift+V clipboard history popup (search, filter, pin, note, drag-out).
#pragma once

#include "settings.h"
#include "shell/clipboard_store.h"

#include <windows.h>

#include <cstdint>
#include <string>
#include <vector>

namespace atrium {

inline constexpr int kHotkeyClipboard = 0x5602; // Ctrl+Shift+V

class ClipboardPopup {
public:
    ClipboardPopup(HINSTANCE instance, HWND hostHwnd, ClipboardStore* store);
    ~ClipboardPopup();
    ClipboardPopup(const ClipboardPopup&) = delete;
    ClipboardPopup& operator=(const ClipboardPopup&) = delete;

    void Apply(const Settings& s);
    void Shutdown();
    bool HandleHotkey(WPARAM hotkeyId);
    void Toggle();
    void Hide();
    void RefreshItems();
    void RefreshDisplays();
    void ReloadLanguage();

private:
    enum class DragState { None, Pending };
    struct ItemHit {
        RECT row{};
        RECT pinBtn{};
        RECT noteBtn{};
        RECT copyBtn{};
        RECT delBtn{};
        int64_t id = 0;
    };
    struct FilterHit {
        RECT rc{};
        std::wstring kind;
        std::wstring label;
    };

    void EnsureWindow();
    void PositionWindow();
    void LayoutControls();
    void ApplyThemeAndFonts();
    void UpdateTexts();
    void SyncHotkey();
    void UnregisterHotkey();
    void BeginNoteEdit(int64_t id);
    void CommitNoteEdit(bool save);
    void CopyAndMaybeHide(int64_t id, bool hideAfter);
    void PaintList(HDC hdc, const RECT& clientRc);

    static LRESULT CALLBACK WindowProc(HWND hwnd, UINT m, WPARAM w, LPARAM l);
    static LRESULT CALLBACK SearchSubclassProc(HWND hwnd, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR data);
    LRESULT HandleMessage(UINT m, WPARAM w, LPARAM l);

    HINSTANCE instance_ = nullptr;
    HWND hostHwnd_ = nullptr;
    ClipboardStore* store_ = nullptr;

    bool enabled_ = true;
    bool hotkeyRegistered_ = false;
    bool shutdown_ = false;
    int menuBarHeightPx_ = 0;

    HWND hwnd_ = nullptr;
    HWND titleLbl_ = nullptr;
    HWND closeBtn_ = nullptr;
    HWND clearBtn_ = nullptr;
    HWND searchEdit_ = nullptr;
    HWND statusLbl_ = nullptr;
    HWND noteEdit_ = nullptr;
    HWND noteSaveBtn_ = nullptr;
    HWND noteCancelBtn_ = nullptr;

    HFONT titleFont_ = nullptr;
    HFONT uiFont_ = nullptr;
    HFONT smallFont_ = nullptr;
    HBRUSH bgBrush_ = nullptr;
    HBRUSH editBrush_ = nullptr;
    bool dark_ = true;
    float scale_ = 1.f;

    std::wstring filterKind_;
    std::vector<ClipboardEntry> items_;
    std::vector<FilterHit> filterHits_;
    std::vector<ItemHit> itemHits_;
    int64_t selectedId_ = 0;
    int64_t hoverId_ = 0;
    std::wstring hoverAction_;
    int scrollY_ = 0;
    int contentHeight_ = 0;
    RECT listArea_{};

    int64_t editingNoteId_ = 0;
    DragState dragState_ = DragState::None;
    POINT dragStart_{};
    int64_t dragItemId_ = 0;
};

} // namespace atrium
