#include "shell/memory_cleaner.h"

#include "localization.h"

#include <psapi.h>
#include <shellapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cstdio>
#include <cwctype>
#include <unordered_map>

namespace atrium {

namespace {

constexpr unsigned long kSystemMemoryListInformation = 80;
constexpr unsigned long kSystemCombinePhysicalMemoryInformation = 130;
constexpr unsigned long kSystemRegistryReconciliationInformation = 155;

constexpr unsigned long kMemoryEmptyWorkingSets = 2;
constexpr unsigned long kMemoryFlushModifiedList = 3;
constexpr unsigned long kMemoryPurgeStandbyList = 4;
constexpr unsigned long kMemoryPurgeLowPriorityStandbyList = 5;

struct MemoryCombineInfoEx {
    HANDLE Handle;
    ULONG_PTR PagesCombined;
    ULONG Flags;
};

using PFN_NtSetSystemInformation = LONG(WINAPI*)(ULONG SystemInformationClass, PVOID SystemInformation, ULONG SystemInformationLength);
using PFN_SetSystemFileCacheSize = BOOL(WINAPI*)(SIZE_T MinimumFileCacheSize, SIZE_T MaximumFileCacheSize, DWORD Flags);
using PFN_SHQueryUserNotificationState = HRESULT(WINAPI*)(int* pquns);

std::wstring LowerTrimmed(std::wstring_view sv)
{
    size_t start = 0;
    size_t end = sv.size();
    while (start < end && std::iswspace(static_cast<wint_t>(sv[start])) != 0)
        ++start;
    while (end > start && std::iswspace(static_cast<wint_t>(sv[end - 1])) != 0)
        --end;
    std::wstring out(sv.substr(start, end - start));
    for (wchar_t& ch : out)
        ch = static_cast<wchar_t>(std::towlower(static_cast<wint_t>(ch)));
    return out;
}

bool EnablePrivilege(const wchar_t* privilegeName)
{
    HANDLE hToken = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &hToken))
        return false;

    LUID luid{};
    bool ok = false;
    if (LookupPrivilegeValueW(nullptr, privilegeName, &luid)) {
        TOKEN_PRIVILEGES tp{};
        tp.PrivilegeCount = 1;
        tp.Privileges[0].Luid = luid;
        tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
        SetLastError(ERROR_SUCCESS);
        if (AdjustTokenPrivileges(hToken, FALSE, &tp, sizeof(tp), nullptr, nullptr))
            ok = (GetLastError() == ERROR_SUCCESS);
    }
    CloseHandle(hToken);
    return ok;
}

bool ContainsProcessName(const std::vector<std::wstring>& list, std::wstring_view lowerName)
{
    return std::ranges::any_of(list, [&](const std::wstring& item) { return item == lowerName; });
}

PFN_NtSetSystemInformation ResolveNtSetSystemInformation()
{
    HMODULE hNtdll = GetModuleHandleW(L"ntdll.dll");
    if (!hNtdll)
        return nullptr;
    return reinterpret_cast<PFN_NtSetSystemInformation>(reinterpret_cast<void*>(GetProcAddress(hNtdll, "NtSetSystemInformation")));
}

void TrimProtectedWorkingSets(const MemoryCleanerConfig& cfg, int& trimmed, int& skipped)
{
    trimmed = 0;
    skipped = 0;

    DWORD fgPid = 0;
    if (HWND fgWnd = GetForegroundWindow())
        GetWindowThreadProcessId(fgWnd, &fgPid);
    const DWORD selfPid = GetCurrentProcessId();

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE)
        return;

    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            const DWORD pid = pe.th32ProcessID;
            const std::wstring exeLower = LowerTrimmed(pe.szExeFile);

            if (pid == 0 || pid == 4 || pid == selfPid || (fgPid != 0 && pid == fgPid) || IsBuiltInProtectedProcess(exeLower) ||
                ContainsProcessName(cfg.protectedProcesses, exeLower) || ContainsProcessName(cfg.extraGameProcesses, exeLower)) {
                ++skipped;
                continue;
            }

            HANDLE hProc = OpenProcess(PROCESS_SET_QUOTA | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
            if (hProc != nullptr) {
                if (EmptyWorkingSet(hProc))
                    ++trimmed;
                CloseHandle(hProc);
            } else {
                ++skipped;
            }
        } while (Process32NextW(snap, &pe));
    }

    CloseHandle(snap);
}

