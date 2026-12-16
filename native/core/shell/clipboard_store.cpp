#include "shell/clipboard_store.h"

#include "log.h"
#include "shell/ole_drag.h"

#include <shellapi.h>
#include <shlobj.h>
#include <wincodec.h>
#include <winrt/base.h>
#include <winsqlite/winsqlite3.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <set>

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

std::wstring Fnv1aHex(const void* data, size_t len)
{
    uint64_t h = 14695981039346656037ULL;
    const auto* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < len; ++i) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    wchar_t buf[17]{};
    swprintf_s(buf, L"%016llx", static_cast<unsigned long long>(h));
    return buf;
}

std::wstring ToLower(std::wstring s)
{
    for (wchar_t& ch : s)
        ch = wchar_t(std::towlower(ch));
    return s;
}

std::wstring MakeTextPreview(const std::wstring& text)
{
    std::wstring out;
    out.reserve(std::min<size_t>(text.size(), 220));
    bool prevSpace = true;
    for (wchar_t ch : text) {
        if (ch == L'\r' || ch == L'\n' || ch == L'\t' || ch == L' ') {
            if (!prevSpace) {
                out.push_back(L' ');
                prevSpace = true;
            }
        } else {
            out.push_back(ch);
            prevSpace = false;
        }
        if (out.size() >= 180)
            break;
    }
    while (!out.empty() && out.back() == L' ')
        out.pop_back();
    if (text.size() > 180 && out.size() >= 180)
        out += L"…";
    return out;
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

std::wstring MakeFilesPreview(const std::vector<std::wstring>& paths)
{
    if (paths.empty())
        return {};
    const std::filesystem::path first(paths.front());
    std::wstring name = first.filename().wstring();
    if (name.empty())
        name = paths.front();
    if (paths.size() == 1)
        return name;
    return name + L" (+" + std::to_wstring(paths.size() - 1) + L")";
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

bool CaptureHbitmapToPng(HBITMAP hbmp, const std::wstring& dir, std::wstring& pathOut, std::wstring& previewOut, std::wstring& hashOut)
{
    if (!hbmp)
        return false;
    winrt::com_ptr<IWICImagingFactory> factory;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(factory.put()))))
        return false;

    winrt::com_ptr<IWICBitmap> bmp;
    if (FAILED(factory->CreateBitmapFromHBITMAP(hbmp, nullptr, WICBitmapIgnoreAlpha, bmp.put())))
        return false;

    UINT width = 0, height = 0;
    bmp->GetSize(&width, &height);
    if (width == 0 || height == 0)
        return false;

    winrt::com_ptr<IStream> memStream;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, memStream.put())))
        return false;

    winrt::com_ptr<IWICBitmapEncoder> encoder;
    if (FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, encoder.put())))
        return false;
    if (FAILED(encoder->Initialize(memStream.get(), WICBitmapEncoderNoCache)))
        return false;

    winrt::com_ptr<IWICBitmapFrameEncode> frame;
    if (FAILED(encoder->CreateNewFrame(frame.put(), nullptr)))
        return false;
    if (FAILED(frame->Initialize(nullptr)) || FAILED(frame->SetSize(width, height)))
        return false;
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
    frame->SetPixelFormat(&fmt);
    if (FAILED(frame->WriteSource(bmp.get(), nullptr)) || FAILED(frame->Commit()) || FAILED(encoder->Commit()))
        return false;

    HGLOBAL hMem = nullptr;
    if (FAILED(GetHGlobalFromStream(memStream.get(), &hMem)) || !hMem)
        return false;
    const size_t size = GlobalSize(hMem);
    if (size == 0)
        return false;
    const void* raw = GlobalLock(hMem);
    if (!raw)
        return false;

    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    hashOut = Fnv1aHex(raw, size);
    pathOut = dir + L"\\img_" + std::to_wstring(NowUnixSec()) + L"_" + hashOut + L".png";
    previewOut = std::to_wstring(width) + L" × " + std::to_wstring(height) + L" PNG";

    bool wrote = false;
    if (GetFileAttributesW(pathOut.c_str()) == INVALID_FILE_ATTRIBUTES) {
        std::ofstream f(std::filesystem::path(pathOut), std::ios::binary);
        if (f) {
            f.write(static_cast<const char*>(raw), std::streamsize(size));
            wrote = f.good();
        }
    } else {
        wrote = true;
    }
    GlobalUnlock(hMem);
    return wrote;
}

