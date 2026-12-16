// Folder stack entries: path normalization, deduplication, background
// display-name/icon loading and Explorer window reuse or launch.

#include "shell/folder_stacks.h"

#include "log.h"
#include "shell/jump_list.h"
#include "shell/shell_icon.h"
#include "shell/shell_launch.h"
#include "shell/shell_taskbar.h"
#include "win32_path.h"

#include <objbase.h>
#include <ole2.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <ocidl.h>
#include <exdisp.h>
#include <servprov.h>

#include <winrt/base.h>

#include <algorithm>
#include <cwctype>
#include <string_view>
#include <unordered_set>

namespace atrium {

namespace {

bool IsWhitespace(wchar_t ch) { return ch == L' ' || ch == L'\t' || ch == L'\r' || ch == L'\n' || ch == L'\v' || ch == L'\f'; }

bool IsSlash(wchar_t ch) { return ch == L'\\' || ch == L'/'; }

bool IsExtendedNamespacePath(std::wstring_view path) { return path.starts_with(L"\\\\?\\") || path.starts_with(L"\\\\.\\"); }

bool HasTrailingDotOrSpaceComponent(std::wstring_view path)
{
    size_t start = 0;
    while (start < path.size()) {
        const size_t slash = path.find(L'\\', start);
        const size_t end = slash == std::wstring_view::npos ? path.size() : slash;
        if (end > start) {
            const wchar_t last = path[end - 1];
            if (last == L'.' || last == L' ')
                return true;
        }
        if (slash == std::wstring_view::npos)
            break;
        start = slash + 1;
    }
    return false;
}

bool CanStripExtendedPrefix(std::wstring_view candidate)
{
    return !candidate.empty() && candidate.size() < MAX_PATH && !HasTrailingDotOrSpaceComponent(candidate);
}

bool IsRootSlash(const std::wstring& path)
{
    if (path.size() == 1)
        return IsSlash(path[0]);
    if (path.size() == 2)
        return path[0] == L'\\' && path[1] == L'\\';
    if (path.size() == 3)
        return std::iswalpha(static_cast<wint_t>(path[0])) != 0 && path[1] == L':' && IsSlash(path[2]);
    if (path.size() == 7 && IsExtendedNamespacePath(path))
        return std::iswalpha(static_cast<wint_t>(path[4])) != 0 && path[5] == L':' && path[6] == L'\\';
    return false;
}

std::wstring DedupeKey(std::wstring path)
{
    if (!IsExtendedNamespacePath(path)) {
        for (wchar_t& ch : path) {
            if (ch == L'/')
                ch = L'\\';
        }
    }
    return FoldCase(path);
}

std::wstring FallbackFolderName(const std::wstring& path)
{
    const bool extended = IsExtendedNamespacePath(path);
    size_t end = path.size();
    while (end > 0 && (path[end - 1] == L'\\' || (!extended && path[end - 1] == L'/')))
        --end;
    if (end == 0)
        return path;
    const size_t slash = path.find_last_of(extended ? L"\\" : L"\\/", end - 1);
    if (slash == std::wstring::npos || slash + 1 >= end)
        return path;
    return path.substr(slash + 1, end - (slash + 1));
}

std::wstring FileNameStem(const std::wstring& path)
{
    const size_t slash = path.find_last_of(L"\\/");
    const size_t start = slash == std::wstring::npos ? 0 : slash + 1;
    const size_t dot = path.find_last_of(L'.');
    const size_t end = (dot != std::wstring::npos && dot > start) ? dot : path.size();
    return path.substr(start, end - start);
}

std::wstring TrimAscii(std::wstring path)
{
    size_t start = 0;
    while (start < path.size() && IsWhitespace(path[start]))
        ++start;
    size_t end = path.size();
    while (end > start && IsWhitespace(path[end - 1]))
        --end;
    if (start > 0 || end < path.size())
        path = path.substr(start, end - start);
    return path;
}

std::wstring NormalizeEntryPath(std::wstring path, bool isFolder)
{
    if (isFolder)
        return NormalizeFolderPath(std::move(path));
    return IsExtendedNamespacePath(path) ? path : TrimAscii(std::move(path));
}

std::vector<std::wstring> DedupePaths(std::vector<std::wstring> paths, size_t maxCount, bool isFolder)
{
    std::vector<std::wstring> out;
    if (maxCount == 0)
        return out;
    out.reserve(std::min(paths.size(), maxCount));
    std::unordered_set<std::wstring> seen;
    for (auto& raw : paths) {
        std::wstring norm = NormalizeEntryPath(std::move(raw), isFolder);
        if (norm.empty())
            continue;
        if (seen.insert(DedupeKey(norm)).second) {
            out.push_back(std::move(norm));
            if (out.size() >= maxCount)
                break;
        }
    }
    return out;
}

struct StaComScope {
    bool owned = false;
    StaComScope() : owned(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) {}
    ~StaComScope()
    {
        if (owned)
            CoUninitialize();
    }
    StaComScope(const StaComScope&) = delete;
    StaComScope& operator=(const StaComScope&) = delete;
};

struct ScopedPidl {
    PIDLIST_ABSOLUTE pidl = nullptr;
    ScopedPidl() = default;
    explicit ScopedPidl(PIDLIST_ABSOLUTE p) : pidl(p) {}
    ~ScopedPidl() { CoTaskMemFree(pidl); }
    ScopedPidl(const ScopedPidl&) = delete;
    ScopedPidl& operator=(const ScopedPidl&) = delete;
};

bool IsImageFile(const std::wstring& path)
{
    const size_t dot = path.find_last_of(L'.');
    const size_t slash = path.find_last_of(L"\\/");
    if (dot == std::wstring::npos || (slash != std::wstring::npos && dot < slash))
        return false;
    const wchar_t* ext = path.c_str() + dot;
    static constexpr const wchar_t* kImageExts[] = {
        L".png", L".jpg", L".jpeg", L".bmp", L".gif", L".webp", L".ico", L".tif", L".tiff", L".heic", L".avif",
    };
    return std::ranges::any_of(kImageExts, [ext](const wchar_t* e) { return _wcsicmp(ext, e) == 0; });
}

StackFolder ResolveEntry(const std::wstring& path, int iconPx, bool isFile)
{
    StackFolder entry;
    entry.path = path;
    const std::wstring friendly = ShellFriendlyPath(path);
    const std::wstring& target = friendly.empty() ? path : friendly;
    if (IsRemotePath(target)) {
        entry.isFile = isFile;
        const std::wstring fallback = isFile ? FileNameStem(target) : FallbackFolderName(target);
        entry.name = fallback.empty() ? target : fallback;
        return entry;
    }

    const DWORD attrs = GetFileAttributesW(target.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES)
        isFile = (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
    entry.isFile = isFile;
    const std::wstring fallback = isFile ? FileNameStem(target) : FallbackFolderName(target);

    winrt::com_ptr<IShellItem> item;
    if (FAILED(SHCreateItemFromParsingName(target.c_str(), nullptr, IID_PPV_ARGS(item.put()))) || !item) {
        entry.name = fallback.empty() ? target : fallback;
        entry.missing = true;
        return entry;
    }

    if (isFile) {
        entry.name = fallback.empty() ? FallbackFolderName(target) : fallback;
    } else {
        PWSTR display = nullptr;
        if (SUCCEEDED(item->GetDisplayName(SIGDN_NORMALDISPLAY, &display)) && display && *display)
            entry.name = display;
        else
            entry.name = fallback;
        CoTaskMemFree(display);
    }

    if (!isFile || !IsImageFile(target) || !LoadShellImage(target, iconPx, entry.icon, true))
        LoadShellImage(target, iconPx, entry.icon, false);
    return entry;
}

bool TryFocusOpenExplorer(const std::wstring& path)
{
    const std::wstring targetPath = ShellFriendlyPath(path);
    if (targetPath.empty() || IsRemotePath(targetPath))
        return false;
    PIDLIST_ABSOLUTE rawTarget = nullptr;
    if (FAILED(SHParseDisplayName(targetPath.c_str(), nullptr, &rawTarget, 0, nullptr)) || !rawTarget)
        return false;
    const ScopedPidl target(rawTarget);

    winrt::com_ptr<IShellWindows> windows;
    if (FAILED(CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_LOCAL_SERVER, IID_PPV_ARGS(windows.put()))) || !windows)
        return false;

    long count = 0;
    if (FAILED(windows->get_Count(&count)))
        return false;

    for (long i = 0; i < count; ++i) {
        VARIANT index{};
        index.vt = VT_I4;
        index.lVal = i;
        winrt::com_ptr<IDispatch> disp;
        if (windows->Item(index, disp.put()) != S_OK || !disp)
            continue;
        auto browser = disp.try_as<IWebBrowserApp>();
        auto sp = disp.try_as<IServiceProvider>();
        if (!browser || !sp)
            continue;
        SHANDLE_PTR rawHwnd = 0;
        if (FAILED(browser->get_HWND(&rawHwnd)) || !rawHwnd)
            continue;
        const HWND hwnd = reinterpret_cast<HWND>(rawHwnd);
        if (!IsWindow(hwnd) || IsHungAppWindow(hwnd) || !ShellResponsive(hwnd, 150, false))
            continue;
        winrt::com_ptr<IShellBrowser> shellBrowser;
        if (FAILED(sp->QueryService(SID_STopLevelBrowser, IID_PPV_ARGS(shellBrowser.put()))) || !shellBrowser)
            continue;
        winrt::com_ptr<IShellView> shellView;
        if (FAILED(shellBrowser->QueryActiveShellView(shellView.put())) || !shellView)
            continue;
        auto folderView = shellView.try_as<IFolderView>();
        if (!folderView)
            continue;
        winrt::com_ptr<IPersistFolder2> persistFolder;
        if (FAILED(folderView->GetFolder(IID_PPV_ARGS(persistFolder.put()))) || !persistFolder)
            continue;
        PIDLIST_ABSOLUTE rawCur = nullptr;
        if (FAILED(persistFolder->GetCurFolder(&rawCur)) || !rawCur)
            continue;
        const ScopedPidl cur(rawCur);
        if (!ILIsEqual(target.pidl, cur.pidl))
            continue;
        if (IsIconic(hwnd))
            ShowWindowAsync(hwnd, SW_RESTORE);
        AllowSetForegroundWindow(ASFW_ANY);
        SetForegroundWindow(hwnd);
        return true;
    }
    return false;
}

// A new File Explorer window on `path`, without waiting on Explorer: the new explorer.exe hands the
// folder to the running shell and leaves.
void LaunchExplorer(const std::wstring& path)
{
    const std::wstring arg = FormatExplorerFolderArg(path);
    if (arg.empty())
        return;
    LaunchRequest req;
    req.target = L"explorer.exe";
    req.parameters = arg;
    req.verb = L"open";
    req.kind = LaunchTargetKind::Folder;
    req.privilege = LaunchPrivilege::ShellDefault;
    ShellLaunch(req);
}

void OpenFile(const std::wstring& path)
{
    LaunchRequest req;
    req.target = path;
    req.verb = L"open";
    req.kind = LaunchTargetKind::Document;
    req.privilege = LaunchPrivilege::ShellDefault;
    req.noAsync = !IsRemotePath(path);
    ShellLaunch(req);
}

} // namespace

std::wstring NormalizeFolderPath(std::wstring path)
{
    if (IsExtendedNamespacePath(path)) {
        while (!path.empty() && path.back() == L'\\' && !IsRootSlash(path))
            path.pop_back();
        return path;
    }
    path = TrimAscii(std::move(path));
    while (!path.empty() && IsSlash(path.back()) && !IsRootSlash(path))
        path.pop_back();
    return path;
}

std::wstring ShellFriendlyPath(const std::wstring& path)
{
    std::wstring out = NormalizeFolderPath(path);
    if (out.empty())
        return {};
    if (!IsExtendedNamespacePath(out)) {
        for (wchar_t& ch : out) {
            if (ch == L'/')
                ch = L'\\';
        }
    }
    if (out.size() >= 7 && out.starts_with(L"\\\\?\\") && std::iswalpha(static_cast<wint_t>(out[4])) != 0 && out[5] == L':' && out[6] == L'\\') {
        const std::wstring candidate = out.substr(4);
        return CanStripExtendedPrefix(candidate) ? candidate : out;
    }
    if (out.size() > 8 && out.starts_with(L"\\\\?\\") && _wcsnicmp(out.c_str() + 4, L"UNC\\", 4) == 0 && out[8] != L'\\' &&
        out.find(L'\\', 8) != std::wstring::npos) {
        const std::wstring candidate = L"\\\\" + out.substr(8);
        return CanStripExtendedPrefix(candidate) ? candidate : out;
    }
    return out;
}

std::wstring FormatExplorerFolderArg(const std::wstring& path)
{
    std::wstring friendly = ShellFriendlyPath(path);
    if (friendly.empty())
        return {};
    // Explorer treats doubled root backslashes ("D:\\") as invalid and falls back to Documents;
    // drive roots have no spaces or commas, so pass them unquoted (D:\).
    if (friendly.back() == L'\\' && !std::ranges::any_of(friendly, [](wchar_t c) { return IsWhitespace(c) || c == L'"' || c == L','; }))
        return friendly;
    return L"\"" + friendly + L"\"";
}

std::vector<std::wstring> DedupeFolders(std::vector<std::wstring> paths, size_t maxCount) { return DedupePaths(std::move(paths), maxCount, true); }

FolderStackModel::FolderStackModel(HWND notify, UINT msg) : notify_(notify), msg_(msg), thread_(&FolderStackModel::Worker, this) {}

FolderStackModel::~FolderStackModel()
{
    {
        std::lock_guard g(mutex_);
        stop_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable())
        thread_.join();
}

void FolderStackModel::SetFolders(std::vector<std::wstring> folders, std::vector<std::wstring> files, int iconPx)
{
    std::vector<std::wstring> normFolders = DedupePaths(std::move(folders), 32, true);
    std::vector<std::wstring> normFiles = DedupePaths(std::move(files), 32, false);
    const int clampedPx = std::clamp(iconPx, 8, 512);
    {
        std::lock_guard g(mutex_);
        pendingFolders_ = std::move(normFolders);
        pendingFiles_ = std::move(normFiles);
        pendingIconPx_ = clampedPx;
        ++pendingGen_;
    }
    cv_.notify_one();
}

std::vector<StackFolder> FolderStackModel::Snapshot() const
{
    std::lock_guard g(mutex_);
    return snapshot_;
}

void FolderStackModel::OpenFolder(const std::wstring& path, bool forceNewWindow, bool isFile)
{
    std::wstring norm = NormalizeEntryPath(path, !isFile);
    if (norm.empty())
        return;
    {
        std::lock_guard g(mutex_);
        openJobs_.push_back(OpenJob{std::move(norm), forceNewWindow, isFile});
    }
    cv_.notify_one();
}

namespace {

std::wstring StripTrailingNonRootSlash(std::wstring path)
{
    for (wchar_t& ch : path)
        if (ch == L'/')
            ch = L'\\';
    while (path.size() > 3 && path.back() == L'\\')
        path.pop_back();
    return path;
}

std::wstring ParentDirectoryForCompare(const std::wstring& cleanSrc)
{
    const size_t slash = cleanSrc.find_last_of(L'\\');
    if (slash == std::wstring::npos)
        return {};
    if (slash == 2 && cleanSrc.size() >= 3 && cleanSrc[1] == L':')
        return cleanSrc.substr(0, 3); // drive root keep trailing slash
    return cleanSrc.substr(0, slash);
}

// Collects where each moved item landed (a conflict may rename it to "name (2)").
struct MoveSink : winrt::implements<MoveSink, IFileOperationProgressSink> {
    std::vector<std::wstring> landed;
    HRESULT __stdcall StartOperations() override { return S_OK; }
    HRESULT __stdcall FinishOperations(HRESULT) override { return S_OK; }
    HRESULT __stdcall PreRenameItem(DWORD, IShellItem*, LPCWSTR) override { return S_OK; }
    HRESULT __stdcall PostRenameItem(DWORD, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override { return S_OK; }
    HRESULT __stdcall PreMoveItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) override { return S_OK; }
    HRESULT __stdcall PostMoveItem(DWORD, IShellItem*, IShellItem*, LPCWSTR, HRESULT hrMove, IShellItem* created) override
    {
        PWSTR path = nullptr;
        if (SUCCEEDED(hrMove) && created && SUCCEEDED(created->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path)
            landed.emplace_back(path);
        CoTaskMemFree(path);
        return S_OK;
    }
    HRESULT __stdcall PreCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) override { return S_OK; }
    HRESULT __stdcall PostCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override { return S_OK; }
    HRESULT __stdcall PreDeleteItem(DWORD, IShellItem*) override { return S_OK; }
    HRESULT __stdcall PostDeleteItem(DWORD, IShellItem*, HRESULT, IShellItem*) override { return S_OK; }
    HRESULT __stdcall PreNewItem(DWORD, IShellItem*, LPCWSTR) override { return S_OK; }
    HRESULT __stdcall PostNewItem(DWORD, IShellItem*, LPCWSTR, LPCWSTR, DWORD, HRESULT, IShellItem*) override { return S_OK; }
    HRESULT __stdcall UpdateProgress(UINT, UINT) override { return S_OK; }
    HRESULT __stdcall ResetTimer() override { return S_OK; }
    HRESULT __stdcall PauseTimer() override { return S_OK; }
    HRESULT __stdcall ResumeTimer() override { return S_OK; }
};

// The moved item's modified time becomes now, so it sorts at the top of a folder ordered by date.
bool TouchModified(const std::wstring& path)
{
    const HANDLE h = CreateFileW(path.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                 FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    const bool ok = SetFileTime(h, nullptr, nullptr, &now) != FALSE;
    CloseHandle(h);
    if (ok)
        SHChangeNotify(SHCNE_UPDATEITEM, SHCNF_PATHW, path.c_str(), nullptr);
    return ok;
}

void MoveFilesShell(const std::wstring& destFolderRaw, const std::vector<std::wstring>& files)
{
    std::wstring dest = ShellFriendlyPath(NormalizeFolderPath(destFolderRaw));
    if (dest.empty())
        return;
    const DWORD destAttrs = GetFileAttributesW(dest.c_str());
    if (destAttrs == INVALID_FILE_ATTRIBUTES || (destAttrs & FILE_ATTRIBUTE_DIRECTORY) == 0)
        return;
    const std::wstring destCmp = StripTrailingNonRootSlash(dest);

    std::vector<std::wstring> validSources;
    validSources.reserve(files.size());
    for (const std::wstring& raw : files) {
        std::wstring src = ShellFriendlyPath(NormalizeEntryPath(raw, false));
        if (src.empty() || GetFileAttributesW(src.c_str()) == INVALID_FILE_ATTRIBUTES)
            continue;
        std::wstring srcCmp = StripTrailingNonRootSlash(src);
        if (srcCmp.size() <= 3 && srcCmp.size() >= 2 && srcCmp[1] == L':')
            continue; // never move a drive root
        if (_wcsicmp(srcCmp.c_str(), destCmp.c_str()) == 0)
            continue; // same folder
        if (destCmp.size() > srcCmp.size() && _wcsnicmp(destCmp.c_str(), srcCmp.c_str(), srcCmp.size()) == 0 && destCmp[srcCmp.size()] == L'\\')
            continue; // destination is a descendant of source
        const std::wstring parentCmp = ParentDirectoryForCompare(srcCmp);
        if (!parentCmp.empty() && _wcsicmp(parentCmp.c_str(), destCmp.c_str()) == 0)
            continue; // already directly in destination
        validSources.push_back(std::move(srcCmp));
    }
    if (validSources.empty())
        return;

    winrt::com_ptr<IFileOperation> op;
    if (FAILED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(op.put()))) || !op)
        return;
    op->SetOperationFlags(FOF_ALLOWUNDO | FOF_NOCONFIRMMKDIR);