bool CallMemoryListCommand(PFN_NtSetSystemInformation pfn, unsigned long cmd)
{
    if (!pfn)
        return false;
    ULONG command = cmd;
    return pfn(kSystemMemoryListInformation, &command, sizeof(command)) >= 0;
}

bool CallFlushFileCache()
{
    HMODULE hKernel = GetModuleHandleW(L"kernel32.dll");
    if (!hKernel)
        return false;
    auto pfn = reinterpret_cast<PFN_SetSystemFileCacheSize>(reinterpret_cast<void*>(GetProcAddress(hKernel, "SetSystemFileCacheSize")));
    if (!pfn)
        return false;
    return pfn(static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1), 0) != FALSE;
}

bool CallCombineMemory(PFN_NtSetSystemInformation pfn)
{
    if (!pfn)
        return false;
    MemoryCombineInfoEx info{};
    return pfn(kSystemCombinePhysicalMemoryInformation, &info, sizeof(info)) >= 0;
}

bool CallRegistryCacheFlush(PFN_NtSetSystemInformation pfn)
{
    if (!pfn)
        return false;
    return pfn(kSystemRegistryReconciliationInformation, nullptr, 0) >= 0;
}

} // namespace

std::vector<std::wstring> ParseMemoryProcessList(std::wstring_view raw)
{
    std::vector<std::wstring> out;
    size_t pos = 0;
    while (pos <= raw.size()) {
        const size_t sep = raw.find_first_of(L",;\r\n", pos);
        const std::wstring_view part = (sep == std::wstring_view::npos) ? raw.substr(pos) : raw.substr(pos, sep - pos);
        std::wstring clean = LowerTrimmed(part);
        if (!clean.empty() && !ContainsProcessName(out, clean))
            out.push_back(std::move(clean));
        if (sep == std::wstring_view::npos)
            break;
        pos = sep + 1;
    }
    return out;
}

bool IsBuiltInProtectedProcess(std::wstring_view exeName)
{
    const std::wstring lower = LowerTrimmed(exeName);
    static constexpr const wchar_t* kProtected[] = {
        L"system",
        L"registry",
        L"memory compression",
        L"smss.exe",
        L"csrss.exe",
        L"wininit.exe",
        L"winlogon.exe",
        L"services.exe",
        L"lsass.exe",
        L"dwm.exe",
        L"explorer.exe",
        L"audiodg.exe",
        L"ctfmon.exe",
        L"textinputhost.exe",
        L"sihost.exe",
        L"shellexperiencehost.exe",
        L"startmenuexperiencehost.exe",
        L"atrium.exe",
        L"atrium.settings.exe",
    };
    for (const wchar_t* name : kProtected) {
        if (lower == name)
            return true;
    }
    return false;
}

bool IsCurrentProcessAdmin()
{
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
        return false;
    TOKEN_ELEVATION elev{};
    DWORD len = 0;
    const bool ok = GetTokenInformation(token, TokenElevation, &elev, sizeof(elev), &len) && elev.TokenIsElevated != 0;
    CloseHandle(token);
    return ok;
}

MemorySnapshot QueryMemorySnapshot()
{
    MemorySnapshot snap{};
    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof(ms);
    if (GlobalMemoryStatusEx(&ms)) {
        snap.totalPhys = ms.ullTotalPhys;
        snap.availPhys = ms.ullAvailPhys;
        snap.usedPhys = (ms.ullTotalPhys > ms.ullAvailPhys) ? (ms.ullTotalPhys - ms.ullAvailPhys) : 0;
        snap.loadPercent = ms.dwMemoryLoad;
    }

    PERFORMANCE_INFORMATION pi{};
    pi.cb = sizeof(pi);
    if (GetPerformanceInfo(&pi, sizeof(pi))) {
        snap.systemCache = static_cast<uint64_t>(pi.SystemCache) * static_cast<uint64_t>(pi.PageSize);
        snap.processCount = pi.ProcessCount;
    }
    return snap;
}