HGLOBAL LoadPngAsDibGlobal(const std::wstring& pngPath)
{
    winrt::com_ptr<IWICImagingFactory> factory;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(factory.put()))))
        return nullptr;

    winrt::com_ptr<IWICBitmapDecoder> decoder;
    if (FAILED(factory->CreateDecoderFromFilename(pngPath.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, decoder.put())))
        return nullptr;

    winrt::com_ptr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, frame.put())))
        return nullptr;

    UINT w = 0, h = 0;
    frame->GetSize(&w, &h);
    if (w == 0 || h == 0)
        return nullptr;

    winrt::com_ptr<IWICFormatConverter> conv;
    if (FAILED(factory->CreateFormatConverter(conv.put())))
        return nullptr;
    if (FAILED(conv->Initialize(frame.get(), GUID_WICPixelFormat32bppBGR, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom)))
        return nullptr;

    const UINT stride = w * 4;
    const size_t pixelBytes = size_t(stride) * size_t(h);
    std::vector<uint8_t> topDown(pixelBytes);
    if (FAILED(conv->CopyPixels(nullptr, stride, UINT(pixelBytes), topDown.data())))
        return nullptr;

    const size_t total = sizeof(BITMAPINFOHEADER) + pixelBytes;
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, total);
    if (!mem)
        return nullptr;
    void* dstRaw = GlobalLock(mem);
    if (!dstRaw) {
        GlobalFree(mem);
        return nullptr;
    }
    auto* hdr = static_cast<BITMAPINFOHEADER*>(dstRaw);
    std::memset(hdr, 0, sizeof(BITMAPINFOHEADER));
    hdr->biSize = sizeof(BITMAPINFOHEADER);
    hdr->biWidth = LONG(w);
    hdr->biHeight = LONG(h); // bottom-up DIB
    hdr->biPlanes = 1;
    hdr->biBitCount = 32;
    hdr->biCompression = BI_RGB;
    hdr->biSizeImage = DWORD(pixelBytes);

    auto* dstPixels = static_cast<uint8_t*>(dstRaw) + sizeof(BITMAPINFOHEADER);
    for (UINT row = 0; row < h; ++row) {
        const uint8_t* srcRow = topDown.data() + size_t(h - 1 - row) * stride;
        std::memcpy(dstPixels + size_t(row) * stride, srcRow, stride);
    }
    GlobalUnlock(mem);
    return mem;
}

HGLOBAL MakeHdropGlobalFromList(const std::vector<std::wstring>& paths)
{
    size_t chars = 1;
    for (const auto& p : paths)
        chars += p.size() + 1;
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DROPFILES) + chars * sizeof(wchar_t));
    if (!mem)
        return nullptr;
    if (void* raw = GlobalLock(mem)) {
        auto* df = static_cast<DROPFILES*>(raw);
        df->pFiles = sizeof(DROPFILES);
        df->fWide = TRUE;
        auto* dst = reinterpret_cast<wchar_t*>(static_cast<uint8_t*>(raw) + sizeof(DROPFILES));
        for (const auto& p : paths) {
            std::memcpy(dst, p.data(), p.size() * sizeof(wchar_t));
            dst += p.size();
            *dst++ = L'\0';
        }
        *dst = L'\0';
        GlobalUnlock(mem);
    }
    return mem;
}

} // namespace

ClipboardStore::ClipboardStore() = default;
ClipboardStore::~ClipboardStore() { Shutdown(); }

void ClipboardStore::Shutdown()
{
    std::lock_guard g(mutex_);
    CloseLocked();
}

void ClipboardStore::CloseLocked()
{
    if (db_) {
        sqlite3_close(db_);
        db_ = nullptr;
    }
}

