#include "shell/ime_assistant_config.h"

#include "settings.h"
#include "win32_path.h"

#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cwctype>
#include <filesystem>
#include <set>

namespace atrium {

namespace json = winrt::Windows::Data::Json;
namespace fs = std::filesystem;

namespace {

std::wstring Str(const json::JsonObject& o, const wchar_t* key, const std::wstring& def = L"")
{
    if (o.HasKey(key) && o.GetNamedValue(key).ValueType() == json::JsonValueType::String)
        return std::wstring(o.GetNamedString(key));
    return def;
}

bool Flag(const json::JsonObject& o, const wchar_t* key, bool def)
{
    if (o.HasKey(key) && o.GetNamedValue(key).ValueType() == json::JsonValueType::Boolean)
        return o.GetNamedBoolean(key);
    return def;
}

int Num(const json::JsonObject& o, const wchar_t* key, int def)
{
    if (o.HasKey(key) && o.GetNamedValue(key).ValueType() == json::JsonValueType::Number) {
        const double v = o.GetNamedNumber(key);
        if (v == v)
            return int(std::lround(v));
    }
    return def;
}

void SetStr(const json::JsonObject& o, const wchar_t* key, const std::wstring& v)
{
    o.SetNamedValue(key, json::JsonValue::CreateStringValue(v));
}

void SetBool(const json::JsonObject& o, const wchar_t* key, bool v)
{
    o.SetNamedValue(key, json::JsonValue::CreateBooleanValue(v));
}

void SetNum(const json::JsonObject& o, const wchar_t* key, int v)
{
    o.SetNamedValue(key, json::JsonValue::CreateNumberValue(double(v)));
}

std::wstring Trim(std::wstring_view sv)
{
    size_t s = 0, e = sv.size();
    while (s < e && iswspace(sv[s]))
        ++s;
    while (e > s && iswspace(sv[e - 1]))
        --e;
    return std::wstring(sv.substr(s, e - s));
}

json::JsonArray WriteFilterRules(const std::vector<ImeWindowFilterRule>& rules)
{
    json::JsonArray arr;
    for (const auto& r : rules) {
        json::JsonObject item;
        SetStr(item, L"process", r.process);
        SetStr(item, L"condition", r.condition);
        SetStr(item, L"windowClass", r.windowClass);
        SetStr(item, L"controlClass", r.controlClass);
        SetStr(item, L"title", r.title);
        arr.Append(item);
    }
    return arr;
}

void ReadFilterRules(const json::JsonObject& parent, const wchar_t* key, std::vector<ImeWindowFilterRule>& out)
{
    if (!parent.HasKey(key) || parent.GetNamedValue(key).ValueType() != json::JsonValueType::Array)
        return;
    out.clear();
    for (const auto& v : parent.GetNamedArray(key)) {
        if (v.ValueType() != json::JsonValueType::Object)
            continue;
        auto e = v.GetObject();
        ImeWindowFilterRule r;
        r.process = Trim(Str(e, L"process"));
        r.condition = Str(e, L"condition");
        r.windowClass = Trim(Str(e, L"windowClass"));
        r.controlClass = Trim(Str(e, L"controlClass"));
        r.title = Trim(Str(e, L"title"));
        if (!r.process.empty() || !r.windowClass.empty() || !r.controlClass.empty() || !r.title.empty())
            out.push_back(std::move(r));
    }
}

json::JsonObject WriteSymbolConfig(const ImeSymbolConfig& s)
{
    json::JsonObject o;
    SetNum(o, L"type", s.type);
    SetStr(o, L"originY", s.originY);
    SetNum(o, L"hideDelayMs", s.hideDelayMs);
    SetNum(o, L"cornerPreference", s.cornerPreference);
    SetNum(o, L"edgeStyle", s.edgeStyle);
    SetStr(o, L"showMode", s.showMode);
    SetBool(o, L"jabEnabled", s.jabEnabled);

    json::JsonObject styles;
    for (int i = 0; i < 6; ++i) {
        const auto& st = s.stateStyles[i];
        json::JsonObject j;
        SetStr(j, L"picturePath", st.picturePath);
        SetNum(j, L"pictureW", st.pictureW);
        SetNum(j, L"pictureH", st.pictureH);
        SetNum(j, L"pictureOffsetX", st.pictureOffsetX);
        SetNum(j, L"pictureOffsetY", st.pictureOffsetY);
        SetStr(j, L"shapeColor", st.shapeColor);
        SetNum(j, L"shapeW", st.shapeW);
        SetNum(j, L"shapeH", st.shapeH);
        SetNum(j, L"shapeOffsetX", st.shapeOffsetX);
        SetNum(j, L"shapeOffsetY", st.shapeOffsetY);
        SetNum(j, L"shapeOpacity", st.shapeOpacity);
        SetStr(j, L"textContent", st.textContent);
        SetStr(j, L"textFont", st.textFont);
        SetNum(j, L"textSize", st.textSize);
        SetNum(j, L"textWeight", st.textWeight);
        SetStr(j, L"textColor", st.textColor);
        SetStr(j, L"textBgColor", st.textBgColor);
        SetNum(j, L"textOffsetX", st.textOffsetX);
        SetNum(j, L"textOffsetY", st.textOffsetY);
        SetNum(j, L"textOpacity", st.textOpacity);
        styles.SetNamedValue(kImeStateKeys[i], j);
    }
    o.SetNamedValue(L"stateStyles", styles);
    o.SetNamedValue(L"blacklistRules", WriteFilterRules(s.blacklistRules));
    o.SetNamedValue(L"whitelistRules", WriteFilterRules(s.whitelistRules));

    json::JsonArray wOff;
    for (const auto& w : s.windowOffsets) {
        json::JsonObject e;
        SetStr(e, L"process", w.process);
        SetStr(e, L"condition", w.condition);
        SetStr(e, L"windowClass", w.windowClass);
        SetStr(e, L"controlClass", w.controlClass);
        SetStr(e, L"title", w.title);
        SetNum(e, L"monitorIndex", w.monitorIndex);
        SetNum(e, L"offsetX", w.offsetX);
        SetNum(e, L"offsetY", w.offsetY);
        wOff.Append(e);
    }
    o.SetNamedValue(L"windowOffsets", wOff);

    json::JsonArray sOff;
    for (const auto& m : s.screenOffsets) {
        json::JsonObject e;
        SetNum(e, L"monitorIndex", m.monitorIndex);
        SetNum(e, L"offsetX", m.offsetX);
        SetNum(e, L"offsetY", m.offsetY);
        sOff.Append(e);
    }
    o.SetNamedValue(L"screenOffsets", sOff);

    json::JsonArray caps;
    for (const auto& c : s.captureRules) {
        json::JsonObject e;
        SetStr(e, L"process", c.process);
        SetStr(e, L"chain", c.chain);
        SetStr(e, L"chainOffsets", c.chainOffsets);
        caps.Append(e);
    }
    o.SetNamedValue(L"captureRules", caps);
    return o;
}

void ReadSymbolConfig(const json::JsonObject& o, ImeSymbolConfig& s)
{
    s.type = Num(o, L"type", s.type);
    s.originY = Str(o, L"originY", s.originY);
    s.hideDelayMs = Num(o, L"hideDelayMs", s.hideDelayMs);
    s.cornerPreference = Num(o, L"cornerPreference", s.cornerPreference);
    s.edgeStyle = Num(o, L"edgeStyle", s.edgeStyle);
    s.showMode = Str(o, L"showMode", s.showMode);
    s.jabEnabled = Flag(o, L"jabEnabled", s.jabEnabled);

    if (o.HasKey(L"stateStyles") && o.GetNamedValue(L"stateStyles").ValueType() == json::JsonValueType::Object) {
        auto styles = o.GetNamedObject(L"stateStyles");
        for (int i = 0; i < 6; ++i) {
            if (!styles.HasKey(kImeStateKeys[i]) || styles.GetNamedValue(kImeStateKeys[i]).ValueType() != json::JsonValueType::Object)
                continue;
            auto j = styles.GetNamedObject(kImeStateKeys[i]);
            auto& st = s.stateStyles[i];
            st.picturePath = Str(j, L"picturePath", st.picturePath);
            st.pictureW = Num(j, L"pictureW", st.pictureW);
            st.pictureH = Num(j, L"pictureH", st.pictureH);
            st.pictureOffsetX = Num(j, L"pictureOffsetX", st.pictureOffsetX);
            st.pictureOffsetY = Num(j, L"pictureOffsetY", st.pictureOffsetY);
            st.shapeColor = Str(j, L"shapeColor", st.shapeColor);
            st.shapeW = Num(j, L"shapeW", st.shapeW);
            st.shapeH = Num(j, L"shapeH", st.shapeH);
            st.shapeOffsetX = Num(j, L"shapeOffsetX", st.shapeOffsetX);
            st.shapeOffsetY = Num(j, L"shapeOffsetY", st.shapeOffsetY);
            st.shapeOpacity = Num(j, L"shapeOpacity", st.shapeOpacity);
            st.textContent = Str(j, L"textContent", st.textContent);
            st.textFont = Str(j, L"textFont", st.textFont);
            st.textSize = Num(j, L"textSize", st.textSize);
            st.textWeight = Num(j, L"textWeight", st.textWeight);
            st.textColor = Str(j, L"textColor", st.textColor);
            st.textBgColor = Str(j, L"textBgColor", st.textBgColor);
            st.textOffsetX = Num(j, L"textOffsetX", st.textOffsetX);
            st.textOffsetY = Num(j, L"textOffsetY", st.textOffsetY);
            st.textOpacity = Num(j, L"textOpacity", st.textOpacity);
        }
    }
    ReadFilterRules(o, L"blacklistRules", s.blacklistRules);
    ReadFilterRules(o, L"whitelistRules", s.whitelistRules);

    if (o.HasKey(L"windowOffsets") && o.GetNamedValue(L"windowOffsets").ValueType() == json::JsonValueType::Array) {
        s.windowOffsets.clear();
        for (const auto& v : o.GetNamedArray(L"windowOffsets")) {
            if (v.ValueType() != json::JsonValueType::Object)
                continue;
            auto e = v.GetObject();
            ImeWindowOffsetRule w;
            w.process = Trim(Str(e, L"process"));
            w.condition = Str(e, L"condition");
            w.windowClass = Trim(Str(e, L"windowClass"));
            w.controlClass = Trim(Str(e, L"controlClass"));
            w.title = Trim(Str(e, L"title"));
            w.monitorIndex = Num(e, L"monitorIndex", 0);
            w.offsetX = Num(e, L"offsetX", 0);
            w.offsetY = Num(e, L"offsetY", 0);
            if (!w.process.empty())
                s.windowOffsets.push_back(std::move(w));
        }
    }
    if (o.HasKey(L"screenOffsets") && o.GetNamedValue(L"screenOffsets").ValueType() == json::JsonValueType::Array) {
        s.screenOffsets.clear();
        for (const auto& v : o.GetNamedArray(L"screenOffsets")) {
            if (v.ValueType() != json::JsonValueType::Object)
                continue;
            auto e = v.GetObject();
            ImeMonitorOffset m;
            m.monitorIndex = Num(e, L"monitorIndex", 1);
            m.offsetX = Num(e, L"offsetX", 0);
            m.offsetY = Num(e, L"offsetY", 0);
            s.screenOffsets.push_back(m);
        }
    }
    if (o.HasKey(L"captureRules") && o.GetNamedValue(L"captureRules").ValueType() == json::JsonValueType::Array) {
        s.captureRules.clear();
        for (const auto& v : o.GetNamedArray(L"captureRules")) {
            if (v.ValueType() != json::JsonValueType::Object)
                continue;
            auto e = v.GetObject();
            ImeCaretCaptureRule c;
            c.process = Trim(Str(e, L"process"));
            c.chain = Trim(Str(e, L"chain", L"GUI>UIA>MSAA"));
            c.chainOffsets = Trim(Str(e, L"chainOffsets"));
            if (!c.process.empty())
                s.captureRules.push_back(std::move(c));
        }
    }
}

bool HasCursorFiles(const fs::path& dir)
{
    std::error_code ec;
    if (!fs::is_directory(dir, ec))
        return false;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        if (!entry.is_regular_file(ec))
            continue;
        std::wstring ext = FoldCase(entry.path().extension().wstring());
        if (ext == L".cur" || ext == L".ani")
            return true;
    }
    return false;
}

bool IsImageFile(const fs::path& p)
{
    std::wstring ext = FoldCase(p.extension().wstring());
    return ext == L".png" || ext == L".ico" || ext == L".bmp" || ext == L".jpg" || ext == L".jpeg";
}

void ClampSymbolConfig(ImeSymbolConfig& s, bool isCursor)
{
    s.type = std::clamp(s.type, 0, 4);
    if (s.originY != L"above")
        s.originY = L"below";
    s.hideDelayMs = std::clamp(s.hideDelayMs, 0, 30000);
    s.cornerPreference = std::clamp(s.cornerPreference, 0, 3);
    s.edgeStyle = std::clamp(s.edgeStyle, 0, 3);
    if (s.showMode != L"whitelist")
        s.showMode = L"blacklist";
    if (isCursor)
        s.jabEnabled = false;
    for (auto& st : s.stateStyles) {
        st.pictureW = std::clamp(st.pictureW, 8, 128);
        st.pictureH = std::clamp(st.pictureH, 8, 128);
        st.pictureOffsetX = std::clamp(st.pictureOffsetX, -400, 400);
        st.pictureOffsetY = std::clamp(st.pictureOffsetY, -400, 400);
        st.shapeW = std::clamp(st.shapeW, 4, 128);
        st.shapeH = std::clamp(st.shapeH, 4, 128);
        st.shapeOffsetX = std::clamp(st.shapeOffsetX, -400, 400);
        st.shapeOffsetY = std::clamp(st.shapeOffsetY, -400, 400);
        st.shapeOpacity = std::clamp(st.shapeOpacity, 16, 255);
        if (st.textFont.empty())
            st.textFont = L"Microsoft YaHei";
        st.textSize = std::clamp(st.textSize, 8, 72);
        st.textWeight = std::clamp(((st.textWeight + 50) / 100) * 100, 100, 900);
        st.textOffsetX = std::clamp(st.textOffsetX, -400, 400);
        st.textOffsetY = std::clamp(st.textOffsetY, -400, 400);
        st.textOpacity = std::clamp(st.textOpacity, 16, 255);
    }
}

} // namespace

