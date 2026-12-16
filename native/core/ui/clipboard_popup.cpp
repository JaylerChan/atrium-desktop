#include "ui/clipboard_popup.h"

#include "desktop_helpers.h"
#include "localization.h"
#include "shell/ole_drag.h"
#include "ui/popup_theme.h"

#include <commctrl.h>
#include <dwmapi.h>
#include <windowsx.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <vector>

namespace atrium {

namespace {

constexpr wchar_t kClassName[] = L"Atrium.ClipboardPopup";
constexpr int kIdClose = 201;
constexpr int kIdClear = 202;
constexpr int kIdSearch = 203;
constexpr int kIdNoteEdit = 204;
constexpr int kIdNoteSave = 205;
constexpr int kIdNoteCancel = 206;

constexpr float kWidthDip = 560.f;
constexpr float kHeightDip = 490.f;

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

std::vector<std::wstring> SplitLines(const std::wstring& s)
{
    std::vector<std::wstring> out;
    size_t pos = 0;
    while (pos < s.size()) {
        const size_t nl = s.find(L'\n', pos);
        const std::wstring item = nl == std::wstring::npos ? s.substr(pos) : s.substr(pos, nl - pos);
        if (!item.empty())
            out.push_back(item);
        if (nl == std::wstring::npos)
            break;
        pos = nl + 1;
    }
    return out;
}

std::wstring RelativeTimeLabel(int64_t unixSec)
{
    const int64_t now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    const int64_t diff = std::max<int64_t>(0, now - unixSec);
    if (diff < 60)
        return Tr(L"Just now");
    if (diff < 3600)
        return std::to_wstring(diff / 60) + L"m";
    if (diff < 86400)
        return std::to_wstring(diff / 3600) + L"h";
    return std::to_wstring(diff / 86400) + L"d";
}

void DrawRoundBox(HDC hdc, const RECT& rc, COLORREF fill, COLORREF border, int radius)
{
    HBRUSH br = CreateSolidBrush(fill);
    HPEN pen = CreatePen(PS_SOLID, 1, border);
    HGDIOBJ oldB = SelectObject(hdc, br);
    HGDIOBJ oldP = SelectObject(hdc, pen);
    RoundRect(hdc, rc.left, rc.top, rc.right, rc.bottom, radius, radius);
    SelectObject(hdc, oldB);
    SelectObject(hdc, oldP);
    DeleteObject(br);
    DeleteObject(pen);
}

bool PtIn(const RECT& r, POINT p) { return PtInRect(&r, p) != FALSE; }

} // namespace

ClipboardPopup::ClipboardPopup(HINSTANCE instance, HWND hostHwnd, ClipboardStore* store)
    : instance_(instance), hostHwnd_(hostHwnd), store_(store)
{
}

ClipboardPopup::~ClipboardPopup() { Shutdown(); }

void ClipboardPopup::Shutdown()
{
    if (shutdown_)
        return;
    shutdown_ = true;
    UnregisterHotkey();
    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    if (titleFont_)
        DeleteObject(titleFont_), titleFont_ = nullptr;
    if (uiFont_)
        DeleteObject(uiFont_), uiFont_ = nullptr;
    if (smallFont_)
        DeleteObject(smallFont_), smallFont_ = nullptr;
    if (bgBrush_)
        DeleteObject(bgBrush_), bgBrush_ = nullptr;
    if (editBrush_)
        DeleteObject(editBrush_), editBrush_ = nullptr;
}

void ClipboardPopup::Apply(const Settings& s)
{
    enabled_ = s.islandEnabled && s.islandClipboardEnabled;
    menuBarHeightPx_ = s.menuBar ? int(std::lround(std::max(18.f, std::round(24.f * float(s.menuBarFontSize) / 13.f)))) : 0;
    SyncHotkey();
    if (!enabled_ && hwnd_ && IsWindowVisible(hwnd_))
        Hide();
    if (hwnd_ && IsWindowVisible(hwnd_)) {
        ApplyThemeAndFonts();
        RefreshItems();
    }
}

void ClipboardPopup::SyncHotkey()
{
    if (enabled_ && !hotkeyRegistered_ && hostHwnd_) {
        hotkeyRegistered_ = RegisterHotKey(hostHwnd_, kHotkeyClipboard, MOD_CONTROL | MOD_SHIFT | MOD_NOREPEAT, 'V') != FALSE;
    } else if (!enabled_ && hotkeyRegistered_) {
        UnregisterHotkey();
    }
}

void ClipboardPopup::UnregisterHotkey()
{
    if (hotkeyRegistered_ && hostHwnd_) {
        UnregisterHotKey(hostHwnd_, kHotkeyClipboard);
        hotkeyRegistered_ = false;
    }
}

bool ClipboardPopup::HandleHotkey(WPARAM hotkeyId)
{
    if (!enabled_ || hotkeyId != WPARAM(kHotkeyClipboard))
        return false;
    Toggle();
    return true;
}

void ClipboardPopup::ReloadLanguage()
{
    if (hwnd_) {
        UpdateTexts();
        InvalidateRect(hwnd_, nullptr, TRUE);
    }
}

void ClipboardPopup::RefreshDisplays()
{
    if (hwnd_ && IsWindowVisible(hwnd_))
        PositionWindow();
}

void ClipboardPopup::Toggle()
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
    scrollY_ = 0;
    editingNoteId_ = 0;
    PositionWindow();
    ApplyThemeAndFonts();
    UpdateTexts();
    RefreshItems();
    LayoutControls();
    ActivateTopmostPopup(hwnd_, searchEdit_);
}

