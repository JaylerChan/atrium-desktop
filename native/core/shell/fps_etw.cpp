#include "shell/fps_etw.h"

#include <wmistr.h>
#include <evntrace.h>
#include <evntcons.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <iterator>

#ifndef EVENT_FILTER_TYPE_EVENT_ID
#define EVENT_FILTER_TYPE_EVENT_ID 0x80000200
#endif

#ifndef PROCESS_TRACE_MODE_RAW_TIMESTAMP
#define PROCESS_TRACE_MODE_RAW_TIMESTAMP 0x00000040
#endif

namespace atrium {

namespace {

constexpr const wchar_t* kSessionName = L"Atrium_Stats_FPS_Session";

// {CA11C036-0102-4A2D-A6AD-F03CFED5D3C9} Microsoft-Windows-DXGI
const GUID kDxgiProvider = {0xca11c036, 0x0102, 0x4a2d, {0xa6, 0xad, 0xf0, 0x3c, 0xfe, 0xd5, 0xd3, 0xc9}};
// {783ACA0A-790E-4D7F-8451-AA850511C6B9} Microsoft-Windows-D3D9
const GUID kD3d9Provider = {0x783aca0a, 0x790e, 0x4d7f, {0x84, 0x51, 0xaa, 0x85, 0x05, 0x11, 0xc6, 0xb9}};
// {802EC45A-1E99-4B83-9920-87C98277BA9D} Microsoft-Windows-DxgKrnl
const GUID kDxgKrnlProvider = {0x802ec45a, 0x1e99, 0x4b83, {0x99, 0x20, 0x87, 0xc9, 0x82, 0x77, 0xba, 0x9d}};

#pragma pack(push, 1)
struct FilterEventId1 {
    BOOLEAN FilterIn;
    UCHAR Reserved;
    USHORT Count;
    USHORT Events[1];
};

struct FilterEventId2 {
    BOOLEAN FilterIn;
    UCHAR Reserved;
    USHORT Count;
    USHORT Events[2];
};
#pragma pack(pop)

struct SessionPropertiesBuffer {
    EVENT_TRACE_PROPERTIES props;
    wchar_t loggerName[64];
};

bool GuidsEqual(const GUID& a, const GUID& b)
{
    return std::memcmp(&a, &b, sizeof(GUID)) == 0;
}

void QueryLowerExeBasename(uint32_t pid, wchar_t* out, size_t cap)
{
    if (!out || cap == 0)
        return;
    out[0] = L'\0';
    if (pid == 0)
        return;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h)
        return;
    wchar_t path[MAX_PATH * 2]{};
    DWORD len = MAX_PATH * 2;
    if (QueryFullProcessImageNameW(h, 0, path, &len) && len > 0) {
        const wchar_t* base = path;
        for (DWORD i = 0; i < len; ++i) {
            if (path[i] == L'\\' || path[i] == L'/')
                base = &path[i + 1];
        }
        size_t j = 0;
        for (; base[j] && j + 1 < cap; ++j)
            out[j] = static_cast<wchar_t>(std::towlower(base[j]));
        out[j] = L'\0';
    }
    CloseHandle(h);
}

struct ChildPidSearch {
    uint32_t hostPid;
    uint32_t foundPid;
};

BOOL CALLBACK EnumUwpChildProc(HWND hwnd, LPARAM lparam)
{
    auto* ctx = reinterpret_cast<ChildPidSearch*>(lparam);
    DWORD cpid = 0;
    GetWindowThreadProcessId(hwnd, &cpid);
    if (cpid != 0 && cpid != ctx->hostPid) {
        ctx->foundPid = static_cast<uint32_t>(cpid);
        return FALSE;
    }
    return TRUE;
}

uint32_t ResolveTargetForegroundPid(wchar_t* outExe, size_t outExeCap)
{
    if (outExe && outExeCap > 0)
        outExe[0] = L'\0';
    HWND fg = GetForegroundWindow();
    if (!fg)
        return 0;
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    if (pid == 0)
        return 0;

    wchar_t exe[64]{};
    QueryLowerExeBasename(static_cast<uint32_t>(pid), exe, std::size(exe));
    if (std::wcscmp(exe, L"applicationframehost.exe") == 0) {
        ChildPidSearch search{static_cast<uint32_t>(pid), 0};
        EnumChildWindows(fg, EnumUwpChildProc, reinterpret_cast<LPARAM>(&search));
        if (search.foundPid != 0) {
            pid = search.foundPid;
            QueryLowerExeBasename(static_cast<uint32_t>(pid), exe, std::size(exe));
        }
    }
    if (outExe && outExeCap > 0)
        wcsncpy_s(outExe, outExeCap, exe, _TRUNCATE);
    return static_cast<uint32_t>(pid);
}

void WINAPI StaticEventRecordCallback(PEVENT_RECORD eventRecord)
{
    if (!eventRecord || !eventRecord->UserContext)
        return;
    reinterpret_cast<FpsEtwMonitor*>(eventRecord->UserContext)->HandleEventRecord(eventRecord);
}

ULONG EnableFilteredProvider(TRACEHANDLE session, const GUID& guid, ULONGLONG keywords, const USHORT* ids, USHORT idCount)
{
    ENABLE_TRACE_PARAMETERS params{};
    params.Version = ENABLE_TRACE_PARAMETERS_VERSION_2;

    FilterEventId1 f1{};
    FilterEventId2 f2{};
    EVENT_FILTER_DESCRIPTOR desc{};
    if (idCount == 1) {
        f1.FilterIn = TRUE;
        f1.Count = 1;
        f1.Events[0] = ids[0];
        desc.Ptr = reinterpret_cast<ULONGLONG>(&f1);
        desc.Size = sizeof(f1);
        desc.Type = EVENT_FILTER_TYPE_EVENT_ID;
        params.EnableFilterDesc = &desc;
        params.FilterDescCount = 1;
    } else if (idCount == 2) {
        f2.FilterIn = TRUE;
        f2.Count = 2;
        f2.Events[0] = ids[0];
        f2.Events[1] = ids[1];
        desc.Ptr = reinterpret_cast<ULONGLONG>(&f2);
        desc.Size = sizeof(f2);
        desc.Type = EVENT_FILTER_TYPE_EVENT_ID;
        params.EnableFilterDesc = &desc;
        params.FilterDescCount = 1;
    }

    ULONG rc = EnableTraceEx2(session, &guid, EVENT_CONTROL_CODE_ENABLE_PROVIDER, TRACE_LEVEL_INFORMATION, keywords, 0, 0, &params);
    if (rc != ERROR_SUCCESS && idCount > 0) {
        ENABLE_TRACE_PARAMETERS plain{};
        plain.Version = ENABLE_TRACE_PARAMETERS_VERSION_2;
        rc = EnableTraceEx2(session, &guid, EVENT_CONTROL_CODE_ENABLE_PROVIDER, TRACE_LEVEL_INFORMATION, keywords, 0, 0, &plain);
    }
    return rc;
}

} // namespace