ImeAssistantConfig DefaultImeAssistantConfig()
{
    ImeAssistantConfig cfg;
    struct StateDefaults {
        const wchar_t* hex;
        const wchar_t* colorName;
        const wchar_t* shortGlyph;
        const wchar_t* overlayLabel;
        const wchar_t* cursorPack;
    };
    const StateDefaults kDefaults[6] = {
        {L"0xFF0000", L"red", L"中", L"中文状态", L"death-stranding"},
        {L"0x0000FF", L"blue", L"英", L"英文状态", L"paper-plane"},
        {L"0x008000", L"green", L"大", L"大写锁定", L"neon-blue"},
        {L"0x0000FF", L"blue", L"US", L"英文键盘", L"paper-plane"},
        {L"0xCCCC00", L"yellow", L"日", L"日文状态", L"default-yellow"},
        {L"0x800080", L"purple", L"韩", L"韩文状态", L"default-purple"},
    };
    cfg.detection.exportStatePath = DefaultImeExportStatePath();

    for (int i = 0; i < 6; ++i) {
        const auto& d = kDefaults[i];
        cfg.cursorTheme.packs[i] = d.cursorPack;

        auto& cs = cfg.caretSymbol.stateStyles[i];
        cs.picturePath = std::wstring(L"default-triangle-") + d.colorName + L".png";
        cs.pictureW = 15;
        cs.pictureH = 15;
        cs.pictureOffsetX = -25;
        cs.pictureOffsetY = 0;
        cs.shapeColor = d.hex;
        cs.shapeW = 9;
        cs.shapeH = 9;
        cs.shapeOffsetX = 0;
        cs.shapeOffsetY = 10;
        cs.textContent = d.shortGlyph;
        cs.textBgColor = d.hex;
        cs.textOffsetX = 0;
        cs.textOffsetY = 10;

        auto& ms = cfg.cursorSymbol.stateStyles[i];
        ms = cs;
        ms.pictureOffsetX = 0;
        ms.pictureOffsetY = 26;
        ms.shapeOffsetX = 0;
        ms.shapeOffsetY = 26;
        ms.textOffsetX = 0;
        ms.textOffsetY = 26;

        auto& ov = cfg.overlay.stateStyles[i];
        ov.text = d.overlayLabel;
        ov.bgColor = d.hex;
        ov.textColor = L"0xFFFFFF";

        auto& bd = cfg.border.stateStyles[i];
        bd.color = d.hex;
        bd.width = 3;
    }
    return cfg;
}

