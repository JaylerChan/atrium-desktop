// Zero-injection ETW frame-rate monitor for the active foreground process.
#pragma once

#include <windows.h>

#include <atomic>
#include <cstdint>

namespace atrium {

class FpsEtwMonitor {
public:
    static constexpr size_t kMaxSlots = 16;
    static constexpr size_t kRingSize = 256;

    struct TimestampRing {
        int64_t ticks[kRingSize]{};
        uint32_t head = 0;
        uint32_t count = 0;
        int64_t lastTick = 0;

        void Push(int64_t qpc);
        int ComputeFps(int64_t nowQpc, int64_t qpcFreq, bool& hasRecent) const;
    };

    struct PidSlot {
        uint32_t pid = 0;
        int64_t lastSeenQpc = 0;
        wchar_t exeName[64]{};
        TimestampRing dxgiRing;
        TimestampRing dxgkRing;
    };

    FpsEtwMonitor() = default;
    ~FpsEtwMonitor();
    FpsEtwMonitor(const FpsEtwMonitor&) = delete;
    FpsEtwMonitor& operator=(const FpsEtwMonitor&) = delete;

    bool Start();
    void Stop();
    bool IsActive() const { return active_.load(std::memory_order_acquire); }

    // Returns true if ETW session is active; fpsOut is -1 when no foreground frames were presented recently.
    bool SampleForegroundFps(int& fpsOut);

    // Public for static Win32 ETW callback.
    void HandleEventRecord(void* eventRecordPtr);

private:
    static DWORD WINAPI ConsumerThreadProc(LPVOID param);
    void RunConsumer();

    PidSlot* FindOrAllocSlotLocked(uint32_t pid, int64_t nowQpc);

    SRWLOCK lock_ = SRWLOCK_INIT;
    PidSlot slots_[kMaxSlots]{};
    int64_t qpcFreq_ = 0;
    uint32_t selfPid_ = 0;

    std::atomic<bool> active_{false};
    std::atomic<bool> stopping_{false};
    uint64_t sessionHandle_ = 0;
    uint64_t traceHandle_ = static_cast<uint64_t>(-1);
    HANDLE thread_ = nullptr;
};

} // namespace atrium