bool ClipboardStore::EnsureOpenLocked()
{
    if (db_)
        return true;
    const std::wstring dir = AtriumDataDir();
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    const std::string dbPath = WideToUtf8(dir + L"\\island.db");
    if (sqlite3_open_v2(dbPath.c_str(), &db_, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) != SQLITE_OK) {
        Log(L"clipboard: failed to open island.db: %S", db_ ? sqlite3_errmsg(db_) : "unknown");
        CloseLocked();
        return false;
    }
    sqlite3_exec(db_, "PRAGMA journal_mode=WAL; PRAGMA synchronous=NORMAL;", nullptr, nullptr, nullptr);
    const char* ddl =
        "CREATE TABLE IF NOT EXISTS clipboard_items ("
        "id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "kind TEXT NOT NULL,"
        "content TEXT NOT NULL,"
        "preview TEXT NOT NULL,"
        "note TEXT NOT NULL DEFAULT '',"
        "hash TEXT NOT NULL,"
        "pinned INTEGER NOT NULL DEFAULT 0,"
        "created_at INTEGER NOT NULL,"
        "updated_at INTEGER NOT NULL"
        ");"
        "CREATE INDEX IF NOT EXISTS idx_clip_kind_hash ON clipboard_items(kind, hash);"
        "CREATE INDEX IF NOT EXISTS idx_clip_pin_time ON clipboard_items(pinned DESC, updated_at DESC);";
    if (sqlite3_exec(db_, ddl, nullptr, nullptr, nullptr) != SQLITE_OK) {
        Log(L"clipboard: DDL failed: %S", sqlite3_errmsg(db_));
        CloseLocked();
        return false;
    }
    return true;
}

void ClipboardStore::Apply(bool enabled, int maxEntries, int retentionDays)
{
    std::lock_guard g(mutex_);
    enabled_ = enabled;
    maxEntries_ = std::clamp(maxEntries, 20, 1000);
    retentionDays_ = (retentionDays == 0 || retentionDays == 1 || retentionDays == 7 || retentionDays == 30) ? retentionDays : 7;
    if (enabled_ && EnsureOpenLocked())
        PruneLocked();
}

void ClipboardStore::PruneLocked()
{
    if (!db_)
        return;
    if (retentionDays_ > 0) {
        const int64_t cutoff = NowUnixSec() - int64_t(retentionDays_) * 86400LL;
        Stmt exp;
        if (exp.Prepare(db_, "DELETE FROM clipboard_items WHERE pinned = 0 AND updated_at < ?1;")) {
            sqlite3_bind_int64(exp.s, 1, cutoff);
            sqlite3_step(exp.s);
        }
    }
    Stmt stmt;
    if (stmt.Prepare(db_, "DELETE FROM clipboard_items WHERE pinned = 0 AND id NOT IN ("
                          "SELECT id FROM clipboard_items WHERE pinned = 0 ORDER BY updated_at DESC LIMIT ?1);")) {
        sqlite3_bind_int(stmt.s, 1, maxEntries_);
        sqlite3_step(stmt.s);
    }

    // Remove orphaned img_*.png cache files strictly inside <DataDir>\clipboard\.
    std::set<std::wstring> kept;
    Stmt imgs;
    if (imgs.Prepare(db_, "SELECT content FROM clipboard_items WHERE kind = 'image';")) {
        while (sqlite3_step(imgs.s) == SQLITE_ROW)
            kept.insert(ToLower(imgs.ColText(0)));
    }
    const std::filesystem::path imgDir(AtriumDataDir() + L"\\clipboard");
    std::error_code ec;
    if (!std::filesystem::exists(imgDir, ec))
        return;
    const auto nowFt = std::filesystem::file_time_type::clock::now();
    for (const auto& entry : std::filesystem::directory_iterator(imgDir, ec)) {
        if (!entry.is_regular_file(ec))
            continue;
        const std::wstring nameLow = ToLower(entry.path().filename().wstring());
        if (!nameLow.starts_with(L"img_") || !nameLow.ends_with(L".png"))
            continue;
        const std::wstring fullLow = ToLower(entry.path().wstring());
        if (kept.contains(fullLow))
            continue;
        const auto mtime = entry.last_write_time(ec);
        if (!ec && (nowFt - mtime) > std::chrono::seconds(60))
            DeleteFileW(entry.path().c_str());
    }
}