void ClampImeAssistantConfig(ImeAssistantConfig& cfg)
{
    if (cfg.detection.mode != L"custom")
        cfg.detection.mode = L"general";
    if (cfg.detection.baseState != L"CN")
        cfg.detection.baseState = L"EN";
    cfg.detection.timeoutMs = std::clamp(cfg.detection.timeoutMs, 30, 2000);
    if (cfg.detection.defaultSwitchMethod != L"LShift" && cfg.detection.defaultSwitchMethod != L"RShift" &&
        cfg.detection.defaultSwitchMethod != L"CtrlSpace") {
        cfg.detection.defaultSwitchMethod = L"IME";
    }
    if (cfg.detection.exportStatePath.empty())
        cfg.detection.exportStatePath = DefaultImeExportStatePath();

    ClampSymbolConfig(cfg.caretSymbol, false);
    ClampSymbolConfig(cfg.cursorSymbol, true);

    cfg.overlay.cornerPreference = std::clamp(cfg.overlay.cornerPreference, 0, 3);
    cfg.overlay.edgeStyle = std::clamp(cfg.overlay.edgeStyle, 0, 3);
    cfg.overlay.animation = std::clamp(cfg.overlay.animation, 0, 2);
    cfg.overlay.hideDelayMs = std::clamp(cfg.overlay.hideDelayMs, 0, 30000);
    if (cfg.overlay.showMode != L"whitelist")
        cfg.overlay.showMode = L"blacklist";
    for (auto& st : cfg.overlay.stateStyles) {
        if (st.font.empty())
            st.font = L"Microsoft YaHei";
        st.size = std::clamp(st.size, 8, 72);
        st.weight = std::clamp(((st.weight + 50) / 100) * 100, 100, 900);
        st.opacity = std::clamp(st.opacity, 16, 255);
        st.offsetX = std::clamp(st.offsetX, -2000, 2000);
        st.offsetY = std::clamp(st.offsetY, -2000, 2000);
        if (st.basePosition.empty())
            st.basePosition = L"center";
    }

    cfg.border.hideDelayMs = std::clamp(cfg.border.hideDelayMs, 0, 30000);
    if (cfg.border.showMode != L"whitelist")
        cfg.border.showMode = L"blacklist";
    cfg.border.pinnedWidth = std::clamp(cfg.border.pinnedWidth, 1, 24);
    for (auto& st : cfg.border.stateStyles)
        st.width = std::clamp(st.width, 1, 24);
}

