#include "shell/window_enhance_config.h"

#include "settings.h"

#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>

#include <algorithm>
#include <cmath>
#include <cwctype>
#include <limits>
#include <sstream>

namespace atrium {

namespace json = winrt::Windows::Data::Json;

namespace {

std::wstring TrimLower(std::wstring_view sv)
{
    size_t start = 0;
    size_t end = sv.size();
    while (start < end && iswspace(sv[start]))
        ++start;
    while (end > start && iswspace(sv[end - 1]))
        --end;
    std::wstring out(sv.substr(start, end - start));
    for (wchar_t& ch : out)
        ch = static_cast<wchar_t>(towlower(ch));
    return out;
}

std::wstring Trim(std::wstring_view sv)
{
    size_t start = 0;
    size_t end = sv.size();
    while (start < end && iswspace(sv[start]))
        ++start;
    while (end > start && iswspace(sv[end - 1]))
        --end;
    return std::wstring(sv.substr(start, end - start));
}

UINT ParseKeyToken(const std::wstring& lower)
{
    if (lower.size() == 1) {
        const wchar_t c = lower[0];
        if (c >= L'a' && c <= L'z')
            return static_cast<UINT>(L'A' + (c - L'a'));
        if (c >= L'0' && c <= L'9')
            return static_cast<UINT>(c);
        switch (c) {
        case L'-': return VK_OEM_MINUS;
        case L'=': return VK_OEM_PLUS;
        case L'[': return VK_OEM_4;
        case L']': return VK_OEM_6;
        case L'\\': return VK_OEM_5;
        case L';': return VK_OEM_1;
        case L'\'': return VK_OEM_7;
        case L',': return VK_OEM_COMMA;
        case L'.': return VK_OEM_PERIOD;
        case L'/': return VK_OEM_2;
        case L'`': return VK_OEM_3;
        default: break;
        }
    }
    if (lower.size() >= 2 && lower[0] == L'f') {
        bool digits = true;
        for (size_t i = 1; i < lower.size(); ++i) {
            if (lower[i] < L'0' || lower[i] > L'9') {
                digits = false;
                break;
            }
        }
        if (digits) {
            const int n = std::stoi(lower.substr(1));
            if (n >= 1 && n <= 24)
                return static_cast<UINT>(VK_F1 + (n - 1));
        }
    }
    if (lower == L"space") return VK_SPACE;
    if (lower == L"tab") return VK_TAB;
    if (lower == L"enter" || lower == L"return") return VK_RETURN;
    if (lower == L"esc" || lower == L"escape") return VK_ESCAPE;
    if (lower == L"backspace" || lower == L"back") return VK_BACK;
    if (lower == L"delete" || lower == L"del") return VK_DELETE;
    if (lower == L"insert" || lower == L"ins") return VK_INSERT;
    if (lower == L"home") return VK_HOME;
    if (lower == L"end") return VK_END;
    if (lower == L"pageup" || lower == L"pgup") return VK_PRIOR;
    if (lower == L"pagedown" || lower == L"pgdn") return VK_NEXT;
    if (lower == L"left") return VK_LEFT;
    if (lower == L"right") return VK_RIGHT;
    if (lower == L"up") return VK_UP;
    if (lower == L"down") return VK_DOWN;
    if (lower == L"pause") return VK_PAUSE;
    if (lower == L"printscreen" || lower == L"prtsc" || lower == L"snapshot") return VK_SNAPSHOT;
    if (lower == L"capslock") return VK_CAPITAL;
    if (lower == L"num0") return VK_NUMPAD0;
    if (lower == L"num1") return VK_NUMPAD1;
    if (lower == L"num2") return VK_NUMPAD2;
    if (lower == L"num3") return VK_NUMPAD3;
    if (lower == L"num4") return VK_NUMPAD4;
    if (lower == L"num5") return VK_NUMPAD5;
    if (lower == L"num6") return VK_NUMPAD6;
    if (lower == L"num7") return VK_NUMPAD7;
    if (lower == L"num8") return VK_NUMPAD8;
    if (lower == L"num9") return VK_NUMPAD9;
    return 0;
}

std::wstring FormatVkName(UINT vk)
{
    if (vk >= L'A' && vk <= L'Z')
        return std::wstring(1, static_cast<wchar_t>(vk));
    if (vk >= L'0' && vk <= L'9')
        return std::wstring(1, static_cast<wchar_t>(vk));
    if (vk >= VK_F1 && vk <= VK_F24)
        return L"F" + std::to_wstring(1 + (vk - VK_F1));
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9)
        return L"Num" + std::to_wstring(vk - VK_NUMPAD0);
    switch (vk) {
    case VK_SPACE: return L"Space";
    case VK_TAB: return L"Tab";
    case VK_RETURN: return L"Enter";
    case VK_ESCAPE: return L"Esc";
    case VK_BACK: return L"Backspace";
    case VK_DELETE: return L"Delete";
    case VK_INSERT: return L"Insert";
    case VK_HOME: return L"Home";
    case VK_END: return L"End";
    case VK_PRIOR: return L"PageUp";
    case VK_NEXT: return L"PageDown";
    case VK_LEFT: return L"Left";
    case VK_RIGHT: return L"Right";
    case VK_UP: return L"Up";
    case VK_DOWN: return L"Down";
    case VK_PAUSE: return L"Pause";
    case VK_SNAPSHOT: return L"PrintScreen";
    case VK_CAPITAL: return L"CapsLock";
    case VK_OEM_MINUS: return L"-";
    case VK_OEM_PLUS: return L"=";
    case VK_OEM_4: return L"[";
    case VK_OEM_6: return L"]";
    case VK_OEM_5: return L"\\";
    case VK_OEM_1: return L";";
    case VK_OEM_7: return L"'";
    case VK_OEM_COMMA: return L",";
    case VK_OEM_PERIOD: return L".";
    case VK_OEM_2: return L"/";
    case VK_OEM_3: return L"`";
    default: return {};
    }
}

std::wstring ReadString(const json::JsonObject& o, const wchar_t* k, const std::wstring& fallback = {})
{
    if (o.HasKey(k) && o.GetNamedValue(k).ValueType() == json::JsonValueType::String)
        return std::wstring(o.GetNamedString(k));
    return fallback;
}

bool ReadBool(const json::JsonObject& o, const wchar_t* k, bool fallback)
{
    if (o.HasKey(k) && o.GetNamedValue(k).ValueType() == json::JsonValueType::Boolean)
        return o.GetNamedBoolean(k);
    return fallback;
}

double ReadNum(const json::JsonObject& o, const wchar_t* k, double fallback)
{
    if (o.HasKey(k) && o.GetNamedValue(k).ValueType() == json::JsonValueType::Number)
        return o.GetNamedNumber(k);
    return fallback;
}

bool ParseKeyAndModifiers(std::wstring_view text, UINT& outMods, UINT& outVk)
{
    outMods = 0;
    outVk = 0;
    if (text.empty())
        return true;

    size_t pos = 0;
    while (pos <= text.size()) {
        const size_t plus = text.find(L'+', pos);
        const std::wstring token = TrimLower(plus == std::wstring_view::npos ? text.substr(pos) : text.substr(pos, plus - pos));
        if (token.empty())
            return false;

        if (token == L"ctrl" || token == L"control") {
            outMods |= MOD_CONTROL;
        } else if (token == L"alt" || token == L"menu") {
            outMods |= MOD_ALT;
        } else if (token == L"shift") {
            outMods |= MOD_SHIFT;
        } else if (token == L"win" || token == L"super" || token == L"lwin" || token == L"rwin") {
            outMods |= MOD_WIN;
        } else {
            if (outVk != 0)
                return false;
            outVk = ParseKeyToken(token);
            if (outVk == 0)
                return false;
        }
        if (plus == std::wstring_view::npos)
            break;
        pos = plus + 1;
    }
    return true;
}

std::wstring FormatModifiersPrefix(UINT modifiers)
{
    std::wstring out;
    if (modifiers & MOD_CONTROL) out += L"Ctrl+";
    if (modifiers & MOD_ALT) out += L"Alt+";
    if (modifiers & MOD_SHIFT) out += L"Shift+";
    if (modifiers & MOD_WIN) out += L"Win+";
    return out;
}

std::wstring FormatTriggerKey(UINT modifiers, UINT vk)
{
    if (modifiers == 0 && vk == 0)
        return {};
    std::wstring out = FormatModifiersPrefix(modifiers);
    if (vk != 0) {
        const std::wstring key = FormatVkName(vk);
        if (key.empty())
            return {};
        out += key;
    } else if (!out.empty() && out.back() == L'+') {
        out.pop_back();
    }
    return out;
}

HotZoneSlotConfig ReadZoneSlot(const json::JsonObject& o)
{
    HotZoneSlotConfig z;
    z.hoverAction = ReadString(o, L"hoverAction", L"none");
    z.hoverArg = ReadString(o, L"hoverArg");
    z.clickAction = ReadString(o, L"clickAction", L"none");
    z.clickArg = ReadString(o, L"clickArg");
    z.wheelUpAction = ReadString(o, L"wheelUpAction", L"none");
    z.wheelUpArg = ReadString(o, L"wheelUpArg");
    z.wheelDownAction = ReadString(o, L"wheelDownAction", L"none");
    z.wheelDownArg = ReadString(o, L"wheelDownArg");

    if (o.HasKey(L"rules") && o.GetNamedValue(L"rules").ValueType() == json::JsonValueType::Array) {
        for (const auto& rv : o.GetNamedArray(L"rules")) {
            if (rv.ValueType() != json::JsonValueType::Object)
                continue;
            const auto ro = rv.GetObject();
            HotZoneRule r;
            r.triggerKey = NormalizeTriggerKeyString(ReadString(ro, L"triggerKey"));
            r.action = ReadString(ro, L"action", L"none");
            r.arg = ReadString(ro, L"arg");
            if (!r.action.empty() && r.action != L"none")
                z.rules.push_back(std::move(r));
        }
        z.hoverAction = L"none";
        z.hoverArg.clear();
        for (const auto& r : z.rules) {
            if (r.triggerKey.empty()) {
                z.hoverAction = r.action;
                z.hoverArg = r.arg;
                break;
            }
        }
    } else if (!z.hoverAction.empty() && z.hoverAction != L"none") {
        // Auto-migrate legacy hoverAction into the unified rule list ("" triggerKey = hover without key).
        z.rules.push_back({L"", z.hoverAction, z.hoverArg});
    }
    return z;
}

json::JsonObject WriteZoneSlot(const HotZoneSlotConfig& z)
{
    json::JsonObject o;
    std::wstring syncedHover = L"none";
    std::wstring syncedHoverArg;
    for (const auto& r : z.rules) {
        if (r.triggerKey.empty() && !r.action.empty() && r.action != L"none") {
            syncedHover = r.action;
            syncedHoverArg = r.arg;
            break;
        }
    }

    o.SetNamedValue(L"hoverAction", json::JsonValue::CreateStringValue(syncedHover));
    if (!syncedHoverArg.empty()) o.SetNamedValue(L"hoverArg", json::JsonValue::CreateStringValue(syncedHoverArg));
    o.SetNamedValue(L"clickAction", json::JsonValue::CreateStringValue(z.clickAction));
    if (!z.clickArg.empty()) o.SetNamedValue(L"clickArg", json::JsonValue::CreateStringValue(z.clickArg));
    o.SetNamedValue(L"wheelUpAction", json::JsonValue::CreateStringValue(z.wheelUpAction));
    if (!z.wheelUpArg.empty()) o.SetNamedValue(L"wheelUpArg", json::JsonValue::CreateStringValue(z.wheelUpArg));
    o.SetNamedValue(L"wheelDownAction", json::JsonValue::CreateStringValue(z.wheelDownAction));
    if (!z.wheelDownArg.empty()) o.SetNamedValue(L"wheelDownArg", json::JsonValue::CreateStringValue(z.wheelDownArg));

    json::JsonArray ra;
    for (const auto& r : z.rules) {
        if (r.action.empty() || r.action == L"none")
            continue;
        json::JsonObject ro;
        ro.SetNamedValue(L"triggerKey", json::JsonValue::CreateStringValue(NormalizeTriggerKeyString(r.triggerKey)));
        ro.SetNamedValue(L"action", json::JsonValue::CreateStringValue(r.action));
        if (!r.arg.empty())
            ro.SetNamedValue(L"arg", json::JsonValue::CreateStringValue(r.arg));
        ra.Append(ro);
    }
    o.SetNamedValue(L"rules", ra);
    return o;
}

void EnsureEightZones(HotCornerMonitorConfig& m)
{
    if (m.zones.size() < 8)
        m.zones.resize(8);
    else if (m.zones.size() > 8)
        m.zones.resize(8);
}

std::vector<GestureBinding> DefaultStarterGestures()
{
    return {
        {L"g-back", L"Back", true, L"L", {}, L"browser_back", L""},
        {L"g-forward", L"Forward", true, L"R", {}, L"browser_forward", L""},
        {L"g-max", L"Maximize / Restore", true, L"U", {}, L"window_max_toggle", L""},
        {L"g-min", L"Minimize", true, L"D", {}, L"window_min", L""},
        {L"g-close", L"Close Window", true, L"DR", {}, L"window_close", L""},
        {L"g-pin", L"Pin Always on Top", true, L"DL", {}, L"window_pin_toggle", L""},
        {L"g-shot", L"Screenshot", true, L"UR", {}, L"screenshot_annotate", L""},
        {L"g-edge", L"Edge Hide Window", true, L"LU", {}, L"window_edge_hide", L""},
        {L"g-desk", L"Show Desktop", true, L"DU", {}, L"desktop_show", L""},
        {L"g-clip", L"Clipboard History", true, L"RL", {}, L"clipboard_open", L""},
    };
}

} // namespace

