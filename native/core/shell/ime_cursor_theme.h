// System cursor skinning per IME state with guaranteed snapshot & lossless restore.
#pragma once

#include "shell/ime_assistant_config.h"

#include <windows.h>

#include <array>
#include <string>
#include <string_view>

namespace atrium {

inline constexpr size_t kImeCursorSlotCount = 17;

struct CursorSlotDescriptor {
    DWORD ocrId;
    const wchar_t* stemUpper;
    const wchar_t* regValueName;
    const wchar_t* defaultFileName;
};

const std::array<CursorSlotDescriptor, kImeCursorSlotCount>& CursorSlotDescriptors();

// Maps case-insensitive file stem (e.g. "Arrow", "IBEAM", "Cross", "Pen") to Windows OCR_* ID (or 0 if unknown).
DWORD MapCursorStemToOcrId(std::wstring_view stem);

class ImeCursorTheme {
public:
    ImeCursorTheme() = default;
    ~ImeCursorTheme();

    ImeCursorTheme(const ImeCursorTheme&) = delete;
    ImeCursorTheme& operator=(const ImeCursorTheme&) = delete;

    void ApplyState(const std::wstring& state, const ImeCursorThemeConfig& cfg, bool force = false);
    void Revert();
    bool Active() const { return applied_; }

private:
    void EnsureOriginCaptured();
    bool ApplySlotFromFile(size_t slotIndex, const std::wstring& filePath);
    void RestoreSlot(size_t slotIndex);

    bool originCaptured_ = false;
    bool applied_ = false;
    std::wstring lastState_;
    std::wstring lastPack_;
    bool lastOnlyIBeam_ = false;
    std::array<std::wstring, kImeCursorSlotCount> originPaths_;
    std::array<bool, kImeCursorSlotCount> slotModified_{};
};

} // namespace atrium
