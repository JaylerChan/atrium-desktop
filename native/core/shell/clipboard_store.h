// SQLite-backed clipboard history (text, images encoded as PNG, and CF_HDROP file lists).
#pragma once

#include <windows.h>

#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

struct sqlite3;

namespace atrium {

struct ClipboardEntry {
    int64_t id = 0;
    std::wstring kind;    // "text" | "image" | "files"
    std::wstring content; // full text, PNG path (for image), or \n-separated file paths (for files)
    std::wstring preview; // 1-line compact preview text
    std::wstring note;
    std::wstring hash;
    bool pinned = false;
    int64_t createdAt = 0;
    int64_t updatedAt = 0;
};

class ClipboardStore {
public:
    ClipboardStore();
    ~ClipboardStore();
    ClipboardStore(const ClipboardStore&) = delete;
    ClipboardStore& operator=(const ClipboardStore&) = delete;

    std::function<void()> onChanged;

    void Apply(bool enabled, int maxEntries, int retentionDays = 7);
    void Shutdown();

    // Call on WM_CLIPBOARDUPDATE. Safe to call when disabled (no-op).
    void OnClipboardUpdate(HWND owner);

    // Search/filter query (filterKind: "" | "text" | "image" | "files" | "pinned").
    std::vector<ClipboardEntry> Query(const std::wstring& search = L"", const std::wstring& filterKind = L"", int limit = 120) const;
    std::optional<ClipboardEntry> Get(int64_t id) const;
    int Count() const;

    bool CopyToClipboard(int64_t id, HWND owner);
    bool TogglePin(int64_t id);
    bool SetNote(int64_t id, const std::wstring& note);
    bool DeleteItem(int64_t id);
    bool ClearUnpinned();

private:
    bool EnsureOpenLocked();
    void CloseLocked();
    void PruneLocked();
    bool UpsertItem(const std::wstring& kind, const std::wstring& content, const std::wstring& preview, const std::wstring& hash);

    mutable std::mutex mutex_;
    sqlite3* db_ = nullptr;
    bool enabled_ = true;
    int maxEntries_ = 200;
    int retentionDays_ = 7;
    ULONGLONG ignoreUntilTick_ = 0;
    std::wstring lastSignature_;
    ULONGLONG lastTick_ = 0;
};

} // namespace atrium
