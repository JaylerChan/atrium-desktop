// Native process suspension/resume ("Freeze") implementation using ntdll NtSuspendProcess / NtResumeProcess.
#include "shell/process_freezer.h"

#include "desktop_helpers.h"
#include "log.h"
#include "settings.h"
#include "win32_path.h"

#include <dwmapi.h>
#include <psapi.h>
#include <tlhelp32.h>
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cwctype>
#include <deque>
#include <unordered_set>

namespace atrium {

namespace json = winrt::Windows::Data::Json;

namespace {

using NtSuspendResumeFn = LONG(NTAPI*)(HANDLE);

struct NtProcApi {
    NtSuspendResumeFn suspend = nullptr;
    NtSuspendResumeFn resume = nullptr;
};

NtProcApi ResolveNtProcApi()
{
    static const NtProcApi api = [] {
        NtProcApi out;
        if (HMODULE ntdll = GetModuleHandleW(L"ntdll.dll")) {
            out.suspend = reinterpret_cast<NtSuspendResumeFn>(GetProcAddress(ntdll, "NtSuspendProcess"));
            out.resume = reinterpret_cast<NtSuspendResumeFn>(GetProcAddress(ntdll, "NtResumeProcess"));
        }
        return out;
    }();
    return api;
}

std::wstring LowerAsciiCopy(std::wstring_view sv)
{
    std::wstring out(sv);
    for (wchar_t& ch : out)
        ch = static_cast<wchar_t>(towlower(ch));
    return out;
}

std::wstring ExeBaseNameLower(const std::wstring& fullPath)
{
    if (fullPath.empty())
        return {};
    const size_t slash = fullPath.find_last_of(L"\\/");
    return LowerAsciiCopy(slash == std::wstring::npos ? std::wstring_view(fullPath) : std::wstring_view(fullPath).substr(slash + 1));
}

uint64_t FileTimeToU64(const FILETIME& ft)
{
    ULARGE_INTEGER uli{};
    uli.LowPart = ft.dwLowDateTime;
    uli.HighPart = ft.dwHighDateTime;
    return uli.QuadPart;
}

bool QueryProcessCreateTimeAndExe(DWORD pid, uint64_t& outCreateTime, std::wstring& outExeLower)
{
    outCreateTime = 0;
    outExeLower.clear();
    if (pid <= 4)
        return false;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h)
        return false;
    FILETIME create{}, exit{}, kernel{}, user{};
    bool ok = GetProcessTimes(h, &create, &exit, &kernel, &user) != FALSE;
    if (ok) {
        outCreateTime = FileTimeToU64(create);
        wchar_t buf[MAX_PATH * 2]{};
        DWORD len = static_cast<DWORD>(std::size(buf));
        if (QueryFullProcessImageNameW(h, 0, buf, &len) && len > 0)
            outExeLower = ExeBaseNameLower(std::wstring(buf, len));
    }
    CloseHandle(h);
    return ok && outCreateTime != 0;
}

bool IsProcessAliveMatching(DWORD pid, uint64_t expectedCreateTime)
{
    if (pid <= 4)
        return false;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h)
        return false;
    DWORD exitCode = 0;
    bool alive = GetExitCodeProcess(h, &exitCode) && exitCode == STILL_ACTIVE;
    if (alive && expectedCreateTime != 0) {
        FILETIME create{}, exit{}, kernel{}, user{};
        if (!GetProcessTimes(h, &create, &exit, &kernel, &user) || FileTimeToU64(create) != expectedCreateTime)
            alive = false;
    }
    CloseHandle(h);
    return alive;
}

bool SuspendOrResumeSinglePid(DWORD pid, uint64_t expectedCreateTime, bool suspend, bool trimMem)
{
    if (pid <= 4 || pid == GetCurrentProcessId())
        return false;
    const NtProcApi api = ResolveNtProcApi();
    NtSuspendResumeFn fn = suspend ? api.suspend : api.resume;
    if (!fn)
        return false;

    const DWORD access = PROCESS_SUSPEND_RESUME | PROCESS_QUERY_LIMITED_INFORMATION | (trimMem ? PROCESS_SET_QUOTA : 0u);
    HANDLE h = OpenProcess(access, FALSE, pid);
    if (!h && trimMem)
        h = OpenProcess(PROCESS_SUSPEND_RESUME | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h)
        return false;

    bool ok = false;
    FILETIME create{}, exit{}, kernel{}, user{};
    if (GetProcessTimes(h, &create, &exit, &kernel, &user) && (expectedCreateTime == 0 || FileTimeToU64(create) == expectedCreateTime)) {
        const LONG status = fn(h);
        ok = (status >= 0);
        if (ok && suspend && trimMem)
            EmptyWorkingSet(h);
    }
    CloseHandle(h);
    return ok;
}

