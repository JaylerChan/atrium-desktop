#include "ui/translate_popup.h"

#include "desktop_helpers.h"
#include "localization.h"
#include "posted.h"
#include "ui/popup_theme.h"

#include <commctrl.h>
#include <dwmapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <memory>

namespace atrium {

namespace {

constexpr wchar_t kClassName[] = L"Atrium.TranslatePopup";
constexpr UINT WM_TRANSLATE_EVENT = WM_APP + 0x61;

constexpr int kIdTarget = 101;
constexpr int kIdClose = 102;
constexpr int kIdInput = 103;
constexpr int kIdRun = 104;
constexpr int kIdPaste = 105;
constexpr int kIdCopy = 106;
constexpr int kIdClear = 107;
constexpr int kIdOutput = 108;

constexpr float kWidthDip = 540.f;
constexpr float kHeightDip = 430.f;

bool IsSystemLight()
{
    DWORD v = 1, size = sizeof(v);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &v,
                 &size);
    return v != 0;
}

std::wstring ReadClipboardText(HWND owner)
{
    if (!IsClipboardFormatAvailable(CF_UNICODETEXT) || !OpenClipboard(owner))
        return {};
    std::wstring out;
    if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
        if (const auto* ptr = static_cast<const wchar_t*>(GlobalLock(h))) {
            out = ptr;
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    return out;
}

bool WriteClipboardText(HWND owner, const std::wstring& text)
{
    if (!OpenClipboard(owner))
        return false;
    EmptyClipboard();
    const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (mem) {
        if (void* p = GlobalLock(mem)) {
            memcpy(p, text.data(), text.size() * sizeof(wchar_t));
            static_cast<wchar_t*>(p)[text.size()] = L'\0';
            GlobalUnlock(mem);
        }
        SetClipboardData(CF_UNICODETEXT, mem);
    }
    CloseClipboard();
    return mem != nullptr;
}

std::wstring GetEditText(HWND edit)
{
    const int len = GetWindowTextLengthW(edit);
    if (len <= 0)
        return {};
    std::wstring buf(size_t(len) + 1, L'\0');
    const int got = GetWindowTextW(edit, buf.data(), len + 1);
    buf.resize(got > 0 ? size_t(got) : 0);
    return buf;
}

} // namespace

TranslatePopup::TranslatePopup(HINSTANCE instance, HWND hostHwnd, LlmCliManager* cli)
    : instance_(instance), hostHwnd_(hostHwnd), cli_(cli)
{
}

TranslatePopup::~TranslatePopup() { Shutdown(); }

void TranslatePopup::Shutdown()
{
    if (shutdown_)
        return;
    shutdown_ = true;
    StopTranslation();
    UnregisterHotkey();
    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    if (titleFont_)
        DeleteObject(titleFont_), titleFont_ = nullptr;
    if (uiFont_)
        DeleteObject(uiFont_), uiFont_ = nullptr;
    if (badgeFont_)
        DeleteObject(badgeFont_), badgeFont_ = nullptr;
    if (bgBrush_)
        DeleteObject(bgBrush_), bgBrush_ = nullptr;
    if (cardBrush_)
        DeleteObject(cardBrush_), cardBrush_ = nullptr;
}

void TranslatePopup::Apply(const Settings& s)
{
    enabled_ = s.islandTranslateEnabled;
    backend_ = s.islandTranslateCli;
    model_ = s.islandTranslateModel;
    effort_ = s.islandTranslateEffort;
    target_ = s.islandTranslateTarget;
    prewarm_ = s.islandTranslatePrewarm;
    menuBarHeightPx_ = s.menuBar ? int(std::lround(std::max(18.f, std::round(24.f * float(s.menuBarFontSize) / 13.f)))) : 0;

    if (cli_)
        cli_->ConfigurePrewarm(enabled_ && prewarm_, backend_, model_);

    SyncHotkey();
    if (!enabled_ && hwnd_ && IsWindowVisible(hwnd_))
        Hide();
    if (hwnd_) {
        ApplyThemeAndFonts();
        UpdateHeaderTexts();
        InvalidateRect(hwnd_, nullptr, TRUE);
    }
}

void TranslatePopup::SyncHotkey()
{
    if (enabled_ && !hotkeyRegistered_ && hostHwnd_) {
        hotkeyRegistered_ = RegisterHotKey(hostHwnd_, kHotkeyTranslate, MOD_ALT | MOD_NOREPEAT, 'T') != FALSE;
    } else if (!enabled_ && hotkeyRegistered_) {
        UnregisterHotkey();
    }
}

void TranslatePopup::UnregisterHotkey()
{
    if (hotkeyRegistered_ && hostHwnd_) {
        UnregisterHotKey(hostHwnd_, kHotkeyTranslate);
        hotkeyRegistered_ = false;
    }
}

bool TranslatePopup::HandleHotkey(WPARAM hotkeyId)
{
    if (!enabled_ || hotkeyId != WPARAM(kHotkeyTranslate))
        return false;
    Toggle(true);
    return true;
}

void TranslatePopup::ReloadLanguage()
{
    if (hwnd_) {
        UpdateHeaderTexts();
        if (inputEdit_)
            SendMessageW(inputEdit_, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(Tr(L"Type or paste text to translate (Ctrl+Enter)…")));
    }
}

void TranslatePopup::RefreshDisplays()
{
    if (hwnd_ && IsWindowVisible(hwnd_))
        PositionWindow();
}

void TranslatePopup::Toggle(bool fillClipboard)
{
    if (!enabled_)
        return;
    EnsureWindow();
    if (!hwnd_)
        return;
    if (IsWindowVisible(hwnd_) && GetForegroundWindow() == hwnd_) {
        Hide();
        return;
    }
    if (fillClipboard && GetEditText(inputEdit_).empty()) {
        const std::wstring clip = ReadClipboardText(hwnd_);
        if (!clip.empty() && clip.size() <= 8000)
            SetWindowTextW(inputEdit_, clip.c_str());
    }
    PositionWindow();
    ApplyThemeAndFonts();
    UpdateHeaderTexts();
    ActivateTopmostPopup(hwnd_, inputEdit_);
    SendMessageW(inputEdit_, EM_SETSEL, 0, -1);
}

void TranslatePopup::ShowWithText(const std::wstring& text, bool autoRun)
{
    if (!enabled_)
        return;
    EnsureWindow();
    if (!hwnd_)
        return;
    SetWindowTextW(inputEdit_, text.c_str());
    PositionWindow();
    ApplyThemeAndFonts();
    UpdateHeaderTexts();
    ActivateTopmostPopup(hwnd_, inputEdit_);
    if (autoRun && !text.empty())
        StartTranslation();
}

void TranslatePopup::Hide()
{
    if (hwnd_)
        ShowWindow(hwnd_, SW_HIDE);
}

void TranslatePopup::EnsureWindow()
{
    if (hwnd_)
        return;
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = &TranslatePopup::WindowProc;
    wc.hInstance = instance_;
    wc.lpszClassName = kClassName;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    RegisterClassExW(&wc);

    hwnd_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, kClassName, L"Atrium Quick Translate",
                            WS_POPUP | WS_CLIPCHILDREN | WS_THICKFRAME, 0, 0, 540, 430, hostHwnd_, nullptr, instance_, this);
    if (!hwnd_)
        return;