    winrt::com_ptr<IShellItem> destItem;
    if (FAILED(SHCreateItemFromParsingName(destCmp.c_str(), nullptr, IID_PPV_ARGS(destItem.put()))) || !destItem)
        return;

    size_t queued = 0;
    for (const std::wstring& src : validSources) {
        winrt::com_ptr<IShellItem> srcItem;
        if (SUCCEEDED(SHCreateItemFromParsingName(src.c_str(), nullptr, IID_PPV_ARGS(srcItem.put()))) && srcItem &&
            SUCCEEDED(op->MoveItem(srcItem.get(), destItem.get(), nullptr, nullptr))) {
            ++queued;
        }
    }
    if (queued > 0) {
        auto sink = winrt::make_self<MoveSink>();
        DWORD cookie = 0;
        const bool advised = SUCCEEDED(op->Advise(sink.get(), &cookie));
        const HRESULT hr = op->PerformOperations();
        if (advised)
            op->Unadvise(cookie);
        size_t touched = 0;
        for (const std::wstring& path : sink->landed)
            touched += TouchModified(path) ? 1 : 0;
        Log(L"stacks: moved %zu item(s) to %s (hr=0x%08X), %zu landed, %zu dated now", queued, destCmp.c_str(), unsigned(hr), sink->landed.size(),
            touched);
    }
}

} // namespace