std::wstring ImeAssistantConfigPath() { return DataDirectory() + L"\\ime_assistant.json"; }
std::wstring ImeStatsPath() { return DataDirectory() + L"\\ime_stats.json"; }
std::wstring UserImeCursorsDir() { return DataDirectory() + L"\\ime\\cursors"; }
std::wstring UserImeSymbolsDir() { return DataDirectory() + L"\\ime\\symbols"; }

std::wstring BundledImeCursorsDir()
{
    const fs::path exeDir = fs::path(ModulePath()).parent_path();
    const fs::path packaged = exeDir / L"Assets" / L"ime" / L"cursors";
    std::error_code ec;
    if (fs::is_directory(packaged, ec))
        return packaged.wstring();
    const fs::path devFallback = exeDir.parent_path().parent_path().parent_path() / L"assets" / L"ime" / L"cursors";
    return fs::is_directory(devFallback, ec) ? devFallback.wstring() : packaged.wstring();
}

std::wstring BundledImeSymbolsDir()
{
    const fs::path exeDir = fs::path(ModulePath()).parent_path();
    const fs::path packaged = exeDir / L"Assets" / L"ime" / L"symbols";
    std::error_code ec;
    if (fs::is_directory(packaged, ec))
        return packaged.wstring();
    const fs::path devFallback = exeDir.parent_path().parent_path().parent_path() / L"assets" / L"ime" / L"symbols";
    return fs::is_directory(devFallback, ec) ? devFallback.wstring() : packaged.wstring();
}

std::wstring DefaultImeExportStatePath()
{
    wchar_t temp[MAX_PATH]{};
    const DWORD len = GetTempPathW(MAX_PATH, temp);
    if (len > 0 && len < MAX_PATH)
        return std::wstring(temp, len) + L"abgox.InputTip.State";
    return DataDirectory() + L"\\ime.state";
}

ImeAssistantConfig LoadImeAssistantConfig()
{
    ImeAssistantConfig cfg = DefaultImeAssistantConfig();
    const std::wstring text = ReadTextFile(ImeAssistantConfigPath());
    if (!text.empty()) {
        ImeAssistantConfig parsed;
        if (ImeAssistantConfigFromJson(text, parsed))
            cfg = std::move(parsed);
    }
    ClampImeAssistantConfig(cfg);
    return cfg;
}

bool SaveImeAssistantConfig(const ImeAssistantConfig& cfg)
{
    ImeAssistantConfig normalized = cfg;
    ClampImeAssistantConfig(normalized);
    return WriteTextFile(ImeAssistantConfigPath(), ImeAssistantConfigToJson(normalized));
}