bool ClipboardStore::UpsertItem(const std::wstring& kind, const std::wstring& content, const std::wstring& preview, const std::wstring& hash)
{
    if (content.empty() || hash.empty())
        return false;
    bool notify = false;
    {
        std::lock_guard g(mutex_);
        if (!enabled_ || !EnsureOpenLocked())
            return false;

        const ULONGLONG nowMs = GetTickCount64();
        const std::wstring sig = kind + L":" + hash;
        if (sig == lastSignature_ && (nowMs - lastTick_) < 400)
            return false;
        lastSignature_ = sig;
        lastTick_ = nowMs;

        const int64_t now = NowUnixSec();
        int64_t existingId = 0;
        {
            Stmt find;
            if (find.Prepare(db_, "SELECT id FROM clipboard_items WHERE kind = ?1 AND hash = ?2 LIMIT 1;")) {
                find.BindText(1, kind);
                find.BindText(2, hash);
                if (sqlite3_step(find.s) == SQLITE_ROW)
                    existingId = sqlite3_column_int64(find.s, 0);
            }
        }

        if (existingId > 0) {
            Stmt upd;
            if (upd.Prepare(db_, "UPDATE clipboard_items SET updated_at = ?1, content = ?2, preview = ?3 WHERE id = ?4;")) {
                sqlite3_bind_int64(upd.s, 1, now);
                upd.BindText(2, content);
                upd.BindText(3, preview);
                sqlite3_bind_int64(upd.s, 4, existingId);
                notify = sqlite3_step(upd.s) == SQLITE_DONE;
            }
        } else {
            Stmt ins;
            if (ins.Prepare(db_, "INSERT INTO clipboard_items(kind, content, preview, note, hash, pinned, created_at, updated_at) "
                                 "VALUES(?1, ?2, ?3, '', ?4, 0, ?5, ?5);")) {
                ins.BindText(1, kind);
                ins.BindText(2, content);
                ins.BindText(3, preview);
                ins.BindText(4, hash);
                sqlite3_bind_int64(ins.s, 5, now);
                notify = sqlite3_step(ins.s) == SQLITE_DONE;
            }
            if (notify)
                PruneLocked();
        }
    }
    if (notify && onChanged)
        onChanged();
    return notify;
}

void ClipboardStore::OnClipboardUpdate(HWND owner)
{
    {
        std::lock_guard g(mutex_);
        if (!enabled_ || GetTickCount64() < ignoreUntilTick_)
            return;
    }

    const bool hasDrop = IsClipboardFormatAvailable(CF_HDROP) != FALSE;
    const bool hasBmp = IsClipboardFormatAvailable(CF_BITMAP) != FALSE;
    const bool hasText = IsClipboardFormatAvailable(CF_UNICODETEXT) != FALSE;
    if (!hasDrop && !hasBmp && !hasText)
        return;

    if (!OpenClipboard(owner))
        return;

    std::wstring kind, content, preview, hash;
    if (hasDrop) {
        if (HANDLE h = GetClipboardData(CF_HDROP)) {
            const auto drop = static_cast<HDROP>(h);
            const UINT count = DragQueryFileW(drop, 0xFFFFFFFFu, nullptr, 0);
            std::vector<std::wstring> paths;
            for (UINT i = 0; i < count && i < 64; ++i) {
                const UINT chars = DragQueryFileW(drop, i, nullptr, 0);
                if (chars == 0 || chars > 4096)
                    continue;
                std::wstring p(size_t(chars) + 1, L'\0');
                DragQueryFileW(drop, i, p.data(), chars + 1);
                p.resize(chars);
                if (!p.empty()) {
                    if (!content.empty())
                        content.push_back(L'\n');
                    content += p;
                    paths.push_back(std::move(p));
                }
            }
            if (!paths.empty()) {
                kind = L"files";
                preview = MakeFilesPreview(paths);
                const std::string utf8 = WideToUtf8(content);
                hash = Fnv1aHex(utf8.data(), utf8.size());
            }
        }
    } else if (hasBmp) {
        if (auto* hbmp = static_cast<HBITMAP>(GetClipboardData(CF_BITMAP))) {
            const std::wstring imgDir = AtriumDataDir() + L"\\clipboard";
            if (CaptureHbitmapToPng(hbmp, imgDir, content, preview, hash))
                kind = L"image";
        }
    } else if (hasText) {
        if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
            if (const auto* ptr = static_cast<const wchar_t*>(GlobalLock(h))) {
                const size_t maxChars = 256 * 1024;
                const size_t rawLen = wcsnlen(ptr, maxChars);
                std::wstring text(ptr, rawLen);
                GlobalUnlock(h);
                if (!text.empty() && !MakeTextPreview(text).empty()) {
                    kind = L"text";
                    preview = MakeTextPreview(text);
                    const std::string utf8 = WideToUtf8(text);
                    hash = Fnv1aHex(utf8.data(), utf8.size());
                    content = std::move(text);
                }
            }
        }
    }
    CloseClipboard();

    if (!kind.empty())
        UpsertItem(kind, content, preview, hash);
}

