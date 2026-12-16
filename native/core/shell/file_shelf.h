// SQLite path-only File Transit Shelf store: never copies or deletes user files on disk.
#pragma once

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

struct sqlite3;

namespace atrium {

struct ShelfItem {
    int64_t id = 0;
    std::wstring path;
    std::wstring name;
    bool isDir = false;
    int64_t sizeBytes = 0;
    int64_t addedAt = 0;
    bool exists = true;
};

class FileShelfStore {
public:
    FileShelfStore();
    ~FileShelfStore();
    FileShelfStore(const FileShelfStore&) = delete;
    FileShelfStore& operator=(const FileShelfStore&) = delete;

    std::function<void()> onChanged;

    void Apply(bool enabled, int cleanDays);
    void Shutdown();

    bool Enabled() const;
    int AddPaths(const std::vector<std::wstring>& paths);
    std::vector<ShelfItem> List() const;
    std::vector<std::wstring> AllExistingPaths() const;
    bool Remove(int64_t id);
    bool Clear();

private:
    bool EnsureOpenLocked();
    void CloseLocked();
    void CleanExpiredLocked();

    mutable std::mutex mutex_;
    sqlite3* db_ = nullptr;
    bool enabled_ = true;
    int cleanDays_ = 7;
};

} // namespace atrium