ParsedHotkey ParseHotkeyString(std::wstring_view text)
{
    ParsedHotkey out;
    if (text.empty())
        return out;
    if (!ParseKeyAndModifiers(text, out.modifiers, out.vk))
        return {};
    if (out.vk == 0)
        return {};
    if (out.modifiers == 0 && !(out.vk >= VK_F1 && out.vk <= VK_F24))
        return {};
    out.valid = true;
    return out;
}

std::wstring FormatHotkeyString(UINT modifiers, UINT vk)
{
    const std::wstring key = FormatVkName(vk);
    if (key.empty())
        return {};
    return FormatModifiersPrefix(modifiers) + key;
}

std::wstring NormalizeHotkeyString(std::wstring_view text)
{
    const ParsedHotkey parsed = ParseHotkeyString(text);
    return parsed.valid ? FormatHotkeyString(parsed.modifiers, parsed.vk) : std::wstring{};
}

ParsedTriggerKey ParseTriggerKeyString(std::wstring_view text)
{
    ParsedTriggerKey out;
    const std::wstring lower = TrimLower(text);
    if (lower.empty() || lower == L"none") {
        out.valid = true;
        return out;
    }
    if (!ParseKeyAndModifiers(text, out.modifiers, out.vk))
        return {};
    if (out.modifiers == 0 && out.vk == 0)
        return {};
    out.valid = true;
    return out;
}

