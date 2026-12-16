#include "ui/workspace_popup.h"

#include "desktop_helpers.h"
#include "localization.h"
#include "ui/popup_theme.h"

#include <dwmapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace atrium {

namespace {

constexpr wchar_t kClassName[] = L"Atrium.WorkspacePopup";
constexpr int kIdClose = 501;
constexpr int kIdTodoInput = 502;
constexpr int kIdTodoAdd = 503;
constexpr int kIdTodoClear = 504;
constexpr int kIdNotePrev = 505;
constexpr int kIdNoteNext = 506;
constexpr int kIdNoteToday = 507;
constexpr int kIdNoteEdit = 508;
constexpr int kIdTimerLabel = 509;
constexpr int kIdTimerMin = 510;
constexpr int kIdTimerAdd = 511;
constexpr int kIdTimerSw = 512;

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

std::wstring ToCrLf(const std::wstring& s)
{
    std::wstring out;
    out.reserve(s.size() + 16);
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == L'\n' && (i == 0 || s[i - 1] != L'\r'))
            out.push_back(L'\r');
        out.push_back(s[i]);
    }
    return out;
}

std::wstring ToLf(const std::wstring& s)
{
    std::wstring out;
    out.reserve(s.size());
    for (wchar_t ch : s) {
        if (ch != L'\r')
            out.push_back(ch);
    }
    return out;
}

std::wstring FormatDuration(int sec)
{
    sec = std::max(0, sec);
    const int h = sec / 3600;
    const int m = (sec % 3600) / 60;
    const int s = sec % 60;
    wchar_t buf[32]{};
    if (h > 0)
        swprintf_s(buf, L"%d:%02d:%02d", h, m, s);
    else
        swprintf_s(buf, L"%02d:%02d", m, s);
    return buf;
}

void DrawRoundBox(HDC hdc, const RECT& r, COLORREF fill, COLORREF border, int radius)
{
    HBRUSH br = CreateSolidBrush(fill);
    HPEN pen = CreatePen(PS_SOLID, 1, border);
    HGDIOBJ oldB = SelectObject(hdc, br);
    HGDIOBJ oldP = SelectObject(hdc, pen);
    RoundRect(hdc, r.left, r.top, r.right, r.bottom, radius, radius);
    SelectObject(hdc, oldB);
    SelectObject(hdc, oldP);
    DeleteObject(br);
    DeleteObject(pen);
}

} // namespace

WorkspacePopup::WorkspacePopup(HINSTANCE instance, ProductivityStore* store) : instance_(instance), store_(store)
{
    currentDate_ = ProductivityStore::TodayDateStr();
}

WorkspacePopup::~WorkspacePopup() { Shutdown(); }