void ClipboardPopup::Hide()
{
    if (hwnd_) {
        editingNoteId_ = 0;
        ShowWindow(hwnd_, SW_HIDE);
    }
}

void ClipboardPopup::EnsureWindow()
{
    if (hwnd_)
        return;
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.style = CS_DBLCLKS;
        wc.hInstance = instance_;
        wc.lpfnWndProc = WindowProc;
        wc.lpszClassName = kClassName;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        RegisterClassExW(&wc);
        registered = true;
    }
    hwnd_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, kClassName, L"Atrium Clipboard", WS_POPUP, 0, 0, 560, 490, nullptr, nullptr, instance_, this);
    if (!hwnd_)
        return;

    const DWM_WINDOW_CORNER_PREFERENCE corner = DWMWCP_ROUND;
    DwmSetWindowAttribute(hwnd_, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));

    titleLbl_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE, 0, 0, 10, 10, hwnd_, nullptr, instance_, nullptr);
    clearBtn_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 0, 0, 10, 10, hwnd_,
                                reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdClear)), instance_, nullptr);
    closeBtn_ = CreateWindowExW(0, L"BUTTON", L"×", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 0, 0, 10, 10, hwnd_,
                                reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdClose)), instance_, nullptr);

    searchEdit_ = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | WS_TABSTOP, 0, 0, 10, 10, hwnd_,
                                  reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdSearch)), instance_, nullptr);
    SetWindowSubclass(searchEdit_, SearchSubclassProc, 1, reinterpret_cast<DWORD_PTR>(this));

    statusLbl_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE, 0, 0, 10, 10, hwnd_, nullptr, instance_, nullptr);

    noteEdit_ = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | ES_AUTOHSCROLL | WS_TABSTOP, 0, 0, 10, 10, hwnd_,
                                reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdNoteEdit)), instance_, nullptr);
    noteSaveBtn_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | BS_PUSHBUTTON, 0, 0, 10, 10, hwnd_,
                                   reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdNoteSave)), instance_, nullptr);
    noteCancelBtn_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | BS_PUSHBUTTON, 0, 0, 10, 10, hwnd_,
                                     reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdNoteCancel)), instance_, nullptr);

    ApplyThemeAndFonts();
    UpdateTexts();
    PositionWindow();
    LayoutControls();
}

void ClipboardPopup::PositionWindow()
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
    const int w = int(std::lround(kWidthDip * scale_));
    const int h = int(std::lround(kHeightDip * scale_));
    const int x = work.left + ((work.right - work.left) - w) / 2;
    const int topBase = work.top + std::max(menuBarHeightPx_, 0) + int(std::lround(14.f * scale_));
    const int y = std::clamp(topBase, int(work.top + 8), int(work.bottom - h - 8));
    SetWindowPos(hwnd_, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE);
}