std::wstring NormalizeTriggerKeyString(std::wstring_view text)
{
    const ParsedTriggerKey parsed = ParseTriggerKeyString(text);
    if (!parsed.valid)
        return {};
    return FormatTriggerKey(parsed.modifiers, parsed.vk);
}

bool TriggerKeyMatchesState(const ParsedTriggerKey& key, UINT heldModifiers, bool vkDown)
{
    if (!key.valid)
        return false;
    if (heldModifiers != key.modifiers)
        return false;
    if (key.vk != 0 && !vkDown)
        return false;
    return true;
}

HotCornerMonitorConfig DefaultHotCornerMonitorConfig(const std::wstring& deviceName)
{
    HotCornerMonitorConfig m;
    m.deviceName = deviceName.empty() ? L"default" : deviceName;
    m.zones.resize(8);
    // MacBook-style defaults: modifier+corner triggers immediately without accidental desktop flicks.
    m.zones[static_cast<size_t>(HotZoneId::TopLeft)].rules = {{L"Shift", L"task_view", L""}};
    m.zones[static_cast<size_t>(HotZoneId::TopLeft)].clickAction = L"island_toggle";
    m.zones[static_cast<size_t>(HotZoneId::TopRight)].rules = {{L"Alt", L"screenshot_annotate", L""}};
    m.zones[static_cast<size_t>(HotZoneId::TopRight)].clickAction = L"screenshot_annotate";
    m.zones[static_cast<size_t>(HotZoneId::BottomRight)].rules = {{L"Shift", L"desktop_show", L""}};
    m.zones[static_cast<size_t>(HotZoneId::BottomLeft)].clickAction = L"clipboard_open";
    return m;
}