void FpsEtwMonitor::TimestampRing::Push(int64_t qpc)
{
    ticks[head] = qpc;
    head = static_cast<uint32_t>((head + 1) % kRingSize);
    if (count < kRingSize)
        ++count;
    lastTick = qpc;
}

int FpsEtwMonitor::TimestampRing::ComputeFps(int64_t nowQpc, int64_t qpcFreq, bool& hasRecent) const
{
    hasRecent = false;
    if (qpcFreq <= 0 || count == 0)
        return -1;

    const int64_t staleCutoff = nowQpc - (qpcFreq * 12) / 10; // 1.2 s
    if (lastTick < staleCutoff)
        return -1;

    const int64_t winStart = nowQpc - qpcFreq;
    int inWindow = 0;
    int64_t oldest = 0;
    int64_t newest = 0;

    const uint32_t startIdx = (head + kRingSize - count) % kRingSize;
    for (uint32_t i = 0; i < count; ++i) {
        const int64_t t = ticks[(startIdx + i) % kRingSize];
        if (t >= winStart && t <= nowQpc) {
            if (inWindow == 0)
                oldest = t;
            newest = t;
            ++inWindow;
        }
    }

    if (inWindow == 0)
        return -1;
    hasRecent = true;
    if (inWindow == 1)
        return 1;

    const int64_t span = newest - oldest;
    if (span >= qpcFreq / 4) {
        const double fps = static_cast<double>(inWindow - 1) * static_cast<double>(qpcFreq) / static_cast<double>(span);
        return std::max(1, static_cast<int>(std::lround(fps)));
    }
    return inWindow;
}

FpsEtwMonitor::~FpsEtwMonitor() { Stop(); }