// Resolves UWP real app child PID when the top-level frame is ApplicationFrameHost.exe.
DWORD ResolveWindowTargetPid(HWND hwnd)
{
    if (!hwnd || !IsWindow(hwnd))
        return 0;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid <= 4)
        return 0;
    const std::wstring exe = ExeBaseNameLower(ProcessImagePath(pid));
    if (exe == L"applicationframehost.exe") {
        struct UwpFind {
            DWORD hostPid = 0;
            DWORD appPid = 0;
        } ctx{pid, 0};
        EnumChildWindows(
            hwnd,
            [](HWND child, LPARAM lp) -> BOOL {
                auto* c = reinterpret_cast<UwpFind*>(lp);
                DWORD cp = 0;
                GetWindowThreadProcessId(child, &cp);
                if (cp > 4 && cp != c->hostPid) {
                    c->appPid = cp;
                    return FALSE;
                }
                return TRUE;
            },
            reinterpret_cast<LPARAM>(&ctx));
        if (ctx.appPid > 4)
            return ctx.appPid;
    }
    return pid;
}

std::wstring QueryWindowTitleText(HWND hwnd)
{
    if (!hwnd || !IsWindow(hwnd))
        return {};
    const int len = GetWindowTextLengthW(hwnd);
    if (len <= 0)
        return {};
    std::wstring text(static_cast<size_t>(len) + 1, L'\0');
    const int got = GetWindowTextW(hwnd, text.data(), len + 1);
    if (got <= 0)
        return {};
    text.resize(static_cast<size_t>(got));
    return text;
}

bool IsCloakedWindow(HWND hwnd)
{
    BOOL cloaked = FALSE;
    return SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != FALSE;
}

bool HasOtherVisibleWindowForPid(DWORD targetPid, HWND targetHwnd, const std::vector<HWND>& allowedSamePidWindows)
{
    struct CheckCtx {
        DWORD pid = 0;
        HWND primary = nullptr;
        const std::vector<HWND>* allowed = nullptr;
        bool found = false;
    } ctx{targetPid, targetHwnd, &allowedSamePidWindows, false};

    EnumWindows(
        [](HWND h, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<CheckCtx*>(lp);
            if (h == c->primary)
                return TRUE;
            if (c->allowed && std::ranges::find(*c->allowed, h) != c->allowed->end())
                return TRUE;
            if (!IsWindowVisible(h) || IsIconic(h) || IsCloakedWindow(h))
                return TRUE;
            const LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
            if ((ex & WS_EX_TOOLWINDOW) != 0 && (ex & WS_EX_APPWINDOW) == 0)
                return TRUE;
            RECT rc{};
            if (!GetWindowRect(h, &rc) || (rc.right - rc.left) < 60 || (rc.bottom - rc.top) < 40)
                return TRUE;
            if (ResolveWindowTargetPid(h) == c->pid) {
                c->found = true;
                return FALSE;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx));
    return ctx.found;
}

std::vector<std::pair<DWORD, uint64_t>> CollectDescendantChildren(DWORD rootPid, uint64_t rootCreateTime)
{
    std::vector<std::pair<DWORD, uint64_t>> out;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE)
        return out;

    struct SnapProc {
        DWORD pid = 0;
        DWORD parentPid = 0;
        std::wstring exeLower;
    };
    std::vector<SnapProc> procs;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            procs.push_back({pe.th32ProcessID, pe.th32ParentProcessID, LowerAsciiCopy(pe.szExeFile)});
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);

    std::unordered_set<DWORD> visited;
    visited.insert(rootPid);
    std::deque<std::pair<DWORD, uint64_t>> q;
    q.emplace_back(rootPid, rootCreateTime);

    constexpr size_t kMaxChildren = 64;
    while (!q.empty() && out.size() < kMaxChildren) {
        const auto [curPid, curCreate] = q.front();
        q.pop_front();
        for (const SnapProc& sp : procs) {
            if (sp.parentPid != curPid || sp.pid <= 4 || sp.pid == GetCurrentProcessId())
                continue;
            if (!visited.insert(sp.pid).second)
                continue;
            if (IsProtectedFreezeProcess(sp.exeLower))
                continue;
            uint64_t childCreate = 0;
            std::wstring childExe;
            if (!QueryProcessCreateTimeAndExe(sp.pid, childCreate, childExe))
                continue;
            if (IsProtectedFreezeProcess(childExe))
                continue;
            // Parent PIDs can be reused by Windows; child must be created after parent.
            if (childCreate < curCreate)
                continue;
            out.emplace_back(sp.pid, childCreate);
            q.emplace_back(sp.pid, childCreate);
            if (out.size() >= kMaxChildren)
                break;
        }
    }
    return out;
}

} // namespace