std::vector<ClipboardEntry> ClipboardStore::Query(const std::wstring& search, const std::wstring& filterKind, int limit) const
{
    std::vector<ClipboardEntry> out;
    std::lock_guard g(mutex_);
    if (!const_cast<ClipboardStore*>(this)->EnsureOpenLocked())
        return out;

    const std::wstring qLower = ToLower(search);
    Stmt stmt;
    if (!stmt.Prepare(db_, "SELECT id, kind, content, preview, note, hash, pinned, created_at, updated_at "
                           "FROM clipboard_items ORDER BY pinned DESC, updated_at DESC LIMIT 400;"))
        return out;

    while (sqlite3_step(stmt.s) == SQLITE_ROW) {
        ClipboardEntry e;
        e.id = sqlite3_column_int64(stmt.s, 0);
        e.kind = stmt.ColText(1);
        e.content = stmt.ColText(2);
        e.preview = stmt.ColText(3);
        e.note = stmt.ColText(4);
        e.hash = stmt.ColText(5);
        e.pinned = sqlite3_column_int(stmt.s, 6) != 0;
        e.createdAt = sqlite3_column_int64(stmt.s, 7);
        e.updatedAt = sqlite3_column_int64(stmt.s, 8);

        if (!filterKind.empty()) {
            if (filterKind == L"pinned") {
                if (!e.pinned)
                    continue;
            } else if (e.kind != filterKind) {
                continue;
            }
        }
        if (!qLower.empty()) {
            const bool match = ToLower(e.preview).find(qLower) != std::wstring::npos || ToLower(e.note).find(qLower) != std::wstring::npos ||
                               (e.kind != L"image" && ToLower(e.content).find(qLower) != std::wstring::npos);
            if (!match)
                continue;
        }
        out.push_back(std::move(e));
        if (int(out.size()) >= limit)
            break;
    }
    return out;
}

std::optional<ClipboardEntry> ClipboardStore::Get(int64_t id) const
{
    std::lock_guard g(mutex_);
    if (!const_cast<ClipboardStore*>(this)->EnsureOpenLocked())
        return std::nullopt;
    Stmt stmt;
    if (!stmt.Prepare(db_, "SELECT id, kind, content, preview, note, hash, pinned, created_at, updated_at FROM clipboard_items WHERE id = ?1;"))
        return std::nullopt;
    sqlite3_bind_int64(stmt.s, 1, id);
    if (sqlite3_step(stmt.s) != SQLITE_ROW)
        return std::nullopt;
    ClipboardEntry e;
    e.id = sqlite3_column_int64(stmt.s, 0);
    e.kind = stmt.ColText(1);
    e.content = stmt.ColText(2);
    e.preview = stmt.ColText(3);
    e.note = stmt.ColText(4);
    e.hash = stmt.ColText(5);
    e.pinned = sqlite3_column_int(stmt.s, 6) != 0;
    e.createdAt = sqlite3_column_int64(stmt.s, 7);
    e.updatedAt = sqlite3_column_int64(stmt.s, 8);
    return e;
}

int ClipboardStore::Count() const
{
    std::lock_guard g(mutex_);
    if (!const_cast<ClipboardStore*>(this)->EnsureOpenLocked())
        return 0;
    Stmt stmt;
    if (!stmt.Prepare(db_, "SELECT COUNT(*) FROM clipboard_items;"))
        return 0;
    return sqlite3_step(stmt.s) == SQLITE_ROW ? sqlite3_column_int(stmt.s, 0) : 0;
}

