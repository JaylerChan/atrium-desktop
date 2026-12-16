#include "shell/ime_cursor_theme.h"

#include "win32_path.h"

#include <algorithm>
#include <cwctype>
#include <filesystem>

namespace atrium {

namespace fs = std::filesystem;

namespace {

std::wstring UpperAscii(std::wstring_view sv)
{
    std::wstring out(sv);
    for (wchar_t& ch : out)
        ch = static_cast<wchar_t>(towupper(ch));
    return out;
}

std::wstring ExpandEnv(const std::wstring& raw)
{
    if (raw.empty())
        return {};
    const DWORD need = ExpandEnvironmentStringsW(raw.c_str(), nullptr, 0);
    if (need == 0)
        return raw;
    std::wstring out(size_t(need), L'\0');
    const DWORD wrote = ExpandEnvironmentStringsW(raw.c_str(), out.data(), need);
    if (wrote == 0)
        return raw;
    if (!out.empty() && out.back() == L'\0')
        out.pop_back();
    return out;
}

std::wstring ReadRegistryCursorPath(const wchar_t* valueName, const wchar_t* fallbackFile)
{
    HKEY key = nullptr;
    std::wstring path;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Control Panel\\Cursors", 0, KEY_QUERY_VALUE, &key) == ERROR_SUCCESS) {
        DWORD type = 0;
        DWORD bytes = 0;
        if (RegQueryValueExW(key, valueName, nullptr, &type, nullptr, &bytes) == ERROR_SUCCESS &&
            (type == REG_SZ || type == REG_EXPAND_SZ) && bytes >= sizeof(wchar_t)) {
            std::wstring raw(size_t(bytes / sizeof(wchar_t)), L'\0');
            if (RegQueryValueExW(key, valueName, nullptr, &type, reinterpret_cast<LPBYTE>(raw.data()), &bytes) == ERROR_SUCCESS) {
                while (!raw.empty() && raw.back() == L'\0')
                    raw.pop_back();
                path = ExpandEnv(raw);
            }
        }
        RegCloseKey(key);
    }
    if (path.empty() && fallbackFile) {
        wchar_t winDir[MAX_PATH]{};
        if (GetWindowsDirectoryW(winDir, MAX_PATH) > 0)
            path = std::wstring(winDir) + L"\\Cursors\\" + fallbackFile;
    }
    return path;
}

} // namespace

const std::array<CursorSlotDescriptor, kImeCursorSlotCount>& CursorSlotDescriptors()
{
    static const std::array<CursorSlotDescriptor, kImeCursorSlotCount> kSlots = {{
        {32512, L"ARROW", L"Arrow", L"aero_arrow.cur"},
        {32513, L"IBEAM", L"IBeam", L"beam_m.cur"},
        {32514, L"WAIT", L"Wait", L"aero_busy.ani"},
        {32515, L"CROSSHAIR", L"Crosshair", L"cross_m.cur"},
        {32516, L"UPARROW", L"UpArrow", L"aero_up.cur"},
        {32642, L"SIZENWSE", L"SizeNWSE", L"aero_nwse.cur"},
        {32643, L"SIZENESW", L"SizeNESW", L"aero_nesw.cur"},
        {32644, L"SIZEWE", L"SizeWE", L"aero_ew.cur"},
        {32645, L"SIZENS", L"SizeNS", L"aero_ns.cur"},
        {32646, L"SIZEALL", L"SizeAll", L"aero_move.cur"},
        {32648, L"NO", L"No", L"aero_unavail.cur"},
        {32649, L"HAND", L"Hand", L"aero_link.cur"},
        {32650, L"APPSTARTING", L"AppStarting", L"aero_working.ani"},
        {32651, L"HELP", L"Help", L"aero_helpsel.cur"},
        {32671, L"PIN", L"Pin", L"aero_pin.cur"},
        {32672, L"PERSON", L"Person", L"aero_person.cur"},
        {32631, L"NWPEN", L"NWPen", L"aero_pen.cur"},
    }};
    return kSlots;
}

DWORD MapCursorStemToOcrId(std::wstring_view stem)
{
    const std::wstring u = UpperAscii(stem);
    if (u == L"CROSS")
        return 32515;
    if (u == L"PEN")
        return 32631;
    if (u == L"PRECISION")
        return 32515;
    if (u == L"LINK" || u == L"HANDSELECT")
        return 32649;
    if (u == L"WORKING")
        return 32650;
    if (u == L"BUSY")
        return 32514;
    if (u == L"MOVE")
        return 32646;
    if (u == L"UNAVAILABLE")
        return 32648;
    for (const auto& desc : CursorSlotDescriptors()) {
        if (u == desc.stemUpper)
            return desc.ocrId;
    }
    return 0;
}

