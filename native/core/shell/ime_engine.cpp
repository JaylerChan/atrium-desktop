#include "shell/ime_engine.h"

#include "shell/keyboard_hook.h"
#include "win32_path.h"

#include <imm.h>

#include <algorithm>
#include <chrono>
#include <cwctype>
#include <string>
#include <thread>
#include <vector>

namespace atrium {

namespace {

std::wstring TrimView(std::wstring_view sv)
{
    size_t s = 0, e = sv.size();
    while (s < e && iswspace(sv[s]))
        ++s;
    while (e > s && iswspace(sv[e - 1]))
        --e;
    return std::wstring(sv.substr(s, e - s));
}

void SendKeyTap(WORD vk, bool down, bool up)
{
    INPUT inputs[2]{};
    UINT count = 0;
    if (down) {
        inputs[count].type = INPUT_KEYBOARD;
        inputs[count].ki.wVk = vk;
        inputs[count].ki.dwExtraInfo = kAtriumSyntheticKey;
        ++count;
    }
    if (up) {
        inputs[count].type = INPUT_KEYBOARD;
        inputs[count].ki.wVk = vk;
        inputs[count].ki.dwFlags = KEYEVENTF_KEYUP;
        inputs[count].ki.dwExtraInfo = kAtriumSyntheticKey;
        ++count;
    }
    if (count > 0)
        SendInput(count, inputs, sizeof(INPUT));
}

void SendCtrlSpace()
{
    INPUT inputs[4]{};
    auto setKey = [&](int idx, WORD vk, DWORD flags) {
        inputs[idx].type = INPUT_KEYBOARD;
        inputs[idx].ki.wVk = vk;
        inputs[idx].ki.dwFlags = flags;
        inputs[idx].ki.dwExtraInfo = kAtriumSyntheticKey;
    };
    setKey(0, VK_LCONTROL, 0);
    setKey(1, VK_SPACE, 0);
    setKey(2, VK_SPACE, KEYEVENTF_KEYUP);
    setKey(3, VK_LCONTROL, KEYEVENTF_KEYUP);
    SendInput(4, inputs, sizeof(INPUT));
}

WORD PrimaryLangFromLayout(DWORD layout) { return PRIMARYLANGID(LOWORD(layout)); }

HKL FindLayoutForPrimaryLang(WORD primaryLangId)
{
    const int count = GetKeyboardLayoutList(0, nullptr);
    if (count <= 0)
        return nullptr;
    std::vector<HKL> list(size_t(count), nullptr);
    const int got = GetKeyboardLayoutList(count, list.data());
    for (int i = 0; i < got; ++i) {
        const LANGID lid = LOWORD(reinterpret_cast<uintptr_t>(list[size_t(i)]) & 0xFFFF);
        if (PRIMARYLANGID(lid) == primaryLangId)
            return list[size_t(i)];
    }
    return nullptr;
}

WORD PrimaryLangForName(std::wstring_view target)
{
    if (target == L"CN")
        return LANG_CHINESE;
    if (target == L"US")
        return LANG_ENGLISH;
    if (target == L"JP")
        return LANG_JAPANESE;
    if (target == L"KR")
        return LANG_KOREAN;
    return 0;
}

HWND EffectiveTargetHwnd(HWND fg)
{
    if (!fg)
        return nullptr;
    GUITHREADINFO info{sizeof(info)};
    if (GetGUIThreadInfo(GetWindowThreadProcessId(fg, nullptr), &info)) {
        if (info.hwndFocus)
            return info.hwndFocus;
        if (info.hwndActive)
            return info.hwndActive;
    }
    return fg;
}

void SetImeControlState(HWND target, DWORD timeoutMs, std::optional<int> openStatus, std::optional<DWORD> convMode)
{
    HWND ime = ImmGetDefaultIMEWnd(target);
    if (!ime)
        return;
    const UINT timeout = (std::clamp)(UINT(timeoutMs), 30u, 2000u);
    DWORD_PTR ignored = 0;
    if (openStatus.has_value())
        SendMessageTimeoutW(ime, WM_IME_CONTROL, IMC_SETOPENSTATUS, LPARAM(*openStatus), SMTO_ABORTIFHUNG | SMTO_BLOCK, timeout, &ignored);
    if (convMode.has_value())
        SendMessageTimeoutW(ime, WM_IME_CONTROL, IMC_SETCONVERSIONMODE, LPARAM(*convMode), SMTO_ABORTIFHUNG | SMTO_BLOCK, timeout, &ignored);
}

std::wstring NarrowUtf8(const std::wstring& s)
{
    if (s.empty())
        return {};
    const int need = WideCharToMultiByte(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0, nullptr, nullptr);
    if (need <= 0)
        return {};
    std::string out(size_t(need), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), int(s.size()), out.data(), need, nullptr, nullptr);
    return std::wstring(out.begin(), out.end());
}

} // namespace