void WorkspacePopup::Shutdown()
{
    if (shutdown_)
        return;
    shutdown_ = true;
    SaveCurrentNote();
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

void WorkspacePopup::Open(Tab tab)
{
    EnsureWindow();
    if (!hwnd_)
        return;
    PositionWindow();
    ApplyThemeAndFonts();
    SwitchTab(tab);
    ActivateTopmostPopup(hwnd_);
}

void WorkspacePopup::RefreshIfVisible()
{
    if (hwnd_ && IsWindowVisible(hwnd_))
        InvalidateRect(hwnd_, nullptr, FALSE);
}

void WorkspacePopup::ReloadLanguage()
{
    if (hwnd_) {
        SetWindowTextW(titleLbl_, Tr(L"Productivity workspace"));
        SetWindowTextW(todoAddBtn_, Tr(L"Add"));
        SetWindowTextW(todoClearBtn_, Tr(L"Clear done"));
        SetWindowTextW(noteTodayBtn_, Tr(L"Today"));
        SetWindowTextW(timerAddBtn_, Tr(L"Add timer"));
        SetWindowTextW(timerSwBtn_, Tr(L"Stopwatch"));
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void WorkspacePopup::RefreshDisplays()
{
    if (hwnd_ && IsWindowVisible(hwnd_))
        PositionWindow();
}

void WorkspacePopup::EnsureWindow()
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
    hwnd_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, kClassName, L"Atrium Workspace", WS_POPUP, 0, 0, 580, 490, nullptr, nullptr, instance_, this);
    if (!hwnd_)
        return;
    const DWM_WINDOW_CORNER_PREFERENCE corner = DWMWCP_ROUND;
    DwmSetWindowAttribute(hwnd_, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));

    titleLbl_ = CreateWindowExW(0, L"STATIC", Tr(L"Productivity workspace"), WS_CHILD | WS_VISIBLE, 0, 0, 10, 10, hwnd_, nullptr, instance_, nullptr);
    closeBtn_ = CreateWindowExW(0, L"BUTTON", L"×", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 0, 0, 10, 10, hwnd_,
                                reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdClose)), instance_, nullptr);

    todoInput_ = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | ES_AUTOHSCROLL | WS_TABSTOP, 0, 0, 10, 10, hwnd_,
                                 reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdTodoInput)), instance_, nullptr);
    todoAddBtn_ = CreateWindowExW(0, L"BUTTON", Tr(L"Add"), WS_CHILD | BS_DEFPUSHBUTTON, 0, 0, 10, 10, hwnd_,
                                  reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdTodoAdd)), instance_, nullptr);
    todoClearBtn_ = CreateWindowExW(0, L"BUTTON", Tr(L"Clear done"), WS_CHILD | BS_PUSHBUTTON, 0, 0, 10, 10, hwnd_,
                                    reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdTodoClear)), instance_, nullptr);

    notePrevBtn_ = CreateWindowExW(0, L"BUTTON", L"<", WS_CHILD | BS_PUSHBUTTON, 0, 0, 10, 10, hwnd_,
                                   reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdNotePrev)), instance_, nullptr);
    noteDateLbl_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | SS_CENTER, 0, 0, 10, 10, hwnd_, nullptr, instance_, nullptr);
    noteNextBtn_ = CreateWindowExW(0, L"BUTTON", L">", WS_CHILD | BS_PUSHBUTTON, 0, 0, 10, 10, hwnd_,
                                   reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdNoteNext)), instance_, nullptr);
    noteTodayBtn_ = CreateWindowExW(0, L"BUTTON", Tr(L"Today"), WS_CHILD | BS_PUSHBUTTON, 0, 0, 10, 10, hwnd_,
                                    reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdNoteToday)), instance_, nullptr);
    noteEdit_ = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | ES_MULTILINE | ES_AUTOVSCROLL | WS_VSCROLL | WS_TABSTOP, 0, 0, 10, 10,
                                hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdNoteEdit)), instance_, nullptr);
    notePathLbl_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD, 0, 0, 10, 10, hwnd_, nullptr, instance_, nullptr);

    timerLabelEdit_ = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | ES_AUTOHSCROLL | WS_TABSTOP, 0, 0, 10, 10, hwnd_,
                                      reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdTimerLabel)), instance_, nullptr);
    timerMinEdit_ = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"25", WS_CHILD | ES_AUTOHSCROLL | ES_NUMBER | WS_TABSTOP, 0, 0, 10, 10, hwnd_,
                                    reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdTimerMin)), instance_, nullptr);
    timerAddBtn_ = CreateWindowExW(0, L"BUTTON", Tr(L"Add timer"), WS_CHILD | BS_DEFPUSHBUTTON, 0, 0, 10, 10, hwnd_,
                                   reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdTimerAdd)), instance_, nullptr);
    timerSwBtn_ = CreateWindowExW(0, L"BUTTON", Tr(L"Stopwatch"), WS_CHILD | BS_PUSHBUTTON, 0, 0, 10, 10, hwnd_,
                                  reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdTimerSw)), instance_, nullptr);

    SendMessageW(todoInput_, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(Tr(L"New todo item…")));
    SendMessageW(noteEdit_, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(Tr(L"Write Markdown notes for this day…")));
    SendMessageW(timerLabelEdit_, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(Tr(L"Timer label (e.g. Deep work)")));

    ApplyThemeAndFonts();
    PositionWindow();
    LayoutControls();
}