std::vector<SnapZoneLayout> DefaultSnapZoneLayouts()
{
    return {
        {L"preset-2col", L"2 Columns", true, {{0.0f, 0.0f, 0.5f, 1.0f}, {0.5f, 0.0f, 1.0f, 1.0f}}},
        {L"preset-3col", L"3 Columns", true, {{0.0f, 0.0f, 1.0f / 3.0f, 1.0f}, {1.0f / 3.0f, 0.0f, 2.0f / 3.0f, 1.0f}, {2.0f / 3.0f, 0.0f, 1.0f, 1.0f}}},
        {L"preset-priority3", L"Focus 3-Column", true, {{0.0f, 0.0f, 0.25f, 1.0f}, {0.25f, 0.0f, 0.75f, 1.0f}, {0.75f, 0.0f, 1.0f, 1.0f}}},
        {L"preset-2x2", L"2×2 Grid", true, {{0.0f, 0.0f, 0.5f, 0.5f}, {0.5f, 0.0f, 1.0f, 0.5f}, {0.0f, 0.5f, 0.5f, 1.0f}, {0.5f, 0.5f, 1.0f, 1.0f}}},
        {L"preset-left-main", L"Main + 2 Side", true, {{0.0f, 0.0f, 0.6f, 1.0f}, {0.6f, 0.0f, 1.0f, 0.5f}, {0.6f, 0.5f, 1.0f, 1.0f}}},
        {L"preset-3x2", L"3×2 Grid", true,
         {{0.0f, 0.0f, 1.0f / 3.0f, 0.5f},
          {1.0f / 3.0f, 0.0f, 2.0f / 3.0f, 0.5f},
          {2.0f / 3.0f, 0.0f, 1.0f, 0.5f},
          {0.0f, 0.5f, 1.0f / 3.0f, 1.0f},
          {1.0f / 3.0f, 0.5f, 2.0f / 3.0f, 1.0f},
          {2.0f / 3.0f, 0.5f, 1.0f, 1.0f}}},
        {L"preset-4x2", L"4×2 Grid", true,
         {{0.0f, 0.0f, 0.25f, 0.5f},
          {0.25f, 0.0f, 0.5f, 0.5f},
          {0.5f, 0.0f, 0.75f, 0.5f},
          {0.75f, 0.0f, 1.0f, 0.5f},
          {0.0f, 0.5f, 0.25f, 1.0f},
          {0.25f, 0.5f, 0.5f, 1.0f},
          {0.5f, 0.5f, 0.75f, 1.0f},
          {0.75f, 0.5f, 1.0f, 1.0f}}},
    };
}

WindowEnhanceConfig DefaultWindowEnhanceConfig()
{
    WindowEnhanceConfig cfg;
    cfg.version = 1;
    cfg.monitors.push_back(DefaultHotCornerMonitorConfig(L"default"));
    cfg.gestures = DefaultStarterGestures();
    cfg.snapLayouts = DefaultSnapZoneLayouts();
    cfg.activeSnapLayoutId = L"preset-3col";
    return cfg;
}

std::wstring WindowEnhanceConfigPath()
{
    const std::wstring s = SettingsPath();
    return s.substr(0, s.find_last_of(L'\\')) + L"\\window_enhance.json";
}

std::wstring WindowEnhanceLayoutsDir()
{
    const std::wstring s = SettingsPath();
    return s.substr(0, s.find_last_of(L'\\')) + L"\\layouts";
}