bool ImeClassifier::MatchRuleValue(DWORD value, std::wstring_view rule)
{
    const std::wstring t = TrimView(rule);
    if (t.empty())
        return true;
    if (t == L"evenNum")
        return (value & 1u) == 0;
    if (t == L"oddNum")
        return (value & 1u) != 0;
    size_t pos = 0;
    const std::wstring target = std::to_wstring(value);
    while (pos <= t.size()) {
        size_t slash = t.find(L'/', pos);
        if (slash == std::wstring::npos)
            slash = t.size();
        if (TrimView(std::wstring_view(t).substr(pos, slash - pos)) == target)
            return true;
        if (slash == t.size())
            break;
        pos = slash + 1;
    }
    return false;
}

void ImeClassifier::Reset() { *this = ImeClassifier{}; }

void ImeClassifier::SyncLearnedBaseline(DWORD openRaw, DWORD convRaw)
{
    lastOpened_ = int64_t(openRaw);
    lastConvMode_ = int64_t(convRaw);
    pendingFeature_.clear();
    lastChangedTick_ = 0;
}

ImeClassifier::Result ImeClassifier::Classify(const ImeStatus& status, HWND fg, const std::wstring& processName, bool windowChanged,
                                            uint64_t nowTickMs, const ImeDetectionConfig& cfg)
{
    Result res;
    res.openRaw = status.openStatusRaw;
    res.convRaw = status.conversionModeRaw;
    res.layout = status.layout;

    if (status.caps) {
        isHwndInitPending_ = false;
        lastState_ = L"Caps";
        res.state = lastState_;
        return res;
    }

    if (status.Empty()) {
        res.state = lastState_;
        res.hwndInitPending = isHwndInitPending_;
        return res;
    }

    const WORD primaryLang = PrimaryLangFromLayout(status.layout);
    if (primaryLang == LANG_ENGLISH) {
        isHwndInitPending_ = false;
        lastState_ = L"US";
        res.state = lastState_;
        return res;
    }
    if (primaryLang == LANG_JAPANESE) {
        isHwndInitPending_ = false;
        lastState_ = L"JP";
        res.state = lastState_;
        return res;
    }
    if (primaryLang == LANG_KOREAN) {
        isHwndInitPending_ = false;
        lastState_ = L"KR";
        res.state = lastState_;
        return res;
    }
    if (primaryLang != LANG_CHINESE) {
        isHwndInitPending_ = false;
        lastState_ = status.Latin() ? L"US" : L"CN";
        res.state = lastState_;
        return res;
    }

    const DWORD opened = status.openStatusRaw;
    const DWORD convMode = status.conversionModeRaw;

    if (cfg.mode == L"general" || cfg.customRules.empty()) {
        const HWND trackedHwnd = status.focusHwnd ? status.focusHwnd : fg;
        if (lastHwnd_ != trackedHwnd || windowChanged) {
            lastHwnd_ = trackedHwnd;
            hwndChangedTick_ = nowTickMs;
            pendingFeature_.clear();
            lastChangedTick_ = 0;
            pendingNonBinary_ = -1;
            nonBinaryTick_ = 0;

            if (FoldCase(processName) != L"explorer.exe") {
                isHwndInitPending_ = true;
                res.hwndInitPending = true;
                res.state = lastState_;
                return res;
            }
            isHwndInitPending_ = false;
            lastOpened_ = int64_t(opened);
            lastConvMode_ = int64_t(convMode);
        }

        if (isHwndInitPending_) {
            if (nowTickMs - hwndChangedTick_ < 200) {
                res.hwndInitPending = true;
                res.state = lastState_;
                return res;
            }
            lastOpened_ = int64_t(opened);
            lastConvMode_ = int64_t(convMode);
            isHwndInitPending_ = false;
        }

        const bool openedChanged = int64_t(opened) != lastOpened_;
        const bool convModeChanged = int64_t(convMode) != lastConvMode_;
        if (openedChanged || convModeChanged) {
            const std::wstring currentFeature = std::to_wstring(opened) + L"," + std::to_wstring(convMode);
            if (pendingFeature_ != currentFeature) {
                pendingFeature_ = currentFeature;
                lastChangedTick_ = nowTickMs;
            } else if (nowTickMs - lastChangedTick_ >= 200) {
                if (convModeChanged) {
                    if (strategy_ == 1 && isNonBinaryIme_) {
                        isNonBinaryIme_ = false;
                        cnValue_ = 0;
                        enValue_ = 0;
                        pendingNonBinary_ = -1;
                        nonBinaryTick_ = 0;
                    }
                    strategy_ = 2;
                    lastOpened_ = int64_t(opened);
                    lastConvMode_ = int64_t(convMode);
                    pendingFeature_.clear();
                    lastChangedTick_ = 0;
                } else if (openedChanged) {
                    if (strategy_ == 2 && isNonBinaryIme_)
                        isNonBinaryIme_ = false;
                    strategy_ = 1;
                    bool deferNonBinary = false;
                    if (opened > 1) {
                        if (pendingNonBinary_ != int64_t(opened)) {
                            pendingNonBinary_ = int64_t(opened);
                            nonBinaryTick_ = nowTickMs;
                            deferNonBinary = true;
                        } else if (nowTickMs - nonBinaryTick_ < 200) {
                            deferNonBinary = true;
                        } else {
                            isNonBinaryIme_ = true;
                            cnValue_ = opened;
                            enValue_ = (lastOpened_ == -1 || lastOpened_ > 1) ? 0u : DWORD(lastOpened_);
                            pendingNonBinary_ = -1;
                            nonBinaryTick_ = 0;
                        }
                    } else {
                        if (lastOpened_ >= 0 && lastOpened_ <= 1) {
                            if (isNonBinaryIme_) {
                                isNonBinaryIme_ = false;
                                cnValue_ = 0;
                                enValue_ = 0;
                            }
                        }
                        pendingNonBinary_ = -1;
                        nonBinaryTick_ = 0;
                    }
                    if (!deferNonBinary) {
                        lastOpened_ = int64_t(opened);
                        lastConvMode_ = int64_t(convMode);
                        pendingFeature_.clear();
                        lastChangedTick_ = 0;
                    }
                }
            }
        } else {
            pendingFeature_.clear();
            lastChangedTick_ = 0;
        }

        std::wstring state;
        switch (strategy_) {
        case 1: state = isNonBinaryIme_ ? (opened == cnValue_ ? L"CN" : L"EN") : (opened ? L"CN" : L"EN"); break;
        case 2: state = (convMode & 1u) ? L"CN" : L"EN"; break;
        default:
            if (isNonBinaryIme_)
                state = (opened == cnValue_) ? L"CN" : L"EN";
            else if (convMode == 0)
                state = opened ? L"CN" : L"EN";
            else if (opened == 0)
                state = L"EN";
            else if (convMode & 1u)
                state = L"CN";
            else
                state = L"EN";
            break;
        }
        lastState_ = state;
        res.state = lastState_;
        return res;
    }

    // Custom rule table evaluation
    std::wstring state = cfg.baseState == L"CN" ? L"CN" : L"EN";
    for (const auto& rule : cfg.customRules) {
        if (MatchRuleValue(opened, rule.openRule) && MatchRuleValue(convMode, rule.convRule)) {
            state = (rule.state == L"CN" || rule.state == L"EN") ? rule.state : state;
            break;
        }
    }
    isHwndInitPending_ = false;
    lastState_ = state;
    res.state = lastState_;
    return res;
}

