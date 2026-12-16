#include "shell/hardware_telemetry.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace atrium {

namespace {

struct NvmlUtilization {
    unsigned int gpu;
    unsigned int memory;
};

struct NvmlMemory {
    unsigned long long total;
    unsigned long long free;
    unsigned long long used;
};

uint64_t FileTimeToU64(const FILETIME& ft)
{
    return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | static_cast<uint64_t>(ft.dwLowDateTime);
}

template<typename Fn>
Fn LoadProc(HMODULE mod, const char* name)
{
    return reinterpret_cast<Fn>(reinterpret_cast<void*>(GetProcAddress(mod, name)));
}

HMODULE LoadNvmlLibrary()
{
    if (HMODULE mod = LoadLibraryW(L"nvml.dll"))
        return mod;
    wchar_t path[MAX_PATH * 2]{};
    const DWORD n = ExpandEnvironmentStringsW(L"%ProgramFiles%\\NVIDIA Corporation\\NVSMI\\nvml.dll", path, static_cast<DWORD>(std::size(path)));
    if (n > 0 && n < std::size(path))
        return LoadLibraryW(path);
    return nullptr;
}

} // namespace

TelemetryReader::~TelemetryReader() { Shutdown(); }

void TelemetryReader::Init()
{
    FILETIME idle{}, kernel{}, user{};
    if (GetSystemTimes(&idle, &kernel, &user)) {
        prevIdle_ = FileTimeToU64(idle);
        prevKernel_ = FileTimeToU64(kernel);
        prevUser_ = FileTimeToU64(user);
        hasPrevCpu_ = true;
    }
    InitNvml();
}

bool TelemetryReader::InitNvml()
{
    if (nvmlInitialized_ && nvmlDevice_)
        return true;
    if (nvmlProbed_ && !nvmlMod_)
        return false;

    if (!nvmlMod_) {
        nvmlProbed_ = true;
        nvmlMod_ = LoadNvmlLibrary();
        if (!nvmlMod_)
            return false;
        pInit_ = LoadProc<FnNvmlInit>(nvmlMod_, "nvmlInit_v2");
        pShutdown_ = LoadProc<FnNvmlShutdown>(nvmlMod_, "nvmlShutdown");
        pGetCount_ = LoadProc<FnNvmlGetCount>(nvmlMod_, "nvmlDeviceGetCount_v2");
        pGetHandle_ = LoadProc<FnNvmlGetHandle>(nvmlMod_, "nvmlDeviceGetHandleByIndex_v2");
        pGetTemp_ = LoadProc<FnNvmlGetTemp>(nvmlMod_, "nvmlDeviceGetTemperature");
        pGetPower_ = LoadProc<FnNvmlGetPower>(nvmlMod_, "nvmlDeviceGetPowerUsage");
        pGetUtil_ = LoadProc<FnNvmlGetUtil>(nvmlMod_, "nvmlDeviceGetUtilizationRates");
        pGetMem_ = LoadProc<FnNvmlGetMem>(nvmlMod_, "nvmlDeviceGetMemoryInfo");
    }

    if (!pInit_ || !pGetCount_ || !pGetHandle_)
        return false;

    if (!nvmlInitialized_) {
        if (pInit_() != 0)
            return false;
        nvmlInitialized_ = true;
    }

    unsigned int count = 0;
    if (pGetCount_(&count) != 0 || count == 0)
        return false;
    void* dev = nullptr;
    if (pGetHandle_(0, &dev) != 0 || !dev)
        return false;
    nvmlDevice_ = dev;
    return true;
}

void TelemetryReader::Shutdown()
{
    if (nvmlInitialized_ && pShutdown_)
        pShutdown_();
    nvmlInitialized_ = false;
    nvmlDevice_ = nullptr;
    if (nvmlMod_) {
        FreeLibrary(nvmlMod_);
        nvmlMod_ = nullptr;
    }
    nvmlProbed_ = false;
}

TelemetrySnapshot TelemetryReader::Sample()
{
    TelemetrySnapshot snap{};

    FILETIME idle{}, kernel{}, user{};
    if (GetSystemTimes(&idle, &kernel, &user)) {
        const uint64_t i = FileTimeToU64(idle);
        const uint64_t k = FileTimeToU64(kernel);
        const uint64_t u = FileTimeToU64(user);
        if (hasPrevCpu_) {
            const uint64_t dIdle = i - prevIdle_;
            const uint64_t dKernel = k - prevKernel_;
            const uint64_t dUser = u - prevUser_;
            const uint64_t total = dKernel + dUser;
            if (total > 0) {
                const double busy = (total > dIdle) ? static_cast<double>(total - dIdle) : 0.0;
                snap.cpuPercent = std::clamp(static_cast<int>(std::lround(busy * 100.0 / static_cast<double>(total))), 0, 100);
            }
        }
        prevIdle_ = i;
        prevKernel_ = k;
        prevUser_ = u;
        hasPrevCpu_ = true;
    }

    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof(ms);
    if (GlobalMemoryStatusEx(&ms) && ms.ullTotalPhys > 0) {
        const uint64_t used = (ms.ullTotalPhys >= ms.ullAvailPhys) ? (ms.ullTotalPhys - ms.ullAvailPhys) : 0;
        constexpr double kGiB = 1024.0 * 1024.0 * 1024.0;
        snap.memTotalGb = static_cast<float>(static_cast<double>(ms.ullTotalPhys) / kGiB);
        snap.memUsedGb = static_cast<float>(static_cast<double>(used) / kGiB);
        snap.memPercent = std::clamp(static_cast<int>(std::lround(static_cast<double>(used) * 100.0 / static_cast<double>(ms.ullTotalPhys))), 0, 100);
    }

    if (nvmlDevice_ || InitNvml()) {
        bool anyOk = false;
        if (pGetTemp_) {
            unsigned int temp = 0;
            if (pGetTemp_(nvmlDevice_, 0 /* NVML_TEMPERATURE_GPU */, &temp) == 0) {
                snap.gpuTempC = static_cast<int>(temp);
                anyOk = true;
            }
        }
        if (pGetPower_) {
            unsigned int mw = 0;
            if (pGetPower_(nvmlDevice_, &mw) == 0) {
                snap.gpuPowerW = static_cast<float>(mw) / 1000.0f;
                anyOk = true;
            }
        }
        if (pGetUtil_) {
            NvmlUtilization util{};
            if (pGetUtil_(nvmlDevice_, &util) == 0) {
                snap.gpuPercent = std::clamp(static_cast<int>(util.gpu), 0, 100);
                anyOk = true;
            }
        }
        if (pGetMem_) {
            NvmlMemory mem{};
            if (pGetMem_(nvmlDevice_, &mem) == 0 && mem.total > 0) {
                snap.vramUsedMb = static_cast<unsigned int>(mem.used / (1024ULL * 1024ULL));
                snap.vramTotalMb = static_cast<unsigned int>(mem.total / (1024ULL * 1024ULL));
                anyOk = true;
            }
        }
        snap.gpuAvailable = anyOk;
    }

    return snap;
}

} // namespace atrium