bool FpsEtwMonitor::Start()
{
    if (active_.load(std::memory_order_acquire))
        return true;

    LARGE_INTEGER freq{};
    QueryPerformanceFrequency(&freq);
    qpcFreq_ = freq.QuadPart;
    selfPid_ = static_cast<uint32_t>(GetCurrentProcessId());
    stopping_.store(false, std::memory_order_release);

    SessionPropertiesBuffer stopBuf{};
    stopBuf.props.Wnode.BufferSize = sizeof(stopBuf);
    stopBuf.props.LoggerNameOffset = offsetof(SessionPropertiesBuffer, loggerName);
    ControlTraceW(0, kSessionName, &stopBuf.props, EVENT_TRACE_CONTROL_STOP);

    SessionPropertiesBuffer buf{};
    buf.props.Wnode.BufferSize = sizeof(buf);
    buf.props.Wnode.Flags = WNODE_FLAG_TRACED_GUID;
    buf.props.Wnode.ClientContext = 1; // QPC clock resolution
    buf.props.BufferSize = 64;
    buf.props.MinimumBuffers = 2;
    buf.props.MaximumBuffers = 8;
    buf.props.FlushTimer = 1;
    buf.props.LogFileMode = EVENT_TRACE_REAL_TIME_MODE;
    buf.props.LoggerNameOffset = offsetof(SessionPropertiesBuffer, loggerName);

    TRACEHANDLE hSession = 0;
    const ULONG rc = StartTraceW(&hSession, kSessionName, &buf.props);
    if (rc != ERROR_SUCCESS) {
        active_.store(false, std::memory_order_release);
        return false;
    }
    sessionHandle_ = static_cast<uint64_t>(hSession);

    const USHORT dxgiIds[2] = {42, 55};
    const USHORT d3d9Ids[1] = {1};
    const USHORT dxgkIds[1] = {184};
    EnableFilteredProvider(hSession, kDxgiProvider, 0x2ULL, dxgiIds, 2);
    EnableFilteredProvider(hSession, kD3d9Provider, 0x2ULL, d3d9Ids, 1);
    EnableFilteredProvider(hSession, kDxgKrnlProvider, 0x1ULL, dxgkIds, 1);

    EVENT_TRACE_LOGFILEW logFile{};
    logFile.LoggerName = const_cast<LPWSTR>(kSessionName);
    logFile.ProcessTraceMode = PROCESS_TRACE_MODE_REAL_TIME | PROCESS_TRACE_MODE_EVENT_RECORD | PROCESS_TRACE_MODE_RAW_TIMESTAMP;
    logFile.EventRecordCallback = &StaticEventRecordCallback;
    logFile.Context = this;

    TRACEHANDLE hTrace = OpenTraceW(&logFile);
    if (hTrace == INVALID_PROCESSTRACE_HANDLE) {
        ControlTraceW(hSession, nullptr, &buf.props, EVENT_TRACE_CONTROL_STOP);
        sessionHandle_ = 0;
        active_.store(false, std::memory_order_release);
        return false;
    }
    traceHandle_ = static_cast<uint64_t>(hTrace);
    active_.store(true, std::memory_order_release);

    thread_ = CreateThread(nullptr, 0, &FpsEtwMonitor::ConsumerThreadProc, this, 0, nullptr);
    if (!thread_) {
        Stop();
        return false;
    }
    return true;
}

void FpsEtwMonitor::Stop()
{
    stopping_.store(true, std::memory_order_release);
    active_.store(false, std::memory_order_release);

    if (sessionHandle_ != 0) {
        SessionPropertiesBuffer stopBuf{};
        stopBuf.props.Wnode.BufferSize = sizeof(stopBuf);
        stopBuf.props.LoggerNameOffset = offsetof(SessionPropertiesBuffer, loggerName);
        ControlTraceW(static_cast<TRACEHANDLE>(sessionHandle_), nullptr, &stopBuf.props, EVENT_TRACE_CONTROL_STOP);
        sessionHandle_ = 0;
    }
    if (traceHandle_ != static_cast<uint64_t>(-1)) {
        CloseTrace(static_cast<TRACEHANDLE>(traceHandle_));
        traceHandle_ = static_cast<uint64_t>(-1);
    }
    if (thread_) {
        WaitForSingleObject(thread_, 3000);
        CloseHandle(thread_);
        thread_ = nullptr;
    }
}

DWORD WINAPI FpsEtwMonitor::ConsumerThreadProc(LPVOID param)
{
    reinterpret_cast<FpsEtwMonitor*>(param)->RunConsumer();
    return 0;
}

void FpsEtwMonitor::RunConsumer()
{
    TRACEHANDLE h = static_cast<TRACEHANDLE>(traceHandle_);
    if (h != INVALID_PROCESSTRACE_HANDLE)
        ProcessTrace(&h, 1, nullptr, nullptr);
    active_.store(false, std::memory_order_release);
}