void ImeSwitcher::SendCapsLockToggleIfActive()
{
    if ((GetKeyState(VK_CAPITAL) & 0x0001) != 0)
        SendKeyTap(VK_CAPITAL, true, true);
}

bool ImeSwitcher::SwitchKeyboard(HWND fg, const std::wstring& targetLang, std::optional<int> openStatus, std::optional<DWORD> convMode,
                                 bool keepCapsLock)
{
    if (!fg)
        fg = GetForegroundWindow();
    if (!fg)
        return false;
    HWND target = EffectiveTargetHwnd(fg);
    if (!keepCapsLock)
        SendCapsLockToggleIfActive();

    const WORD wantLang = PrimaryLangForName(targetLang);
    if (!wantLang)
        return false;

    const DWORD tid = GetWindowThreadProcessId(target, nullptr);
    const HKL current = tid ? GetKeyboardLayout(tid) : nullptr;
    const WORD currentLang = current ? PRIMARYLANGID(LOWORD(reinterpret_cast<uintptr_t>(current) & 0xFFFF)) : 0;
    if (currentLang != wantLang) {
        HKL hkl = FindLayoutForPrimaryLang(wantLang);
        if (!hkl)
            return false;
        PostMessageW(target, WM_INPUTLANGCHANGEREQUEST, 0, reinterpret_cast<LPARAM>(hkl));
        if (openStatus.has_value() || convMode.has_value())
            std::this_thread::sleep_for(std::chrono::milliseconds(45));
    }

    if (openStatus.has_value() || convMode.has_value())
        SetImeControlState(target, 160, openStatus, convMode);
    return true;
}

