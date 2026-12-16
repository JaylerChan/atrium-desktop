#include "shell/file_shelf.h"

#include "log.h"
#include "shell/ole_drag.h"

#include <windows.h>
#include <winsqlite/winsqlite3.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>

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

FileShelfStore::FileShelfStore() = default;
FileShelfStore::~FileShelfStore() { Shutdown(); }

void FileShelfStore::Shutdown()
{
    std::lock_guard g(mutex_);
    CloseLocked();
}

void FileShelfStore::CloseLocked()
{
    if (db_) {
        sqlite3_close(db_);
        db_ = nullptr;
    }
}

bool FileShelfStore::EnsureOpenLocked()
{
    if (db_)
        return true;
    const std::wstring dir = AtriumDataDir();
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    const std::string dbPath = WideToUtf8(dir + L"\\island.db");
    if (sqlite3_open_v2(dbPath.c_str(), &db_, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) != SQLITE_OK) {
        Log(L"shelf: failed to open island.db: %S", db_ ? sqlite3_errmsg(db_) : "unknown");
        CloseLocked();
        return false;
    }
    sqlite3_exec(db_, "PRAGMA journal_mode=WAL; PRAGMA synchronous=NORMAL;", nullptr, nullptr, nullptr);
    const char* ddl =
        "CREATE TABLE IF NOT EXISTS shelf_items ("
        "id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "path TEXT NOT NULL UNIQUE,"
        "name TEXT NOT NULL,"
        "is_dir INTEGER NOT NULL,"
        "size_bytes INTEGER NOT NULL,"
        "added_at INTEGER NOT NULL"
        ");"
        "CREATE INDEX IF NOT EXISTS idx_shelf_added ON shelf_items(added_at DESC);";
    if (sqlite3_exec(db_, ddl, nullptr, nullptr, nullptr) != SQLITE_OK) {
        Log(L"shelf: DDL failed: %S", sqlite3_errmsg(db_));
        CloseLocked();
        return false;
    }
    return true;
}

void FileShelfStore::Apply(bool enabled, int cleanDays)
{
    std::lock_guard g(mutex_);
    enabled_ = enabled;
    cleanDays_ = (cleanDays == 0 || cleanDays == 1 || cleanDays == 7 || cleanDays == 30) ? cleanDays : 7;
    if (enabled_ && EnsureOpenLocked())
        CleanExpiredLocked();
}

bool FileShelfStore::Enabled() const
{
    std::lock_guard g(mutex_);
    return enabled_;
}

void FileShelfStore::CleanExpiredLocked()
{
    if (!db_ || cleanDays_ <= 0)
        return;
    const int64_t cutoff = NowUnixSec() - int64_t(cleanDays_) * 86400LL;
    Stmt del;
    if (del.Prepare(db_, "DELETE FROM shelf_items WHERE added_at < ?1;")) {
        sqlite3_bind_int64(del.s, 1, cutoff);
        sqlite3_step(del.s);
    }
}

int FileShelfStore::AddPaths(const std::vector<std::wstring>& paths)
{
    int added = 0;
    {
        std::lock_guard g(mutex_);
        if (!enabled_ || !EnsureOpenLocked())
            return 0;
        const int64_t now = NowUnixSec();
        for (const auto& raw : paths) {
            if (raw.empty())
                continue;
            WIN32_FILE_ATTRIBUTE_DATA attr{};
            if (!GetFileAttributesExW(raw.c_str(), GetFileExInfoStandard, &attr))
                continue;
            const bool isDir = (attr.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            const int64_t sizeBytes = isDir ? 0 : (int64_t(attr.nFileSizeHigh) << 32) | int64_t(attr.nFileSizeLow);
            std::wstring name = std::filesystem::path(raw).filename().wstring();
            if (name.empty())
                name = raw;

            Stmt ins;
            if (ins.Prepare(db_, "INSERT INTO shelf_items(path, name, is_dir, size_bytes, added_at) VALUES(?1, ?2, ?3, ?4, ?5) "
                                 "ON CONFLICT(path) DO UPDATE SET name=excluded.name, is_dir=excluded.is_dir, size_bytes=excluded.size_bytes, added_at=excluded.added_at;")) {
                ins.BindText(1, raw);
                ins.BindText(2, name);
                sqlite3_bind_int(ins.s, 3, isDir ? 1 : 0);
                sqlite3_bind_int64(ins.s, 4, sizeBytes);
                sqlite3_bind_int64(ins.s, 5, now);
                if (sqlite3_step(ins.s) == SQLITE_DONE)
                    ++added;
            }
        }
    }
    if (added > 0 && onChanged)
        onChanged();
    return added;
}

std::vector<ShelfItem> FileShelfStore::List() const
{
    std::vector<ShelfItem> out;
    std::lock_guard g(mutex_);
    if (!const_cast<FileShelfStore*>(this)->EnsureOpenLocked())
        return out;
    Stmt stmt;
    if (!stmt.Prepare(db_, "SELECT id, path, name, is_dir, size_bytes, added_at FROM shelf_items ORDER BY added_at DESC LIMIT 80;"))
        return out;
    while (sqlite3_step(stmt.s) == SQLITE_ROW) {
        ShelfItem item;
        item.id = sqlite3_column_int64(stmt.s, 0);
        item.path = stmt.ColText(1);
        item.name = stmt.ColText(2);
        item.isDir = sqlite3_column_int(stmt.s, 3) != 0;
        item.sizeBytes = sqlite3_column_int64(stmt.s, 4);
        item.addedAt = sqlite3_column_int64(stmt.s, 5);
        item.exists = GetFileAttributesW(item.path.c_str()) != INVALID_FILE_ATTRIBUTES;
        out.push_back(std::move(item));
    }
    return out;
}

std::vector<std::wstring> FileShelfStore::AllExistingPaths() const
{
    std::vector<std::wstring> out;
    for (const auto& item : List()) {
        if (item.exists)
            out.push_back(item.path);
    }
    return out;
}

bool FileShelfStore::Remove(int64_t id)
{
    bool ok = false;
    {
        std::lock_guard g(mutex_);
        if (!EnsureOpenLocked())
            return false;
        Stmt del;
        if (del.Prepare(db_, "DELETE FROM shelf_items WHERE id = ?1;")) {
            sqlite3_bind_int64(del.s, 1, id);
            ok = sqlite3_step(del.s) == SQLITE_DONE;
        }
    }
    if (ok && onChanged)
        onChanged();
    return ok;
}

bool FileShelfStore::Clear()
{
    bool ok = false;
    {
        std::lock_guard g(mutex_);
        if (!EnsureOpenLocked())
            return false;
        ok = sqlite3_exec(db_, "DELETE FROM shelf_items;", nullptr, nullptr, nullptr) == SQLITE_OK;
    }
    if (ok && onChanged)
        onChanged();
    return ok;
}

} // namespace atrium