    auto mk = [&](const wchar_t* cls, const wchar_t* txt, DWORD style, DWORD exStyle, int id) -> HWND {
        return CreateWindowExW(exStyle, cls, txt, WS_CHILD | WS_VISIBLE | style, 0, 0, 10, 10, hwnd_, reinterpret_cast<HMENU>(INT_PTR(id)), instance_,
                               nullptr);
    };

    titleLbl_ = mk(L"STATIC", L"", SS_LEFT | SS_CENTERIMAGE, 0, 0);
    modelBadge_ = mk(L"STATIC", L"", SS_LEFT | SS_CENTERIMAGE, 0, 0);
    targetBtn_ = mk(L"BUTTON", L"", BS_PUSHBUTTON | WS_TABSTOP, 0, kIdTarget);
    closeBtn_ = mk(L"BUTTON", L"×", BS_PUSHBUTTON, 0, kIdClose);
    inputEdit_ = mk(L"EDIT", L"", ES_MULTILINE | ES_AUTOVSCROLL | WS_VSCROLL | ES_WANTRETURN | WS_TABSTOP, 0, kIdInput);
    runBtn_ = mk(L"BUTTON", L"", BS_DEFPUSHBUTTON | WS_TABSTOP, 0, kIdRun);
    pasteBtn_ = mk(L"BUTTON", L"", BS_PUSHBUTTON | WS_TABSTOP, 0, kIdPaste);
    copyBtn_ = mk(L"BUTTON", L"", BS_PUSHBUTTON | WS_TABSTOP, 0, kIdCopy);
    clearBtn_ = mk(L"BUTTON", L"", BS_PUSHBUTTON | WS_TABSTOP, 0, kIdClear);
    statusLbl_ = mk(L"STATIC", L"", SS_RIGHT | SS_CENTERIMAGE, 0, 0);
    outputEdit_ = mk(L"EDIT", L"", ES_MULTILINE | ES_AUTOVSCROLL | WS_VSCROLL | ES_READONLY | WS_TABSTOP, 0, kIdOutput);