std::wstring ImeAssistantConfigToJson(const ImeAssistantConfig& cfg)
{
    json::JsonObject root;
    SetNum(root, L"version", cfg.version);
    SetBool(root, L"windowRulesEnabled", cfg.windowRulesEnabled);
    SetBool(root, L"hotkeyRulesEnabled", cfg.hotkeyRulesEnabled);
    SetBool(root, L"keyStatsEnabled", cfg.keyStatsEnabled);

    json::JsonObject det;
    SetStr(det, L"mode", cfg.detection.mode);
    SetStr(det, L"baseState", cfg.detection.baseState);
    SetNum(det, L"timeoutMs", cfg.detection.timeoutMs);
    SetBool(det, L"keepCapsLockWhenStateSwitch", cfg.detection.keepCapsLockWhenStateSwitch);
    SetBool(det, L"keepCapsLockWhenKeyboardSwitch", cfg.detection.keepCapsLockWhenKeyboardSwitch);
    SetStr(det, L"defaultSwitchMethod", cfg.detection.defaultSwitchMethod);
    SetBool(det, L"exportStateEnabled", cfg.detection.exportStateEnabled);
    SetStr(det, L"exportStatePath", cfg.detection.exportStatePath);
    SetBool(det, L"debugStateCodeEnabled", cfg.detection.debugStateCodeEnabled);
    SetBool(det, L"debugCaptureModeEnabled", cfg.detection.debugCaptureModeEnabled);
    SetBool(det, L"paused", cfg.detection.paused);
    json::JsonArray cust;
    for (const auto& r : cfg.detection.customRules) {
        json::JsonObject item;
        SetStr(item, L"openRule", r.openRule);
        SetStr(item, L"convRule", r.convRule);
        SetStr(item, L"state", r.state);
        cust.Append(item);
    }
    det.SetNamedValue(L"customRules", cust);
    root.SetNamedValue(L"detection", det);

    json::JsonObject cur;
    SetBool(cur, L"enabled", cfg.cursorTheme.enabled);
    SetBool(cur, L"onlyIBeam", cfg.cursorTheme.onlyIBeam);
    json::JsonObject curPacks;
    for (int i = 0; i < 6; ++i)
        SetStr(curPacks, kImeStateKeys[i], cfg.cursorTheme.packs[i]);
    cur.SetNamedValue(L"packs", curPacks);
    root.SetNamedValue(L"cursorTheme", cur);

    root.SetNamedValue(L"caretSymbol", WriteSymbolConfig(cfg.caretSymbol));
    root.SetNamedValue(L"cursorSymbol", WriteSymbolConfig(cfg.cursorSymbol));

    json::JsonObject ov;
    SetBool(ov, L"enabled", cfg.overlay.enabled);
    SetBool(ov, L"liquidGlass", cfg.overlay.liquidGlass);
    SetBool(ov, L"onlyFocusScreen", cfg.overlay.onlyFocusScreen);
    SetNum(ov, L"cornerPreference", cfg.overlay.cornerPreference);
    SetNum(ov, L"edgeStyle", cfg.overlay.edgeStyle);
    SetNum(ov, L"animation", cfg.overlay.animation);
    SetNum(ov, L"hideDelayMs", cfg.overlay.hideDelayMs);
    SetBool(ov, L"reshowOnProcess", cfg.overlay.reshowOnProcess);
    SetBool(ov, L"reshowOnTitle", cfg.overlay.reshowOnTitle);
    SetBool(ov, L"reshowOnClass", cfg.overlay.reshowOnClass);
    SetBool(ov, L"showOnNormal", cfg.overlay.showOnNormal);
    SetBool(ov, L"showOnMaximized", cfg.overlay.showOnMaximized);
    SetBool(ov, L"showOnFullscreen", cfg.overlay.showOnFullscreen);
    SetStr(ov, L"showMode", cfg.overlay.showMode);
    json::JsonObject ovStyles;
    for (int i = 0; i < 6; ++i) {
        const auto& st = cfg.overlay.stateStyles[i];
        json::JsonObject j;
        SetStr(j, L"text", st.text);
        SetStr(j, L"font", st.font);
        SetNum(j, L"size", st.size);
        SetNum(j, L"weight", st.weight);
        SetStr(j, L"textColor", st.textColor);
        SetStr(j, L"bgColor", st.bgColor);
        SetNum(j, L"opacity", st.opacity);
        SetStr(j, L"basePosition", st.basePosition);
        SetNum(j, L"offsetX", st.offsetX);
        SetNum(j, L"offsetY", st.offsetY);
        ovStyles.SetNamedValue(kImeStateKeys[i], j);
    }
    ov.SetNamedValue(L"stateStyles", ovStyles);
    ov.SetNamedValue(L"blacklistRules", WriteFilterRules(cfg.overlay.blacklistRules));
    ov.SetNamedValue(L"whitelistRules", WriteFilterRules(cfg.overlay.whitelistRules));
    root.SetNamedValue(L"overlay", ov);

    json::JsonObject bd;
    SetBool(bd, L"enabled", cfg.border.enabled);
    SetNum(bd, L"hideDelayMs", cfg.border.hideDelayMs);
    SetBool(bd, L"reshowOnProcess", cfg.border.reshowOnProcess);
    SetBool(bd, L"reshowOnTitle", cfg.border.reshowOnTitle);
    SetBool(bd, L"reshowOnClass", cfg.border.reshowOnClass);
    SetBool(bd, L"showOnNormal", cfg.border.showOnNormal);
    SetBool(bd, L"showOnMaximized", cfg.border.showOnMaximized);
    SetBool(bd, L"showOnFullscreen", cfg.border.showOnFullscreen);
    SetBool(bd, L"maxTop", cfg.border.maxTop);
    SetBool(bd, L"maxBottom", cfg.border.maxBottom);
    SetBool(bd, L"maxLeft", cfg.border.maxLeft);
    SetBool(bd, L"maxRight", cfg.border.maxRight);
    SetBool(bd, L"fullTop", cfg.border.fullTop);
    SetBool(bd, L"fullBottom", cfg.border.fullBottom);
    SetBool(bd, L"fullLeft", cfg.border.fullLeft);
    SetBool(bd, L"fullRight", cfg.border.fullRight);
    SetStr(bd, L"showMode", cfg.border.showMode);
    SetStr(bd, L"pinnedColor", cfg.border.pinnedColor);
    SetNum(bd, L"pinnedWidth", cfg.border.pinnedWidth);
    json::JsonObject bdStyles;
    for (int i = 0; i < 6; ++i) {
        json::JsonObject j;
        SetStr(j, L"color", cfg.border.stateStyles[i].color);
        SetNum(j, L"width", cfg.border.stateStyles[i].width);
        bdStyles.SetNamedValue(kImeStateKeys[i], j);
    }
    bd.SetNamedValue(L"stateStyles", bdStyles);
    bd.SetNamedValue(L"blacklistRules", WriteFilterRules(cfg.border.blacklistRules));
    bd.SetNamedValue(L"whitelistRules", WriteFilterRules(cfg.border.whitelistRules));
    root.SetNamedValue(L"border", bd);

    json::JsonArray wr;
    for (const auto& r : cfg.windowRules) {
        json::JsonObject j;
        SetStr(j, L"id", r.id);
        SetBool(j, L"enabled", r.enabled);
        SetStr(j, L"process", r.process);
        SetStr(j, L"condition", r.condition);
        SetStr(j, L"windowClass", r.windowClass);
        SetStr(j, L"controlClass", r.controlClass);
        SetStr(j, L"title", r.title);
        SetStr(j, L"trigger", r.trigger);
        SetNum(j, L"idleTimerMs", r.idleTimerMs);
        SetStr(j, L"textMonitorRegex", r.textMonitorRegex);
        SetStr(j, L"hotkeyMonitorSeq", r.hotkeyMonitorSeq);
        SetNum(j, L"priority", r.priority);
        wr.Append(j);
    }
    root.SetNamedValue(L"windowRules", wr);

    json::JsonArray hr;
    for (const auto& r : cfg.hotkeyRules) {
        json::JsonObject j;
        SetStr(j, L"id", r.id);
        SetBool(j, L"enabled", r.enabled);
        SetStr(j, L"hotkey", r.hotkey);
        SetStr(j, L"trigger", r.trigger);
        SetStr(j, L"process", r.process);
        SetStr(j, L"condition", r.condition);
        SetStr(j, L"windowClass", r.windowClass);
        SetStr(j, L"controlClass", r.controlClass);
        SetStr(j, L"title", r.title);
        hr.Append(j);
    }
    root.SetNamedValue(L"hotkeyRules", hr);

    return std::wstring(root.Stringify());
}

