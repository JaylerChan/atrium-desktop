#include "ui/mail_compose.h"

#include "desktop_helpers.h"
#include "localization.h"
#include "posted.h"
#include "ui/popup_theme.h"

#include <dwmapi.h>
#include <windowsx.h>
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>

#include <algorithm>
#include <cmath>
#include <thread>

namespace json = winrt::Windows::Data::Json;

namespace atrium {

namespace {

constexpr wchar_t kClassName[] = L"Atrium.MailCompose";
constexpr UINT WM_MAIL_SENT = WM_APP + 0x62;

constexpr int kIdClose = 301;
constexpr int kIdFrom = 302;
constexpr int kIdTo = 303;
constexpr int kIdSubj = 304;
constexpr int kIdBody = 305;
constexpr int kIdSend = 306;

struct SendResult {
    bool ok = false;
    std::wstring error;
};

bool IsSystemLight()
{
    DWORD v = 1, size = sizeof(v);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &v,
                 &size);
    return v != 0;
}

std::wstring GetEditText(HWND edit)
{
    if (!edit)
        return {};
    const int len = GetWindowTextLengthW(edit);
    if (len <= 0)
        return {};
    std::wstring buf(size_t(len) + 1, L'\0');
    const int got = GetWindowTextW(edit, buf.data(), len + 1);
    buf.resize(got > 0 ? size_t(got) : 0);
    return buf;
}

} // namespace

MailComposePopup::MailComposePopup(HINSTANCE instance, MailManager* mail) : instance_(instance), mail_(mail) {}
MailComposePopup::~MailComposePopup() { Shutdown(); }

void MailComposePopup::Shutdown()
{
    if (shutdown_)
        return;
    shutdown_ = true;
    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    if (titleFont_)
        DeleteObject(titleFont_), titleFont_ = nullptr;
    if (uiFont_)
        DeleteObject(uiFont_), uiFont_ = nullptr;
    if (bgBrush_)
        DeleteObject(bgBrush_), bgBrush_ = nullptr;
    if (editBrush_)
        DeleteObject(editBrush_), editBrush_ = nullptr;
}

void MailComposePopup::Open(const std::wstring& accountId, const std::wstring& to, const std::wstring& subject)
{
    EnsureWindow();
    if (!hwnd_)
        return;
    PositionWindow();
    ApplyThemeAndFonts();
    UpdateTexts();
    PopulateAccounts(accountId);
    SetWindowTextW(toEdit_, to.c_str());
    SetWindowTextW(subjEdit_, subject.c_str());
    SetWindowTextW(bodyEdit_, L"");
    SetWindowTextW(statusLbl_, L"");
    ActivateTopmostPopup(hwnd_, to.empty() ? toEdit_ : bodyEdit_);
}

void MailComposePopup::Hide()
{
    if (hwnd_)
        ShowWindow(hwnd_, SW_HIDE);
}

void MailComposePopup::ReloadLanguage()
{
    if (hwnd_)
        UpdateTexts();
}

void MailComposePopup::EnsureWindow()
{
    if (hwnd_)
        return;
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.hInstance = instance_;
        wc.lpfnWndProc = WindowProc;
        wc.lpszClassName = kClassName;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        RegisterClassExW(&wc);
        registered = true;
    }
    hwnd_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, kClassName, L"Atrium Mail", WS_POPUP, 0, 0, 520, 420, nullptr, nullptr, instance_, this);
    if (!hwnd_)
        return;
    const DWM_WINDOW_CORNER_PREFERENCE corner = DWMWCP_ROUND;
    DwmSetWindowAttribute(hwnd_, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));

    titleLbl_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE, 0, 0, 10, 10, hwnd_, nullptr, instance_, nullptr);
    closeBtn_ = CreateWindowExW(0, L"BUTTON", L"×", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 0, 0, 10, 10, hwnd_,
                                reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdClose)), instance_, nullptr);
    fromCombo_ = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_TABSTOP, 0, 0, 10, 180, hwnd_,
                                 reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdFrom)), instance_, nullptr);
    toEdit_ = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | WS_TABSTOP, 0, 0, 10, 10, hwnd_,
                              reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdTo)), instance_, nullptr);
    subjEdit_ = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | WS_TABSTOP, 0, 0, 10, 10, hwnd_,
                                reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdSubj)), instance_, nullptr);
    bodyEdit_ = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_AUTOVSCROLL | WS_VSCROLL | WS_TABSTOP, 0, 0, 10,
                                10, hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdBody)), instance_, nullptr);
    statusLbl_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE, 0, 0, 10, 10, hwnd_, nullptr, instance_, nullptr);
    sendBtn_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON, 0, 0, 10, 10, hwnd_,
                               reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdSend)), instance_, nullptr);

    ApplyThemeAndFonts();
    UpdateTexts();
    PositionWindow();
    LayoutControls();
}