bool ClipboardStore::CopyToClipboard(int64_t id, HWND owner)
{
    const auto item = Get(id);
    if (!item)
        return false;

    {
        std::lock_guard g(mutex_);
        ignoreUntilTick_ = GetTickCount64() + 1200;
    }

    if (!OpenClipboard(owner))
        return false;
    EmptyClipboard();
    bool ok = false;
    if (item->kind == L"text") {
        const size_t bytes = (item->content.size() + 1) * sizeof(wchar_t);
        if (HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
            if (void* p = GlobalLock(mem)) {
                std::memcpy(p, item->content.data(), item->content.size() * sizeof(wchar_t));
                static_cast<wchar_t*>(p)[item->content.size()] = L'\0';
                GlobalUnlock(mem);
            }
            ok = SetClipboardData(CF_UNICODETEXT, mem) != nullptr;
        }
    } else if (item->kind == L"files") {
        const auto paths = SplitLines(item->content);
        if (HGLOBAL mem = MakeHdropGlobalFromList(paths))
            ok = SetClipboardData(CF_HDROP, mem) != nullptr;
    } else if (item->kind == L"image") {
        if (HGLOBAL dib = LoadPngAsDibGlobal(item->content))
            ok = SetClipboardData(CF_DIB, dib) != nullptr;
        if (GetFileAttributesW(item->content.c_str()) != INVALID_FILE_ATTRIBUTES) {
            if (HGLOBAL hd = MakeHdropGlobalFromList({item->content}))
                ok = SetClipboardData(CF_HDROP, hd) != nullptr || ok;
        }
    }
    CloseClipboard();

    if (ok) {
        {
            std::lock_guard g(mutex_);
            if (EnsureOpenLocked()) {
                Stmt upd;
                if (upd.Prepare(db_, "UPDATE clipboard_items SET updated_at = ?1 WHERE id = ?2;")) {
                    sqlite3_bind_int64(upd.s, 1, NowUnixSec());
                    sqlite3_bind_int64(upd.s, 2, id);
                    sqlite3_step(upd.s);
                }
            }
        }
        if (onChanged)
            onChanged();
    }
    return ok;
}

bool ClipboardStore::TogglePin(int64_t id)
{
    bool ok = false;
    {
        std::lock_guard g(mutex_);
        if (!EnsureOpenLocked())
            return false;
        Stmt upd;
        if (upd.Prepare(db_, "UPDATE clipboard_items SET pinned = 1 - pinned WHERE id = ?1;")) {
            sqlite3_bind_int64(upd.s, 1, id);
            ok = sqlite3_step(upd.s) == SQLITE_DONE;
        }
    }
    if (ok && onChanged)
        onChanged();
    return ok;
}

bool ClipboardStore::SetNote(int64_t id, const std::wstring& note)
{
    bool ok = false;
    {
        std::lock_guard g(mutex_);
        if (!EnsureOpenLocked())
            return false;
        Stmt upd;
        if (upd.Prepare(db_, "UPDATE clipboard_items SET note = ?1 WHERE id = ?2;")) {
            upd.BindText(1, note);
            sqlite3_bind_int64(upd.s, 2, id);
            ok = sqlite3_step(upd.s) == SQLITE_DONE;
        }
    }
    if (ok && onChanged)
        onChanged();
    return ok;
}

bool ClipboardStore::DeleteItem(int64_t id)
{
    bool ok = false;
    {
        std::lock_guard g(mutex_);
        if (!EnsureOpenLocked())
            return false;
        Stmt del;
        if (del.Prepare(db_, "DELETE FROM clipboard_items WHERE id = ?1;")) {
            sqlite3_bind_int64(del.s, 1, id);
            ok = sqlite3_step(del.s) == SQLITE_DONE;
        }
        if (ok)
            PruneLocked();
    }
    if (ok && onChanged)
        onChanged();
    return ok;
}

bool ClipboardStore::ClearUnpinned()
{
    bool ok = false;
    {
        std::lock_guard g(mutex_);
        if (!EnsureOpenLocked())
            return false;
        ok = sqlite3_exec(db_, "DELETE FROM clipboard_items WHERE pinned = 0;", nullptr, nullptr, nullptr) == SQLITE_OK;
        if (ok)
            PruneLocked();
    }
    if (ok && onChanged)
        onChanged();
    return ok;
}

} // namespace atrium