bool IsProtectedFreezeProcess(std::wstring_view exeLower)
{
    if (exeLower.empty())
        return false;
    const std::wstring lower = LowerAsciiCopy(exeLower);
    static constexpr std::array<std::wstring_view, 34> kBlocked = {
        L"atrium.exe",
        L"atrium.settings.exe",
        L"atrium.wallpaper.exe",
        L"atrium.desktopagent.exe",
        L"atrium.ocrworker.exe",
        L"explorer.exe",
        L"dwm.exe",
        L"csrss.exe",
        L"wininit.exe",
        L"winlogon.exe",
        L"services.exe",
        L"lsass.exe",
        L"svchost.exe",
        L"smss.exe",
        L"sihost.exe",
        L"ctfmon.exe",
        L"textinputhost.exe",
        L"msmpeng.exe",
        L"mpdefendercoreservice.exe",
        L"hipsdaemon.exe",
        L"hipstray.exe",
        L"searchhost.exe",
        L"shellexperiencehost.exe",
        L"startmenuexperiencehost.exe",
        L"applicationframehost.exe",
        L"runtimebroker.exe",
        L"taskmgr.exe",
        L"audiodg.exe",
        L"fontdrvhost.exe",
        L"conhost.exe",
        L"system",
        L"registry",
        L"memory compression",
        L"smartscreen.exe",
    };
    return std::ranges::find(kBlocked, lower) != kBlocked.end();
}

std::wstring SerializeFrozenRecoveryJson(const std::vector<FrozenRecoveryItem>& items)
{
    json::JsonArray arr;
    for (const auto& item : items) {
        if (item.pid <= 4)
            continue;
        json::JsonObject obj;
        obj.SetNamedValue(L"pid", json::JsonValue::CreateNumberValue(static_cast<double>(item.pid)));
        obj.SetNamedValue(L"createTime", json::JsonValue::CreateStringValue(std::to_wstring(item.createTime)));
        obj.SetNamedValue(L"exe", json::JsonValue::CreateStringValue(item.exe));
        json::JsonArray kids;
        for (const auto& [cpid, ctime] : item.children) {
            json::JsonObject ko;
            ko.SetNamedValue(L"pid", json::JsonValue::CreateNumberValue(static_cast<double>(cpid)));
            ko.SetNamedValue(L"createTime", json::JsonValue::CreateStringValue(std::to_wstring(ctime)));
            kids.Append(ko);
        }
        obj.SetNamedValue(L"children", kids);
        arr.Append(obj);
    }
    return std::wstring(arr.Stringify());
}