    SetWindowSubclass(inputEdit_, &TranslatePopup::EditSubclassProc, 1, reinterpret_cast<DWORD_PTR>(this));
    SetWindowSubclass(outputEdit_, &TranslatePopup::EditSubclassProc, 2, reinterpret_cast<DWORD_PTR>(this));
    SendMessageW(inputEdit_, EM_SETLIMITTEXT, 32000, 0);
    SendMessageW(outputEdit_, EM_SETLIMITTEXT, 64000, 0);
    SendMessageW(inputEdit_, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(Tr(L"Type or paste text to translate (Ctrl+Enter)…")));

    ApplyThemeAndFonts();
    UpdateHeaderTexts();
    PositionWindow();
    LayoutControls();
}

void TranslatePopup::PositionWindow()
{
    if (!hwnd_)
        return;
    HMONITOR mon = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(mon, &mi);
    scale_ = PopupScale(mi.rcMonitor);
    const int w = int(std::lround(kWidthDip * scale_));
    const int h = int(std::lround(kHeightDip * scale_));
    const int x = mi.rcWork.left + ((mi.rcWork.right - mi.rcWork.left) - w) / 2;
    const int topBase = std::max<int>(int(mi.rcMonitor.top + std::lround(menuBarHeightPx_ * scale_)), int(mi.rcWork.top));
    const int y = topBase + int(std::lround(12.f * scale_));
    SetWindowPos(hwnd_, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE);
    LayoutControls();
}