bool WindowEnhanceConfigFromJson(const std::wstring& text, WindowEnhanceConfig& out)
{
    json::JsonObject o{nullptr};
    if (!json::JsonObject::TryParse(text, o))
        return false;

    WindowEnhanceConfig cfg;
    cfg.version = static_cast<int>(ReadNum(o, L"version", 1));

    if (o.HasKey(L"monitors") && o.GetNamedValue(L"monitors").ValueType() == json::JsonValueType::Array) {
        for (const auto& v : o.GetNamedArray(L"monitors")) {
            if (v.ValueType() != json::JsonValueType::Object)
                continue;
            const auto mo = v.GetObject();
            HotCornerMonitorConfig mc;
            mc.deviceName = Trim(ReadString(mo, L"deviceName", L"default"));
            if (mc.deviceName.empty())
                mc.deviceName = L"default";
            if (mo.HasKey(L"zones") && mo.GetNamedValue(L"zones").ValueType() == json::JsonValueType::Array) {
                for (const auto& zv : mo.GetNamedArray(L"zones")) {
                    if (mc.zones.size() >= 8)
                        break;
                    if (zv.ValueType() == json::JsonValueType::Object)
                        mc.zones.push_back(ReadZoneSlot(zv.GetObject()));
                }
            }
            EnsureEightZones(mc);
            cfg.monitors.push_back(std::move(mc));
        }
    }
    if (cfg.monitors.empty())
        cfg.monitors.push_back(DefaultHotCornerMonitorConfig(L"default"));

    if (o.HasKey(L"gestures") && o.GetNamedValue(L"gestures").ValueType() == json::JsonValueType::Array) {
        for (const auto& v : o.GetNamedArray(L"gestures")) {
            if (cfg.gestures.size() >= kMaxCustomGestures)
                break;
            if (v.ValueType() != json::JsonValueType::Object)
                continue;
            const auto go = v.GetObject();
            GestureBinding g;
            g.id = ReadString(go, L"id");
            g.name = ReadString(go, L"name");
            g.enabled = ReadBool(go, L"enabled", true);
            g.pattern = ReadString(go, L"pattern");
            g.action = ReadString(go, L"action", L"none");
            g.actionArg = ReadString(go, L"actionArg");
            if (go.HasKey(L"templatePoints") && go.GetNamedValue(L"templatePoints").ValueType() == json::JsonValueType::Array) {
                for (const auto& pv : go.GetNamedArray(L"templatePoints")) {
                    if (pv.ValueType() != json::JsonValueType::Object)
                        continue;
                    const auto po = pv.GetObject();
                    GesturePointF pt;
                    pt.x = static_cast<float>(ReadNum(po, L"x", 0.0));
                    pt.y = static_cast<float>(ReadNum(po, L"y", 0.0));
                    g.templatePoints.push_back(pt);
                }
            }
            if (g.id.empty())
                g.id = L"g-" + std::to_wstring(cfg.gestures.size() + 1);
            if (!g.pattern.empty() || !g.templatePoints.empty())
                cfg.gestures.push_back(std::move(g));
        }
    } else {
        cfg.gestures = DefaultStarterGestures();
    }

    if (o.HasKey(L"layouts") && o.GetNamedValue(L"layouts").ValueType() == json::JsonValueType::Array) {
        for (const auto& v : o.GetNamedArray(L"layouts")) {
            if (v.ValueType() != json::JsonValueType::Object)
                continue;
            const auto lo = v.GetObject();
            WindowLayoutSnapshot snap;
            snap.id = ReadString(lo, L"id");
            snap.name = ReadString(lo, L"name");
            snap.hotkey = NormalizeHotkeyString(ReadString(lo, L"hotkey"));
            snap.createdUtc = static_cast<int64_t>(ReadNum(lo, L"createdUtc", 0));
            snap.thumbnailPath = ReadString(lo, L"thumbnailPath");
            if (lo.HasKey(L"entries") && lo.GetNamedValue(L"entries").ValueType() == json::JsonValueType::Array) {
                for (const auto& ev : lo.GetNamedArray(L"entries")) {
                    if (ev.ValueType() != json::JsonValueType::Object)
                        continue;
                    const auto eo = ev.GetObject();
                    LayoutWindowEntry we;
                    we.processName = TrimLower(ReadString(eo, L"processName"));
                    we.titleHint = ReadString(eo, L"titleHint");
                    we.monitorDevice = ReadString(eo, L"monitorDevice");
                    we.rect.left = static_cast<LONG>(ReadNum(eo, L"left", 0));
                    we.rect.top = static_cast<LONG>(ReadNum(eo, L"top", 0));
                    we.rect.right = static_cast<LONG>(ReadNum(eo, L"right", 0));
                    we.rect.bottom = static_cast<LONG>(ReadNum(eo, L"bottom", 0));
                    we.showCmd = static_cast<UINT>(ReadNum(eo, L"showCmd", SW_SHOWNORMAL));
                    we.topmost = ReadBool(eo, L"topmost", false);
                    if (!we.processName.empty() && we.rect.right > we.rect.left && we.rect.bottom > we.rect.top)
                        snap.entries.push_back(std::move(we));
                }
            }
            if (!snap.id.empty() && !snap.name.empty())
                cfg.layouts.push_back(std::move(snap));
        }
    }

    cfg.snapLayouts = DefaultSnapZoneLayouts();
    cfg.activeSnapLayoutId = ReadString(o, L"activeSnapLayoutId", L"preset-3col");
    if (cfg.activeSnapLayoutId.empty())
        cfg.activeSnapLayoutId = L"preset-3col";
    if (o.HasKey(L"snapLayouts") && o.GetNamedValue(L"snapLayouts").ValueType() == json::JsonValueType::Array) {
        size_t customCount = 0;
        for (const auto& v : o.GetNamedArray(L"snapLayouts")) {
            if (v.ValueType() != json::JsonValueType::Object)
                continue;
            const auto so = v.GetObject();
            const std::wstring id = Trim(ReadString(so, L"id"));
            const std::wstring name = Trim(ReadString(so, L"name"));
            if (id.empty() || id.starts_with(L"preset-"))
                continue;
            if (customCount >= 32)
                break;
            SnapZoneLayout custom;
            custom.id = id;
            custom.name = name.empty() ? id : name;
            custom.isPreset = false;
            if (so.HasKey(L"zones") && so.GetNamedValue(L"zones").ValueType() == json::JsonValueType::Array) {
                for (const auto& zv : so.GetNamedArray(L"zones")) {
                    if (zv.ValueType() != json::JsonValueType::Object || custom.zones.size() >= 32)
                        continue;
                    const auto zo = zv.GetObject();
                    SnapZoneCell cell;
                    cell.left = std::clamp(static_cast<float>(ReadNum(zo, L"left", 0.0)), 0.0f, 1.0f);
                    cell.top = std::clamp(static_cast<float>(ReadNum(zo, L"top", 0.0)), 0.0f, 1.0f);
                    cell.right = std::clamp(static_cast<float>(ReadNum(zo, L"right", 1.0)), 0.0f, 1.0f);
                    cell.bottom = std::clamp(static_cast<float>(ReadNum(zo, L"bottom", 1.0)), 0.0f, 1.0f);
                    if (cell.right > cell.left + 0.02f && cell.bottom > cell.top + 0.02f)
                        custom.zones.push_back(cell);
                }
            }
            if (!custom.zones.empty()) {
                cfg.snapLayouts.push_back(std::move(custom));
                ++customCount;
            }
        }
    }

    out = std::move(cfg);
    return true;
}

