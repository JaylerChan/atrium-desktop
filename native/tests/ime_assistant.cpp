#include "settings.h"
#include "shell/ime_assistant_config.h"
#include "shell/ime_caret_tracker.h"
#include "shell/ime_cursor_theme.h"
#include "shell/ime_engine.h"
#include "shell/ime_rules.h"
#include "ui/stats_format.h"

#include <gtest/gtest.h>

using namespace atrium;

namespace {

ImeStatus MakeCnStatus(DWORD openRaw, DWORD convRaw, bool caps = false, HWND focus = reinterpret_cast<HWND>(0x1234))
{
    ImeStatus s;
    s.layout = 0x08040804;
    s.ime = true;
    s.open = openRaw != 0;
    s.native = (convRaw & IME_CMODE_NATIVE) != 0;
    s.openStatusRaw = openRaw;
    s.conversionModeRaw = convRaw;
    s.caps = s.upper = caps;
    s.reliable = true;
    s.focusHwnd = focus;
    return s;
}

} // namespace

TEST(ImeAssistantTest, ClassifierBasicLanguagesAndCaps)
{
    ImeClassifier cls;
    ImeDetectionConfig cfg;

    ImeStatus caps = MakeCnStatus(1, 1025, true);
    EXPECT_EQ(cls.Classify(caps, reinterpret_cast<HWND>(1), L"notepad.exe", false, 100, cfg).state, L"Caps");

    ImeStatus us;
    us.layout = 0x04090409;
    EXPECT_EQ(cls.Classify(us, reinterpret_cast<HWND>(1), L"notepad.exe", false, 200, cfg).state, L"US");

    ImeStatus jp;
    jp.layout = 0x04110411;
    jp.ime = true;
    EXPECT_EQ(cls.Classify(jp, reinterpret_cast<HWND>(1), L"notepad.exe", false, 300, cfg).state, L"JP");

    ImeStatus kr;
    kr.layout = 0x04120412;
    kr.ime = true;
    EXPECT_EQ(cls.Classify(kr, reinterpret_cast<HWND>(1), L"notepad.exe", false, 400, cfg).state, L"KR");
}

TEST(ImeAssistantTest, ClassifierGeneralAdaptiveLearning)
{
    ImeClassifier cls;
    ImeDetectionConfig cfg;
    const HWND w1 = reinterpret_cast<HWND>(0x100);

    // Non-explorer window starts with 200ms init pending guard
    auto r0 = cls.Classify(MakeCnStatus(1, 1025, false, w1), w1, L"Code.exe", true, 1000, cfg);
    EXPECT_TRUE(r0.hwndInitPending);

    // After 250ms, settles cleanly into CN baseline
    auto r1 = cls.Classify(MakeCnStatus(1, 1025, false, w1), w1, L"Code.exe", false, 1250, cfg);
    EXPECT_FALSE(r1.hwndInitPending);
    EXPECT_EQ(r1.state, L"CN");

    // Change conversionMode -> 0 held >= 200ms learns strategy=2 and classifies EN
    cls.Classify(MakeCnStatus(1, 0, false, w1), w1, L"Code.exe", false, 1300, cfg);
    auto r2 = cls.Classify(MakeCnStatus(1, 0, false, w1), w1, L"Code.exe", false, 1520, cfg);
    EXPECT_EQ(cls.Strategy(), 2);
    EXPECT_EQ(r2.state, L"EN");
}