void TranslatePopup::ApplyThemeAndFonts()
{
    if (!hwnd_)
        return;
    dark_ = !IsSystemLight();
    const COLORREF bg = dark_ ? RGB(26, 28, 34) : RGB(246, 247, 250);
    const COLORREF card = dark_ ? RGB(36, 39, 48) : RGB(255, 255, 255);
    if (bgBrush_)
        DeleteObject(bgBrush_);
    if (cardBrush_)
        DeleteObject(cardBrush_);
    bgBrush_ = CreateSolidBrush(bg);
    cardBrush_ = CreateSolidBrush(card);

    const DWORD cornerPref = 2; // DWMWCP_ROUND
    DwmSetWindowAttribute(hwnd_, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &cornerPref, sizeof(cornerPref));
    const BOOL darkMode = dark_ ? TRUE : FALSE;
    DwmSetWindowAttribute(hwnd_, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &darkMode, sizeof(darkMode));
    const DWORD backdrop = 3; // DWMSBT_TRANSIENTWINDOW
    DwmSetWindowAttribute(hwnd_, 38 /* DWMWA_SYSTEMBACKDROP_TYPE */, &backdrop, sizeof(backdrop));

    if (titleFont_)
        DeleteObject(titleFont_);
    if (uiFont_)
        DeleteObject(uiFont_);
    if (badgeFont_)
        DeleteObject(badgeFont_);

    auto mkFont = [&](int dip, int weight) -> HFONT {
        return CreateFontW(-int(std::lround(float(dip) * scale_)), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                           CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    };
    titleFont_ = mkFont(15, FW_SEMIBOLD);
    uiFont_ = mkFont(13, FW_NORMAL);
    badgeFont_ = mkFont(11, FW_NORMAL);

    SendMessageW(titleLbl_, WM_SETFONT, WPARAM(titleFont_), TRUE);
    SendMessageW(modelBadge_, WM_SETFONT, WPARAM(badgeFont_), TRUE);
    SendMessageW(statusLbl_, WM_SETFONT, WPARAM(badgeFont_), TRUE);
    for (HWND child : {targetBtn_, closeBtn_, inputEdit_, runBtn_, pasteBtn_, copyBtn_, clearBtn_, outputEdit_})
        SendMessageW(child, WM_SETFONT, WPARAM(uiFont_), TRUE);
}

void TranslatePopup::LayoutControls()
{
    if (!hwnd_)
        return;
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    const int pad = int(std::lround(14.f * scale_));
    const int gap = int(std::lround(8.f * scale_));
    const int hdrH = int(std::lround(30.f * scale_));
    const int btnH = int(std::lround(30.f * scale_));
    const int closeW = int(std::lround(30.f * scale_));
    const int targetW = int(std::lround(112.f * scale_));
    const int titleW = int(std::lround(96.f * scale_));

    int y = pad;
    MoveWindow(titleLbl_, pad, y, titleW, hdrH, TRUE);
    const int badgeX = pad + titleW + gap / 2;
    const int badgeW = std::max(40, w - badgeX - closeW - targetW - 2 * gap - pad);
    MoveWindow(modelBadge_, badgeX, y + 2, badgeW, hdrH - 2, TRUE);
    MoveWindow(targetBtn_, w - pad - closeW - gap - targetW, y + 1, targetW, hdrH - 2, TRUE);
    MoveWindow(closeBtn_, w - pad - closeW, y + 1, closeW, hdrH - 2, TRUE);

    y += hdrH + gap;
    const int availH = std::max(120, h - y - pad - btnH - 2 * gap);
    const int inH = int(std::lround(availH * 0.44));
    const int outH = availH - inH;
    MoveWindow(inputEdit_, pad, y, w - 2 * pad, inH, TRUE);

    y += inH + gap;
    const int runW = int(std::lround(108.f * scale_));
    const int smallBtnW = int(std::lround(84.f * scale_));
    int x = pad;
    MoveWindow(runBtn_, x, y, runW, btnH, TRUE);
    x += runW + gap;
    MoveWindow(pasteBtn_, x, y, smallBtnW, btnH, TRUE);
    x += smallBtnW + gap;
    MoveWindow(copyBtn_, x, y, smallBtnW - int(std::lround(12.f * scale_)), btnH, TRUE);
    x += smallBtnW - int(std::lround(12.f * scale_)) + gap;
    MoveWindow(clearBtn_, x, y, smallBtnW - int(std::lround(16.f * scale_)), btnH, TRUE);
    x += smallBtnW - int(std::lround(16.f * scale_)) + gap;
    MoveWindow(statusLbl_, x, y + 4, std::max(20, w - pad - x), btnH - 4, TRUE);

    y += btnH + gap;
    MoveWindow(outputEdit_, pad, y, w - 2 * pad, outH, TRUE);
}

void TranslatePopup::UpdateHeaderTexts()
{
    if (!hwnd_)
        return;
    SetWindowTextW(titleLbl_, Tr(L"Quick translate"));
    std::wstring badge = backend_ + L" · " + model_;
    if (backend_ == L"codebuddy" && prewarm_) {
        badge += L" · ";
        badge += (cli_ && cli_->IsPrewarmReady()) ? Tr(L"Warm") : L"ACP";
    }
    SetWindowTextW(modelBadge_, badge.c_str());

    const wchar_t* targetLabel = target_ == L"zh-CN" ? Tr(L"To Chinese") : target_ == L"en" ? Tr(L"To English") : Tr(L"Auto (EN/ZH)");
    SetWindowTextW(targetBtn_, targetLabel);
    SetWindowTextW(runBtn_, activeRequestId_ ? Tr(L"Stop") : Tr(L"Translate"));
    SetWindowTextW(pasteBtn_, Tr(L"Paste clipboard"));
    SetWindowTextW(copyBtn_, Tr(L"Copy"));
    SetWindowTextW(clearBtn_, Tr(L"Clear text"));
    if (activeRequestId_ == 0 && GetWindowTextLengthW(statusLbl_) == 0)
        SetStatusText(Tr(L"Ready · Alt+T"));
}

void TranslatePopup::SetStatusText(const std::wstring& status)
{
    if (statusLbl_)
        SetWindowTextW(statusLbl_, status.c_str());
}

void TranslatePopup::AppendOutput(const std::wstring& chunk)
{
    if (!outputEdit_ || chunk.empty())
        return;
    std::wstring norm;
    norm.reserve(chunk.size() + 8);
    for (size_t i = 0; i < chunk.size(); ++i) {
        if (chunk[i] == L'\n' && (i == 0 || chunk[i - 1] != L'\r'))
            norm.push_back(L'\r');
        norm.push_back(chunk[i]);
    }
    const int len = GetWindowTextLengthW(outputEdit_);
    SendMessageW(outputEdit_, EM_SETSEL, WPARAM(len), LPARAM(len));
    SendMessageW(outputEdit_, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(norm.c_str()));
}

void TranslatePopup::StartTranslation()
{
    if (!cli_ || !hwnd_)
        return;
    if (activeRequestId_ != 0) {
        StopTranslation();
        return;
    }
    const std::wstring text = GetEditText(inputEdit_);
    if (text.empty())
        return;
    SetWindowTextW(outputEdit_, L"");
    requestStartMs_ = GetTickCount64();
    SetStatusText(Tr(L"Translating…"));

    TranslateRequest req;
    req.backend = backend_;
    req.model = model_;
    req.effort = effort_;
    req.targetLang = target_;
    req.text = text;
    req.usePrewarm = prewarm_;

    const HWND targetHwnd = hwnd_;
    activeRequestId_ = cli_->StartTranslate(req, [targetHwnd](const TranslateUpdate& ev) {
        auto copy = std::make_unique<TranslateUpdate>(ev);
        PostOwned(targetHwnd, WM_TRANSLATE_EVENT, 0, std::move(copy));
    });
    UpdateHeaderTexts();
}

void TranslatePopup::StopTranslation()
{
    if (activeRequestId_ != 0 && cli_) {
        cli_->CancelTranslate(activeRequestId_);
        activeRequestId_ = 0;
        SetStatusText(Tr(L"Stopped"));
        UpdateHeaderTexts();
    }
}

void TranslatePopup::PasteClipboardIntoInput()
{
    const std::wstring text = ReadClipboardText(hwnd_);
    if (!text.empty()) {
        SetWindowTextW(inputEdit_, text.c_str());
        SetFocus(inputEdit_);
    }
}

void TranslatePopup::CopyOutputToClipboard()
{
    const std::wstring text = GetEditText(outputEdit_);
    if (!text.empty() && WriteClipboardText(hwnd_, text))
        SetStatusText(Tr(L"Copied"));
}

void TranslatePopup::CycleTarget()
{
    if (target_ == L"auto")
        target_ = L"zh-CN";
    else if (target_ == L"zh-CN")
        target_ = L"en";
    else
        target_ = L"auto";
    UpdateHeaderTexts();
}

LRESULT CALLBACK TranslatePopup::EditSubclassProc(HWND hwnd, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR data)
{
    auto* self = reinterpret_cast<TranslatePopup*>(data);
    if (m == WM_KEYDOWN) {
        if (w == VK_ESCAPE && self) {
            self->Hide();
            return 0;
        }
        if (w == 'A' && (GetKeyState(VK_CONTROL) & 0x8000)) {
            SendMessageW(hwnd, EM_SETSEL, 0, -1);
            return 0;
        }
        if (w == VK_RETURN && (GetKeyState(VK_CONTROL) & 0x8000) && self) {
            self->StartTranslation();
            return 0;
        }
    }
    return DefSubclassProc(hwnd, m, w, l);
}

LRESULT CALLBACK TranslatePopup::WindowProc(HWND hwnd, UINT m, WPARAM w, LPARAM l)
{
    auto* self = reinterpret_cast<TranslatePopup*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (m == WM_NCCREATE) {
        self = static_cast<TranslatePopup*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);
        if (self)
            self->hwnd_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    if (self)
        return self->HandleMessage(m, w, l);
    return DefWindowProcW(hwnd, m, w, l);
}

LRESULT TranslatePopup::HandleMessage(UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_NCCALCSIZE:
        if (w == TRUE)
            return 0;
        break;
    case WM_NCHITTEST: {
        POINT pt{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
        ScreenToClient(hwnd_, &pt);
        if (pt.y >= 0 && pt.y < int(std::lround(44.f * scale_)))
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
        const HWND ctrl = reinterpret_cast<HWND>(l);
        const bool subtle = ctrl == modelBadge_ || ctrl == statusLbl_;
        SetTextColor(hdc, dark_ ? (subtle ? RGB(170, 178, 194) : RGB(242, 244, 248)) : (subtle ? RGB(95, 102, 115) : RGB(24, 26, 30)));
        return LRESULT(bgBrush_);
    }
    case WM_CTLCOLOREDIT: {
        HDC hdc = reinterpret_cast<HDC>(w);
        SetBkColor(hdc, dark_ ? RGB(36, 39, 48) : RGB(255, 255, 255));
        SetTextColor(hdc, dark_ ? RGB(242, 244, 248) : RGB(24, 26, 30));
        return LRESULT(cardBrush_);
    }
    case WM_COMMAND:
        switch (LOWORD(w)) {
        case kIdRun: StartTranslation(); return 0;
        case kIdPaste: PasteClipboardIntoInput(); return 0;
        case kIdCopy: CopyOutputToClipboard(); return 0;
        case kIdClear:
            SetWindowTextW(inputEdit_, L"");
            SetWindowTextW(outputEdit_, L"");
            SetStatusText(Tr(L"Ready · Alt+T"));
            SetFocus(inputEdit_);
            return 0;
        case kIdTarget: CycleTarget(); return 0;
        case kIdClose: Hide(); return 0;
        default: break;
        }
        break;
    case WM_TRANSLATE_EVENT:
        if (auto ev = TakePosted<TranslateUpdate>(l); ev && ev->requestId == activeRequestId_) {
            if (!ev->textChunk.empty())
                AppendOutput(ev->textChunk);
            if (ev->done) {
                activeRequestId_ = 0;
                if (ev->ok) {
                    const double sec = double(GetTickCount64() - requestStartMs_) / 1000.0;
                    SetStatusText(TrFormat(L"Done (%.1fs)", sec));
                } else {
                    SetStatusText(ev->error.empty() ? Tr(L"Stopped") : ev->error);
                }
                UpdateHeaderTexts();
            }
        }
        return 0;
    case WM_CLOSE:
        Hide();
        return 0;
    default: break;
    }
    return DefWindowProcW(hwnd_, m, w, l);
}

} // namespace atrium
