#include "shell/productivity_store.h"

#include "log.h"
#include "shell/ole_drag.h"

#include <windows.h>
#include <winsqlite/winsqlite3.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace atrium {

namespace {

std::string WideToUtf8(const std::wstring& w)
{
    if (w.empty())
        return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0)
        return {};
    std::string out(size_t(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::wstring Utf8ToWide(const char* s, int len = -1)
{
    if (!s || len == 0)
        return {};
    const int inLen = len < 0 ? int(std::strlen(s)) : len;
    if (inLen <= 0)
        return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s, inLen, nullptr, 0);
    if (n <= 0)
        return {};
    std::wstring out(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s, inLen, out.data(), n);
    return out;
}

int64_t NowUnixSec()
{
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

std::wstring FormatMmSs(int sec)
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

struct Stmt {
    sqlite3_stmt* s = nullptr;
    ~Stmt()
    {
        if (s)
            sqlite3_finalize(s);
    }
    bool Prepare(sqlite3* db, const char* sql) { return sqlite3_prepare_v2(db, sql, -1, &s, nullptr) == SQLITE_OK; }
    void BindText(int idx, const std::wstring& w)
    {
        const std::string u = WideToUtf8(w);
        sqlite3_bind_text(s, idx, u.c_str(), int(u.size()), SQLITE_TRANSIENT);
    }
    std::wstring ColText(int idx) const
    {
        const auto* p = reinterpret_cast<const char*>(sqlite3_column_text(s, idx));
        const int bytes = sqlite3_column_bytes(s, idx);
        return Utf8ToWide(p, bytes);
    }
};

} // namespace

ProductivityStore::ProductivityStore()
{
    std::lock_guard g(mutex_);
    if (EnsureOpenLocked())
        LoadTimersLocked();
}

ProductivityStore::~ProductivityStore() { Shutdown(); }

void ProductivityStore::Shutdown()
{
    std::lock_guard g(mutex_);
    for (auto& t : timers_) {
        t.running = false;
        PersistTimerLocked(t);
    }
    CloseLocked();
}

void ProductivityStore::CloseLocked()
{
    if (db_) {
        sqlite3_close(db_);
        db_ = nullptr;
    }
}

bool ProductivityStore::EnsureOpenLocked()
{
    if (db_)
        return true;
    const std::wstring dir = AtriumDataDir();
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    const std::string dbPath = WideToUtf8(dir + L"\\island.db");
    if (sqlite3_open_v2(dbPath.c_str(), &db_, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) != SQLITE_OK) {
        Log(L"productivity: failed to open island.db");
        CloseLocked();
        return false;
    }
    sqlite3_exec(db_, "PRAGMA journal_mode=WAL; PRAGMA synchronous=NORMAL;", nullptr, nullptr, nullptr);
    const char* ddl =
        "CREATE TABLE IF NOT EXISTS todo_items ("
        "id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "title TEXT NOT NULL,"
        "done INTEGER NOT NULL DEFAULT 0,"
        "priority INTEGER NOT NULL DEFAULT 0,"
        "created_at INTEGER NOT NULL"
        ");"
        "CREATE TABLE IF NOT EXISTS timer_items ("
        "id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "label TEXT NOT NULL,"
        "countdown INTEGER NOT NULL DEFAULT 1,"
        "total_sec INTEGER NOT NULL DEFAULT 1500,"
        "current_sec INTEGER NOT NULL DEFAULT 1500"
        ");";
    if (sqlite3_exec(db_, ddl, nullptr, nullptr, nullptr) != SQLITE_OK) {
        CloseLocked();
        return false;
    }
    return true;
}

void ProductivityStore::LoadTimersLocked()
{
    timers_.clear();
    if (!db_)
        return;
    Stmt stmt;
    if (!stmt.Prepare(db_, "SELECT id, label, countdown, total_sec, current_sec FROM timer_items ORDER BY id ASC;"))
        return;
    while (sqlite3_step(stmt.s) == SQLITE_ROW) {
        TimerTask t;
        t.id = sqlite3_column_int64(stmt.s, 0);
        t.label = stmt.ColText(1);
        t.countdown = sqlite3_column_int(stmt.s, 2) != 0;
        t.totalSec = sqlite3_column_int(stmt.s, 3);
        t.currentSec = sqlite3_column_int(stmt.s, 4);
        t.running = false;
        timers_.push_back(std::move(t));
    }
}

void ProductivityStore::PersistTimerLocked(const TimerTask& t)
{
    if (!db_ || t.id <= 0)
        return;
    Stmt upd;
    if (upd.Prepare(db_, "UPDATE timer_items SET current_sec = ?1 WHERE id = ?2;")) {
        sqlite3_bind_int(upd.s, 1, t.currentSec);
        sqlite3_bind_int64(upd.s, 2, t.id);
        sqlite3_step(upd.s);
    }
}

std::vector<TodoItem> ProductivityStore::ListTodos() const
{
    std::vector<TodoItem> out;
    std::lock_guard g(mutex_);
    if (!const_cast<ProductivityStore*>(this)->EnsureOpenLocked())
        return out;
    Stmt stmt;
    if (!stmt.Prepare(db_, "SELECT id, title, done, priority, created_at FROM todo_items ORDER BY done ASC, priority DESC, created_at DESC;"))
        return out;
    while (sqlite3_step(stmt.s) == SQLITE_ROW) {
        TodoItem it;
        it.id = sqlite3_column_int64(stmt.s, 0);
        it.title = stmt.ColText(1);
        it.done = sqlite3_column_int(stmt.s, 2) != 0;
        it.priority = sqlite3_column_int(stmt.s, 3);
        it.createdAt = sqlite3_column_int64(stmt.s, 4);
        out.push_back(std::move(it));
    }
    return out;
}

int ProductivityStore::OpenTodoCount() const
{
    std::lock_guard g(mutex_);
    if (!const_cast<ProductivityStore*>(this)->EnsureOpenLocked())
        return 0;
    Stmt stmt;
    if (!stmt.Prepare(db_, "SELECT COUNT(*) FROM todo_items WHERE done = 0;"))
        return 0;
    return sqlite3_step(stmt.s) == SQLITE_ROW ? sqlite3_column_int(stmt.s, 0) : 0;
}

bool ProductivityStore::AddTodo(const std::wstring& title, int priority)
{
    if (title.empty())
        return false;
    bool ok = false;
    {
        std::lock_guard g(mutex_);
        if (!EnsureOpenLocked())
            return false;
        Stmt ins;
        if (ins.Prepare(db_, "INSERT INTO todo_items(title, done, priority, created_at) VALUES(?1, 0, ?2, ?3);")) {
            ins.BindText(1, title);
            sqlite3_bind_int(ins.s, 2, std::clamp(priority, 0, 2));
            sqlite3_bind_int64(ins.s, 3, NowUnixSec());
            ok = sqlite3_step(ins.s) == SQLITE_DONE;
        }
    }
    if (ok && onChanged)
        onChanged();
    return ok;
}

bool ProductivityStore::ToggleTodo(int64_t id)
{
    bool ok = false;
    {
        std::lock_guard g(mutex_);
        if (!EnsureOpenLocked())
            return false;
        Stmt upd;
        if (upd.Prepare(db_, "UPDATE todo_items SET done = 1 - done WHERE id = ?1;")) {
            sqlite3_bind_int64(upd.s, 1, id);
            ok = sqlite3_step(upd.s) == SQLITE_DONE;
        }
    }
    if (ok && onChanged)
        onChanged();
    return ok;
}

bool ProductivityStore::CyclePriority(int64_t id)
{
    bool ok = false;
    {
        std::lock_guard g(mutex_);
        if (!EnsureOpenLocked())
            return false;
        Stmt upd;
        if (upd.Prepare(db_, "UPDATE todo_items SET priority = (priority + 1) % 3 WHERE id = ?1;")) {
            sqlite3_bind_int64(upd.s, 1, id);
            ok = sqlite3_step(upd.s) == SQLITE_DONE;
        }
    }
    if (ok && onChanged)
        onChanged();
    return ok;
}

bool ProductivityStore::DeleteTodo(int64_t id)
{
    bool ok = false;
    {
        std::lock_guard g(mutex_);
        if (!EnsureOpenLocked())
            return false;
        Stmt del;
        if (del.Prepare(db_, "DELETE FROM todo_items WHERE id = ?1;")) {
            sqlite3_bind_int64(del.s, 1, id);
            ok = sqlite3_step(del.s) == SQLITE_DONE;
        }
    }
    if (ok && onChanged)
        onChanged();
    return ok;
}

bool ProductivityStore::ClearDoneTodos()
{
    bool ok = false;
    {
        std::lock_guard g(mutex_);
        if (!EnsureOpenLocked())
            return false;
        ok = sqlite3_exec(db_, "DELETE FROM todo_items WHERE done = 1;", nullptr, nullptr, nullptr) == SQLITE_OK;
    }
    if (ok && onChanged)
        onChanged();
    return ok;
}

std::wstring ProductivityStore::TodayDateStr()
{
    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t buf[16]{};
    swprintf_s(buf, L"%04d-%02d-%02d", st.wYear, st.wMonth, st.wDay);
    return buf;
}

std::wstring ProductivityStore::ShiftDateStr(const std::wstring& dateStr, int deltaDays)
{
    int y = 0, m = 0, d = 0;
    if (swscanf_s(dateStr.c_str(), L"%d-%d-%d", &y, &m, &d) != 3)
        return TodayDateStr();
    SYSTEMTIME st{};
    st.wYear = WORD(y);
    st.wMonth = WORD(m);
    st.wDay = WORD(d);
    st.wHour = 12;
    FILETIME ft{};
    if (!SystemTimeToFileTime(&st, &ft))
        return TodayDateStr();
    ULARGE_INTEGER uli{ft.dwLowDateTime, ft.dwHighDateTime};
    const int64_t deltaTicks = int64_t(deltaDays) * 86400LL * 10000000LL;
    uli.QuadPart = static_cast<ULONGLONG>(static_cast<int64_t>(uli.QuadPart) + deltaTicks);
    ft.dwLowDateTime = uli.LowPart;
    ft.dwHighDateTime = uli.HighPart;
    SYSTEMTIME out{};
    if (!FileTimeToSystemTime(&ft, &out))
        return TodayDateStr();
    wchar_t buf[16]{};
    swprintf_s(buf, L"%04d-%02d-%02d", out.wYear, out.wMonth, out.wDay);
    return buf;
}

std::wstring ProductivityStore::DailyNotePath(const std::wstring& dateStr)
{
    const std::wstring safe = dateStr.size() == 10 ? dateStr : TodayDateStr();
    return AtriumDataDir() + L"\\notes\\" + safe + L".md";
}

std::wstring ProductivityStore::LoadDailyNote(const std::wstring& dateStr) const
{
    const std::filesystem::path p(DailyNotePath(dateStr));
    std::ifstream f(p, std::ios::binary);
    if (!f)
        return {};
    std::string bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (bytes.size() >= 3 && static_cast<unsigned char>(bytes[0]) == 0xEF && static_cast<unsigned char>(bytes[1]) == 0xBB &&
        static_cast<unsigned char>(bytes[2]) == 0xBF)
        bytes.erase(0, 3);
    return Utf8ToWide(bytes.c_str(), int(bytes.size()));
}

bool ProductivityStore::SaveDailyNote(const std::wstring& dateStr, const std::wstring& content)
{
    const std::filesystem::path p(DailyNotePath(dateStr));
    std::error_code ec;
    std::filesystem::create_directories(p.parent_path(), ec);
    const std::string utf8 = WideToUtf8(content);
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    if (!f)
        return false;
    f.write(utf8.data(), std::streamsize(utf8.size()));
    return f.good();
}

std::vector<TimerTask> ProductivityStore::ListTimers() const
{
    std::lock_guard g(mutex_);
    return timers_;
}

bool ProductivityStore::AddTimer(const std::wstring& label, int minutes, bool countdown)
{
    const int total = countdown ? std::clamp(minutes, 1, 720) * 60 : 0;
    const std::wstring lbl = label.empty() ? (countdown ? std::to_wstring(minutes) + L"m Timer" : L"Stopwatch") : label;
    bool ok = false;
    {
        std::lock_guard g(mutex_);
        if (!EnsureOpenLocked())
            return false;
        Stmt ins;
        if (ins.Prepare(db_, "INSERT INTO timer_items(label, countdown, total_sec, current_sec) VALUES(?1, ?2, ?3, ?4);")) {
            ins.BindText(1, lbl);
            sqlite3_bind_int(ins.s, 2, countdown ? 1 : 0);
            sqlite3_bind_int(ins.s, 3, total);
            sqlite3_bind_int(ins.s, 4, total);
            if (sqlite3_step(ins.s) == SQLITE_DONE) {
                TimerTask t;
                t.id = sqlite3_last_insert_rowid(db_);
                t.label = lbl;
                t.countdown = countdown;
                t.totalSec = total;
                t.currentSec = total;
                t.running = true;
                timers_.push_back(std::move(t));
                ok = true;
            }
        }
    }
    if (ok && onChanged)
        onChanged();
    return ok;
}

bool ProductivityStore::ToggleTimer(int64_t id)
{
    bool ok = false;
    {
        std::lock_guard g(mutex_);
        for (auto& t : timers_) {
            if (t.id == id) {
                if (t.countdown && t.currentSec <= 0)
                    t.currentSec = t.totalSec;
                t.running = !t.running;
                PersistTimerLocked(t);
                ok = true;
                break;
            }
        }
    }
    if (ok && onChanged)
        onChanged();
    return ok;
}

bool ProductivityStore::ResetTimer(int64_t id)
{
    bool ok = false;
    {
        std::lock_guard g(mutex_);
        for (auto& t : timers_) {
            if (t.id == id) {
                t.running = false;
                t.currentSec = t.countdown ? t.totalSec : 0;
                PersistTimerLocked(t);
                ok = true;
                break;
            }
        }
    }
    if (ok && onChanged)
        onChanged();
    return ok;
}

bool ProductivityStore::DeleteTimer(int64_t id)
{
    bool ok = false;
    {
        std::lock_guard g(mutex_);
        if (EnsureOpenLocked()) {
            Stmt del;
            if (del.Prepare(db_, "DELETE FROM timer_items WHERE id = ?1;")) {
                sqlite3_bind_int64(del.s, 1, id);
                sqlite3_step(del.s);
            }
        }
        ok = std::erase_if(timers_, [&](const TimerTask& t) { return t.id == id; }) > 0;
    }
    if (ok && onChanged)
        onChanged();
    return ok;
}

bool ProductivityStore::HasRunningTimer() const
{
    std::lock_guard g(mutex_);
    return std::ranges::any_of(timers_, &TimerTask::running);
}

std::wstring ProductivityStore::ActiveTimerSummary() const
{
    std::lock_guard g(mutex_);
    for (const auto& t : timers_) {
        if (t.running)
            return L"⏱ " + FormatMmSs(t.currentSec);
    }
    return {};
}

void ProductivityStore::TickOneSecond(std::vector<std::wstring>& finishedLabelsOut)
{
    finishedLabelsOut.clear();
    bool anyRunning = false;
    {
        std::lock_guard g(mutex_);
        for (auto& t : timers_) {
            if (!t.running)
                continue;
            anyRunning = true;
            if (t.countdown) {
                if (t.currentSec > 0)
                    --t.currentSec;
                if (t.currentSec <= 0) {
                    t.currentSec = 0;
                    t.running = false;
                    PersistTimerLocked(t);
                    finishedLabelsOut.push_back(t.label);
                }
            } else {
                ++t.currentSec;
            }
        }
    }
    if (anyRunning && onChanged)
        onChanged();
}

} // namespace atrium