void ClipboardPopup::ApplyThemeAndFonts()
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
    if (smallFont_)
        DeleteObject(smallFont_);
    titleFont_ = makeFont(14, FW_SEMIBOLD);
    uiFont_ = makeFont(13, FW_NORMAL);
    smallFont_ = makeFont(11, FW_MEDIUM);

    SendMessageW(titleLbl_, WM_SETFONT, WPARAM(titleFont_), TRUE);
    for (HWND c : {clearBtn_, closeBtn_, searchEdit_, statusLbl_, noteEdit_, noteSaveBtn_, noteCancelBtn_})
        SendMessageW(c, WM_SETFONT, WPARAM(uiFont_), TRUE);
}

void ClipboardPopup::UpdateTexts()
{
    if (!hwnd_)
        return;
    SetWindowTextW(titleLbl_, Tr(L"Clipboard history (Ctrl+Shift+V)"));
    SetWindowTextW(clearBtn_, Tr(L"Clear all"));
    SendMessageW(searchEdit_, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(Tr(L"Search clipboard text, files, notes…")));
    SendMessageW(noteEdit_, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(Tr(L"Add note for this item…")));
    SetWindowTextW(noteSaveBtn_, Tr(L"Save"));
    SetWindowTextW(noteCancelBtn_, Tr(L"Cancel"));
    if (GetWindowTextLengthW(statusLbl_) == 0)
        SetWindowTextW(statusLbl_, Tr(L"Drag item out to drop into any app · Double-click to copy"));
}

void ClipboardPopup::LayoutControls()
{
    if (!hwnd_)
        return;
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    const int pad = int(std::lround(14.f * scale_));
    const int gap = int(std::lround(8.f * scale_));
    const int btnH = int(std::lround(26.f * scale_));
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;

    MoveWindow(closeBtn_, w - pad - int(std::lround(28.f * scale_)), pad - 2, int(std::lround(28.f * scale_)), btnH, TRUE);
    MoveWindow(clearBtn_, w - pad - int(std::lround(100.f * scale_)), pad - 2, int(std::lround(66.f * scale_)), btnH, TRUE);
    MoveWindow(titleLbl_, pad, pad + int(std::lround(2.f * scale_)), w - pad * 2 - int(std::lround(108.f * scale_)), btnH, TRUE);

    const int searchY = pad + btnH + gap;
    MoveWindow(searchEdit_, pad, searchY, w - pad * 2, int(std::lround(28.f * scale_)), TRUE);

    const int filterTop = searchY + int(std::lround(34.f * scale_));
    const int filterH = int(std::lround(26.f * scale_));
    const int footerH = editingNoteId_ ? int(std::lround(64.f * scale_)) : int(std::lround(28.f * scale_));
    listArea_ = {pad, filterTop + filterH + gap, w - pad, h - pad - footerH};

    if (editingNoteId_) {
        const int noteY = h - pad - int(std::lround(56.f * scale_));
        const int saveW = int(std::lround(62.f * scale_));
        const int cancelW = int(std::lround(68.f * scale_));
        MoveWindow(noteEdit_, pad, noteY, w - pad * 2 - saveW - cancelW - gap * 2, int(std::lround(26.f * scale_)), TRUE);
        MoveWindow(noteSaveBtn_, w - pad - saveW - cancelW - gap, noteY, saveW, int(std::lround(26.f * scale_)), TRUE);
        MoveWindow(noteCancelBtn_, w - pad - cancelW, noteY, cancelW, int(std::lround(26.f * scale_)), TRUE);
        ShowWindow(noteEdit_, SW_SHOW);
        ShowWindow(noteSaveBtn_, SW_SHOW);
        ShowWindow(noteCancelBtn_, SW_SHOW);
        MoveWindow(statusLbl_, pad, h - pad - int(std::lround(22.f * scale_)), w - pad * 2, int(std::lround(20.f * scale_)), TRUE);
    } else {
        ShowWindow(noteEdit_, SW_HIDE);
        ShowWindow(noteSaveBtn_, SW_HIDE);
        ShowWindow(noteCancelBtn_, SW_HIDE);
        MoveWindow(statusLbl_, pad, h - pad - int(std::lround(20.f * scale_)), w - pad * 2, int(std::lround(20.f * scale_)), TRUE);
    }
}