TEST(ImeAssistantTest, ClassifierCustomRulesAndMatching)
{
    EXPECT_TRUE(ImeClassifier::MatchRuleValue(3, L"oddNum"));
    EXPECT_FALSE(ImeClassifier::MatchRuleValue(4, L"oddNum"));
    EXPECT_TRUE(ImeClassifier::MatchRuleValue(4, L"evenNum"));
    EXPECT_TRUE(ImeClassifier::MatchRuleValue(1025, L"1/1025"));
    EXPECT_FALSE(ImeClassifier::MatchRuleValue(1024, L"1/1025"));
    EXPECT_TRUE(ImeClassifier::MatchRuleValue(99, L""));

    ImeClassifier cls;
    ImeDetectionConfig cfg;
    cfg.mode = L"custom";
    cfg.baseState = L"EN";
    cfg.customRules = {
        {L"1", L"1025", L"CN"},
        {L"0", L"", L"EN"},
    };
    const HWND w1 = reinterpret_cast<HWND>(0x200);
    EXPECT_EQ(cls.Classify(MakeCnStatus(1, 1025, false, w1), w1, L"Code.exe", true, 100, cfg).state, L"CN");
    EXPECT_EQ(cls.Classify(MakeCnStatus(0, 1025, false, w1), w1, L"Code.exe", false, 200, cfg).state, L"EN");
    EXPECT_EQ(cls.Classify(MakeCnStatus(2, 512, false, w1), w1, L"Code.exe", false, 300, cfg).state, L"EN");
}

TEST(ImeAssistantTest, CursorStemMappingAndColors)
{
    EXPECT_EQ(MapCursorStemToOcrId(L"Arrow"), 32512u);
    EXPECT_EQ(MapCursorStemToOcrId(L"IBEAM"), 32513u);
    EXPECT_EQ(MapCursorStemToOcrId(L"cross"), 32515u);
    EXPECT_EQ(MapCursorStemToOcrId(L"Pen"), 32631u);
    EXPECT_EQ(MapCursorStemToOcrId(L"Wait"), 32514u);
    EXPECT_EQ(MapCursorStemToOcrId(L"AppStarting"), 32650u);
    EXPECT_EQ(MapCursorStemToOcrId(L"unknown_cursor"), 0u);

    COLORREF rgb = 0;
    EXPECT_TRUE(ParseHexRgb(L"0xFF0000", rgb));
    EXPECT_EQ(rgb, RGB(255, 0, 0));
    EXPECT_TRUE(ParseHexRgb(L"#00cc88", rgb));
    EXPECT_EQ(rgb, RGB(0x00, 0xCC, 0x88));
    EXPECT_FALSE(ParseHexRgb(L"invalid", rgb));
}

TEST(ImeAssistantTest, WindowRulesConflictPriorityAndHotkeys)
{
    WindowContext ctx;
    ctx.process = L"Code.exe";
    ctx.windowClass = L"Chrome_WidgetWin_1";
    ctx.controlClass = L"Chrome_RenderWidgetHostHWND";
    ctx.title = L"main.cpp - Visual Studio Code";

    std::vector<ImeWindowRule> rules = {
        {L"1", true, L"Code\\.exe", L"", L"", L"", L"", L"switchStateEN-IME", 0, L"", L"", 0},
        {L"2", true, L"Code\\.exe", L"title", L"", L"", L"Visual Studio Code", L"switchStateCN-IME", 0, L"", L"", 0},
        {L"3", true, L"Code\\.exe", L"", L"", L"", L"", L"setWindowTop", 0, L"", L"", 0},
    };
    const auto fired = EvaluateWindowRuleTriggers(rules, ctx);
    EXPECT_EQ(fired.size(), 2u);
    // Same conflict group "switchState": condition "title" (weight 20) beats process-only (weight 10)
    EXPECT_TRUE(std::find(fired.begin(), fired.end(), L"switchStateCN-IME") != fired.end());
    EXPECT_TRUE(std::find(fired.begin(), fired.end(), L"setWindowTop") != fired.end());

    const auto hkShift = ParseImeHotkeyString(L"LShift Up");
    EXPECT_TRUE(hkShift.valid);
    EXPECT_TRUE(hkShift.soloShiftUp);
    EXPECT_EQ(hkShift.shiftVk, UINT(VK_LSHIFT));

    const auto hkCombo = ParseImeHotkeyString(L"Ctrl+Alt+I");
    EXPECT_TRUE(hkCombo.valid);
    EXPECT_FALSE(hkCombo.soloShiftUp);
    EXPECT_EQ(hkCombo.modifiers, UINT(MOD_CONTROL | MOD_ALT));
    EXPECT_EQ(hkCombo.vk, UINT('I'));
}