bool ImeSwitcher::SwitchState(HWND fg, const std::wstring& targetState, const std::wstring& method, ImeClassifier& cls,
                              const ImeDetectionConfig& cfg)
{
    if (!fg)
        fg = GetForegroundWindow();
    if (!fg)
        return false;
    HWND target = EffectiveTargetHwnd(fg);

    if (targetState == L"Caps") {
        if ((GetKeyState(VK_CAPITAL) & 0x0001) == 0)
            SendKeyTap(VK_CAPITAL, true, true);
        return true;
    }

    if (targetState == L"US" || targetState == L"JP" || targetState == L"KR")
        return SwitchKeyboard(fg, targetState, std::nullopt, std::nullopt, cfg.keepCapsLockWhenKeyboardSwitch);

    if (!cfg.keepCapsLockWhenStateSwitch)
        SendCapsLockToggleIfActive();

    std::wstring desired = targetState;
    if (desired == L"CN/EN")
        desired = (cls.LastState() == L"CN") ? L"EN" : L"CN";
    if (desired != L"CN" && desired != L"EN")
        return false;

    const DWORD tid = GetWindowThreadProcessId(target, nullptr);
    const HKL current = tid ? GetKeyboardLayout(tid) : nullptr;
    const WORD currentLang = current ? PRIMARYLANGID(LOWORD(reinterpret_cast<uintptr_t>(current) & 0xFFFF)) : 0;
    const bool switchedLayout = currentLang != LANG_CHINESE;
    if (switchedLayout) {
        if (HKL hkl = FindLayoutForPrimaryLang(LANG_CHINESE)) {
            PostMessageW(target, WM_INPUTLANGCHANGEREQUEST, 0, reinterpret_cast<LPARAM>(hkl));
            std::this_thread::sleep_for(std::chrono::milliseconds(45));
        }
    }

    const std::wstring effectiveMethod = method.empty() ? cfg.defaultSwitchMethod : method;
    if (effectiveMethod == L"LShift") {
        if (switchedLayout || cls.LastState() != desired)
            SendKeyTap(VK_LSHIFT, true, true);
        return true;
    }
    if (effectiveMethod == L"RShift") {
        if (switchedLayout || cls.LastState() != desired)
            SendKeyTap(VK_RSHIFT, true, true);
        return true;
    }
    if (effectiveMethod == L"CtrlSpace") {
        if (switchedLayout || cls.LastState() != desired)
            SendCtrlSpace();
        return true;
    }

    // "IME" API direct control
    if (cfg.mode == L"general") {
        switch (cls.Strategy()) {
        case 1: {
            const int v = (desired == L"CN") ? (cls.IsNonBinaryIme() ? int(cls.CnValue()) : 1)
                                            : (cls.IsNonBinaryIme() ? int(cls.EnValue()) : 0);
            SetImeControlState(target, DWORD(cfg.timeoutMs), v, std::nullopt);
            break;
        }
        case 2: SetImeControlState(target, DWORD(cfg.timeoutMs), std::nullopt, desired == L"CN" ? DWORD(1025) : DWORD(0)); break;
        default:
            if (cls.IsNonBinaryIme()) {
                SetImeControlState(target, DWORD(cfg.timeoutMs), desired == L"CN" ? int(cls.CnValue()) : int(cls.EnValue()), std::nullopt);
            } else {
                SetImeControlState(target, DWORD(cfg.timeoutMs), desired == L"CN" ? 1 : 0, desired == L"CN" ? DWORD(1025) : DWORD(0));
            }
            break;
        }
    } else {
        SetImeControlState(target, DWORD(cfg.timeoutMs), desired == L"CN" ? 1 : 0, desired == L"CN" ? DWORD(1025) : DWORD(0));
    }

    const ImeStatus post = QueryImeStatus(target, true, UINT(cfg.timeoutMs));
    if (post.reliable)
        cls.SyncLearnedBaseline(post.openStatusRaw, post.conversionModeRaw);
    return true;
}

bool ExportImeStateFile(const std::wstring& state, const ImeDetectionConfig& cfg, std::wstring& lastExported)
{
    if (!cfg.exportStateEnabled || cfg.exportStatePath.empty() || state == lastExported)
        return false;
    const std::wstring tmpPath = cfg.exportStatePath + L".tmp";
    const std::wstring ascii = NarrowUtf8(state);
    HANDLE file = CreateFileW(tmpPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return false;
    std::string bytes(state.size(), '\0');
    for (size_t i = 0; i < state.size(); ++i)
        bytes[i] = char(state[i] & 0x7F);
    (void)ascii;
    DWORD written = 0;
    const BOOL ok = WriteFile(file, bytes.data(), DWORD(bytes.size()), &written, nullptr);
    CloseHandle(file);
    if (!ok || written != bytes.size()) {
        DeleteFileW(tmpPath.c_str());
        return false;
    }
    if (!MoveFileExW(tmpPath.c_str(), cfg.exportStatePath.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(tmpPath.c_str());
        return false;
    }
    lastExported = state;
    return true;
}

} // namespace atrium