std::wstring WindowEnhanceConfigToJson(const WindowEnhanceConfig& cfg)
{
    json::JsonObject o;
    o.SetNamedValue(L"version", json::JsonValue::CreateNumberValue(cfg.version));

    json::JsonArray monitors;
    for (const auto& m : cfg.monitors) {
        json::JsonObject mo;
        mo.SetNamedValue(L"deviceName", json::JsonValue::CreateStringValue(m.deviceName));
        json::JsonArray za;
        for (size_t i = 0; i < 8; ++i)
            za.Append(WriteZoneSlot(i < m.zones.size() ? m.zones[i] : HotZoneSlotConfig{}));
        mo.SetNamedValue(L"zones", za);
        monitors.Append(mo);
    }
    o.SetNamedValue(L"monitors", monitors);

    json::JsonArray gestures;
    const size_t gestureCount = std::min(cfg.gestures.size(), kMaxCustomGestures);
    for (size_t i = 0; i < gestureCount; ++i) {
        const auto& g = cfg.gestures[i];
        json::JsonObject go;
        go.SetNamedValue(L"id", json::JsonValue::CreateStringValue(g.id));
        go.SetNamedValue(L"name", json::JsonValue::CreateStringValue(g.name));
        go.SetNamedValue(L"enabled", json::JsonValue::CreateBooleanValue(g.enabled));
        go.SetNamedValue(L"pattern", json::JsonValue::CreateStringValue(g.pattern));
        go.SetNamedValue(L"action", json::JsonValue::CreateStringValue(g.action));
        if (!g.actionArg.empty())
            go.SetNamedValue(L"actionArg", json::JsonValue::CreateStringValue(g.actionArg));
        if (!g.templatePoints.empty()) {
            json::JsonArray pts;
            for (const auto& pt : g.templatePoints) {
                json::JsonObject po;
                po.SetNamedValue(L"x", json::JsonValue::CreateNumberValue(pt.x));
                po.SetNamedValue(L"y", json::JsonValue::CreateNumberValue(pt.y));
                pts.Append(po);
            }
            go.SetNamedValue(L"templatePoints", pts);
        }
        gestures.Append(go);
    }
    o.SetNamedValue(L"gestures", gestures);

    json::JsonArray layouts;
    for (const auto& snap : cfg.layouts) {
        json::JsonObject lo;
        lo.SetNamedValue(L"id", json::JsonValue::CreateStringValue(snap.id));
        lo.SetNamedValue(L"name", json::JsonValue::CreateStringValue(snap.name));
        if (!snap.hotkey.empty())
            lo.SetNamedValue(L"hotkey", json::JsonValue::CreateStringValue(snap.hotkey));
        lo.SetNamedValue(L"createdUtc", json::JsonValue::CreateNumberValue(static_cast<double>(snap.createdUtc)));
        if (!snap.thumbnailPath.empty())
            lo.SetNamedValue(L"thumbnailPath", json::JsonValue::CreateStringValue(snap.thumbnailPath));
        json::JsonArray ea;
        for (const auto& we : snap.entries) {
            json::JsonObject eo;
            eo.SetNamedValue(L"processName", json::JsonValue::CreateStringValue(we.processName));
            eo.SetNamedValue(L"titleHint", json::JsonValue::CreateStringValue(we.titleHint));
            eo.SetNamedValue(L"monitorDevice", json::JsonValue::CreateStringValue(we.monitorDevice));
            eo.SetNamedValue(L"left", json::JsonValue::CreateNumberValue(we.rect.left));
            eo.SetNamedValue(L"top", json::JsonValue::CreateNumberValue(we.rect.top));
            eo.SetNamedValue(L"right", json::JsonValue::CreateNumberValue(we.rect.right));
            eo.SetNamedValue(L"bottom", json::JsonValue::CreateNumberValue(we.rect.bottom));
            eo.SetNamedValue(L"showCmd", json::JsonValue::CreateNumberValue(we.showCmd));
            eo.SetNamedValue(L"topmost", json::JsonValue::CreateBooleanValue(we.topmost));
            ea.Append(eo);
        }
        lo.SetNamedValue(L"entries", ea);
        layouts.Append(lo);
    }
    o.SetNamedValue(L"layouts", layouts);

    o.SetNamedValue(L"activeSnapLayoutId", json::JsonValue::CreateStringValue(cfg.activeSnapLayoutId.empty() ? L"preset-3col" : cfg.activeSnapLayoutId));
    const std::vector<SnapZoneLayout>& snapList = cfg.snapLayouts.empty() ? DefaultSnapZoneLayouts() : cfg.snapLayouts;
    json::JsonArray snaps;
    for (const auto& sl : snapList) {
        if (sl.id.empty() || sl.zones.empty())
            continue;
        json::JsonObject so;
        so.SetNamedValue(L"id", json::JsonValue::CreateStringValue(sl.id));
        so.SetNamedValue(L"name", json::JsonValue::CreateStringValue(sl.name));
        so.SetNamedValue(L"isPreset", json::JsonValue::CreateBooleanValue(sl.isPreset));
        json::JsonArray za;
        for (const auto& cell : sl.zones) {
            json::JsonObject zo;
            zo.SetNamedValue(L"left", json::JsonValue::CreateNumberValue(cell.left));
            zo.SetNamedValue(L"top", json::JsonValue::CreateNumberValue(cell.top));
            zo.SetNamedValue(L"right", json::JsonValue::CreateNumberValue(cell.right));
            zo.SetNamedValue(L"bottom", json::JsonValue::CreateNumberValue(cell.bottom));
            za.Append(zo);
        }
        so.SetNamedValue(L"zones", za);
        snaps.Append(so);
    }
    o.SetNamedValue(L"snapLayouts", snaps);

    return std::wstring(o.Stringify());
}