bool ParseFrozenRecoveryJson(const std::wstring& text, std::vector<FrozenRecoveryItem>& out)
{
    out.clear();
    if (text.empty())
        return true;
    json::JsonArray arr{nullptr};
    if (!json::JsonArray::TryParse(text, arr))
        return false;
    auto parseU64 = [](const json::JsonObject& o, const wchar_t* k) -> uint64_t {
        if (!o.HasKey(k))
            return 0;
        const auto val = o.GetNamedValue(k);
        if (val.ValueType() == json::JsonValueType::String) {
            try {
                return std::stoull(std::wstring(val.GetString()));
            } catch (...) {
                return 0;
            }
        }
        if (val.ValueType() == json::JsonValueType::Number)
            return static_cast<uint64_t>(std::max(0.0, val.GetNumber()));
        return 0;
    };
    for (const auto& node : arr) {
        if (node.ValueType() != json::JsonValueType::Object)
            continue;
        const auto o = node.GetObject();
        FrozenRecoveryItem item;
        item.pid = static_cast<DWORD>(parseU64(o, L"pid"));
        item.createTime = parseU64(o, L"createTime");
        if (o.HasKey(L"exe") && o.GetNamedValue(L"exe").ValueType() == json::JsonValueType::String)
            item.exe = std::wstring(o.GetNamedString(L"exe"));
        if (o.HasKey(L"children") && o.GetNamedValue(L"children").ValueType() == json::JsonValueType::Array) {
            for (const auto& kv : o.GetNamedArray(L"children")) {
                if (kv.ValueType() != json::JsonValueType::Object)
                    continue;
                const auto ko = kv.GetObject();
                const DWORD cpid = static_cast<DWORD>(parseU64(ko, L"pid"));
                const uint64_t ctime = parseU64(ko, L"createTime");
                if (cpid > 4)
                    item.children.emplace_back(cpid, ctime);
            }
        }
        if (item.pid > 4)
            out.push_back(std::move(item));
    }
    return true;
}

uint64_t ComputeNextBreathDelayMs(int intervalSec, int wakeMs)
{
    const int sec = std::clamp(intervalSec, 5, 300);
    const int wake = std::clamp(wakeMs, 50, 2000);
    return static_cast<uint64_t>(sec) * 1000ULL + static_cast<uint64_t>(wake);
}

ProcessFreezer::ProcessFreezer() = default;

ProcessFreezer::~ProcessFreezer() { Shutdown(); }

void ProcessFreezer::Configure(int breathIntervalSec, int breathWakeMs, bool trimOnFreeze)
{
    std::lock_guard lk(mutex_);
    breathIntervalSec_ = std::clamp(breathIntervalSec, 5, 300);
    breathWakeMs_ = std::clamp(breathWakeMs, 50, 2000);
    trimOnFreeze_ = trimOnFreeze;
    const ULONGLONG now = GetTickCount64();
    const ULONGLONG maxWait = static_cast<ULONGLONG>(breathIntervalSec_) * 1000ULL;
    for (auto& [pid, e] : frozen_) {
        if (e.autoBreath && !e.breathingNow && e.nextBreathAtMs > now + maxWait)
            e.nextBreathAtMs = now + maxWait;
    }
    cv_.notify_all();
}

std::wstring ProcessFreezer::RecoveryFilePath() const { return DataDirectory() + L"\\frozen_recovery.json"; }

void ProcessFreezer::PersistRecoveryLocked() const
{
    std::vector<FrozenRecoveryItem> items;
    items.reserve(frozen_.size());
    for (const auto& [pid, e] : frozen_) {
        FrozenRecoveryItem ri;
        ri.pid = e.rootPid;
        ri.createTime = e.createTime;
        ri.exe = e.exeName;
        for (const auto& c : e.children)
            ri.children.emplace_back(c.pid, c.createTime);
        items.push_back(std::move(ri));
    }
    static_cast<void>(WriteTextFile(RecoveryFilePath(), SerializeFrozenRecoveryJson(items)));
}

void ProcessFreezer::RecoverFromDisk()
{
    const std::wstring path = RecoveryFilePath();
    const std::wstring raw = ReadTextFile(path);
    if (raw.empty())
        return;
    std::vector<FrozenRecoveryItem> items;
    if (!ParseFrozenRecoveryJson(raw, items)) {
        static_cast<void>(WriteTextFile(path, L"[]"));
        return;
    }
    int recovered = 0;
    for (const auto& item : items) {
        if (SuspendOrResumeSinglePid(item.pid, item.createTime, false, false))
            ++recovered;
        for (const auto& [cpid, ctime] : item.children)
            static_cast<void>(SuspendOrResumeSinglePid(cpid, ctime, false, false));
    }
    static_cast<void>(WriteTextFile(path, L"[]"));
    if (recovered > 0)
        Log(L"freezer: recovered %d orphaned frozen process(es) from previous session", recovered);
}

bool ProcessFreezer::SuspendEntryLocked(FrozenEntry& e) const
{
    if (e.currentlySuspended)
        return true;
    if (!SuspendOrResumeSinglePid(e.rootPid, e.createTime, true, trimOnFreeze_))
        return false;
    for (const FrozenChild& c : e.children)
        static_cast<void>(SuspendOrResumeSinglePid(c.pid, c.createTime, true, trimOnFreeze_));
    e.currentlySuspended = true;
    return true;
}