namespace {

std::wstring StripExeExtension(std::wstring_view name)
{
    if (name.size() > 4) {
        const std::wstring_view tail = name.substr(name.size() - 4);
        if (_wcsnicmp(tail.data(), L".exe", 4) == 0)
            return std::wstring(name.substr(0, name.size() - 4));
    }
    return std::wstring(name);
}

bool IsHelperProcessStem(std::wstring_view lowerStem)
{
    static constexpr const wchar_t* kHelpers[] = {
        L"msedgewebview2", L"language_server", L"language_server_windows_x64",
        L"steamwebhelper", L"wechatappex",     L"crashpad_handler",
        L"node",           L"codex",
    };
    for (const wchar_t* h : kHelpers) {
        if (lowerStem == h)
            return true;
    }
    return false;
}

bool IsShellBoundaryStem(std::wstring_view lowerStem)
{
    static constexpr const wchar_t* kBoundary[] = {
        L"explorer", L"services",   L"sihost",  L"wininit",         L"system",  L"cmd",
        L"pwsh",     L"powershell", L"svchost", L"windowsterminal", L"conhost", L"taskhostw",
    };
    for (const wchar_t* b : kBoundary) {
        if (lowerStem == b)
            return true;
    }
    return false;
}

struct ProcessMemoryCountersEx2Compat {
    DWORD cb;
    DWORD PageFaultCount;
    SIZE_T PeakWorkingSetSize;
    SIZE_T WorkingSetSize;
    SIZE_T QuotaPeakPagedPoolUsage;
    SIZE_T QuotaPagedPoolUsage;
    SIZE_T QuotaPeakNonPagedPoolUsage;
    SIZE_T QuotaNonPagedPoolUsage;
    SIZE_T PagefileUsage;
    SIZE_T PeakPagefileUsage;
    SIZE_T PrivateUsage;
    SIZE_T PrivateWorkingSetSize;
    ULONG64 SharedCommitUsage;
};

} // namespace

std::vector<AppMemoryGroup> AggregateAppMemory(const std::vector<RawProcessMemorySample>& samples, uint64_t& outCompressionBytes,
                                               bool sortByCommit)
{
    outCompressionBytes = 0;
    std::unordered_map<DWORD, const RawProcessMemorySample*> byPid;
    byPid.reserve(samples.size());
    for (const auto& s : samples) {
        if (s.pid != 0)
            byPid[s.pid] = &s;
    }

    struct GroupAcc {
        AppMemoryGroup group;
        bool hasRootWindow = false;
        std::wstring ownerExeName;
    };
    std::unordered_map<std::wstring, GroupAcc> groups;

    for (const auto& s : samples) {
        if (s.pid == 0)
            continue;
        std::wstring stem = StripExeExtension(s.exeName);
        std::wstring lower = LowerTrimmed(stem);
        if (lower == L"memory compression") {
            outCompressionBytes += s.privateWorkingSetBytes;
            continue;
        }

        const RawProcessMemorySample* cur = &s;
        std::wstring ownerExe = s.exeName;
        for (int hop = 0; hop < 12 && IsHelperProcessStem(lower); ++hop) {
            auto pit = byPid.find(cur->parentPid);
            if (pit == byPid.end())
                break;
            const RawProcessMemorySample* parent = pit->second;
            if (parent->createTime > 0 && cur->createTime > 0 && parent->createTime > cur->createTime)
                break;
            const std::wstring parentStem = StripExeExtension(parent->exeName);
            const std::wstring parentLower = LowerTrimmed(parentStem);
            if (IsShellBoundaryStem(parentLower))
                break;
            cur = parent;
            stem = parentStem;
            lower = parentLower;
            ownerExe = parent->exeName;
        }

        std::wstring display = stem;
        if (lower == L"vmmemwsl")
            display = L"WSL 2 (vmmemWSL)";
        else if (lower == L"com.docker.backend" || lower == L"com.docker.build" || lower == L"com.docker.proxy")
            display = L"Docker Desktop";

        const std::wstring key = LowerTrimmed(display);
        auto& acc = groups[key];
        if (acc.group.processCount == 0) {
            acc.group.appName = display;
            acc.ownerExeName = ownerExe;
        }
        acc.group.processCount += 1;
        acc.group.privateWorkingSetBytes += s.privateWorkingSetBytes;
        acc.group.privateCommitBytes += s.privateCommitBytes;

        if (s.primaryHwnd != nullptr) {
            const bool isRoot = (cur->pid == s.pid);
            if (!acc.group.primaryHwnd || (isRoot && !acc.hasRootWindow)) {
                acc.group.primaryHwnd = s.primaryHwnd;
                acc.group.primaryPid = s.pid;
                acc.hasRootWindow = isRoot;
                acc.ownerExeName = s.exeName;
            }
        }
    }

    std::vector<AppMemoryGroup> out;
    out.reserve(groups.size());
    for (auto& [k, acc] : groups) {
        const std::wstring exeCheck = !acc.ownerExeName.empty() ? acc.ownerExeName : acc.group.appName + L".exe";
        acc.group.canFreeze = (acc.group.primaryHwnd != nullptr && acc.group.primaryPid > 4 &&
                               acc.group.primaryPid != GetCurrentProcessId() && !IsBuiltInProtectedProcess(exeCheck));
        out.push_back(std::move(acc.group));
    }

    std::ranges::sort(out, [sortByCommit](const AppMemoryGroup& a, const AppMemoryGroup& b) {
        const uint64_t va = sortByCommit ? a.privateCommitBytes : a.privateWorkingSetBytes;
        const uint64_t vb = sortByCommit ? b.privateCommitBytes : b.privateWorkingSetBytes;
        if (va != vb)
            return va > vb;
        return a.privateCommitBytes > b.privateCommitBytes;
    });
    return out;
}

