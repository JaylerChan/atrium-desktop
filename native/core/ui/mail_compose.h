// Native Win32 dark/light compose & quick-reply popup for Direct Mail (SMTPS 465).
#pragma once

#include "shell/mail_client.h"

#include <windows.h>

#include <string>
#include <vector>

namespace atrium {

class MailComposePopup {
public:
    MailComposePopup(HINSTANCE instance, MailManager* mail);
    ~MailComposePopup();
    MailComposePopup(const MailComposePopup&) = delete;
    MailComposePopup& operator=(const MailComposePopup&) = delete;

    void Open(const std::wstring& accountId = L"", const std::wstring& to = L"", const std::wstring& subject = L"");
    void Hide();
    void Shutdown();
    void ReloadLanguage();

private:
    struct AccountChoice {
        std::wstring id;
        std::wstring email;
    };

    void EnsureWindow();
    void PositionWindow();
    void LayoutControls();
    void ApplyThemeAndFonts();
    void UpdateTexts();
    void PopulateAccounts(const std::wstring& preferId);
    void StartSend();

    static LRESULT CALLBACK WindowProc(HWND hwnd, UINT m, WPARAM w, LPARAM l);
    LRESULT HandleMessage(UINT m, WPARAM w, LPARAM l);

    HINSTANCE instance_ = nullptr;
    MailManager* mail_ = nullptr;
    bool shutdown_ = false;
    bool sending_ = false;

    HWND hwnd_ = nullptr;
    HWND titleLbl_ = nullptr;
    HWND closeBtn_ = nullptr;
    HWND fromCombo_ = nullptr;
    HWND toEdit_ = nullptr;
    HWND subjEdit_ = nullptr;
    HWND bodyEdit_ = nullptr;
    HWND statusLbl_ = nullptr;
    HWND sendBtn_ = nullptr;

    HFONT titleFont_ = nullptr;
    HFONT uiFont_ = nullptr;
    HBRUSH bgBrush_ = nullptr;
    HBRUSH editBrush_ = nullptr;
    bool dark_ = true;
    float scale_ = 1.f;
    std::vector<AccountChoice> choices_;
};

} // namespace atrium