void MailComposePopup::PositionWindow()
{
    if (!hwnd_)
        return;
    POINT cur{};
    GetCursorPos(&cur);
    const HMONITOR mon = MonitorFromPoint(cur, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{sizeof(mi)};
    if (!GetMonitorInfoW(mon, &mi))
        return;
    const RECT work = mi.rcWork;
    const UINT dpi = GetDpiForWindow(hwnd_);
    scale_ = dpi ? float(dpi) / 96.f : PopupScale(work);
    const int w = int(std::lround(520.f * scale_));
    const int h = int(std::lround(420.f * scale_));
    const int x = work.left + ((work.right - work.left) - w) / 2;
    const int y = work.top + ((work.bottom - work.top) - h) / 2;
    SetWindowPos(hwnd_, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE);
}

void MailComposePopup::ApplyThemeAndFonts()
{
    if (!hwnd_)
        return;
    dark_ = !IsSystemLight();
    const BOOL darkMode = dark_ ? TRUE : FALSE;
    DwmSetWindowAttribute(hwnd_, DWMWA_USE_IMMERSIVE_DARK_MODE, &darkMode, sizeof(darkMode));
    if (bgBrush_)
        DeleteObject(bgBrush_);
    if (editBrush_)
        DeleteObject(editBrush_);
    bgBrush_ = CreateSolidBrush(dark_ ? RGB(26, 28, 34) : RGB(246, 247, 250));
    editBrush_ = CreateSolidBrush(dark_ ? RGB(36, 39, 48) : RGB(255, 255, 255));

    auto makeFont = [&](int ptDip, int weight) {
        return CreateFontW(-int(std::lround(float(ptDip) * scale_)), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                           CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    };
    if (titleFont_)
        DeleteObject(titleFont_);
    if (uiFont_)
        DeleteObject(uiFont_);
    titleFont_ = makeFont(14, FW_SEMIBOLD);
    uiFont_ = makeFont(13, FW_NORMAL);

    SendMessageW(titleLbl_, WM_SETFONT, WPARAM(titleFont_), TRUE);
    for (HWND c : {closeBtn_, fromCombo_, toEdit_, subjEdit_, bodyEdit_, statusLbl_, sendBtn_})
        SendMessageW(c, WM_SETFONT, WPARAM(uiFont_), TRUE);
}

void MailComposePopup::UpdateTexts()
{
    if (!hwnd_)
        return;
    SetWindowTextW(titleLbl_, Tr(L"Compose email"));
    SendMessageW(toEdit_, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(Tr(L"To (recipient email)")));
    SendMessageW(subjEdit_, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(Tr(L"Subject")));
    SendMessageW(bodyEdit_, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(Tr(L"Message body…")));
    SetWindowTextW(sendBtn_, sending_ ? Tr(L"Sending…") : Tr(L"Send"));
}

void MailComposePopup::LayoutControls()
{
    if (!hwnd_)
        return;
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    const int pad = int(std::lround(14.f * scale_));
    const int gap = int(std::lround(8.f * scale_));
    const int rowH = int(std::lround(28.f * scale_));
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;

    MoveWindow(titleLbl_, pad, pad, w - pad * 2 - int(std::lround(36.f * scale_)), rowH, TRUE);
    MoveWindow(closeBtn_, w - pad - int(std::lround(28.f * scale_)), pad - 2, int(std::lround(28.f * scale_)), int(std::lround(26.f * scale_)), TRUE);

    int y = pad + rowH + gap;
    MoveWindow(fromCombo_, pad, y, w - pad * 2, rowH, TRUE);
    y += rowH + gap;
    MoveWindow(toEdit_, pad, y, w - pad * 2, rowH, TRUE);
    y += rowH + gap;
    MoveWindow(subjEdit_, pad, y, w - pad * 2, rowH, TRUE);
    y += rowH + gap;

    const int bottomH = int(std::lround(30.f * scale_));
    MoveWindow(bodyEdit_, pad, y, w - pad * 2, std::max(80, h - y - pad - bottomH - gap), TRUE);

    const int sendW = int(std::lround(90.f * scale_));
    MoveWindow(sendBtn_, w - pad - sendW, h - pad - bottomH, sendW, bottomH, TRUE);
    MoveWindow(statusLbl_, pad, h - pad - bottomH + int(std::lround(4.f * scale_)), w - pad * 2 - sendW - gap, bottomH, TRUE);
}

void MailComposePopup::PopulateAccounts(const std::wstring& preferId)
{
    choices_.clear();
    SendMessageW(fromCombo_, CB_RESETCONTENT, 0, 0);
    if (!mail_)
        return;
    json::JsonObject root{nullptr};
    if (!json::JsonObject::TryParse(mail_->AccountsJson(), root) || !root.HasKey(L"accounts"))
        return;
    int selIdx = 0;
    for (const auto& item : root.GetNamedArray(L"accounts")) {
        if (!item || item.ValueType() != json::JsonValueType::Object)
            continue;
        const auto o = item.GetObject();
        const std::wstring id(o.GetNamedString(L"id", L""));
        const std::wstring email(o.GetNamedString(L"email", L""));
        if (id.empty() || email.empty())
            continue;
        const int idx = int(SendMessageW(fromCombo_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(email.c_str())));
        choices_.push_back({id, email});
        if (!preferId.empty() && id == preferId)
            selIdx = idx;
    }
    if (!choices_.empty())
        SendMessageW(fromCombo_, CB_SETCURSEL, WPARAM(selIdx), 0);
}

void MailComposePopup::StartSend()
{
    if (sending_ || !mail_)
        return;
    const int sel = int(SendMessageW(fromCombo_, CB_GETCURSEL, 0, 0));
    const std::wstring accId = (sel >= 0 && size_t(sel) < choices_.size()) ? choices_[size_t(sel)].id : L"";
    const std::wstring to = GetEditText(toEdit_);
    const std::wstring subj = GetEditText(subjEdit_);
    const std::wstring body = GetEditText(bodyEdit_);
    if (accId.empty() || to.empty()) {
        SetWindowTextW(statusLbl_, Tr(L"Select an account and enter recipient."));
        return;
    }

    sending_ = true;
    EnableWindow(sendBtn_, FALSE);
    UpdateTexts();
    SetWindowTextW(statusLbl_, Tr(L"Sending…"));

    const HWND target = hwnd_;
    std::thread([mail = mail_, accId, to, subj, body, target] {
        auto res = std::make_unique<SendResult>();
        res->ok = mail->SendMail(accId, to, subj, body, res->error);
        PostOwned(target, WM_MAIL_SENT, 0, std::move(res));
    }).detach();
}

LRESULT CALLBACK MailComposePopup::WindowProc(HWND hwnd, UINT m, WPARAM w, LPARAM l)
{
    auto* self = reinterpret_cast<MailComposePopup*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (m == WM_NCCREATE) {
        self = static_cast<MailComposePopup*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);
        if (self)
            self->hwnd_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    if (self)
        return self->HandleMessage(m, w, l);
    return DefWindowProcW(hwnd, m, w, l);
}

LRESULT MailComposePopup::HandleMessage(UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_NCCALCSIZE:
        if (w == TRUE)
            return 0;
        break;
    case WM_NCHITTEST: {
        POINT pt{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
        ScreenToClient(hwnd_, &pt);
        if (pt.y >= 0 && pt.y < int(std::lround(40.f * scale_)))
            return HTCAPTION;
        return HTCLIENT;
    }
    case WM_SIZE: LayoutControls(); return 0;
    case WM_KEYDOWN:
        if (w == VK_ESCAPE) {
            Hide();
            return 0;
        }
        break;
    case WM_ERASEBKGND: {
        RECT rc{};
        GetClientRect(hwnd_, &rc);
        FillRect(reinterpret_cast<HDC>(w), &rc, bgBrush_ ? bgBrush_ : GetSysColorBrush(COLOR_WINDOW));
        return 1;
    }
    case WM_CTLCOLORSTATIC: {
        HDC hdc = reinterpret_cast<HDC>(w);
        SetBkColor(hdc, dark_ ? RGB(26, 28, 34) : RGB(246, 247, 250));
        SetTextColor(hdc, dark_ ? RGB(242, 244, 248) : RGB(24, 26, 30));
        return LRESULT(bgBrush_);
    }
    case WM_CTLCOLOREDIT: {
        HDC hdc = reinterpret_cast<HDC>(w);
        SetBkColor(hdc, dark_ ? RGB(36, 39, 48) : RGB(255, 255, 255));
        SetTextColor(hdc, dark_ ? RGB(242, 244, 248) : RGB(24, 26, 30));
        return LRESULT(editBrush_);
    }
    case WM_COMMAND:
        if (LOWORD(w) == kIdClose) {
            Hide();
            return 0;
        }
        if (LOWORD(w) == kIdSend) {
            StartSend();
            return 0;
        }
        break;
    case WM_MAIL_SENT:
        sending_ = false;
        EnableWindow(sendBtn_, TRUE);
        UpdateTexts();
        if (auto res = TakePosted<SendResult>(l)) {
            if (res->ok) {
                Hide();
            } else {
                SetWindowTextW(statusLbl_, res->error.c_str());
            }
        }
        return 0;
    case WM_CLOSE: Hide(); return 0;
    default: break;
    }
    return DefWindowProcW(hwnd_, m, w, l);
}

} // namespace atrium