void FolderStackModel::MoveFilesToFolder(const std::wstring& destFolder, const std::vector<std::wstring>& files)
{
    std::wstring normDest = NormalizeFolderPath(destFolder);
    if (normDest.empty() || files.empty())
        return;
    std::vector<std::wstring> copy;
    copy.reserve(std::min<size_t>(files.size(), 64));
    for (const std::wstring& f : files) {
        if (!f.empty()) {
            copy.push_back(f);
            if (copy.size() >= 64)
                break;
        }
    }
    if (copy.empty())
        return;
    {
        std::lock_guard g(mutex_);
        moveJobs_.push_back(MoveJob{std::move(normDest), std::move(copy)});
    }
    cv_.notify_one();
}

void FolderStackModel::Worker()
{
    const StaComScope com;
    for (;;) {
        OpenJob openJob;
        MoveJob moveJob;
        bool hasOpen = false;
        bool hasMove = false;
        std::vector<std::wstring> folders, files;
        int iconPx = 32;
        uint64_t gen = 0;
        {
            std::unique_lock g(mutex_);
            cv_.wait(g, [&] { return stop_ || !openJobs_.empty() || !moveJobs_.empty() || pendingGen_ != resolvedGen_; });
            if (stop_)
                break;
            if (!openJobs_.empty()) {
                openJob = std::move(openJobs_.front());
                openJobs_.pop_front();
                hasOpen = true;
            } else if (!moveJobs_.empty()) {
                moveJob = std::move(moveJobs_.front());
                moveJobs_.pop_front();
                hasMove = true;
            } else {
                folders = pendingFolders_;
                files = pendingFiles_;
                iconPx = pendingIconPx_;
                gen = pendingGen_;
            }
        }
        if (hasOpen) {
            if (openJob.isFile) {
                OpenFile(openJob.path);
                continue;
            }
            // Explorer's windows are asked only while it answers: a hung shell never holds this thread
            // (nor Atrium's exit, which joins it).
            const bool tryFocus = !openJob.forceNewWindow && !IsRemotePath(openJob.path) && ShellResponsive(GetShellWindow(), 300, false);
            if (!tryFocus || !TryFocusOpenExplorer(openJob.path))
                LaunchExplorer(openJob.path);
            continue;
        }
        if (hasMove) {
            MoveFilesShell(moveJob.destFolder, moveJob.files);
            continue;
        }
        ResolveBatch(folders, files, iconPx, gen);
    }
}

void FolderStackModel::ResolveBatch(const std::vector<std::wstring>& folders, const std::vector<std::wstring>& files, int iconPx, uint64_t gen)
{
    std::vector<StackFolder> resolved;
    resolved.reserve(folders.size() + files.size());
    auto append = [&](const std::vector<std::wstring>& paths, bool isFile) {
        for (const std::wstring& path : paths) {
            {
                std::lock_guard g(mutex_);
                if (stop_ || pendingGen_ != gen)
                    return false;
            }
            resolved.push_back(ResolveEntry(path, iconPx, isFile));
        }
        return true;
    };
    if (!append(folders, false) || !append(files, true))
        return;
    HWND notify = nullptr;
    UINT msg = 0;
    {
        std::lock_guard g(mutex_);
        if (stop_ || pendingGen_ != gen)
            return;
        snapshot_ = std::move(resolved);
        resolvedGen_ = gen;
        notify = notify_;
        msg = msg_;
    }
    if (notify)
        PostMessageW(notify, msg, 0, 0);
}

} // namespace atrium