AppMemorySnapshot QueryAppMemorySnapshot(bool sortByCommit, size_t maxApps)
{
    AppMemorySnapshot result{};
    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof(ms);
    if (GlobalMemoryStatusEx(&ms)) {
        result.totalPhysBytes = ms.ullTotalPhys;
        result.availPhysBytes = ms.ullAvailPhys;
        result.usedPhysBytes = (ms.ullTotalPhys > ms.ullAvailPhys) ? (ms.ullTotalPhys - ms.ullAvailPhys) : 0;
    }

    PERFORMANCE_INFORMATION pi{};
    pi.cb = sizeof(pi);
    if (GetPerformanceInfo(&pi, sizeof(pi))) {
        const uint64_t page = static_cast<uint64_t>(pi.PageSize);
        result.committedBytes = static_cast<uint64_t>(pi.CommitTotal) * page;
        result.commitLimitBytes = static_cast<uint64_t>(pi.CommitLimit) * page;
    }

    std::unordered_map<DWORD, HWND> pidToHwnd;
    EnumWindows(
        [](HWND h, LPARAM lp) -> BOOL {
            if (!IsWindowVisible(h))
                return TRUE;
            const LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
            if ((ex & WS_EX_TOOLWINDOW) != 0 && (ex & WS_EX_APPWINDOW) == 0)
                return TRUE;
            if (!IsIconic(h)) {
                RECT rc{};
                if (!GetWindowRect(h, &rc) || (rc.right - rc.left) < 60 || (rc.bottom - rc.top) < 40)
                    return TRUE;
            }
            DWORD pid = 0;
            GetWindowThreadProcessId(h, &pid);
            if (pid > 4) {
                auto* map = reinterpret_cast<std::unordered_map<DWORD, HWND>*>(lp);
                map->try_emplace(pid, h);
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&pidToHwnd));

    std::vector<RawProcessMemorySample> samples;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe{};
        pe.dwSize = sizeof(pe);
        if (Process32FirstW(snap, &pe)) {
            do {
                if (pe.th32ProcessID == 0)
                    continue;
                RawProcessMemorySample s;
                s.pid = pe.th32ProcessID;
                s.parentPid = pe.th32ParentProcessID;
                s.exeName = pe.szExeFile;
                if (auto wit = pidToHwnd.find(s.pid); wit != pidToHwnd.end())
                    s.primaryHwnd = wit->second;

                HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, s.pid);
                if (hp) {
                    FILETIME ftCreate{}, ftExit{}, ftKernel{}, ftUser{};
                    if (GetProcessTimes(hp, &ftCreate, &ftExit, &ftKernel, &ftUser)) {
                        ULARGE_INTEGER ui{};
                        ui.LowPart = ftCreate.dwLowDateTime;
                        ui.HighPart = ftCreate.dwHighDateTime;
                        s.createTime = ui.QuadPart;
                    }
                    ProcessMemoryCountersEx2Compat pmc2{};
                    pmc2.cb = sizeof(pmc2);
                    if (GetProcessMemoryInfo(hp, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc2), sizeof(pmc2))) {
                        s.privateWorkingSetBytes = pmc2.PrivateWorkingSetSize > 0
                            ? static_cast<uint64_t>(pmc2.PrivateWorkingSetSize)
                            : static_cast<uint64_t>(pmc2.WorkingSetSize);
                        s.privateCommitBytes = static_cast<uint64_t>(pmc2.PrivateUsage);
                    } else {
                        PROCESS_MEMORY_COUNTERS_EX pmcEx{};
                        pmcEx.cb = sizeof(pmcEx);
                        if (GetProcessMemoryInfo(hp, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmcEx), sizeof(pmcEx))) {
                            s.privateWorkingSetBytes = static_cast<uint64_t>(pmcEx.WorkingSetSize);
                            s.privateCommitBytes = static_cast<uint64_t>(pmcEx.PrivateUsage);
                        }
                    }
                    CloseHandle(hp);
                }
                samples.push_back(std::move(s));
            } while (Process32NextW(snap, &pe));
        }
        CloseHandle(snap);
    }

    result.apps = AggregateAppMemory(samples, result.compressionBytes, sortByCommit);
    if (maxApps > 0 && result.apps.size() > maxApps)
        result.apps.resize(maxApps);
    return result;
}