bool ImeAssistantConfigFromJson(const std::wstring& text, ImeAssistantConfig& out)
{
    json::JsonObject root{nullptr};
    if (!json::JsonObject::TryParse(text, root))
        return false;

    ImeAssistantConfig cfg = DefaultImeAssistantConfig();
    cfg.version = Num(root, L"version", cfg.version);
    cfg.windowRulesEnabled = Flag(root, L"windowRulesEnabled", cfg.windowRulesEnabled);
    cfg.hotkeyRulesEnabled = Flag(root, L"hotkeyRulesEnabled", cfg.hotkeyRulesEnabled);
    cfg.keyStatsEnabled = Flag(root, L"keyStatsEnabled", cfg.keyStatsEnabled);

    if (root.HasKey(L"detection") && root.GetNamedValue(L"detection").ValueType() == json::JsonValueType::Object) {
        auto det = root.GetNamedObject(L"detection");
        cfg.detection.mode = Str(det, L"mode", cfg.detection.mode);
        cfg.detection.baseState = Str(det, L"baseState", cfg.detection.baseState);
        cfg.detection.timeoutMs = Num(det, L"timeoutMs", cfg.detection.timeoutMs);
        cfg.detection.keepCapsLockWhenStateSwitch = Flag(det, L"keepCapsLockWhenStateSwitch", cfg.detection.keepCapsLockWhenStateSwitch);
        cfg.detection.keepCapsLockWhenKeyboardSwitch = Flag(det, L"keepCapsLockWhenKeyboardSwitch", cfg.detection.keepCapsLockWhenKeyboardSwitch);
        cfg.detection.defaultSwitchMethod = Str(det, L"defaultSwitchMethod", cfg.detection.defaultSwitchMethod);
        cfg.detection.exportStateEnabled = Flag(det, L"exportStateEnabled", cfg.detection.exportStateEnabled);
        cfg.detection.exportStatePath = Str(det, L"exportStatePath", cfg.detection.exportStatePath);
        cfg.detection.debugStateCodeEnabled = Flag(det, L"debugStateCodeEnabled", cfg.detection.debugStateCodeEnabled);
        cfg.detection.debugCaptureModeEnabled = Flag(det, L"debugCaptureModeEnabled", cfg.detection.debugCaptureModeEnabled);
        cfg.detection.paused = Flag(det, L"paused", cfg.detection.paused);
        if (det.HasKey(L"customRules") && det.GetNamedValue(L"customRules").ValueType() == json::JsonValueType::Array) {
            cfg.detection.customRules.clear();
            for (const auto& v : det.GetNamedArray(L"customRules")) {
                if (v.ValueType() != json::JsonValueType::Object)
                    continue;
                auto e = v.GetObject();
                ImeCustomDetectionRule r;
                r.openRule = Trim(Str(e, L"openRule"));
                r.convRule = Trim(Str(e, L"convRule"));
                r.state = Str(e, L"state", L"CN");
                cfg.detection.customRules.push_back(std::move(r));
            }
        }
    }

    if (root.HasKey(L"cursorTheme") && root.GetNamedValue(L"cursorTheme").ValueType() == json::JsonValueType::Object) {
        auto cur = root.GetNamedObject(L"cursorTheme");
        cfg.cursorTheme.enabled = Flag(cur, L"enabled", cfg.cursorTheme.enabled);
        cfg.cursorTheme.onlyIBeam = Flag(cur, L"onlyIBeam", cfg.cursorTheme.onlyIBeam);
        if (cur.HasKey(L"packs") && cur.GetNamedValue(L"packs").ValueType() == json::JsonValueType::Object) {
            auto p = cur.GetNamedObject(L"packs");
            for (int i = 0; i < 6; ++i)
                cfg.cursorTheme.packs[i] = Str(p, kImeStateKeys[i], cfg.cursorTheme.packs[i]);
        }
    }

    if (root.HasKey(L"caretSymbol") && root.GetNamedValue(L"caretSymbol").ValueType() == json::JsonValueType::Object)
        ReadSymbolConfig(root.GetNamedObject(L"caretSymbol"), cfg.caretSymbol);
    if (root.HasKey(L"cursorSymbol") && root.GetNamedValue(L"cursorSymbol").ValueType() == json::JsonValueType::Object)
        ReadSymbolConfig(root.GetNamedObject(L"cursorSymbol"), cfg.cursorSymbol);

    if (root.HasKey(L"overlay") && root.GetNamedValue(L"overlay").ValueType() == json::JsonValueType::Object) {
        auto ov = root.GetNamedObject(L"overlay");
        cfg.overlay.enabled = Flag(ov, L"enabled", cfg.overlay.enabled);
        cfg.overlay.liquidGlass = Flag(ov, L"liquidGlass", cfg.overlay.liquidGlass);
        cfg.overlay.onlyFocusScreen = Flag(ov, L"onlyFocusScreen", cfg.overlay.onlyFocusScreen);
        cfg.overlay.cornerPreference = Num(ov, L"cornerPreference", cfg.overlay.cornerPreference);
        cfg.overlay.edgeStyle = Num(ov, L"edgeStyle", cfg.overlay.edgeStyle);
        cfg.overlay.animation = Num(ov, L"animation", cfg.overlay.animation);
        cfg.overlay.hideDelayMs = Num(ov, L"hideDelayMs", cfg.overlay.hideDelayMs);
        cfg.overlay.reshowOnProcess = Flag(ov, L"reshowOnProcess", cfg.overlay.reshowOnProcess);
        cfg.overlay.reshowOnTitle = Flag(ov, L"reshowOnTitle", cfg.overlay.reshowOnTitle);
        cfg.overlay.reshowOnClass = Flag(ov, L"reshowOnClass", cfg.overlay.reshowOnClass);
        cfg.overlay.showOnNormal = Flag(ov, L"showOnNormal", cfg.overlay.showOnNormal);
        cfg.overlay.showOnMaximized = Flag(ov, L"showOnMaximized", cfg.overlay.showOnMaximized);
        cfg.overlay.showOnFullscreen = Flag(ov, L"showOnFullscreen", cfg.overlay.showOnFullscreen);
        cfg.overlay.showMode = Str(ov, L"showMode", cfg.overlay.showMode);
        if (ov.HasKey(L"stateStyles") && ov.GetNamedValue(L"stateStyles").ValueType() == json::JsonValueType::Object) {
            auto styles = ov.GetNamedObject(L"stateStyles");
            for (int i = 0; i < 6; ++i) {
                if (!styles.HasKey(kImeStateKeys[i]) || styles.GetNamedValue(kImeStateKeys[i]).ValueType() != json::JsonValueType::Object)
                    continue;
                auto j = styles.GetNamedObject(kImeStateKeys[i]);
                auto& st = cfg.overlay.stateStyles[i];
                st.text = Str(j, L"text", st.text);
                st.font = Str(j, L"font", st.font);
                st.size = Num(j, L"size", st.size);
                st.weight = Num(j, L"weight", st.weight);
                st.textColor = Str(j, L"textColor", st.textColor);
                st.bgColor = Str(j, L"bgColor", st.bgColor);
                st.opacity = Num(j, L"opacity", st.opacity);
                st.basePosition = Str(j, L"basePosition", st.basePosition);
                st.offsetX = Num(j, L"offsetX", st.offsetX);
                st.offsetY = Num(j, L"offsetY", st.offsetY);
            }
        }
        ReadFilterRules(ov, L"blacklistRules", cfg.overlay.blacklistRules);
        ReadFilterRules(ov, L"whitelistRules", cfg.overlay.whitelistRules);
    }

    if (root.HasKey(L"border") && root.GetNamedValue(L"border").ValueType() == json::JsonValueType::Object) {
        auto bd = root.GetNamedObject(L"border");
        cfg.border.enabled = Flag(bd, L"enabled", cfg.border.enabled);
        cfg.border.hideDelayMs = Num(bd, L"hideDelayMs", cfg.border.hideDelayMs);
        cfg.border.reshowOnProcess = Flag(bd, L"reshowOnProcess", cfg.border.reshowOnProcess);
        cfg.border.reshowOnTitle = Flag(bd, L"reshowOnTitle", cfg.border.reshowOnTitle);
        cfg.border.reshowOnClass = Flag(bd, L"reshowOnClass", cfg.border.reshowOnClass);
        cfg.border.showOnNormal = Flag(bd, L"showOnNormal", cfg.border.showOnNormal);
        cfg.border.showOnMaximized = Flag(bd, L"showOnMaximized", cfg.border.showOnMaximized);
        cfg.border.showOnFullscreen = Flag(bd, L"showOnFullscreen", cfg.border.showOnFullscreen);
        cfg.border.maxTop = Flag(bd, L"maxTop", cfg.border.maxTop);
        cfg.border.maxBottom = Flag(bd, L"maxBottom", cfg.border.maxBottom);
        cfg.border.maxLeft = Flag(bd, L"maxLeft", cfg.border.maxLeft);
        cfg.border.maxRight = Flag(bd, L"maxRight", cfg.border.maxRight);
        cfg.border.fullTop = Flag(bd, L"fullTop", cfg.border.fullTop);
        cfg.border.fullBottom = Flag(bd, L"fullBottom", cfg.border.fullBottom);
        cfg.border.fullLeft = Flag(bd, L"fullLeft", cfg.border.fullLeft);
        cfg.border.fullRight = Flag(bd, L"fullRight", cfg.border.fullRight);
        cfg.border.showMode = Str(bd, L"showMode", cfg.border.showMode);
        cfg.border.pinnedColor = Str(bd, L"pinnedColor", cfg.border.pinnedColor);
        cfg.border.pinnedWidth = Num(bd, L"pinnedWidth", cfg.border.pinnedWidth);
        if (bd.HasKey(L"stateStyles") && bd.GetNamedValue(L"stateStyles").ValueType() == json::JsonValueType::Object) {
            auto styles = bd.GetNamedObject(L"stateStyles");
            for (int i = 0; i < 6; ++i) {
                if (!styles.HasKey(kImeStateKeys[i]) || styles.GetNamedValue(kImeStateKeys[i]).ValueType() != json::JsonValueType::Object)
                    continue;
                auto j = styles.GetNamedObject(kImeStateKeys[i]);
                cfg.border.stateStyles[i].color = Str(j, L"color", cfg.border.stateStyles[i].color);
                cfg.border.stateStyles[i].width = Num(j, L"width", cfg.border.stateStyles[i].width);
            }
        }
        ReadFilterRules(bd, L"blacklistRules", cfg.border.blacklistRules);
        ReadFilterRules(bd, L"whitelistRules", cfg.border.whitelistRules);
    }

    if (root.HasKey(L"windowRules") && root.GetNamedValue(L"windowRules").ValueType() == json::JsonValueType::Array) {
        cfg.windowRules.clear();
        for (const auto& v : root.GetNamedArray(L"windowRules")) {
            if (v.ValueType() != json::JsonValueType::Object)
                continue;
            auto e = v.GetObject();
            ImeWindowRule r;
            r.id = Str(e, L"id");
            r.enabled = Flag(e, L"enabled", true);
            r.process = Trim(Str(e, L"process"));
            r.condition = Str(e, L"condition");
            r.windowClass = Trim(Str(e, L"windowClass"));
            r.controlClass = Trim(Str(e, L"controlClass"));
            r.title = Trim(Str(e, L"title"));
            r.trigger = Str(e, L"trigger");
            r.idleTimerMs = Num(e, L"idleTimerMs", 0);
            r.textMonitorRegex = Str(e, L"textMonitorRegex");
            r.hotkeyMonitorSeq = Trim(Str(e, L"hotkeyMonitorSeq"));
            r.priority = Num(e, L"priority", 0);
            if (!r.process.empty() && !r.trigger.empty())
                cfg.windowRules.push_back(std::move(r));
        }
    }

    if (root.HasKey(L"hotkeyRules") && root.GetNamedValue(L"hotkeyRules").ValueType() == json::JsonValueType::Array) {
        cfg.hotkeyRules.clear();
        for (const auto& v : root.GetNamedArray(L"hotkeyRules")) {
            if (v.ValueType() != json::JsonValueType::Object)
                continue;
            auto e = v.GetObject();
            ImeHotkeyRule r;
            r.id = Str(e, L"id");
            r.enabled = Flag(e, L"enabled", true);
            r.hotkey = Trim(Str(e, L"hotkey"));
            r.trigger = Str(e, L"trigger");
            r.process = Trim(Str(e, L"process"));
            r.condition = Str(e, L"condition");
            r.windowClass = Trim(Str(e, L"windowClass"));
            r.controlClass = Trim(Str(e, L"controlClass"));
            r.title = Trim(Str(e, L"title"));
            if (!r.hotkey.empty() && !r.trigger.empty())
                cfg.hotkeyRules.push_back(std::move(r));
        }
    }

    ClampImeAssistantConfig(cfg);
    out = std::move(cfg);
    return true;
}

