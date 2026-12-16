#include "shell/ime_rules.h"

#include "shell/displays.h"
#include "shell/keyboard_hook.h"
#include "win32_path.h"

#include <dwmapi.h>

#include <algorithm>
#include <cwctype>
#include <map>
#include <regex>
#include <sstream>

namespace atrium {

namespace {

std::wstring Trim(std::wstring_view sv)
{
    size_t s = 0, e = sv.size();
    while (s < e && iswspace(sv[s]))
        ++s;
    while (e > s && iswspace(sv[e - 1]))
        --e;
    return std::wstring(sv.substr(s, e - s));
}

bool ContainsFolded(std::wstring_view haystack, std::wstring_view needle)
{
    if (needle.empty())
        return true;
    const std::wstring h = FoldCase(std::wstring(haystack));
    const std::wstring n = FoldCase(std::wstring(needle));
    return h.find(n) != std::wstring::npos;
}

std::wstring WindowClassOf(HWND h)
{
    if (!h)
        return {};
    wchar_t buf[256]{};
    const int n = GetClassNameW(h, buf, int(sizeof(buf) / sizeof(buf[0])));
    return n > 0 ? std::wstring(buf, size_t(n)) : std::wstring();
}

std::wstring WindowTitleOf(HWND h)
{
    if (!h)
        return {};
    const int len = GetWindowTextLengthW(h);
    if (len <= 0)
        return {};
    std::wstring buf(size_t(len + 1), L'\0');
    const int got = GetWindowTextW(h, buf.data(), len + 1);
    buf.resize(got > 0 ? size_t(got) : 0);
    return buf;
}

int ConditionWeight(std::wstring_view cond)
{
    if (cond == L"classAndTitle")
        return 30;
    if (cond == L"class" || cond == L"title")
        return 20;
    return 10;
}

std::vector<std::wstring> SplitPipe(std::wstring_view sv)
{
    std::vector<std::wstring> parts;
    size_t pos = 0;
    while (pos <= sv.size()) {
        size_t sep = sv.find(L'|', pos);
        if (sep == std::wstring_view::npos)
            sep = sv.size();
        const std::wstring part = Trim(sv.substr(pos, sep - pos));
        if (!part.empty())
            parts.push_back(part);
        if (sep == sv.size())
            break;
        pos = sep + 1;
    }
    return parts;
}

ImeRulesEngine* g_rulesEngine = nullptr;

bool OnRulesHookKey(void* ctx, DWORD vk, DWORD scan, bool /*extended*/, bool down, bool injected, ULONG_PTR extraInfo)
{
    auto* self = static_cast<ImeRulesEngine*>(ctx);
    return self ? self->HandleKey(vk, scan, down, injected, extraInfo) : false;
}

} // namespace

WindowContext CaptureWindowContext(HWND fg)
{
    WindowContext ctx;
    if (!fg || !IsWindow(fg))
        return ctx;
    ctx.hwnd = fg;
    ctx.windowClass = WindowClassOf(fg);
    ctx.title = WindowTitleOf(fg);
    const LONG_PTR style = GetWindowLongPtrW(fg, GWL_STYLE);
    const LONG_PTR ex = GetWindowLongPtrW(fg, GWL_EXSTYLE);
    ctx.isTopmost = (ex & WS_EX_TOPMOST) != 0;
    ctx.isMaximized = IsZoomed(fg) != FALSE;

    const DWORD tid = GetWindowThreadProcessId(fg, &ctx.pid);
    if (ctx.pid != 0) {
        ctx.processPath = ProcessImagePath(ctx.pid);
        const size_t slash = ctx.processPath.find_last_of(L"\\/");
        ctx.process = (slash != std::wstring::npos) ? ctx.processPath.substr(slash + 1) : ctx.processPath;
    }

    GUITHREADINFO gti{sizeof(gti)};
    if (tid && GetGUIThreadInfo(tid, &gti)) {
        ctx.focusHwnd = gti.hwndFocus ? gti.hwndFocus : fg;
        if (gti.hwndFocus)
            ctx.controlClass = WindowClassOf(gti.hwndFocus);
    } else {
        ctx.focusHwnd = fg;
    }

    RECT wr{};
    GetWindowRect(fg, &wr);
    RECT ext = wr;
    if (FAILED(DwmGetWindowAttribute(fg, DWMWA_EXTENDED_FRAME_BOUNDS, &ext, sizeof(ext))))
        ext = wr;
    ctx.windowRect = ext;

    if (HMONITOR mon = MonitorFromWindow(fg, MONITOR_DEFAULTTONEAREST)) {
        MONITORINFO mi{sizeof(mi)};
        if (GetMonitorInfoW(mon, &mi)) {
            ctx.isFullscreen = IsFullscreenWindowBounds(wr, ext, mi.rcMonitor, mi.rcWork, DWORD(style), ctx.isMaximized);
        }
    }
    return ctx;
}

bool SafeRegexMatch(std::wstring_view haystack, std::wstring_view pattern)
{
    const std::wstring pat = Trim(pattern);
    if (pat.empty())
        return true;
    try {
        std::wregex re(pat, std::regex_constants::ECMAScript | std::regex_constants::icase);
        return std::regex_search(haystack.begin(), haystack.end(), re);
    } catch (...) {
        return ContainsFolded(haystack, pat);
    }
}

bool MatchWindowCondition(std::wstring_view condition, std::wstring_view ruleWindowClass, std::wstring_view ruleControlClass,
                          std::wstring_view ruleTitle, const WindowContext& ctx)
{
    auto classMatches = [&]() {
        const bool wcOk = ruleWindowClass.empty() || SafeRegexMatch(ctx.windowClass, ruleWindowClass);
        const bool ccOk = ruleControlClass.empty() || SafeRegexMatch(ctx.controlClass, ruleControlClass);
        return wcOk && ccOk;
    };
    auto titleMatches = [&]() { return ruleTitle.empty() || SafeRegexMatch(ctx.title, ruleTitle); };

    if (condition == L"class")
        return classMatches();
    if (condition == L"title")
        return titleMatches();
    if (condition == L"classAndTitle")
        return classMatches() && titleMatches();
    return true;
}

bool MatchFilterRules(const std::vector<ImeWindowFilterRule>& rules, const WindowContext& ctx)
{
    for (const auto& rule : rules) {
        if (!rule.process.empty() && !SafeRegexMatch(ctx.process, rule.process))
            continue;
        if (MatchWindowCondition(rule.condition, rule.windowClass, rule.controlClass, rule.title, ctx))
            return true;
    }
    return false;
}

std::wstring ConflictGroupForTrigger(std::wstring_view trigger)
{
    if (trigger.starts_with(L"switchState") || trigger == L"ignoreStateSwitch")
        return L"switchState";
    if (trigger.starts_with(L"switchKeyboard") || trigger == L"ignoreKeyboardSwitch")
        return L"switchKeyboard";
    if (trigger == L"setWindowTop" || trigger == L"cancelWindowTop" || trigger == L"toggleWindowTop")
        return L"windowTop";
    if (trigger == L"pause" || trigger == L"resume" || trigger == L"toggle")
        return L"appControl";
    if (trigger == L"showStateCode" || trigger == L"showCaptureMode")
        return L"show";
    return {};
}

std::vector<std::wstring> EvaluateWindowRuleTriggers(const std::vector<ImeWindowRule>& rules, const WindowContext& ctx)
{
    struct Ranked {
        std::wstring trigger;
        int score;
    };
    std::map<std::wstring, Ranked> bestByGroup;
    std::vector<std::wstring> other;

    for (const auto& r : rules) {
        if (!r.enabled || r.trigger.empty())
            continue;
        if (r.condition == L"idleTimer" || r.condition == L"textMonitor" || r.condition == L"hotkeyMonitor")
            continue;
        if (!r.process.empty() && !SafeRegexMatch(ctx.process, r.process))
            continue;
        if (!MatchWindowCondition(r.condition, r.windowClass, r.controlClass, r.title, ctx))
            continue;

        const int score = r.priority * 100 + ConditionWeight(r.condition);
        const std::wstring group = ConflictGroupForTrigger(r.trigger);
        if (!group.empty()) {
            auto it = bestByGroup.find(group);
            if (it == bestByGroup.end() || score > it->second.score)
                bestByGroup[group] = Ranked{r.trigger, score};
        } else {
            other.push_back(r.trigger);
        }
    }

    std::vector<std::wstring> result;
    for (const auto& [group, ranked] : bestByGroup) {
        (void)group;
        if (ranked.trigger == L"ignoreStateSwitch" || ranked.trigger == L"ignoreKeyboardSwitch")
            continue;
        result.push_back(ranked.trigger);
    }
    for (const auto& t : other)
        result.push_back(t);
    return result;
}

ParsedImeHotkey ParseImeHotkeyString(std::wstring_view text)
{
    ParsedImeHotkey out;
    const std::wstring trimmed = Trim(text);
    if (trimmed.empty())
        return out;

    const std::wstring folded = FoldCase(trimmed);
    if (folded == L"lshift up" || folded == L"~lshift up") {
        out.soloShiftUp = true;
        out.shiftVk = VK_LSHIFT;
        out.valid = true;
        return out;
    }
    if (folded == L"rshift up" || folded == L"~rshift up") {
        out.soloShiftUp = true;
        out.shiftVk = VK_RSHIFT;
        out.valid = true;
        return out;
    }
    if (folded == L"shift up" || folded == L"~shift up") {
        out.soloShiftUp = true;
        out.shiftVk = VK_SHIFT;
        out.valid = true;
        return out;
    }

    std::wstringstream ss(folded);
    std::wstring token;
    while (std::getline(ss, token, L'+')) {
        token = Trim(token);
        if (token.empty())
            continue;
        if (token == L"ctrl" || token == L"control")
            out.modifiers |= MOD_CONTROL;
        else if (token == L"alt")
            out.modifiers |= MOD_ALT;
        else if (token == L"shift")
            out.modifiers |= MOD_SHIFT;
        else if (token == L"win" || token == L"lwin")
            out.modifiers |= MOD_WIN;
        else if (token == L"space")
            out.vk = VK_SPACE;
        else if (token == L"enter" || token == L"return")
            out.vk = VK_RETURN;
        else if (token == L"tab")
            out.vk = VK_TAB;
        else if (token == L"esc" || token == L"escape")
            out.vk = VK_ESCAPE;
        else if (token == L"capslock" || token == L"caps")
            out.vk = VK_CAPITAL;
        else if (token == L"backspace")
            out.vk = VK_BACK;
        else if (token.size() == 1 && token[0] >= L'a' && token[0] <= L'z')
            out.vk = UINT(L'A' + (token[0] - L'a'));
        else if (token.size() == 1 && token[0] >= L'0' && token[0] <= L'9')
            out.vk = UINT(token[0]);
        else if (token.size() >= 2 && token[0] == L'f') {
            const int f = _wtoi(token.c_str() + 1);
            if (f >= 1 && f <= 24)
                out.vk = UINT(VK_F1 + f - 1);
        } else if (token == L";")
            out.vk = VK_OEM_1;
        else if (token == L"/")
            out.vk = VK_OEM_2;
        else if (token == L"`")
            out.vk = VK_OEM_3;
        else if (token == L"[")
            out.vk = VK_OEM_4;
        else if (token == L"]")
            out.vk = VK_OEM_6;
    }
    out.valid = (out.vk != 0);
    return out;
}

std::wstring ImeRulesEngine::NormalizeKeyToken(DWORD vk)
{
    if (vk >= 'A' && vk <= 'Z')
        return std::wstring(1, wchar_t(vk));
    if (vk >= '0' && vk <= '9')
        return std::wstring(1, wchar_t(vk));
    if (vk >= VK_F1 && vk <= VK_F24)
        return L"F" + std::to_wstring(vk - VK_F1 + 1);
    switch (vk) {
    case VK_LCONTROL:
    case VK_RCONTROL:
    case VK_CONTROL: return L"Ctrl";
    case VK_LMENU:
    case VK_RMENU:
    case VK_MENU: return L"Alt";
    case VK_LSHIFT: return L"LShift";
    case VK_RSHIFT: return L"RShift";
    case VK_SHIFT: return L"Shift";
    case VK_LWIN:
    case VK_RWIN: return L"Win";
    case VK_SPACE: return L"Space";
    case VK_RETURN: return L"Enter";
    case VK_TAB: return L"Tab";
    case VK_ESCAPE: return L"Esc";
    case VK_CAPITAL: return L"CapsLock";
    case VK_BACK: return L"Backspace";
    default: return {};
    }
}

ImeRulesEngine::~ImeRulesEngine() { Shutdown(); }

void ImeRulesEngine::Initialize(TriggerCallback onTrigger)
{
    onTrigger_ = std::move(onTrigger);
    g_rulesEngine = this;
    if (!hookToken_)
        hookToken_ = KeyboardHook::Instance().Add(&OnRulesHookKey, this);
}

void ImeRulesEngine::Shutdown()
{
    if (hookToken_) {
        KeyboardHook::Instance().Remove(hookToken_);
        hookToken_ = 0;
    }
    if (g_rulesEngine == this)
        g_rulesEngine = nullptr;
    onTrigger_ = nullptr;
}

void ImeRulesEngine::UpdateConfig(const ImeAssistantConfig& cfg)
{
    cfg_ = cfg;
    compiledHotkeys_.clear();
    if (cfg_.hotkeyRulesEnabled) {
        for (const auto& hr : cfg_.hotkeyRules) {
            if (!hr.enabled)
                continue;
            const ParsedImeHotkey parsed = ParseImeHotkeyString(hr.hotkey);
            if (parsed.valid)
                compiledHotkeys_.push_back(HotkeyEntry{hr, parsed});
        }
    }
    RebuildActiveMonitors(currentCtx_);
}

void ImeRulesEngine::OnWindowContextChanged(const WindowContext& ctx)
{
    currentCtx_ = ctx;
    RebuildActiveMonitors(ctx);
}

void ImeRulesEngine::RebuildActiveMonitors(const WindowContext& ctx)
{
    activeIdleRules_.clear();
    activeTextRules_.clear();
    activeSeqRules_.clear();
    textBuffer_.clear();
    seqBuffer_.clear();
    seqMaxLen_ = 0;
    idleResetTick_ = GetTickCount64();
    idleFiredForPause_ = false;

    if (!cfg_.windowRulesEnabled || cfg_.detection.paused || ctx.process.empty())
        return;

    for (const auto& r : cfg_.windowRules) {
        if (!r.enabled || r.trigger.empty())
            continue;
        if (!r.process.empty() && !SafeRegexMatch(ctx.process, r.process))
            continue;
        if (r.condition == L"idleTimer" && r.idleTimerMs > 0) {
            activeIdleRules_.push_back(r);
        } else if (r.condition == L"textMonitor" && !r.textMonitorRegex.empty()) {
            activeTextRules_.push_back(r);
        } else if (r.condition == L"hotkeyMonitor" && !r.hotkeyMonitorSeq.empty()) {
            activeSeqRules_.push_back(r);
            const auto seq = SplitPipe(r.hotkeyMonitorSeq);
            seqMaxLen_ = (std::max)(seqMaxLen_, seq.size());
        }
    }
}

void ImeRulesEngine::TickIdle(uint64_t nowTickMs, uint64_t lastKeyboardInputTickMs)
{
    if (activeIdleRules_.empty() || cfg_.detection.paused || !onTrigger_)
        return;
    const uint64_t baseTick = (std::max)(idleResetTick_, lastKeyboardInputTickMs);
    if (nowTickMs < baseTick)
        return;
    const uint64_t elapsed = nowTickMs - baseTick;
    if (elapsed < 100) {
        idleFiredForPause_ = false;
        return;
    }
    if (idleFiredForPause_)
        return;
    for (const auto& r : activeIdleRules_) {
        if (elapsed >= uint64_t(r.idleTimerMs)) {
            idleFiredForPause_ = true;
            onTrigger_(r.trigger);
            break;
        }
    }
}

bool ImeRulesEngine::MatchesWindowScope(const ImeHotkeyRule& rule, const WindowContext& ctx) const
{
    if (rule.process.empty())
        return true;
    if (!SafeRegexMatch(ctx.process, rule.process))
        return false;
    return MatchWindowCondition(rule.condition, rule.windowClass, rule.controlClass, rule.title, ctx);
}

bool ImeRulesEngine::HandleKey(DWORD vk, DWORD scan, bool down, bool /*injected*/, ULONG_PTR extraInfo)
{
    if (extraInfo == kAtriumSyntheticKey)
        return false;

    if (vk == VK_LCONTROL)
        lCtrlDown_ = down;
    else if (vk == VK_RCONTROL)
        rCtrlDown_ = down;
    else if (vk == VK_LMENU)
        lAltDown_ = down;
    else if (vk == VK_RMENU)
        rAltDown_ = down;
    else if (vk == VK_LSHIFT)
        lShiftDown_ = down;
    else if (vk == VK_RSHIFT)
        rShiftDown_ = down;
    else if (vk == VK_LWIN)
        lWinDown_ = down;
    else if (vk == VK_RWIN)
        rWinDown_ = down;

    const bool isModifier = vk == VK_LSHIFT || vk == VK_RSHIFT || vk == VK_SHIFT || vk == VK_LCONTROL || vk == VK_RCONTROL ||
                            vk == VK_CONTROL || vk == VK_LMENU || vk == VK_RMENU || vk == VK_MENU || vk == VK_LWIN || vk == VK_RWIN;

    if (!isModifier) {
        lShiftSoloCandidate_ = false;
        rShiftSoloCandidate_ = false;
    } else if (vk == VK_LSHIFT) {
        if (down && !lCtrlDown_ && !rCtrlDown_ && !lAltDown_ && !rAltDown_ && !lWinDown_ && !rWinDown_ && !rShiftDown_)
            lShiftSoloCandidate_ = true;
        else if (!down && lShiftSoloCandidate_) {
            lShiftSoloCandidate_ = false;
            if (cfg_.hotkeyRulesEnabled && onTrigger_) {
                for (const auto& entry : compiledHotkeys_) {
                    if (entry.parsed.soloShiftUp && (entry.parsed.shiftVk == VK_LSHIFT || entry.parsed.shiftVk == VK_SHIFT) &&
                        MatchesWindowScope(entry.rule, currentCtx_)) {
                        if (!cfg_.detection.paused || entry.rule.trigger == L"resume" || entry.rule.trigger == L"toggle")
                            onTrigger_(entry.rule.trigger);
                    }
                }
            }
        }
    } else if (vk == VK_RSHIFT) {
        if (down && !lCtrlDown_ && !rCtrlDown_ && !lAltDown_ && !rAltDown_ && !lWinDown_ && !rWinDown_ && !lShiftDown_)
            rShiftSoloCandidate_ = true;
        else if (!down && rShiftSoloCandidate_) {
            rShiftSoloCandidate_ = false;
            if (cfg_.hotkeyRulesEnabled && onTrigger_) {
                for (const auto& entry : compiledHotkeys_) {
                    if (entry.parsed.soloShiftUp && (entry.parsed.shiftVk == VK_RSHIFT || entry.parsed.shiftVk == VK_SHIFT) &&
                        MatchesWindowScope(entry.rule, currentCtx_)) {
                        if (!cfg_.detection.paused || entry.rule.trigger == L"resume" || entry.rule.trigger == L"toggle")
                            onTrigger_(entry.rule.trigger);
                    }
                }
            }
        }
    } else {
        lShiftSoloCandidate_ = false;
        rShiftSoloCandidate_ = false;
    }

    if (down && cfg_.hotkeyRulesEnabled && onTrigger_) {
        UINT mods = 0;
        if (lCtrlDown_ || rCtrlDown_)
            mods |= MOD_CONTROL;
        if (lAltDown_ || rAltDown_)
            mods |= MOD_ALT;
        if (lShiftDown_ || rShiftDown_)
            mods |= MOD_SHIFT;
        if (lWinDown_ || rWinDown_)
            mods |= MOD_WIN;

        for (const auto& entry : compiledHotkeys_) {
            if (!entry.parsed.soloShiftUp && entry.parsed.vk == vk && entry.parsed.modifiers == mods &&
                MatchesWindowScope(entry.rule, currentCtx_)) {
                if (!cfg_.detection.paused || entry.rule.trigger == L"resume" || entry.rule.trigger == L"toggle") {
                    onTrigger_(entry.rule.trigger);
                    return false;
                }
            }
        }
    }

    if (down && !cfg_.detection.paused && onTrigger_) {
        if (!activeTextRules_.empty()) {
            BYTE kb[256]{};
            wchar_t chars[8]{};
            if (GetKeyboardState(kb)) {
                const int got = ToUnicodeEx(vk, scan, kb, chars, 8, 0, GetKeyboardLayout(0));
                if (got > 0) {
                    textBuffer_.append(chars, size_t(got));
                    if (textBuffer_.size() > 50)
                        textBuffer_.erase(0, textBuffer_.size() - 50);
                    for (const auto& r : activeTextRules_) {
                        if (SafeRegexMatch(textBuffer_, r.textMonitorRegex)) {
                            textBuffer_.clear();
                            onTrigger_(r.trigger);
                            break;
                        }
                    }
                }
            }
        }
        if (!activeSeqRules_.empty() && seqMaxLen_ > 0) {
            const std::wstring token = NormalizeKeyToken(vk);
            if (!token.empty()) {
                const uint64_t now = GetTickCount64();
                if (now - seqLastTick_ > 5000)
                    seqBuffer_.clear();
                seqLastTick_ = now;
                seqBuffer_.push_back(token);
                if (seqBuffer_.size() > seqMaxLen_)
                    seqBuffer_.erase(seqBuffer_.begin(), seqBuffer_.begin() + ptrdiff_t(seqBuffer_.size() - seqMaxLen_));
                for (const auto& r : activeSeqRules_) {
                    const auto seq = SplitPipe(r.hotkeyMonitorSeq);
                    if (!seq.empty() && seqBuffer_.size() >= seq.size()) {
                        bool match = true;
                        const size_t start = seqBuffer_.size() - seq.size();
                        for (size_t i = 0; i < seq.size(); ++i) {
                            if (FoldCase(seqBuffer_[start + i]) != FoldCase(seq[i])) {
                                match = false;
                                break;
                            }
                        }
                        if (match) {
                            seqBuffer_.clear();
                            textBuffer_.clear();
                            onTrigger_(r.trigger);
                            break;
                        }
                    }
                }
            }
        }
    }

    return false;
}

} // namespace atrium