bool IsGameOrFullscreenActive(const MemoryCleanerConfig& cfg, std::wstring& reason)
{
    reason.clear();

    if (HMODULE hShell = GetModuleHandleW(L"shell32.dll")) {
        auto pfn = reinterpret_cast<PFN_SHQueryUserNotificationState>(reinterpret_cast<void*>(GetProcAddress(hShell, "SHQueryUserNotificationState")));
        if (pfn) {
            int state = 0;
            if (SUCCEEDED(pfn(&state))) {
                // QUNS_BUSY=2, QUNS_RUNNING_D3D_FULL_SCREEN=3, QUNS_PRESENTATION_MODE=4
                if (state == 3) {
                    reason = Tr(L"Fullscreen game / 3D app detected");
                    return true;
                }
                if (state == 2 || state == 4) {
                    reason = Tr(L"Fullscreen focus state detected");
                    return true;
                }
            }
        }
    }

    if (!cfg.extraGameProcesses.empty()) {
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap != INVALID_HANDLE_VALUE) {
            PROCESSENTRY32W pe{};
            pe.dwSize = sizeof(pe);
            if (Process32FirstW(snap, &pe)) {
                do {
                    const std::wstring exeLower = LowerTrimmed(pe.szExeFile);
                    if (ContainsProcessName(cfg.extraGameProcesses, exeLower)) {
                        reason = TrFormat(L"Game process %s detected", pe.szExeFile);
                        CloseHandle(snap);
                        return true;
                    }
                } while (Process32NextW(snap, &pe));
            }
            CloseHandle(snap);
        }
    }

    return false;
}

AutoCleanTrigger EvaluateAutoClean(const MemoryCleanerConfig& cfg, uint32_t loadPercent, bool inGame, bool exitedGame, ULONGLONG nowMs,
                                     ULONGLONG lastCleanMs)
{
    if (!cfg.enabled || !cfg.autoCleanEnabled)
        return AutoCleanTrigger::None;
    if (cfg.pauseInGame && inGame)
        return AutoCleanTrigger::None;

    const ULONGLONG cooldownMs = static_cast<ULONGLONG>(std::clamp(cfg.cooldownSeconds, 30, 600)) * 1000ULL;
    if (lastCleanMs > 0 && nowMs >= lastCleanMs && (nowMs - lastCleanMs) < cooldownMs)
        return AutoCleanTrigger::None;

    if (exitedGame && cfg.autoCleanOnGameExit && loadPercent >= 60u)
        return AutoCleanTrigger::GameExit;

    const uint32_t thresh = static_cast<uint32_t>(std::clamp(cfg.thresholdPercent, 50, 95));
    if (loadPercent >= thresh)
        return AutoCleanTrigger::Threshold;

    if (cfg.intervalMinutes > 0 && lastCleanMs > 0 && nowMs >= lastCleanMs) {
        const ULONGLONG intervalMs = static_cast<ULONGLONG>(std::clamp(cfg.intervalMinutes, 5, 120)) * 60000ULL;
        if ((nowMs - lastCleanMs) >= intervalMs)
            return AutoCleanTrigger::Interval;
    }

    return AutoCleanTrigger::None;
}

