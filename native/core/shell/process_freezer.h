// Native process suspension/resume ("Freeze") with protected process guard, auto-breath scheduler, and crash recovery.
#pragma once

#include <windows.h>

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace atrium {

enum class FreezeState {
    None = 0,
    Frozen = 1,
    FrozenBreathing = 2,
};

enum class FreezeOutcome {
    Frozen,
    AlreadyFrozen,
    ProtectedProcess,
    OtherWindowVisible,
    AccessDenied,
    InvalidTarget,
};

struct FrozenRecoveryItem {
    DWORD pid = 0;
    uint64_t createTime = 0;
    std::wstring exe;
    std::vector<std::pair<DWORD, uint64_t>> children;
};

// Pure helpers exposed for unit testing.
bool IsProtectedFreezeProcess(std::wstring_view exeLower);
std::wstring SerializeFrozenRecoveryJson(const std::vector<FrozenRecoveryItem>& items);
bool ParseFrozenRecoveryJson(const std::wstring& text, std::vector<FrozenRecoveryItem>& out);
uint64_t ComputeNextBreathDelayMs(int intervalSec, int wakeMs);

class ProcessFreezer {
public:
    ProcessFreezer();
    ~ProcessFreezer();
    ProcessFreezer(const ProcessFreezer&) = delete;
    ProcessFreezer& operator=(const ProcessFreezer&) = delete;

    void Configure(int breathIntervalSec, int breathWakeMs, bool trimOnFreeze);
    void RecoverFromDisk();

    FreezeOutcome FreezeWindow(HWND hwnd, bool autoBreath, const std::vector<HWND>& allowedSamePidWindows = {}, bool checkOtherVisibleWindows = true);
    bool ThawWindow(HWND hwnd);
    bool ThawPid(DWORD pid);
    bool ThawExe(std::wstring_view exePathOrName);
    // Returns FreezeOutcome (Frozen if newly frozen, AlreadyFrozen if thawed — check outNowFrozen for final state).
    FreezeOutcome ToggleWindowFreeze(HWND hwnd, bool defaultAutoBreath, bool& outNowFrozen);
    bool SetAutoBreathForWindow(HWND hwnd, bool on);
    bool SetAutoBreathByPid(DWORD pid, bool on);
    FreezeState GetWindowFreezeState(HWND hwnd) const;
    FreezeState GetPidFreezeState(DWORD pid) const;

    void ResumeAll();
    void Shutdown();
    std::wstring StatusJson() const;

    std::function<void()> onChanged;

private:
    struct FrozenChild {
        DWORD pid = 0;
        uint64_t createTime = 0;
    };
    struct FrozenEntry {
        DWORD rootPid = 0;
        uint64_t createTime = 0;
        std::wstring exeName;
        std::wstring title;
        std::vector<FrozenChild> children;
        bool autoBreath = false;
        bool currentlySuspended = false;
        bool breathingNow = false;
        ULONGLONG frozenAtMs = 0;
        ULONGLONG nextBreathAtMs = 0;
        uint32_t breathCount = 0;
    };

    void EnsureBreathThreadLocked();
    void BreathLoop();
    void PersistRecoveryLocked() const;
    std::wstring RecoveryFilePath() const;
    bool SuspendEntryLocked(FrozenEntry& e) const;
    bool ResumeEntryLocked(FrozenEntry& e) const;
    void NotifyChanged() const;

    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::thread breathThread_;
    bool stopping_ = false;
    int breathIntervalSec_ = 30;
    int breathWakeMs_ = 250;
    bool trimOnFreeze_ = false;
    std::unordered_map<DWORD, FrozenEntry> frozen_;
};

} // namespace atrium