ImeCursorTheme::~ImeCursorTheme() { Revert(); }

void ImeCursorTheme::EnsureOriginCaptured()
{
    if (originCaptured_)
        return;
    const auto& slots = CursorSlotDescriptors();
    for (size_t i = 0; i < slots.size(); ++i)
        originPaths_[i] = ReadRegistryCursorPath(slots[i].regValueName, slots[i].defaultFileName);
    originCaptured_ = true;
}

bool ImeCursorTheme::ApplySlotFromFile(size_t slotIndex, const std::wstring& filePath)
{
    if (filePath.empty())
        return false;
    HCURSOR hCur = LoadCursorFromFileW(filePath.c_str());
    if (!hCur)
        return false;
    const DWORD ocrId = CursorSlotDescriptors()[slotIndex].ocrId;
    // SetSystemCursor destroys the handle internally on success; do not DestroyCursor afterward.
    if (!SetSystemCursor(hCur, ocrId)) {
        DestroyCursor(hCur);
        return false;
    }
    slotModified_[slotIndex] = true;
    applied_ = true;
    return true;
}

void ImeCursorTheme::RestoreSlot(size_t slotIndex)
{
    if (!slotModified_[slotIndex])
        return;
    if (!ApplySlotFromFile(slotIndex, originPaths_[slotIndex])) {
        SystemParametersInfoW(SPI_SETCURSORS, 0, nullptr, 0);
        slotModified_.fill(false);
        applied_ = false;
        return;
    }
    slotModified_[slotIndex] = false;
}

void ImeCursorTheme::ApplyState(const std::wstring& state, const ImeCursorThemeConfig& cfg, bool force)
{
    if (!cfg.enabled) {
        Revert();
        return;
    }
    const int idx = ImeStateIndex(state);
    const std::wstring& packName = cfg.packs[idx];
    if (!force && applied_ && state == lastState_ && packName == lastPack_ && cfg.onlyIBeam == lastOnlyIBeam_)
        return;

    EnsureOriginCaptured();
    lastState_ = state;
    lastPack_ = packName;
    lastOnlyIBeam_ = cfg.onlyIBeam;

    if (packName.empty()) {
        Revert();
        lastState_ = state;
        lastPack_ = packName;
        lastOnlyIBeam_ = cfg.onlyIBeam;
        return;
    }

    const std::wstring packDir = ResolveCursorPackDir(packName);
    if (packDir.empty()) {
        Revert();
        return;
    }

    std::array<std::wstring, kImeCursorSlotCount> foundFiles;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(packDir, ec)) {
        if (!entry.is_regular_file(ec))
            continue;
        const std::wstring ext = FoldCase(entry.path().extension().wstring());
        if (ext != L".cur" && ext != L".ani")
            continue;
        const DWORD ocrId = MapCursorStemToOcrId(entry.path().stem().wstring());
        if (!ocrId)
            continue;
        for (size_t i = 0; i < kImeCursorSlotCount; ++i) {
            if (CursorSlotDescriptors()[i].ocrId == ocrId) {
                foundFiles[i] = entry.path().wstring();
                break;
            }
        }
    }

    if (cfg.onlyIBeam) {
        for (size_t i = 0; i < kImeCursorSlotCount; ++i) {
            if (CursorSlotDescriptors()[i].ocrId != 32513)
                RestoreSlot(i);
        }
        constexpr size_t kIbeamIdx = 1;
        if (!foundFiles[kIbeamIdx].empty())
            ApplySlotFromFile(kIbeamIdx, foundFiles[kIbeamIdx]);
        else
            RestoreSlot(kIbeamIdx);
        applied_ = slotModified_[kIbeamIdx];
        return;
    }

    bool anyApplied = false;
    for (size_t i = 0; i < kImeCursorSlotCount; ++i) {
        if (!foundFiles[i].empty())
            anyApplied |= ApplySlotFromFile(i, foundFiles[i]);
        else
            RestoreSlot(i);
    }
    applied_ = anyApplied;
}

void ImeCursorTheme::Revert()
{
    if (!applied_ && std::none_of(slotModified_.begin(), slotModified_.end(), [](bool m) { return m; })) {
        lastState_.clear();
        return;
    }
    bool allRestored = originCaptured_;
    if (originCaptured_) {
        for (size_t i = 0; i < kImeCursorSlotCount; ++i) {
            if (slotModified_[i]) {
                if (!ApplySlotFromFile(i, originPaths_[i])) {
                    allRestored = false;
                    break;
                }
                slotModified_[i] = false;
            }
        }
    }
    if (!allRestored)
        SystemParametersInfoW(SPI_SETCURSORS, 0, nullptr, 0);
    slotModified_.fill(false);
    applied_ = false;
    lastState_.clear();
    lastPack_.clear();
}

} // namespace atrium