WindowEnhanceConfig LoadWindowEnhanceConfig()
{
    const std::wstring text = ReadTextFile(WindowEnhanceConfigPath());
    WindowEnhanceConfig cfg;
    if (!text.empty() && WindowEnhanceConfigFromJson(text, cfg))
        return cfg;
    return DefaultWindowEnhanceConfig();
}

bool SaveWindowEnhanceConfig(const WindowEnhanceConfig& cfg)
{
    return WriteTextFile(WindowEnhanceConfigPath(), WindowEnhanceConfigToJson(cfg));
}

std::wstring ExtractGestureDirectionPattern(const std::vector<POINT>& rawPoints, int minStepPx)
{
    if (rawPoints.size() < 2)
        return {};
    const int stepSq = std::max(8, minStepPx) * std::max(8, minStepPx);
    std::wstring dirs;
    POINT anchor = rawPoints.front();

    for (size_t i = 1; i < rawPoints.size(); ++i) {
        const int dx = rawPoints[i].x - anchor.x;
        const int dy = rawPoints[i].y - anchor.y;
        if (dx * dx + dy * dy < stepSq)
            continue;

        wchar_t dir = L'\0';
        if (std::abs(dx) >= std::abs(dy))
            dir = dx >= 0 ? L'R' : L'L';
        else
            dir = dy >= 0 ? L'D' : L'U';

        if (dirs.empty() || dirs.back() != dir)
            dirs.push_back(dir);
        anchor = rawPoints[i];
        if (dirs.size() >= 12)
            break;
    }
    return dirs;
}

std::vector<GesturePointF> NormalizeGestureTemplate(const std::vector<POINT>& rawPoints, size_t sampleCount)
{
    if (rawPoints.size() < 2 || sampleCount < 4)
        return {};

    std::vector<double> cumDist(rawPoints.size(), 0.0);
    for (size_t i = 1; i < rawPoints.size(); ++i) {
        const double dx = static_cast<double>(rawPoints[i].x - rawPoints[i - 1].x);
        const double dy = static_cast<double>(rawPoints[i].y - rawPoints[i - 1].y);
        cumDist[i] = cumDist[i - 1] + std::hypot(dx, dy);
    }
    const double totalLen = cumDist.back();
    if (totalLen < 24.0)
        return {};

    std::vector<GesturePointF> resampled;
    resampled.reserve(sampleCount);
    size_t seg = 0;
    for (size_t s = 0; s < sampleCount; ++s) {
        const double target = totalLen * static_cast<double>(s) / static_cast<double>(sampleCount - 1);
        while (seg + 1 < cumDist.size() && cumDist[seg + 1] < target)
            ++seg;
        if (seg + 1 >= rawPoints.size()) {
            resampled.push_back({static_cast<float>(rawPoints.back().x), static_cast<float>(rawPoints.back().y)});
            continue;
        }
        const double segLen = std::max(1e-6, cumDist[seg + 1] - cumDist[seg]);
        const double t = std::clamp((target - cumDist[seg]) / segLen, 0.0, 1.0);
        const double x = rawPoints[seg].x + t * (rawPoints[seg + 1].x - rawPoints[seg].x);
        const double y = rawPoints[seg].y + t * (rawPoints[seg + 1].y - rawPoints[seg].y);
        resampled.push_back({static_cast<float>(x), static_cast<float>(y)});
    }

    float minX = resampled[0].x, maxX = resampled[0].x;
    float minY = resampled[0].y, maxY = resampled[0].y;
    for (const auto& p : resampled) {
        minX = std::min(minX, p.x);
        maxX = std::max(maxX, p.x);
        minY = std::min(minY, p.y);
        maxY = std::max(maxY, p.y);
    }
    const float cx = 0.5f * (minX + maxX);
    const float cy = 0.5f * (minY + maxY);
    const float scale = std::max(12.0f, std::max(maxX - minX, maxY - minY) * 0.5f);
    for (auto& p : resampled) {
        p.x = (p.x - cx) / scale;
        p.y = (p.y - cy) / scale;
    }
    return resampled;
}

float CompareGestureTemplates(const std::vector<GesturePointF>& a, const std::vector<GesturePointF>& b)
{
    if (a.size() != b.size() || a.empty())
        return (std::numeric_limits<float>::max)();
    double sum = 0.0;
    for (size_t i = 0; i < a.size(); ++i)
        sum += std::hypot(static_cast<double>(a[i].x - b[i].x), static_cast<double>(a[i].y - b[i].y));
    return static_cast<float>(sum / static_cast<double>(a.size()));
}

int MatchGestureBinding(const std::vector<GestureBinding>& bindings, const std::vector<POINT>& rawPoints, std::wstring& outPattern)
{
    outPattern = ExtractGestureDirectionPattern(rawPoints);
    if (outPattern.empty())
        return -1;

    const auto stroke = NormalizeGestureTemplate(rawPoints, 32);
    if (!stroke.empty()) {
        int bestIdx = -1;
        float bestDist = 0.25f;
        for (size_t i = 0; i < bindings.size(); ++i) {
            const auto& g = bindings[i];
            if (!g.enabled || g.action == L"none" || g.templatePoints.size() != stroke.size())
                continue;
            const float d = CompareGestureTemplates(stroke, g.templatePoints);
            if (d < bestDist) {
                bestDist = d;
                bestIdx = static_cast<int>(i);
            }
        }
        if (bestIdx >= 0)
            return bestIdx;
    }

    for (size_t i = 0; i < bindings.size(); ++i) {
        const auto& g = bindings[i];
        if (!g.enabled || g.action == L"none")
            continue;
        if (g.pattern == outPattern)
            return static_cast<int>(i);
    }
    return -1;
}