void ClipboardPopup::RefreshItems()
{
    if (!store_)
        return;
    items_ = store_->Query(GetEditText(searchEdit_), filterKind_, 120);
    if (!items_.empty()) {
        const bool keep = std::ranges::any_of(items_, [this](const ClipboardEntry& e) { return e.id == selectedId_; });
        if (!keep)
            selectedId_ = items_.front().id;
    } else {
        selectedId_ = 0;
    }
    const int rowH = int(std::lround(62.f * scale_));
    const int rowGap = int(std::lround(6.f * scale_));
    contentHeight_ = items_.empty() ? 0 : int(items_.size()) * (rowH + rowGap);
    const int viewH = std::max(1, int(listArea_.bottom - listArea_.top));
    scrollY_ = std::clamp(scrollY_, 0, std::max(0, contentHeight_ - viewH));
    if (hwnd_)
        InvalidateRect(hwnd_, nullptr, FALSE);
}

void ClipboardPopup::BeginNoteEdit(int64_t id)
{
    editingNoteId_ = id;
    std::wstring existing;
    for (const auto& it : items_) {
        if (it.id == id) {
            existing = it.note;
            break;
        }
    }
    SetWindowTextW(noteEdit_, existing.c_str());
    LayoutControls();
    SetFocus(noteEdit_);
    SendMessageW(noteEdit_, EM_SETSEL, 0, -1);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void ClipboardPopup::CommitNoteEdit(bool save)
{
    if (save && editingNoteId_ && store_)
        store_->SetNote(editingNoteId_, GetEditText(noteEdit_));
    editingNoteId_ = 0;
    LayoutControls();
    RefreshItems();
}

void ClipboardPopup::CopyAndMaybeHide(int64_t id, bool hideAfter)
{
    if (!store_ || !id)
        return;
    if (store_->CopyToClipboard(id, hwnd_)) {
        SetWindowTextW(statusLbl_, Tr(L"Copied"));
        if (hideAfter)
            Hide();
        else
            RefreshItems();
    }
}

void ClipboardPopup::PaintList(HDC hdc, const RECT& clientRc)
{
    const int w = clientRc.right - clientRc.left;
    const int h = clientRc.bottom - clientRc.top;
    HDC mem = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, w, h);
    HGDIOBJ oldBmp = SelectObject(mem, bmp);

    const COLORREF bg = dark_ ? RGB(26, 28, 34) : RGB(246, 247, 250);
    const COLORREF card = dark_ ? RGB(36, 39, 48) : RGB(255, 255, 255);
    const COLORREF cardSel = dark_ ? RGB(47, 56, 74) : RGB(228, 238, 255);
    const COLORREF border = dark_ ? RGB(58, 63, 76) : RGB(214, 219, 228);
    const COLORREF fg = dark_ ? RGB(240, 243, 249) : RGB(24, 26, 30);
    const COLORREF sub = dark_ ? RGB(154, 163, 181) : RGB(95, 102, 115);
    const COLORREF accent = RGB(59, 130, 246);

    HBRUSH bgBr = CreateSolidBrush(bg);
    FillRect(mem, &clientRc, bgBr);
    DeleteObject(bgBr);
    SetBkMode(mem, TRANSPARENT);

    // Filter pills row
    filterHits_.clear();
    const struct {
        const wchar_t* kind;
        const wchar_t* label;
    } filters[] = {
        {L"", L"All"}, {L"text", L"Text"}, {L"image", L"Images"}, {L"files", L"Files"}, {L"pinned", L"Pinned"},
    };
    const int pad = int(std::lround(14.f * scale_));
    const int filterY = int(std::lround(82.f * scale_));
    const int filterH = int(std::lround(26.f * scale_));
    int fx = pad;
    SelectObject(mem, smallFont_);
    for (const auto& f : filters) {
        const std::wstring lbl = Tr(f.label);
        SIZE sz{};
        GetTextExtentPoint32W(mem, lbl.c_str(), int(lbl.size()), &sz);
        const int pw = sz.cx + int(std::lround(20.f * scale_));
        const RECT pr{fx, filterY, fx + pw, filterY + filterH};
        const bool active = filterKind_ == f.kind;
        DrawRoundBox(mem, pr, active ? accent : card, active ? accent : border, int(std::lround(10.f * scale_)));
        SetTextColor(mem, active ? RGB(255, 255, 255) : fg);
        RECT tr = pr;
        DrawTextW(mem, lbl.c_str(), -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        filterHits_.push_back({pr, f.kind, lbl});
        fx += pw + int(std::lround(6.f * scale_));
    }

    // List region with clipping
    itemHits_.clear();
    SaveDC(mem);
    IntersectClipRect(mem, listArea_.left, listArea_.top, listArea_.right, listArea_.bottom);

    if (items_.empty()) {
        SelectObject(mem, uiFont_);
        SetTextColor(mem, sub);
        RECT er = listArea_;
        DrawTextW(mem, Tr(L"No clipboard items yet"), -1, &er, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    } else {
        const int rowH = int(std::lround(62.f * scale_));
        const int rowGap = int(std::lround(6.f * scale_));
        const int radius = int(std::lround(10.f * scale_));
        int y = listArea_.top - scrollY_;

        for (const auto& item : items_) {
            const RECT rr{listArea_.left, y, listArea_.right, y + rowH};
            if (rr.bottom >= listArea_.top && rr.top <= listArea_.bottom) {
                const bool sel = item.id == selectedId_;
                const bool hot = item.id == hoverId_;
                DrawRoundBox(mem, rr, sel ? cardSel : card, sel ? accent : (hot ? RGB(92, 108, 138) : border), radius);

                // Kind pill badge
                const int badgeW = int(std::lround(38.f * scale_));
                const int badgeH = int(std::lround(20.f * scale_));
                const RECT br{rr.left + int(std::lround(10.f * scale_)), rr.top + int(std::lround(10.f * scale_)),
                              rr.left + int(std::lround(10.f * scale_)) + badgeW, rr.top + int(std::lround(10.f * scale_)) + badgeH};
                const COLORREF badgeBg = item.kind == L"image" ? RGB(16, 155, 118) : item.kind == L"files" ? RGB(217, 119, 6) : RGB(59, 130, 246);
                DrawRoundBox(mem, br, badgeBg, badgeBg, int(std::lround(6.f * scale_)));
                SelectObject(mem, smallFont_);
                SetTextColor(mem, RGB(255, 255, 255));
                RECT btr = br;
                const wchar_t* tag = item.kind == L"image" ? L"IMG" : item.kind == L"files" ? L"FILE" : L"TXT";
                DrawTextW(mem, tag, -1, &btr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

                // Action buttons on right when hovered or selected
                const int actW = int(std::lround(24.f * scale_));
                const int actGap = int(std::lround(4.f * scale_));
                const int actTop = rr.top + int(std::lround(8.f * scale_));
                const int actBot = actTop + int(std::lround(22.f * scale_));
                int ax = rr.right - int(std::lround(8.f * scale_));
                const RECT delBtn{ax - actW, actTop, ax, actBot};
                ax -= actW + actGap;
                const RECT copyBtn{ax - actW, actTop, ax, actBot};
                ax -= actW + actGap;
                const RECT noteBtn{ax - actW, actTop, ax, actBot};
                ax -= actW + actGap;
                const RECT pinBtn{ax - actW, actTop, ax, actBot};

                if (hot || sel || item.pinned) {
                    SelectObject(mem, smallFont_);
                    auto drawAct = [&](const RECT& ar, const wchar_t* glyph, bool on) {
                        DrawRoundBox(mem, ar, on ? RGB(234, 179, 8) : bg, border, int(std::lround(6.f * scale_)));
                        SetTextColor(mem, on ? RGB(20, 20, 24) : fg);
                        RECT t = ar;
                        DrawTextW(mem, glyph, -1, &t, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
                    };
                    drawAct(pinBtn, item.pinned ? L"★" : L"☆", item.pinned);
                    if (hot || sel) {
                        drawAct(noteBtn, L"✎", !item.note.empty());
                        drawAct(copyBtn, L"⧉", false);
                        drawAct(delBtn, L"×", false);
                    }
                }

                // Preview text
                const int textLeft = br.right + int(std::lround(10.f * scale_));
                const int textRight = (hot || sel) ? (pinBtn.left - int(std::lround(8.f * scale_))) : (rr.right - int(std::lround(66.f * scale_)));
                RECT p1{textLeft, rr.top + int(std::lround(9.f * scale_)), textRight, rr.top + int(std::lround(31.f * scale_))};
                SelectObject(mem, uiFont_);
                SetTextColor(mem, fg);
                DrawTextW(mem, item.preview.c_str(), -1, &p1, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

                // Second line: Note + relative time
                RECT p2{textLeft, rr.top + int(std::lround(34.f * scale_)), rr.right - int(std::lround(10.f * scale_)), rr.bottom - int(std::lround(8.f * scale_))};
                SelectObject(mem, smallFont_);
                SetTextColor(mem, item.note.empty() ? sub : RGB(56, 189, 248));
                std::wstring meta = RelativeTimeLabel(item.updatedAt);
                if (!item.note.empty())
                    meta += L" · " + item.note;
                DrawTextW(mem, meta.c_str(), -1, &p2, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

                itemHits_.push_back({rr, pinBtn, noteBtn, copyBtn, delBtn, item.id});
            }
            y += rowH + rowGap;
        }
    }

    RestoreDC(mem, -1);

    BitBlt(hdc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
    SelectObject(mem, oldBmp);
    DeleteObject(bmp);
    DeleteDC(mem);
}

LRESULT CALLBACK ClipboardPopup::SearchSubclassProc(HWND hwnd, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR data)
{
    auto* self = reinterpret_cast<ClipboardPopup*>(data);
    if (m == WM_KEYDOWN && self) {
        if (w == VK_ESCAPE) {
            self->Hide();
            return 0;
        }
        if (w == VK_RETURN && self->selectedId_) {
            self->CopyAndMaybeHide(self->selectedId_, true);
            return 0;
        }
        if ((w == VK_DOWN || w == VK_UP) && !self->items_.empty()) {
            size_t idx = 0;
            for (size_t i = 0; i < self->items_.size(); ++i) {
                if (self->items_[i].id == self->selectedId_) {
                    idx = i;
                    break;
                }
            }
            if (w == VK_DOWN && idx + 1 < self->items_.size())
                ++idx;
            else if (w == VK_UP && idx > 0)
                --idx;
            self->selectedId_ = self->items_[idx].id;
            InvalidateRect(self->hwnd_, nullptr, FALSE);
            return 0;
        }
    }
    return DefSubclassProc(hwnd, m, w, l);
}

LRESULT CALLBACK ClipboardPopup::WindowProc(HWND hwnd, UINT m, WPARAM w, LPARAM l)
{
    auto* self = reinterpret_cast<ClipboardPopup*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (m == WM_NCCREATE) {
        self = static_cast<ClipboardPopup*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);
        if (self)
            self->hwnd_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    if (self)
        return self->HandleMessage(m, w, l);
    return DefWindowProcW(hwnd, m, w, l);
}

LRESULT ClipboardPopup::HandleMessage(UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_NCCALCSIZE:
        if (w == TRUE)
            return 0;
        break;
    case WM_NCHITTEST: {
        POINT pt{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
        ScreenToClient(hwnd_, &pt);
        if (pt.y >= 0 && pt.y < int(std::lround(42.f * scale_)))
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
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hwnd_, &ps);
        RECT rc{};
        GetClientRect(hwnd_, &rc);
        PaintList(hdc, rc);
        EndPaint(hwnd_, &ps);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_CTLCOLORSTATIC: {
        HDC hdc = reinterpret_cast<HDC>(w);
        SetBkColor(hdc, dark_ ? RGB(26, 28, 34) : RGB(246, 247, 250));
        const HWND ctrl = reinterpret_cast<HWND>(l);
        const bool subtle = ctrl == statusLbl_;
        SetTextColor(hdc, dark_ ? (subtle ? RGB(154, 163, 181) : RGB(242, 244, 248)) : (subtle ? RGB(95, 102, 115) : RGB(24, 26, 30)));
        return LRESULT(bgBrush_);
    }
    case WM_CTLCOLOREDIT: {
        HDC hdc = reinterpret_cast<HDC>(w);
        SetBkColor(hdc, dark_ ? RGB(36, 39, 48) : RGB(255, 255, 255));
        SetTextColor(hdc, dark_ ? RGB(242, 244, 248) : RGB(24, 26, 30));
        return LRESULT(editBrush_);
    }
    case WM_MOUSEWHEEL: {
        const int delta = GET_WHEEL_DELTA_WPARAM(w);
        const int step = int(std::lround(48.f * scale_));
        const int viewH = std::max(1, int(listArea_.bottom - listArea_.top));
        scrollY_ = std::clamp(scrollY_ - (delta / 120) * step, 0, std::max(0, contentHeight_ - viewH));
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    }
    case WM_MOUSEMOVE: {
        const POINT pt{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
        if (dragState_ == DragState::Pending && (w & MK_LBUTTON)) {
            if (std::abs(pt.x - dragStart_.x) >= 6 || std::abs(pt.y - dragStart_.y) >= 6) {
                dragState_ = DragState::None;
                ReleaseCapture();
                if (store_ && dragItemId_) {
                    if (const auto entry = store_->Get(dragItemId_)) {
                        if (entry->kind == L"text")
                            StartTextDrag(hwnd_, entry->content);
                        else if (entry->kind == L"image")
                            StartImageFileDrag(hwnd_, entry->content);
                        else if (entry->kind == L"files")
                            StartFilesDrag(hwnd_, SplitLines(entry->content));
                    }
                }
                return 0;
            }
        }
        int64_t newHover = 0;
        if (PtIn(listArea_, pt)) {
            for (const auto& ih : itemHits_) {
                if (PtIn(ih.row, pt)) {
                    newHover = ih.id;
                    break;
                }
            }
        }
        if (newHover != hoverId_) {
            hoverId_ = newHover;
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
        return 0;
    }
    case WM_LBUTTONDOWN: {
        const POINT pt{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
        for (const auto& fh : filterHits_) {
            if (PtIn(fh.rc, pt)) {
                filterKind_ = fh.kind;
                scrollY_ = 0;
                RefreshItems();
                return 0;
            }
        }
        if (PtIn(listArea_, pt)) {
            for (const auto& ih : itemHits_) {
                if (!PtIn(ih.row, pt))
                    continue;
                selectedId_ = ih.id;
                if (PtIn(ih.pinBtn, pt) && store_) {
                    store_->TogglePin(ih.id);
                    RefreshItems();
                    return 0;
                }
                if (PtIn(ih.noteBtn, pt)) {
                    BeginNoteEdit(ih.id);
                    return 0;
                }
                if (PtIn(ih.copyBtn, pt)) {
                    CopyAndMaybeHide(ih.id, false);
                    return 0;
                }
                if (PtIn(ih.delBtn, pt) && store_) {
                    store_->DeleteItem(ih.id);
                    RefreshItems();
                    return 0;
                }
                dragState_ = DragState::Pending;
                dragStart_ = pt;
                dragItemId_ = ih.id;
                SetCapture(hwnd_);
                InvalidateRect(hwnd_, nullptr, FALSE);
                return 0;
            }
        }
        break;
    }
    case WM_LBUTTONUP:
        if (dragState_ == DragState::Pending) {
            dragState_ = DragState::None;
            if (GetCapture() == hwnd_)
                ReleaseCapture();
        }
        break;
    case WM_LBUTTONDBLCLK: {
        const POINT pt{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
        if (PtIn(listArea_, pt)) {
            for (const auto& ih : itemHits_) {
                if (PtIn(ih.row, pt)) {
                    CopyAndMaybeHide(ih.id, true);
                    return 0;
                }
            }
        }
        break;
    }
    case WM_COMMAND:
        if (LOWORD(w) == kIdSearch && HIWORD(w) == EN_CHANGE) {
            scrollY_ = 0;
            RefreshItems();
            return 0;
        }
        switch (LOWORD(w)) {
        case kIdClear:
            if (store_) {
                store_->ClearUnpinned();
                RefreshItems();
            }
            return 0;
        case kIdClose: Hide(); return 0;
        case kIdNoteSave: CommitNoteEdit(true); return 0;
        case kIdNoteCancel: CommitNoteEdit(false); return 0;
        default: break;
        }
        break;
    case WM_CLOSE: Hide(); return 0;
    default: break;
    }
    return DefWindowProcW(hwnd_, m, w, l);
}

} // namespace atrium