std::vector<std::wstring> ListCursorPacks()
{
    std::set<std::wstring> names;
    auto scan = [&](const std::wstring& rootDir) {
        std::error_code ec;
        if (!fs::is_directory(rootDir, ec))
            return;
        for (const auto& entry : fs::directory_iterator(rootDir, ec)) {
            if (entry.is_directory(ec) && HasCursorFiles(entry.path()))
                names.insert(entry.path().filename().wstring());
        }
    };
    scan(BundledImeCursorsDir());
    scan(UserImeCursorsDir());
    return {names.begin(), names.end()};
}

std::vector<std::wstring> ListSymbolImages()
{
    std::set<std::wstring> names;
    auto scan = [&](const std::wstring& rootDir) {
        std::error_code ec;
        if (!fs::is_directory(rootDir, ec))
            return;
        for (const auto& entry : fs::directory_iterator(rootDir, ec)) {
            if (entry.is_regular_file(ec) && IsImageFile(entry.path()))
                names.insert(entry.path().filename().wstring());
        }
    };
    scan(BundledImeSymbolsDir());
    scan(UserImeSymbolsDir());
    return {names.begin(), names.end()};
}

std::wstring ResolveCursorPackDir(const std::wstring& packName)
{
    if (packName.empty() || packName.find(L"..") != std::wstring::npos)
        return {};
    std::error_code ec;
    const fs::path pDirect(packName);
    if (pDirect.is_absolute() && HasCursorFiles(pDirect))
        return pDirect.wstring();

    const fs::path userDir = fs::path(UserImeCursorsDir()) / packName;
    if (HasCursorFiles(userDir))
        return userDir.wstring();
    const fs::path bundledDir = fs::path(BundledImeCursorsDir()) / packName;
    if (HasCursorFiles(bundledDir))
        return bundledDir.wstring();
    return {};
}

