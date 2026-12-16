// Compact single-line formatting for top MenuBar hardware telemetry readout.
#pragma once

#include "shell/hardware_telemetry.h"

#include <cstdio>
#include <string>

namespace atrium {

inline void FormatStatsMenuBarStrings(const TelemetrySnapshot& snap, int fps, bool etwActive, bool showVram, std::wstring& outFull,
                                      std::wstring& outCompact)
{
    const std::wstring fpsStr = (etwActive && fps >= 0) ? (L"FPS " + std::to_wstring(fps)) : L"FPS --";
    const std::wstring cpuStr = L"CPU " + std::to_wstring(snap.cpuPercent) + L"%";
    std::wstring gpuFull;
    std::wstring gpuCompact;
    if (snap.gpuAvailable) {
        wchar_t bufFull[64]{};
        wchar_t bufCompact[64]{};
        if (showVram && snap.vramTotalMb > 0) {
            const double vramGb = static_cast<double>(snap.vramUsedMb) / 1024.0;
            swprintf_s(bufFull, L"GPU %d%% %d\u00B0C %.0fW %.1fG", snap.gpuPercent, snap.gpuTempC, static_cast<double>(snap.gpuPowerW), vramGb);
            swprintf_s(bufCompact, L"GPU %d%% %d\u00B0C %.1fG", snap.gpuPercent, snap.gpuTempC, vramGb);
        } else {
            swprintf_s(bufFull, L"GPU %d%% %d\u00B0C %.0fW", snap.gpuPercent, snap.gpuTempC, static_cast<double>(snap.gpuPowerW));
            swprintf_s(bufCompact, L"GPU %d%% %d\u00B0C", snap.gpuPercent, snap.gpuTempC);
        }
        gpuFull = bufFull;
        gpuCompact = bufCompact;
    } else {
        gpuFull = gpuCompact = L"GPU N/A";
    }
    const std::wstring memStr = L"MEM " + std::to_wstring(snap.memPercent) + L"%";
    outFull = fpsStr + L" \u00B7 " + cpuStr + L" \u00B7 " + gpuFull + L" \u00B7 " + memStr;
    outCompact = fpsStr + L" \u00B7 " + cpuStr + L" \u00B7 " + gpuCompact + L" \u00B7 " + memStr;
}

} // namespace atrium