bool ProcessFreezer::ResumeEntryLocked(FrozenEntry& e) const
{
    if (!e.currentlySuspended)
        return true;
    bool ok = SuspendOrResumeSinglePid(e.rootPid, e.createTime, false, false);
    for (const FrozenChild& c : e.children)
        static_cast<void>(SuspendOrResumeSinglePid(c.pid, c.createTime, false, false));
    e.currentlySuspended = false;
    e.breathingNow = false;
    return ok;
}

void ProcessFreezer::NotifyChanged() const
{
    if (onChanged)
        onChanged();
}

void ProcessFreezer::EnsureBreathThreadLocked()
{
    if (!stopping_ && !breathThread_.joinable())
        breathThread_ = std::thread([this] { BreathLoop(); });
}

FreezeOutcome ProcessFreezer::FreezeWindow(HWND hwnd, bool autoBreath, const std::vector<HWND>& allowedSamePidWindows, bool checkOtherVisibleWindows)
{
    if (!hwnd || !IsWindow(hwnd))
        return FreezeOutcome::InvalidTarget;
    const DWORD pid = ResolveWindowTargetPid(hwnd);
    if (pid <= 4 || pid == GetCurrentProcessId())
        return FreezeOutcome::ProtectedProcess;

    uint64_t createTime = 0;
    std::wstring exeLower;
    if (!QueryProcessCreateTimeAndExe(pid, createTime, exeLower))
        return FreezeOutcome::AccessDenied;
    if (IsProtectedFreezeProcess(exeLower))
        return FreezeOutcome::ProtectedProcess;

    if (checkOtherVisibleWindows && HasOtherVisibleWindowForPid(pid, hwnd, allowedSamePidWindows))
        return FreezeOutcome::OtherWindowVisible;

    std::vector<std::pair<DWORD, uint64_t>> childPairs = CollectDescendantChildren(pid, createTime);
    std::wstring title = QueryWindowTitleText(hwnd);

    bool changed = false;
    {
        std::lock_guard lk(mutex_);
        if (stopping_)
            return FreezeOutcome::InvalidTarget;
        if (auto it = frozen_.find(pid); it != frozen_.end()) {
            it->second.autoBreath = autoBreath;
            if (!title.empty())
                it->second.title = std::move(title);
            if (autoBreath && it->second.nextBreathAtMs == 0)
                it->second.nextBreathAtMs = GetTickCount64() + static_cast<ULONGLONG>(breathIntervalSec_) * 1000ULL;
            if (autoBreath)
                EnsureBreathThreadLocked();
            cv_.notify_all();
            PersistRecoveryLocked();
            changed = true;
            // Already tracked cleanly under mutex; return FreezeOutcome::AlreadyFrozen or Frozen? Wait: still notify!
        } else {
            FrozenEntry entry;
            entry.rootPid = pid;
            entry.createTime = createTime;
            entry.exeName = exeLower;
            entry.title = std::move(title);
            for (const auto& [cpid, ctime] : childPairs)
                entry.children.push_back({cpid, ctime});
            entry.autoBreath = autoBreath;
            entry.frozenAtMs = GetTickCount64();
            entry.nextBreathAtMs = autoBreath ? (entry.frozenAtMs + static_cast<ULONGLONG>(breathIntervalSec_) * 1000ULL) : 0ULL;

            if (!SuspendEntryLocked(entry))
                return FreezeOutcome::AccessDenied;
            if (autoBreath)
                EnsureBreathThreadLocked();
            Log(L"freezer: suspended %s (pid %lu, +%zu child, breath=%s)", entry.exeName.c_str(), pid, entry.children.size(),
                autoBreath ? L"on" : L"off");
            frozen_.emplace(pid, std::move(entry));
            PersistRecoveryLocked();
            cv_.notify_all();
            changed = true;
        }
    }
    if (changed)
        NotifyChanged();
    return FreezeOutcome::Frozen;
}

bool ProcessFreezer::ThawPid(DWORD pid)
{
    if (pid <= 4)
        return false;
    bool removed = false;
    {
        std::lock_guard lk(mutex_);
        auto it = frozen_.find(pid);
        if (it == frozen_.end())
            return false;
        ResumeEntryLocked(it->second);
        Log(L"freezer: thawed %s (pid %lu)", it->second.exeName.c_str(), pid);
        frozen_.erase(it);
        PersistRecoveryLocked();
        cv_.notify_all();
        removed = true;
    }
    if (removed)
        NotifyChanged();
    return true;
}