MemoryCleanResult ExecuteMemoryClean(MemoryCleanMode mode, const MemoryCleanerConfig& cfg, bool isAdmin)
{
    MemoryCleanResult res{};
    res.mode = mode;
    res.isAdmin = isAdmin;

    const ULONGLONG t0 = GetTickCount64();
    const MemorySnapshot before = QueryMemorySnapshot();
    res.usedBefore = before.usedPhys;
    res.loadBefore = before.loadPercent;

    EnablePrivilege(L"SeProfileSingleProcessPrivilege");
    EnablePrivilege(L"SeIncreaseQuotaPrivilege");
    EnablePrivilege(L"SeDebugPrivilege");

    PFN_NtSetSystemInformation pfnNtSet = ResolveNtSetSystemInformation();

    TrimProtectedWorkingSets(cfg, res.trimmedProcesses, res.skippedProcesses);

    if (mode == MemoryCleanMode::Smart) {
        res.ntStepsTotal = 4;
        if (CallCombineMemory(pfnNtSet)) ++res.ntStepsOk;
        if (CallRegistryCacheFlush(pfnNtSet)) ++res.ntStepsOk;
        if (CallMemoryListCommand(pfnNtSet, kMemoryPurgeLowPriorityStandbyList)) ++res.ntStepsOk;
        if (CallFlushFileCache()) ++res.ntStepsOk;
    } else {
        res.ntStepsTotal = 5;
        if (cfg.protectedProcesses.empty())
            CallMemoryListCommand(pfnNtSet, kMemoryEmptyWorkingSets);
        if (CallFlushFileCache()) ++res.ntStepsOk;
        if (CallRegistryCacheFlush(pfnNtSet)) ++res.ntStepsOk;
        if (CallCombineMemory(pfnNtSet)) ++res.ntStepsOk;
        if (CallMemoryListCommand(pfnNtSet, kMemoryFlushModifiedList)) ++res.ntStepsOk;
        if (CallMemoryListCommand(pfnNtSet, kMemoryPurgeStandbyList)) ++res.ntStepsOk;
    }

    Sleep(120);

    const MemorySnapshot after = QueryMemorySnapshot();
    res.usedAfter = after.usedPhys;
    res.loadAfter = after.loadPercent;
    res.freedBytes = static_cast<int64_t>(before.usedPhys) - static_cast<int64_t>(after.usedPhys);
    res.elapsedMs = static_cast<uint32_t>(GetTickCount64() - t0);

    const wchar_t* modeName = (mode == MemoryCleanMode::Smart) ? Tr(L"Smart clean") : Tr(L"Deep release");
    const double sec = static_cast<double>(res.elapsedMs) / 1000.0;

    if (!isAdmin && res.ntStepsOk == 0) {
        if (res.freedBytes > 0) {
            res.summaryText = TrFormat(L"%s finished (limited): freed %s (%u%% -> %u%%)", modeName,
                                       FormatMemoryBytes(static_cast<uint64_t>(res.freedBytes)).c_str(), res.loadBefore, res.loadAfter);
        } else {
            res.summaryText = TrFormat(L"Limited mode trimmed %d processes; run Atrium as admin for kernel cache release", res.trimmedProcesses);
        }
    } else if (res.freedBytes > 0) {
        res.summaryText = TrFormat(L"%s finished: freed %s (%u%% -> %u%% · %.1fs)", modeName,
                                   FormatMemoryBytes(static_cast<uint64_t>(res.freedBytes)).c_str(), res.loadBefore, res.loadAfter, sec);
    } else {
        res.summaryText = TrFormat(L"%s finished: trimmed %d processes & cache (%u%% used · %.1fs)", modeName, res.trimmedProcesses, res.loadAfter, sec);
    }
    return res;
}

std::wstring FormatMemoryBytes(uint64_t bytes)
{
    wchar_t buf[64]{};
    constexpr double kKB = 1024.0;
    constexpr double kMB = kKB * 1024.0;
    constexpr double kGB = kMB * 1024.0;

    if (static_cast<double>(bytes) >= kGB)
        swprintf_s(buf, L"%.2f GB", static_cast<double>(bytes) / kGB);
    else if (static_cast<double>(bytes) >= kMB)
        swprintf_s(buf, L"%.1f MB", static_cast<double>(bytes) / kMB);
    else
        swprintf_s(buf, L"%.0f KB", static_cast<double>(bytes) / kKB);
    return buf;
}

} // namespace atrium
