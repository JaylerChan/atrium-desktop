// CPU, RAM, and NVIDIA GPU (NVML) hardware telemetry reader.
#pragma once

#include <windows.h>

#include <cstdint>

namespace atrium {

struct TelemetrySnapshot {
    int cpuPercent = 0;
    int memPercent = 0;
    float memUsedGb = 0.0f;
    float memTotalGb = 0.0f;

    bool gpuAvailable = false;
    int gpuPercent = 0;
    int gpuTempC = 0;
    float gpuPowerW = 0.0f;
    unsigned int vramUsedMb = 0;
    unsigned int vramTotalMb = 0;
};

class TelemetryReader {
public:
    TelemetryReader() = default;
    ~TelemetryReader();
    TelemetryReader(const TelemetryReader&) = delete;
    TelemetryReader& operator=(const TelemetryReader&) = delete;

    void Init();
    void Shutdown();
    TelemetrySnapshot Sample();

private:
    bool InitNvml();

    uint64_t prevIdle_ = 0;
    uint64_t prevKernel_ = 0;
    uint64_t prevUser_ = 0;
    bool hasPrevCpu_ = false;

    HMODULE nvmlMod_ = nullptr;
    bool nvmlProbed_ = false;
    bool nvmlInitialized_ = false;
    void* nvmlDevice_ = nullptr;

    using FnNvmlInit = int (*)(void);
    using FnNvmlShutdown = int (*)(void);
    using FnNvmlGetCount = int (*)(unsigned int*);
    using FnNvmlGetHandle = int (*)(unsigned int, void**);
    using FnNvmlGetTemp = int (*)(void*, int, unsigned int*);
    using FnNvmlGetPower = int (*)(void*, unsigned int*);
    using FnNvmlGetUtil = int (*)(void*, void*);
    using FnNvmlGetMem = int (*)(void*, void*);

    FnNvmlInit pInit_ = nullptr;
    FnNvmlShutdown pShutdown_ = nullptr;
    FnNvmlGetCount pGetCount_ = nullptr;
    FnNvmlGetHandle pGetHandle_ = nullptr;
    FnNvmlGetTemp pGetTemp_ = nullptr;
    FnNvmlGetPower pGetPower_ = nullptr;
    FnNvmlGetUtil pGetUtil_ = nullptr;
    FnNvmlGetMem pGetMem_ = nullptr;
};

} // namespace atrium