TEST(ImeAssistantTest, ConfigJsonRoundTripAndDefaults)
{
    ImeAssistantConfig cfg = DefaultImeAssistantConfig();
    EXPECT_EQ(cfg.cursorTheme.packs[0], L"death-stranding");
    EXPECT_EQ(cfg.cursorTheme.packs[1], L"paper-plane");
    EXPECT_EQ(cfg.cursorTheme.packs[2], L"neon-blue");
    EXPECT_FALSE(cfg.cursorTheme.enabled);

    cfg.caretSymbol.type = 4;
    cfg.caretSymbol.jabEnabled = true;
    cfg.border.enabled = true;
    cfg.overlay.enabled = true;
    cfg.overlay.liquidGlass = true;
    cfg.hotkeyRulesEnabled = true;
    cfg.hotkeyRules.push_back({L"h1", true, L"LShift Up", L"switchStateCN/EN-IME", L"", L"", L"", L"", L""});

    const std::wstring json = ImeAssistantConfigToJson(cfg);
    ImeAssistantConfig parsed;
    ASSERT_TRUE(ImeAssistantConfigFromJson(json, parsed));
    EXPECT_EQ(parsed, cfg);

    ImeAssistantConfig garbage;
    EXPECT_FALSE(ImeAssistantConfigFromJson(L"{not valid json", garbage));
}

TEST(StatsPlacementTest, SettingsRoundTripAndClamp)
{
    Settings base;
    EXPECT_EQ(base.statsPlacement, L"floating");

    Settings menubar = base;
    menubar.statsOverlay = true;
    menubar.statsPlacement = L"menubar";
    const std::wstring json = menubar.ToJson();

    Settings parsed;
    ASSERT_TRUE(Settings::FromJson(json, base, parsed));
    parsed.Clamp();
    EXPECT_TRUE(parsed.statsOverlay);
    EXPECT_EQ(parsed.statsPlacement, L"menubar");

    Settings invalid = base;
    invalid.statsPlacement = L"docked-nowhere";
    invalid.Clamp();
    EXPECT_EQ(invalid.statsPlacement, L"floating");
}

TEST(StatsPlacementTest, FormatMenuBarTelemetryStrings)
{
    TelemetrySnapshot snap;
    snap.cpuPercent = 24;
    snap.memPercent = 42;
    snap.gpuAvailable = true;
    snap.gpuPercent = 68;
    snap.gpuTempC = 61;
    snap.gpuPowerW = 142.0f;
    snap.vramUsedMb = 6144;
    snap.vramTotalMb = 12288;

    std::wstring full, compact;
    FormatStatsMenuBarStrings(snap, 144, true, true, full, compact);
    EXPECT_NE(full.find(L"FPS 144"), std::wstring::npos);
    EXPECT_NE(full.find(L"CPU 24%"), std::wstring::npos);
    EXPECT_NE(full.find(L"142W"), std::wstring::npos);
    EXPECT_NE(full.find(L"6.0G"), std::wstring::npos);
    EXPECT_EQ(compact.find(L"142W"), std::wstring::npos);
    EXPECT_NE(compact.find(L"6.0G"), std::wstring::npos);

    FormatStatsMenuBarStrings(snap, -1, false, false, full, compact);
    EXPECT_NE(full.find(L"FPS --"), std::wstring::npos);
    EXPECT_EQ(full.find(L"6.0G"), std::wstring::npos);

    snap.gpuAvailable = false;
    FormatStatsMenuBarStrings(snap, 60, true, true, full, compact);
    EXPECT_NE(full.find(L"GPU N/A"), std::wstring::npos);
    EXPECT_NE(full.find(L"MEM 42%"), std::wstring::npos);
}