std::wstring ResolveSymbolImagePath(const std::wstring& imageName)
{
    if (imageName.empty() || imageName.find(L"..") != std::wstring::npos)
        return {};
    std::error_code ec;
    const fs::path pDirect(imageName);
    if (pDirect.is_absolute() && fs::is_regular_file(pDirect, ec))
        return pDirect.wstring();

    const fs::path userFile = fs::path(UserImeSymbolsDir()) / imageName;
    if (fs::is_regular_file(userFile, ec))
        return userFile.wstring();
    const fs::path bundledFile = fs::path(BundledImeSymbolsDir()) / imageName;
    if (fs::is_regular_file(bundledFile, ec))
        return bundledFile.wstring();
    return {};
}

bool ParseHexRgb(std::wstring_view text, COLORREF& outRgb)
{
    std::wstring t = Trim(text);
    if (t.empty())
        return false;
    if (t.size() >= 2 && (t[0] == L'0') && (t[1] == L'x' || t[1] == L'X'))
        t = t.substr(2);
    else if (t[0] == L'#')
        t = t.substr(1);
    if (t.size() != 6)
        return false;
    uint32_t rgb = 0;
    for (wchar_t ch : t) {
        rgb <<= 4;
        if (ch >= L'0' && ch <= L'9')
            rgb |= uint32_t(ch - L'0');
        else if (ch >= L'a' && ch <= L'f')
            rgb |= uint32_t(ch - L'a' + 10);
        else if (ch >= L'A' && ch <= L'F')
            rgb |= uint32_t(ch - L'A' + 10);
        else
            return false;
    }
    const BYTE r = BYTE((rgb >> 16) & 0xFF);
    const BYTE g = BYTE((rgb >> 8) & 0xFF);
    const BYTE b = BYTE(rgb & 0xFF);
    outRgb = RGB(r, g, b);
    return true;
}

D2D1_COLOR_F ParseHexColorF(std::wstring_view text, float alpha, D2D1_COLOR_F fallback)
{
    COLORREF rgb = 0;
    if (!ParseHexRgb(text, rgb))
        return fallback;
    return D2D1::ColorF(GetRValue(rgb) / 255.f, GetGValue(rgb) / 255.f, GetBValue(rgb) / 255.f, std::clamp(alpha, 0.f, 1.f));
}

} // namespace atrium