FpsEtwMonitor::PidSlot* FpsEtwMonitor::FindOrAllocSlotLocked(uint32_t pid, int64_t nowQpc)
{
    PidSlot* freeSlot = nullptr;
    PidSlot* oldestSlot = &slots_[0];
    for (size_t i = 0; i < kMaxSlots; ++i) {
        if (slots_[i].pid == pid)
            return &slots_[i];
        if (slots_[i].pid == 0 && !freeSlot)
            freeSlot = &slots_[i];
        if (slots_[i].lastSeenQpc < oldestSlot->lastSeenQpc)
            oldestSlot = &slots_[i];
    }
    PidSlot* chosen = freeSlot ? freeSlot : oldestSlot;
    *chosen = PidSlot{};
    chosen->pid = pid;
    chosen->lastSeenQpc = nowQpc;
    QueryLowerExeBasename(pid, chosen->exeName, std::size(chosen->exeName));
    return chosen;
}

void FpsEtwMonitor::HandleEventRecord(void* eventRecordPtr)
{
    if (stopping_.load(std::memory_order_relaxed) || !eventRecordPtr)
        return;
    const auto* ev = static_cast<const EVENT_RECORD*>(eventRecordPtr);
    const uint32_t pid = static_cast<uint32_t>(ev->EventHeader.ProcessId);
    if (pid == 0 || pid == selfPid_)
        return;

    const GUID& prov = ev->EventHeader.ProviderId;
    const USHORT id = ev->EventHeader.EventDescriptor.Id;
    bool isDxgi = false;
    bool isDxgk = false;

    if (GuidsEqual(prov, kDxgiProvider)) {
        if (id != 42 && id != 55)
            return;
        isDxgi = true;
    } else if (GuidsEqual(prov, kD3d9Provider)) {
        if (id != 1)
            return;
        isDxgi = true;
    } else if (GuidsEqual(prov, kDxgKrnlProvider)) {
        if (id != 184)
            return;
        isDxgk = true;
    } else {
        return;
    }

    int64_t ts = ev->EventHeader.TimeStamp.QuadPart;
    if (ts <= 0) {
        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        ts = now.QuadPart;
    }

    AcquireSRWLockExclusive(&lock_);
    PidSlot* slot = FindOrAllocSlotLocked(pid, ts);
    if (slot) {
        slot->lastSeenQpc = ts;
        if (std::wcscmp(slot->exeName, L"dwm.exe") != 0) {
            if (isDxgi)
                slot->dxgiRing.Push(ts);
            if (isDxgk)
                slot->dxgkRing.Push(ts);
        }
    }
    ReleaseSRWLockExclusive(&lock_);
}

bool FpsEtwMonitor::SampleForegroundFps(int& fpsOut)
{
    fpsOut = -1;
    if (!active_.load(std::memory_order_acquire))
        return false;

    wchar_t fgExe[64]{};
    const uint32_t fgPid = ResolveTargetForegroundPid(fgExe, std::size(fgExe));
    if (fgPid == 0 || fgPid == selfPid_ || std::wcscmp(fgExe, L"dwm.exe") == 0)
        return true;

    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    const int64_t nowQpc = now.QuadPart;

    AcquireSRWLockShared(&lock_);

    for (size_t i = 0; i < kMaxSlots; ++i) {
        const PidSlot& s = slots_[i];
        if (s.pid == fgPid) {
            bool hasRecent = false;
            int fps = s.dxgiRing.ComputeFps(nowQpc, qpcFreq_, hasRecent);
            if (!hasRecent)
                fps = s.dxgkRing.ComputeFps(nowQpc, qpcFreq_, hasRecent);
            if (hasRecent) {
                fpsOut = fps;
                ReleaseSRWLockShared(&lock_);
                return true;
            }
            break;
        }
    }

    if (fgExe[0] != L'\0') {
        int bestFps = -1;
        int64_t bestLastTick = 0;
        for (size_t i = 0; i < kMaxSlots; ++i) {
            const PidSlot& s = slots_[i];
            if (s.pid == 0 || std::wcscmp(s.exeName, fgExe) != 0)
                continue;
            bool hasRecent = false;
            int fps = s.dxgiRing.ComputeFps(nowQpc, qpcFreq_, hasRecent);
            int64_t tick = s.dxgiRing.lastTick;
            if (!hasRecent) {
                fps = s.dxgkRing.ComputeFps(nowQpc, qpcFreq_, hasRecent);
                tick = s.dxgkRing.lastTick;
            }
            if (hasRecent && tick > bestLastTick) {
                bestLastTick = tick;
                bestFps = fps;
            }
        }
        fpsOut = bestFps;
    }

    ReleaseSRWLockShared(&lock_);
    return true;
}

} // namespace atrium