bool ProcessFreezer::ThawWindow(HWND hwnd)
{
    const DWORD pid = ResolveWindowTargetPid(hwnd);
    return ThawPid(pid);
}

bool ProcessFreezer::ThawExe(std::wstring_view exePathOrName)
{
    const std::wstring target = ExeBaseNameLower(std::wstring(exePathOrName));
    if (target.empty())
        return false;
    bool removed = false;
    {
        std::lock_guard lk(mutex_);
        for (auto it = frozen_.begin(); it != frozen_.end();) {
            if (it->second.exeName == target) {
                ResumeEntryLocked(it->second);
                Log(L"freezer: thawed %s by exe (pid %lu)", it->second.exeName.c_str(), it->first);
                it = frozen_.erase(it);
                removed = true;
            } else {
                ++it;
            }
        }
        if (removed) {
            PersistRecoveryLocked();
            cv_.notify_all();
        }
    }
    if (removed)
        NotifyChanged();
    return removed;
}

FreezeOutcome ProcessFreezer::ToggleWindowFreeze(HWND hwnd, bool defaultAutoBreath, bool& outNowFrozen)
{
    outNowFrozen = false;
    if (!hwnd || !IsWindow(hwnd))
        return FreezeOutcome::InvalidTarget;
    if (GetWindowFreezeState(hwnd) != FreezeState::None) {
        ThawWindow(hwnd);
        outNowFrozen = false;
        return FreezeOutcome::Frozen;
    }
    const FreezeOutcome res = FreezeWindow(hwnd, defaultAutoBreath, {}, false);
    outNowFrozen = (res == FreezeOutcome::Frozen);
    return res;
}

bool ProcessFreezer::SetAutoBreathByPid(DWORD pid, bool on)
{
    bool updated = false;
    {
        std::lock_guard lk(mutex_);
        auto it = frozen_.find(pid);
        if (it == frozen_.end())
            return false;
        it->second.autoBreath = on;
        it->second.nextBreathAtMs = on ? (GetTickCount64() + static_cast<ULONGLONG>(breathIntervalSec_) * 1000ULL) : 0ULL;
        if (on)
            EnsureBreathThreadLocked();
        cv_.notify_all();
        updated = true;
    }
    if (updated)
        NotifyChanged();
    return true;
}

bool ProcessFreezer::SetAutoBreathForWindow(HWND hwnd, bool on)
{
    const DWORD pid = ResolveWindowTargetPid(hwnd);
    return SetAutoBreathByPid(pid, on);
}

FreezeState ProcessFreezer::GetWindowFreezeState(HWND hwnd) const
{
    const DWORD pid = ResolveWindowTargetPid(hwnd);
    return GetPidFreezeState(pid);
}

FreezeState ProcessFreezer::GetPidFreezeState(DWORD pid) const
{
    if (pid <= 4)
        return FreezeState::None;
    std::lock_guard lk(mutex_);
    if (const auto it = frozen_.find(pid); it != frozen_.end())
        return it->second.autoBreath ? FreezeState::FrozenBreathing : FreezeState::Frozen;
    for (const auto& [rpid, entry] : frozen_) {
        for (const FrozenChild& c : entry.children) {
            if (c.pid == pid)
                return entry.autoBreath ? FreezeState::FrozenBreathing : FreezeState::Frozen;
        }
    }
    return FreezeState::None;
}

void ProcessFreezer::ResumeAll()
{
    bool hadAny = false;
    {
        std::lock_guard lk(mutex_);
        hadAny = !frozen_.empty();
        for (auto& [pid, entry] : frozen_)
            ResumeEntryLocked(entry);
        frozen_.clear();
        PersistRecoveryLocked();
        cv_.notify_all();
    }
    if (hadAny) {
        Log(L"freezer: resumed all frozen processes");
        NotifyChanged();
    }
}

void ProcessFreezer::Shutdown()
{
    {
        std::lock_guard lk(mutex_);
        stopping_ = true;
        cv_.notify_all();
    }
    if (breathThread_.joinable())
        breathThread_.join();
    ResumeAll();
}

