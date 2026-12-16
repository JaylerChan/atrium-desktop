// Native Windows memory cleaner engine (ported from MemCleanLite): safe protected working-set
// trimming, NT kernel standby/modified list flushing, page combining, and game-guard heuristics.
#pragma once

#include <windows.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace atrium {

struct MemoryCleanerConfig {
    bool enabled = true;
    bool autoCleanEnabled = true;
    int thresholdPercent = 75;   // 50..95
    int intervalMinutes = 10;    // 0 = threshold only; 5..120
    int cooldownSeconds = 90;    // 30..600
    bool pauseInGame = false;
    bool autoCleanOnGameExit = true;
    bool showNotification = true;
    std::vector<std::wstring> protectedProcesses;
    std::vector<std::wstring> extraGameProcesses;
};

struct MemorySnapshot {
    uint64_t totalPhys = 0;
    uint64_t availPhys = 0;
    uint64_t usedPhys = 0;
    uint64_t systemCache = 0;
    uint32_t loadPercent = 0;
    uint32_t processCount = 0;
};

struct RawProcessMemorySample {
    DWORD pid = 0;
    DWORD parentPid = 0;
    uint64_t createTime = 0;
    std::wstring exeName;
    uint64_t privateWorkingSetBytes = 0;
    uint64_t privateCommitBytes = 0;
    HWND primaryHwnd = nullptr;
};

struct AppMemoryGroup {
    std::wstring appName;
    int processCount = 0;
    uint64_t privateWorkingSetBytes = 0;
    uint64_t privateCommitBytes = 0;
    DWORD primaryPid = 0;
    HWND primaryHwnd = nullptr;
    bool canFreeze = false;
    bool isFrozen = false;
    bool isBreathing = false;
};

struct AppMemorySnapshot {
    uint64_t totalPhysBytes = 0;
    uint64_t availPhysBytes = 0;
    uint64_t usedPhysBytes = 0;
    uint64_t committedBytes = 0;
    uint64_t commitLimitBytes = 0;
    uint64_t compressionBytes = 0;
    std::vector<AppMemoryGroup> apps;
};

enum class MemoryCleanMode {
    Smart = 0,
    Deep = 1,
};

enum class AutoCleanTrigger {
    None = 0,
    Threshold = 1,
    Interval = 2,
    GameExit = 3,
};

struct MemoryCleanResult {
    MemoryCleanMode mode = MemoryCleanMode::Smart;
    bool isAdmin = false;
    uint64_t usedBefore = 0;
    uint64_t usedAfter = 0;
    int64_t freedBytes = 0;
    uint32_t loadBefore = 0;
    uint32_t loadAfter = 0;
    uint32_t elapsedMs = 0;
    int trimmedProcesses = 0;
    int skippedProcesses = 0;
    int ntStepsOk = 0;
    int ntStepsTotal = 0;
    std::wstring summaryText;
};

std::vector<std::wstring> ParseMemoryProcessList(std::wstring_view raw);
bool IsBuiltInProtectedProcess(std::wstring_view exeName);
bool IsCurrentProcessAdmin();
MemorySnapshot QueryMemorySnapshot();
std::vector<AppMemoryGroup> AggregateAppMemory(const std::vector<RawProcessMemorySample>& samples, uint64_t& outCompressionBytes,
                                               bool sortByCommit = false);
AppMemorySnapshot QueryAppMemorySnapshot(bool sortByCommit = false, size_t maxApps = 24);
bool IsGameOrFullscreenActive(const MemoryCleanerConfig& cfg, std::wstring& reason);
AutoCleanTrigger EvaluateAutoClean(const MemoryCleanerConfig& cfg, uint32_t loadPercent, bool inGame, bool exitedGame, ULONGLONG nowMs,
                                     ULONGLONG lastCleanMs);
MemoryCleanResult ExecuteMemoryClean(MemoryCleanMode mode, const MemoryCleanerConfig& cfg, bool isAdmin);
std::wstring FormatMemoryBytes(uint64_t bytes);

} // namespace atrium