HotZoneHit HotZoneHitTest(POINT cursorPx, const RECT& monitorRect, int zoneSizePx, const std::vector<RECT>& occupiedAtriumRects)
{
    HotZoneHit result;
    if (!PtInRect(&monitorRect, cursorPx))
        return result;

    const int monW = static_cast<int>(monitorRect.right - monitorRect.left);
    const int monH = static_cast<int>(monitorRect.bottom - monitorRect.top);
    if (monW < 64 || monH < 64)
        return result;

    const int corner = std::clamp(zoneSizePx, 8, std::min(monW, monH) / 3);
    const int edge = std::clamp(zoneSizePx / 2, 4, 24);

    const RECT zones[8] = {
        {monitorRect.left, monitorRect.top, monitorRect.left + corner, monitorRect.top + corner},                       // TopLeft
        {monitorRect.left + corner, monitorRect.top, monitorRect.right - corner, monitorRect.top + edge},             // TopEdge
        {monitorRect.right - corner, monitorRect.top, monitorRect.right, monitorRect.top + corner},                   // TopRight
        {monitorRect.right - edge, monitorRect.top + corner, monitorRect.right, monitorRect.bottom - corner},         // RightEdge
        {monitorRect.right - corner, monitorRect.bottom - corner, monitorRect.right, monitorRect.bottom},             // BottomRight
        {monitorRect.left + corner, monitorRect.bottom - edge, monitorRect.right - corner, monitorRect.bottom},       // BottomEdge
        {monitorRect.left, monitorRect.bottom - corner, monitorRect.left + corner, monitorRect.bottom},               // BottomLeft
        {monitorRect.left, monitorRect.top + corner, monitorRect.left + edge, monitorRect.bottom - corner},           // LeftEdge
    };

    for (int i = 0; i < 8; ++i) {
        if (PtInRect(&zones[i], cursorPx)) {
            result.hit = true;
            result.zoneIndex = i;
            result.zoneRect = zones[i];
            break;
        }
    }
    if (!result.hit)
        return result;

    for (const RECT& r : occupiedAtriumRects) {
        if (r.right > r.left && r.bottom > r.top && PtInRect(&r, cursorPx)) {
            result.blockedByAtrium = true;
            break;
        }
    }
    return result;
}

RECT ComputeEdgeHideWindowRect(const RECT& originalRect, const RECT& workRect, DockHideSide side, bool hidden, int peekPx)
{
    const int w = std::max(1, static_cast<int>(originalRect.right - originalRect.left));
    const int h = std::max(1, static_cast<int>(originalRect.bottom - originalRect.top));
    const int peek = std::clamp(peekPx, 2, 16);

    if (!hidden) {
        int left = std::clamp(static_cast<int>(originalRect.left), static_cast<int>(workRect.left),
                              std::max(static_cast<int>(workRect.left), static_cast<int>(workRect.right) - w));
        int top = std::clamp(static_cast<int>(originalRect.top), static_cast<int>(workRect.top),
                             std::max(static_cast<int>(workRect.top), static_cast<int>(workRect.bottom) - h));
        switch (side) {
        case DockHideSide::Left: left = workRect.left; break;
        case DockHideSide::Right: left = workRect.right - w; break;
        case DockHideSide::Top: top = workRect.top; break;
        case DockHideSide::Bottom: top = workRect.bottom - h; break;
        default: break;
        }
        return RECT{left, top, left + w, top + h};
    }

    int left = static_cast<int>(originalRect.left);
    int top = static_cast<int>(originalRect.top);
    switch (side) {
    case DockHideSide::Left: left = workRect.left - w + peek; break;
    case DockHideSide::Right: left = workRect.right - peek; break;
    case DockHideSide::Top: top = workRect.top - h + peek; break;
    case DockHideSide::Bottom: top = workRect.bottom - peek; break;
    default: break;
    }
    return RECT{left, top, left + w, top + h};
}

AltResizeAnchor PickAltResizeAnchor(const RECT& windowRect, POINT cursorPx)
{
    const int midX = windowRect.left + (windowRect.right - windowRect.left) / 2;
    const int midY = windowRect.top + (windowRect.bottom - windowRect.top) / 2;
    if (cursorPx.y < midY)
        return cursorPx.x < midX ? AltResizeAnchor::TopLeft : AltResizeAnchor::TopRight;
    return cursorPx.x < midX ? AltResizeAnchor::BottomLeft : AltResizeAnchor::BottomRight;
}

RECT ComputeAltDragResizeRect(const RECT& startRect, int dx, int dy, AltResizeAnchor anchor, int minW, int minH)
{
    RECT r = startRect;
    switch (anchor) {
    case AltResizeAnchor::Move:
        r.left += dx;
        r.right += dx;
        r.top += dy;
        r.bottom += dy;
        return r;
    case AltResizeAnchor::TopLeft:
        r.left = std::min(startRect.left + dx, startRect.right - minW);
        r.top = std::min(startRect.top + dy, startRect.bottom - minH);
        return r;
    case AltResizeAnchor::TopRight:
        r.right = std::max(startRect.right + dx, startRect.left + minW);
        r.top = std::min(startRect.top + dy, startRect.bottom - minH);
        return r;
    case AltResizeAnchor::BottomLeft:
        r.left = std::min(startRect.left + dx, startRect.right - minW);
        r.bottom = std::max(startRect.bottom + dy, startRect.top + minH);
        return r;
    case AltResizeAnchor::BottomRight:
        r.right = std::max(startRect.right + dx, startRect.left + minW);
        r.bottom = std::max(startRect.bottom + dy, startRect.top + minH);
        return r;
    }
    return r;
}

} // namespace atrium