void ProcessFreezer::BreathLoop()
{
    std::unique_lock lk(mutex_);
    while (!stopping_) {
        const ULONGLONG now = GetTickCount64();
        DWORD duePid = 0;
        ULONGLONG earliest = ULLONG_MAX;
        std::vector<DWORD> deadPids;

        for (const auto& [pid, entry] : frozen_) {
            if (!IsProcessAliveMatching(entry.rootPid, entry.createTime)) {
                deadPids.push_back(pid);
                continue;
            }
            if (entry.autoBreath && !entry.breathingNow && entry.nextBreathAtMs > 0)
                earliest = std::min(earliest, entry.nextBreathAtMs);
        }
        if (!deadPids.empty()) {
            for (DWORD pid : deadPids)
                frozen_.erase(pid);
            PersistRecoveryLocked();
        }
        for (const auto& [pid, entry] : frozen_) {
            if (entry.autoBreath && !entry.breathingNow && entry.nextBreathAtMs <= now) {
                duePid = pid;
                break;
            }
        }

        if (duePid == 0) {
            if (earliest == ULLONG_MAX) {
                cv_.wait(lk, [this] {
                    if (stopping_)
                        return true;
                    return std::ranges::any_of(frozen_, [](const auto& kv) { return kv.second.autoBreath; });
                });
            } else {
                const ULONGLONG waitMs = earliest > now ? (earliest - now) : 0ULL;
                cv_.wait_for(lk, std::chrono::milliseconds(waitMs));
            }
            continue;
        }

        auto it = frozen_.find(duePid);
        if (it == frozen_.end() || !it->second.autoBreath)
            continue;

        ResumeEntryLocked(it->second);
        it->second.breathingNow = true;
        const int wakeMs = breathWakeMs_;

        cv_.wait_for(lk, std::chrono::milliseconds(wakeMs), [this, duePid] {
            if (stopping_)
                return true;
            const auto cur = frozen_.find(duePid);
            return cur == frozen_.end() || !cur->second.autoBreath;
        });
        if (stopping_)
            break;
        auto cur = frozen_.find(duePid);
        if (cur != frozen_.end()) {
            cur->second.breathingNow = false;
            if (cur->second.autoBreath && IsProcessAliveMatching(cur->second.rootPid, cur->second.createTime)) {
                SuspendEntryLocked(cur->second);
                ++cur->second.breathCount;
                cur->second.nextBreathAtMs = GetTickCount64() + static_cast<ULONGLONG>(breathIntervalSec_) * 1000ULL;
            } else if (!IsProcessAliveMatching(cur->second.rootPid, cur->second.createTime)) {
                frozen_.erase(cur);
                PersistRecoveryLocked();
            }
        }
    }
}

std::wstring ProcessFreezer::StatusJson() const
{
    json::JsonObject root;
    root.SetNamedValue(L"op", json::JsonValue::CreateStringValue(L"ok"));
    json::JsonArray arr;
    const ULONGLONG now = GetTickCount64();
    {
        std::lock_guard lk(mutex_);
        for (const auto& [pid, e] : frozen_) {
            json::JsonObject item;
            item.SetNamedValue(L"pid", json::JsonValue::CreateNumberValue(static_cast<double>(e.rootPid)));
            item.SetNamedValue(L"exe", json::JsonValue::CreateStringValue(e.exeName));
            item.SetNamedValue(L"title", json::JsonValue::CreateStringValue(e.title));
            item.SetNamedValue(L"autoBreath", json::JsonValue::CreateBooleanValue(e.autoBreath));
            item.SetNamedValue(L"breathing", json::JsonValue::CreateBooleanValue(e.breathingNow));
            item.SetNamedValue(L"breathCount", json::JsonValue::CreateNumberValue(static_cast<double>(e.breathCount)));
            item.SetNamedValue(L"childCount", json::JsonValue::CreateNumberValue(static_cast<double>(e.children.size())));
            const ULONGLONG secs = now >= e.frozenAtMs ? (now - e.frozenAtMs) / 1000ULL : 0ULL;
            item.SetNamedValue(L"frozenSec", json::JsonValue::CreateNumberValue(static_cast<double>(secs)));
            arr.Append(item);
        }
    }
    root.SetNamedValue(L"items", arr);
    return std::wstring(root.Stringify());
}

} // namespace atrium