void WorkspacePopup::PositionWindow()
{
    if (!hwnd_)
        return;
    POINT cur{};
    GetCursorPos(&cur);
    const HMONITOR mon = MonitorFromPoint(cur, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{sizeof(mi)};
    if (!GetMonitorInfoW(mon, &mi))
        return;
    const UINT dpi = GetDpiForWindow(hwnd_);
    scale_ = dpi ? float(dpi) / 96.f : 1.f;
    const int w = int(std::lround(580.f * scale_));
    const int h = int(std::lround(490.f * scale_));
    const int x = mi.rcWork.left + ((mi.rcWork.right - mi.rcWork.left) - w) / 2;
    const int y = mi.rcWork.top + ((mi.rcWork.bottom - mi.rcWork.top) - h) / 2;
    SetWindowPos(hwnd_, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE);
}

void WorkspacePopup::ApplyThemeAndFonts()
{
    if (!hwnd_)
        return;
    dark_ = !IsSystemLight();
    const BOOL dm = dark_ ? TRUE : FALSE;
    DwmSetWindowAttribute(hwnd_, DWMWA_USE_IMMERSIVE_DARK_MODE, &dm, sizeof(dm));
    if (bgBrush_)
        DeleteObject(bgBrush_);
    if (editBrush_)
        DeleteObject(editBrush_);
    bgBrush_ = CreateSolidBrush(dark_ ? RGB(26, 28, 34) : RGB(246, 247, 250));
    editBrush_ = CreateSolidBrush(dark_ ? RGB(36, 39, 48) : RGB(255, 255, 255));

    auto mk = [&](int pt, int wt) {
        return CreateFontW(-int(std::lround(float(pt) * scale_)), 0, 0, 0, wt, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                           CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    };
    if (titleFont_)
        DeleteObject(titleFont_);
    if (uiFont_)
        DeleteObject(uiFont_);
    if (smallFont_)
        DeleteObject(smallFont_);
    titleFont_ = mk(14, FW_SEMIBOLD);
    uiFont_ = mk(13, FW_NORMAL);
    smallFont_ = mk(11, FW_MEDIUM);

    SendMessageW(titleLbl_, WM_SETFONT, WPARAM(titleFont_), TRUE);
    for (HWND c : {closeBtn_, todoInput_, todoAddBtn_, todoClearBtn_, notePrevBtn_, noteDateLbl_, noteNextBtn_, noteTodayBtn_, noteEdit_, notePathLbl_,
                   timerLabelEdit_, timerMinEdit_, timerAddBtn_, timerSwBtn_})
        SendMessageW(c, WM_SETFONT, WPARAM(uiFont_), TRUE);
}

void WorkspacePopup::LayoutControls()
{
    if (!hwnd_)
        return;
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    const int pad = int(std::lround(14.f * scale_));
    const int gap = int(std::lround(8.f * scale_));
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    const int rowH = int(std::lround(28.f * scale_));

    MoveWindow(titleLbl_, pad, pad, w - pad * 2 - 40, rowH, TRUE);
    MoveWindow(closeBtn_, w - pad - rowH, pad - 2, rowH, int(std::lround(26.f * scale_)), TRUE);

    const int topY = int(std::lround(86.f * scale_));
    MoveWindow(todoClearBtn_, w - pad - int(std::lround(96.f * scale_)), topY, int(std::lround(96.f * scale_)), rowH, TRUE);
    MoveWindow(todoAddBtn_, w - pad - int(std::lround(96.f * scale_)) - gap - int(std::lround(68.f * scale_)), topY,
               int(std::lround(68.f * scale_)), rowH, TRUE);
    MoveWindow(todoInput_, pad, topY, w - pad * 2 - int(std::lround(164.f * scale_)) - gap * 2, rowH, TRUE);

    const int navW = int(std::lround(32.f * scale_));
    MoveWindow(notePrevBtn_, pad, topY, navW, rowH, TRUE);
    MoveWindow(noteDateLbl_, pad + navW + gap, topY + 4, int(std::lround(112.f * scale_)), rowH - 4, TRUE);
    MoveWindow(noteNextBtn_, pad + navW + gap + int(std::lround(112.f * scale_)) + gap, topY, navW, rowH, TRUE);
    MoveWindow(noteTodayBtn_, pad + navW * 2 + gap * 3 + int(std::lround(112.f * scale_)), topY, int(std::lround(76.f * scale_)), rowH, TRUE);
    MoveWindow(noteEdit_, pad, topY + rowH + gap, w - pad * 2, h - (topY + rowH + gap) - pad - int(std::lround(24.f * scale_)), TRUE);
    MoveWindow(notePathLbl_, pad, h - pad - int(std::lround(20.f * scale_)), w - pad * 2, int(std::lround(20.f * scale_)), TRUE);

    const int minW = int(std::lround(56.f * scale_));
    const int swW = int(std::lround(88.f * scale_));
    const int addTW = int(std::lround(88.f * scale_));
    MoveWindow(timerSwBtn_, w - pad - swW, topY, swW, rowH, TRUE);
    MoveWindow(timerAddBtn_, w - pad - swW - gap - addTW, topY, addTW, rowH, TRUE);
    MoveWindow(timerMinEdit_, w - pad - swW - gap * 2 - addTW - minW, topY, minW, rowH, TRUE);
    MoveWindow(timerLabelEdit_, pad, topY, w - pad * 2 - swW - addTW - minW - gap * 3, rowH, TRUE);
}

void WorkspacePopup::SwitchTab(Tab tab)
{
    if (tab_ == Tab::Notes && tab != Tab::Notes)
        SaveCurrentNote();
    tab_ = tab;
    scrollY_ = 0;

    const bool tTodos = tab == Tab::Todos;
    const bool tNotes = tab == Tab::Notes;
    const bool tTimers = tab == Tab::Timers;
    for (HWND c : {todoInput_, todoAddBtn_, todoClearBtn_})
        ShowWindow(c, tTodos ? SW_SHOW : SW_HIDE);
    for (HWND c : {notePrevBtn_, noteDateLbl_, noteNextBtn_, noteTodayBtn_, noteEdit_, notePathLbl_})
        ShowWindow(c, tNotes ? SW_SHOW : SW_HIDE);
    for (HWND c : {timerLabelEdit_, timerMinEdit_, timerAddBtn_, timerSwBtn_})
        ShowWindow(c, tTimers ? SW_SHOW : SW_HIDE);

    if (tNotes)
        LoadDateNote(currentDate_);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void WorkspacePopup::LoadDateNote(const std::wstring& dateStr)
{
    if (!store_)
        return;
    SaveCurrentNote();
    currentDate_ = dateStr;
    loadingNote_ = true;
    SetWindowTextW(noteDateLbl_, currentDate_.c_str());
    SetWindowTextW(noteEdit_, ToCrLf(store_->LoadDailyNote(currentDate_)).c_str());
    SetWindowTextW(notePathLbl_, ProductivityStore::DailyNotePath(currentDate_).c_str());
    loadingNote_ = false;
}

void WorkspacePopup::SaveCurrentNote()
{
    if (!store_ || loadingNote_ || !noteEdit_ || tab_ != Tab::Notes)
        return;
    store_->SaveDailyNote(currentDate_, ToLf(GetEditText(noteEdit_)));
}

void WorkspacePopup::PaintClient(HDC hdc, const RECT& rc)
{
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    HDC mem = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, w, h);
    HGDIOBJ oldBmp = SelectObject(mem, bmp);

    const COLORREF bg = dark_ ? RGB(26, 28, 34) : RGB(246, 247, 250);
    const COLORREF card = dark_ ? RGB(36, 39, 48) : RGB(255, 255, 255);
    const COLORREF border = dark_ ? RGB(58, 63, 76) : RGB(214, 219, 228);
    const COLORREF fg = dark_ ? RGB(240, 243, 249) : RGB(24, 26, 30);
    const COLORREF sub = dark_ ? RGB(154, 163, 181) : RGB(95, 102, 115);
    const COLORREF accent = RGB(59, 130, 246);

    HBRUSH bgBr = CreateSolidBrush(bg);
    FillRect(mem, &rc, bgBr);
    DeleteObject(bgBr);
    SetBkMode(mem, TRANSPARENT);
    hits_.clear();

    // Tabs row at y = 48
    const struct {
        Tab t;
        const wchar_t* id;
        std::wstring label;
    } tabs[] = {
        {Tab::Todos, L"tab:0", Tr(L"Todos")},
        {Tab::Notes, L"tab:1", Tr(L"Daily Note")},
        {Tab::Timers, L"tab:2", Tr(L"Timers")},
    };
    const int pad = int(std::lround(14.f * scale_));
    const int tabY = int(std::lround(48.f * scale_));
    const int tabH = int(std::lround(28.f * scale_));
    int tx = pad;
    SelectObject(mem, uiFont_);
    for (const auto& td : tabs) {
        SIZE sz{};
        GetTextExtentPoint32W(mem, td.label.c_str(), int(td.label.size()), &sz);
        const int tw = sz.cx + int(std::lround(26.f * scale_));
        const RECT tr{tx, tabY, tx + tw, tabY + tabH};
        const bool active = tab_ == td.t;
        DrawRoundBox(mem, tr, active ? accent : card, active ? accent : border, int(std::lround(12.f * scale_)));
        SetTextColor(mem, active ? RGB(255, 255, 255) : fg);
        RECT txtR = tr;
        DrawTextW(mem, td.label.c_str(), -1, &txtR, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        hits_.push_back({tr, td.id});
        tx += tw + int(std::lround(8.f * scale_));
    }

    const int listTop = int(std::lround(124.f * scale_));
    const int listBot = h - pad;
    if (tab_ == Tab::Todos && store_) {
        SaveDC(mem);
        IntersectClipRect(mem, pad, listTop, w - pad, listBot);
        const auto items = store_->ListTodos();
        if (items.empty()) {
            SetTextColor(mem, sub);
            RECT er{pad, listTop, w - pad, listBot};
            DrawTextW(mem, Tr(L"No todos yet"), -1, &er, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        } else {
            const int rowH = int(std::lround(44.f * scale_));
            int y = listTop - scrollY_;
            for (const auto& it : items) {
                const RECT rr{pad, y, w - pad, y + rowH - 6};
                if (rr.bottom >= listTop && rr.top <= listBot) {
                    DrawRoundBox(mem, rr, card, border, 10);
                    const RECT chk{rr.left + 8, rr.top + 6, rr.left + 32, rr.bottom - 6};
                    SelectObject(mem, uiFont_);
                    SetTextColor(mem, it.done ? RGB(16, 185, 129) : fg);
                    RECT ct = chk;
                    DrawTextW(mem, it.done ? L"☑" : L"☐", -1, &ct, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
                    hits_.push_back({chk, L"todo-chk:" + std::to_wstring(it.id)});

                    const RECT priR{rr.right - 76, rr.top + 7, rr.right - 36, rr.bottom - 7};
                    const COLORREF priCol = it.priority == 2 ? RGB(239, 68, 68) : it.priority == 1 ? RGB(245, 158, 11) : sub;
                    DrawRoundBox(mem, priR, bg, border, 8);
                    SelectObject(mem, smallFont_);
                    SetTextColor(mem, priCol);
                    RECT pt = priR;
                    DrawTextW(mem, it.priority == 2 ? L"!!" : (it.priority == 1 ? L"!" : L"-"), -1, &pt, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
                    hits_.push_back({priR, L"todo-pri:" + std::to_wstring(it.id)});

                    const RECT delR{rr.right - 30, rr.top + 7, rr.right - 6, rr.bottom - 7};
                    SetTextColor(mem, sub);
                    RECT dt = delR;
                    DrawTextW(mem, L"×", -1, &dt, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
                    hits_.push_back({delR, L"todo-del:" + std::to_wstring(it.id)});

                    RECT tr{chk.right + 6, rr.top, priR.left - 8, rr.bottom};
                    SelectObject(mem, uiFont_);
                    SetTextColor(mem, it.done ? sub : fg);
                    DrawTextW(mem, it.title.c_str(), -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
                }
                y += rowH;
            }
        }
        RestoreDC(mem, -1);
    } else if (tab_ == Tab::Timers && store_) {
        // Quick preset buttons
        const struct {
            const wchar_t* id;
            const wchar_t* label;
        } presets[] = {
            {L"preset:25", L"+ 25m"},
            {L"preset:5", L"+ 5m"},
            {L"preset:15", L"+ 15m"},
        };
        int px = pad;
        SelectObject(mem, smallFont_);
        for (const auto& pr : presets) {
            const RECT b{px, listTop, px + int(std::lround(68.f * scale_)), listTop + int(std::lround(26.f * scale_))};
            DrawRoundBox(mem, b, card, border, 10);
            SetTextColor(mem, fg);
            RECT bt = b;
            DrawTextW(mem, pr.label, -1, &bt, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            hits_.push_back({b, pr.id});
            px += int(std::lround(74.f * scale_));
        }

        const int tTop = listTop + int(std::lround(36.f * scale_));
        SaveDC(mem);
        IntersectClipRect(mem, pad, tTop, w - pad, listBot);
        const auto timers = store_->ListTimers();
        if (timers.empty()) {
            SelectObject(mem, uiFont_);
            SetTextColor(mem, sub);
            RECT er{pad, tTop, w - pad, listBot};
            DrawTextW(mem, Tr(L"No timers running\nUse presets or add a timer above"), -1, &er, DT_CENTER | DT_VCENTER);
        } else {
            const int rowH = int(std::lround(54.f * scale_));
            int y = tTop - scrollY_;
            for (const auto& t : timers) {
                const RECT rr{pad, y, w - pad, y + rowH - 6};
                if (rr.bottom >= tTop && rr.top <= listBot) {
                    DrawRoundBox(mem, rr, card, t.running ? RGB(16, 185, 129) : border, 10);
                    SelectObject(mem, uiFont_);
                    SetTextColor(mem, fg);
                    RECT lr{rr.left + 12, rr.top, rr.right - 220, rr.bottom};
                    DrawTextW(mem, t.label.c_str(), -1, &lr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

                    const std::wstring clock = FormatDuration(t.currentSec);
                    SetTextColor(mem, t.running ? RGB(52, 211, 153) : fg);
                    RECT cr{rr.right - 216, rr.top, rr.right - 134, rr.bottom};
                    DrawTextW(mem, clock.c_str(), -1, &cr, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);

                    SelectObject(mem, smallFont_);
                    const RECT togR{rr.right - 126, rr.top + 9, rr.right - 68, rr.bottom - 9};
                    DrawRoundBox(mem, togR, t.running ? RGB(245, 158, 11) : accent, border, 8);
                    SetTextColor(mem, RGB(255, 255, 255));
                    RECT tr = togR;
                    DrawTextW(mem, t.running ? Tr(L"Pause") : Tr(L"Start"), -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
                    hits_.push_back({togR, L"timer-tog:" + std::to_wstring(t.id)});

                    const RECT rstR{rr.right - 64, rr.top + 9, rr.right - 34, rr.bottom - 9};
                    DrawRoundBox(mem, rstR, bg, border, 8);
                    SetTextColor(mem, fg);
                    RECT rt = rstR;
                    DrawTextW(mem, L"↺", -1, &rt, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
                    hits_.push_back({rstR, L"timer-rst:" + std::to_wstring(t.id)});

                    const RECT delR{rr.right - 30, rr.top + 9, rr.right - 6, rr.bottom - 9};
                    SetTextColor(mem, sub);
                    RECT dt = delR;
                    DrawTextW(mem, L"×", -1, &dt, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
                    hits_.push_back({delR, L"timer-del:" + std::to_wstring(t.id)});
                }
                y += rowH;
            }
        }
        RestoreDC(mem, -1);
    }

    BitBlt(hdc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
    SelectObject(mem, oldBmp);
    DeleteObject(bmp);
    DeleteDC(mem);
}

LRESULT CALLBACK WorkspacePopup::WindowProc(HWND hwnd, UINT m, WPARAM w, LPARAM l)
{
    auto* self = reinterpret_cast<WorkspacePopup*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (m == WM_NCCREATE) {
        self = static_cast<WorkspacePopup*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);
        if (self)
            self->hwnd_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    if (self)
        return self->HandleMessage(m, w, l);
    return DefWindowProcW(hwnd, m, w, l);
}

LRESULT WorkspacePopup::HandleMessage(UINT m, WPARAM w, LPARAM l)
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
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hwnd_, &ps);
        RECT rc{};
        GetClientRect(hwnd_, &rc);
        PaintClient(hdc, rc);
        EndPaint(hwnd_, &ps);
        return 0;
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
    case WM_MOUSEWHEEL: {
        const int delta = GET_WHEEL_DELTA_WPARAM(w);
        scrollY_ = std::max(0, scrollY_ - (delta / 120) * int(std::lround(44.f * scale_)));
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    }
    case WM_LBUTTONDOWN: {
        const POINT pt{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
        for (const auto& h : hits_) {
            if (!PtInRect(&h.rc, pt))
                continue;
            if (h.id == L"tab:0") {
                SwitchTab(Tab::Todos);
                return 0;
            }
            if (h.id == L"tab:1") {
                SwitchTab(Tab::Notes);
                return 0;
            }
            if (h.id == L"tab:2") {
                SwitchTab(Tab::Timers);
                return 0;
            }
            if (!store_)
                return 0;
            if (h.id.starts_with(L"todo-chk:"))
                store_->ToggleTodo(_wtoi64(h.id.substr(9).c_str()));
            else if (h.id.starts_with(L"todo-pri:"))
                store_->CyclePriority(_wtoi64(h.id.substr(9).c_str()));
            else if (h.id.starts_with(L"todo-del:"))
                store_->DeleteTodo(_wtoi64(h.id.substr(9).c_str()));
            else if (h.id.starts_with(L"preset:"))
                store_->AddTimer(L"", _wtoi(h.id.substr(7).c_str()), true);
            else if (h.id.starts_with(L"timer-tog:"))
                store_->ToggleTimer(_wtoi64(h.id.substr(10).c_str()));
            else if (h.id.starts_with(L"timer-rst:"))
                store_->ResetTimer(_wtoi64(h.id.substr(10).c_str()));
            else if (h.id.starts_with(L"timer-del:"))
                store_->DeleteTimer(_wtoi64(h.id.substr(10).c_str()));
            InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;
        }
        break;
    }
    case WM_COMMAND:
        if (LOWORD(w) == kIdNoteEdit && HIWORD(w) == EN_CHANGE && tab_ == Tab::Notes) {
            SaveCurrentNote();
            return 0;
        }
        switch (LOWORD(w)) {
        case kIdClose:
            SaveCurrentNote();
            ShowWindow(hwnd_, SW_HIDE);
            return 0;
        case kIdTodoAdd:
            if (store_) {
                const std::wstring txt = GetEditText(todoInput_);
                if (!txt.empty() && store_->AddTodo(txt, 0))
                    SetWindowTextW(todoInput_, L"");
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
            return 0;
        case kIdTodoClear:
            if (store_)
                store_->ClearDoneTodos(), InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;
        case kIdNotePrev: LoadDateNote(ProductivityStore::ShiftDateStr(currentDate_, -1)); return 0;
        case kIdNoteNext: LoadDateNote(ProductivityStore::ShiftDateStr(currentDate_, 1)); return 0;
        case kIdNoteToday: LoadDateNote(ProductivityStore::TodayDateStr()); return 0;
        case kIdTimerAdd:
            if (store_) {
                const int mins = std::clamp(_wtoi(GetEditText(timerMinEdit_).c_str()), 1, 720);
                store_->AddTimer(GetEditText(timerLabelEdit_), mins, true);
                SetWindowTextW(timerLabelEdit_, L"");
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
            return 0;
        case kIdTimerSw:
            if (store_) {
                store_->AddTimer(GetEditText(timerLabelEdit_), 0, false);
                SetWindowTextW(timerLabelEdit_, L"");
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
            return 0;
        default: break;
        }
        break;
    case WM_KEYDOWN:
        if (w == VK_ESCAPE) {
            SaveCurrentNote();
            ShowWindow(hwnd_, SW_HIDE);
            return 0;
        }
        break;
    case WM_CLOSE:
        SaveCurrentNote();
        ShowWindow(hwnd_, SW_HIDE);
        return 0;
    default: break;
    }
    return DefWindowProcW(hwnd_, m, w, l);
}

} // namespace atrium
