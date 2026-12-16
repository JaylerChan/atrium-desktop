#include "settings.h"
#include "shell/window_enhance_config.h"

#include <gtest/gtest.h>

#include <cmath>
#include <vector>

using namespace atrium;

namespace {

std::vector<POINT> LinePoints(POINT a, POINT b, int steps = 10)
{
    std::vector<POINT> pts;
    for (int i = 0; i <= steps; ++i) {
        const double t = static_cast<double>(i) / static_cast<double>(steps);
        pts.push_back({a.x + static_cast<LONG>(std::lround((b.x - a.x) * t)),
                       a.y + static_cast<LONG>(std::lround((b.y - a.y) * t))});
    }
    return pts;
}

} // namespace

TEST(WindowEnhanceTest, HotkeyParseFormatAndReject)
{
    const ParsedHotkey h1 = ParseHotkeyString(L"ctrl + alt + h");
    EXPECT_TRUE(h1.valid);
    EXPECT_EQ(h1.modifiers, static_cast<UINT>(MOD_CONTROL | MOD_ALT));
    EXPECT_EQ(h1.vk, static_cast<UINT>('H'));
    EXPECT_EQ(FormatHotkeyString(h1.modifiers, h1.vk), L"Ctrl+Alt+H");

    const ParsedHotkey h2 = ParseHotkeyString(L"Alt+Shift+A");
    EXPECT_TRUE(h2.valid);
    EXPECT_EQ(NormalizeHotkeyString(L" shift + alt + a "), L"Alt+Shift+A");

    const ParsedHotkey fn = ParseHotkeyString(L"F12");
    EXPECT_TRUE(fn.valid);
    EXPECT_EQ(fn.modifiers, 0u);
    EXPECT_EQ(fn.vk, static_cast<UINT>(VK_F12));

    EXPECT_FALSE(ParseHotkeyString(L"").valid);
    EXPECT_FALSE(ParseHotkeyString(L"Ctrl+").valid);
    EXPECT_FALSE(ParseHotkeyString(L"A").valid);
    EXPECT_FALSE(ParseHotkeyString(L"Ctrl+A+B").valid);
}

TEST(WindowEnhanceTest, GesturePatternAndTemplateMatching)
{
    std::vector<POINT> dr = LinePoints({100, 100}, {100, 220});
    auto second = LinePoints({100, 220}, {240, 220});
    dr.insert(dr.end(), second.begin() + 1, second.end());
    EXPECT_EQ(ExtractGestureDirectionPattern(dr), L"DR");

    const auto cfg = DefaultWindowEnhanceConfig();
    std::wstring matchedPat;
    const int idx = MatchGestureBinding(cfg.gestures, dr, matchedPat);
    EXPECT_GE(idx, 0);
    EXPECT_EQ(matchedPat, L"DR");
    EXPECT_EQ(cfg.gestures[static_cast<size_t>(idx)].action, L"window_close");

    // Custom zigzag normalized template test & 64-gesture cap
    std::vector<GestureBinding> full;
    for (int i = 0; i < 70; ++i) {
        GestureBinding g;
        g.id = L"g-" + std::to_wstring(i);
        g.name = g.id;
        g.pattern = L"LR";
        g.action = L"clipboard_open";
        full.push_back(g);
    }
    WindowEnhanceConfig bigCfg;
    bigCfg.monitors.push_back(DefaultHotCornerMonitorConfig(L"default"));
    bigCfg.gestures = std::move(full);
    WindowEnhanceConfig roundTripped;
    ASSERT_TRUE(WindowEnhanceConfigFromJson(WindowEnhanceConfigToJson(bigCfg), roundTripped));
    EXPECT_EQ(roundTripped.gestures.size(), kMaxCustomGestures);
}

TEST(WindowEnhanceTest, HotZoneHitTestAndAtriumExclusion)
{
    const RECT primary{0, 0, 1920, 1080};
    const RECT secondary{-1920, 0, 0, 1080};
    const std::vector<RECT> occupied{{0, 0, 1920, 32}, {500, 1020, 1420, 1080}};

    const auto tlBlocked = HotZoneHitTest({5, 5}, primary, 18, occupied);
    EXPECT_TRUE(tlBlocked.hit);
    EXPECT_EQ(tlBlocked.zoneIndex, static_cast<int>(HotZoneId::TopLeft));
    EXPECT_TRUE(tlBlocked.blockedByAtrium);

    const auto brFree = HotZoneHitTest({1915, 1075}, primary, 18, occupied);
    EXPECT_TRUE(brFree.hit);
    EXPECT_EQ(brFree.zoneIndex, static_cast<int>(HotZoneId::BottomRight));
    EXPECT_FALSE(brFree.blockedByAtrium);

    const auto secLeft = HotZoneHitTest({-1918, 500}, secondary, 18, occupied);
    EXPECT_TRUE(secLeft.hit);
    EXPECT_EQ(secLeft.zoneIndex, static_cast<int>(HotZoneId::LeftEdge));
    EXPECT_FALSE(secLeft.blockedByAtrium);

    const auto centerMiss = HotZoneHitTest({960, 540}, primary, 18, occupied);
    EXPECT_FALSE(centerMiss.hit);
}

TEST(WindowEnhanceTest, EdgeHideAndAltDragGeometry)
{
    const RECT orig{200, 100, 800, 600};
    const RECT work{0, 32, 1920, 1040};
    const RECT hiddenLeft = ComputeEdgeHideWindowRect(orig, work, DockHideSide::Left, true, 4);
    EXPECT_EQ(hiddenLeft.right, 4);
    EXPECT_EQ(hiddenLeft.right - hiddenLeft.left, 600);

    const RECT shownRight = ComputeEdgeHideWindowRect(orig, work, DockHideSide::Right, false, 4);
    EXPECT_EQ(shownRight.right, 1920);
    EXPECT_EQ(shownRight.right - shownRight.left, 600);

    const RECT start{100, 100, 500, 400};
    EXPECT_EQ(PickAltResizeAnchor(start, {150, 150}), AltResizeAnchor::TopLeft);
    EXPECT_EQ(PickAltResizeAnchor(start, {450, 350}), AltResizeAnchor::BottomRight);

    const RECT moved = ComputeAltDragResizeRect(start, 40, -20, AltResizeAnchor::Move);
    EXPECT_EQ(moved.left, 140);
    EXPECT_EQ(moved.top, 80);

    const RECT shrunkTooSmall = ComputeAltDragResizeRect(start, 500, 500, AltResizeAnchor::TopLeft, 140, 90);
    EXPECT_EQ(shrunkTooSmall.right - shrunkTooSmall.left, 140);
    EXPECT_EQ(shrunkTooSmall.bottom - shrunkTooSmall.top, 90);
}

TEST(WindowEnhanceTest, ConfigAndSettingsRoundTripAndClamp)
{
    WindowEnhanceConfig cfg = DefaultWindowEnhanceConfig();
    WindowLayoutSnapshot snap;
    snap.id = L"layout-1";
    snap.name = L"Dev";
    snap.hotkey = L"Ctrl+Alt+1";
    snap.createdUtc = 123456;
    snap.entries.push_back({L"code.exe", L"Atrium", L"DISPLAY1", RECT{0, 40, 1200, 900}, SW_SHOWNORMAL, true});
    cfg.layouts.push_back(snap);

    WindowEnhanceConfig decoded;
    ASSERT_TRUE(WindowEnhanceConfigFromJson(WindowEnhanceConfigToJson(cfg), decoded));
    ASSERT_EQ(decoded.layouts.size(), 1u);
    EXPECT_EQ(decoded.layouts[0].hotkey, L"Ctrl+Alt+1");
    ASSERT_EQ(decoded.layouts[0].entries.size(), 1u);
    EXPECT_TRUE(decoded.layouts[0].entries[0].topmost);

    Settings s;
    s.islandFontSize = 99;
    s.cwEdgeHideSpeedMs = 10;
    s.cwHotCornersDelayMs = 9999;
    s.cwHotCornersSizePx = 2;
    s.cwGesturesButton = L"invalid";
    s.cwAltDragModifier = L"invalid";
    s.alwaysRunAsAdmin = false;
    s.cwScreenshotHotkey = L"Ctrl+Shift+F5";
    s.Clamp();
    EXPECT_EQ(s.islandFontSize, 20);
    EXPECT_EQ(s.cwEdgeHideSpeedMs, 60);
    EXPECT_EQ(s.cwHotCornersDelayMs, 1000);
    EXPECT_EQ(s.cwHotCornersSizePx, 8);
    EXPECT_EQ(s.cwGesturesButton, L"right");
    EXPECT_EQ(s.cwAltDragModifier, L"alt");

    Settings parsed;
    ASSERT_TRUE(Settings::FromJson(s.ToJson(), Settings{}, parsed));
    EXPECT_FALSE(parsed.alwaysRunAsAdmin);
    EXPECT_EQ(parsed.islandFontSize, 20);
    EXPECT_EQ(parsed.cwScreenshotHotkey, L"Ctrl+Shift+F5");
}

TEST(WindowEnhanceTest, TriggerKeyParseNormalizeAndExactMatch)
{
    const ParsedTriggerKey empty = ParseTriggerKeyString(L"");
    EXPECT_TRUE(empty.valid);
    EXPECT_TRUE(empty.IsEmpty());
    EXPECT_EQ(NormalizeTriggerKeyString(L"none"), L"");
    EXPECT_TRUE(TriggerKeyMatchesState(empty, 0, true));
    EXPECT_FALSE(TriggerKeyMatchesState(empty, MOD_SHIFT, true));

    const ParsedTriggerKey shiftOnly = ParseTriggerKeyString(L" shift ");
    EXPECT_TRUE(shiftOnly.valid);
    EXPECT_EQ(shiftOnly.modifiers, static_cast<UINT>(MOD_SHIFT));
    EXPECT_EQ(shiftOnly.vk, 0u);
    EXPECT_EQ(NormalizeTriggerKeyString(L"SHIFT"), L"Shift");
    EXPECT_TRUE(TriggerKeyMatchesState(shiftOnly, MOD_SHIFT, true));
    EXPECT_FALSE(TriggerKeyMatchesState(shiftOnly, 0, true));
    EXPECT_FALSE(TriggerKeyMatchesState(shiftOnly, MOD_CONTROL | MOD_SHIFT, true));

    const ParsedTriggerKey combo = ParseTriggerKeyString(L"alt + shift + d");
    EXPECT_TRUE(combo.valid);
    EXPECT_EQ(combo.modifiers, static_cast<UINT>(MOD_ALT | MOD_SHIFT));
    EXPECT_EQ(combo.vk, static_cast<UINT>('D'));
    EXPECT_EQ(NormalizeTriggerKeyString(L"shift+alt+d"), L"Alt+Shift+D");
    EXPECT_TRUE(TriggerKeyMatchesState(combo, MOD_ALT | MOD_SHIFT, true));
    EXPECT_FALSE(TriggerKeyMatchesState(combo, MOD_ALT | MOD_SHIFT, false));
    EXPECT_FALSE(TriggerKeyMatchesState(combo, MOD_SHIFT, true));
}

TEST(WindowEnhanceTest, HotCornerMultiRulesRoundTripDeletionAndMigration)
{
    // 1. Multi-rule round-trip
    WindowEnhanceConfig cfg = DefaultWindowEnhanceConfig();
    auto& br = cfg.monitors[0].zones[static_cast<size_t>(HotZoneId::BottomRight)];
    br.rules = {
        {L"Shift", L"desktop_show", L""},
        {L"Alt", L"screenshot_annotate", L""},
    };
    WindowEnhanceConfig rt;
    ASSERT_TRUE(WindowEnhanceConfigFromJson(WindowEnhanceConfigToJson(cfg), rt));
    const auto& rtBr = rt.monitors[0].zones[static_cast<size_t>(HotZoneId::BottomRight)];
    ASSERT_EQ(rtBr.rules.size(), 2u);
    EXPECT_EQ(rtBr.rules[0].triggerKey, L"Shift");
    EXPECT_EQ(rtBr.rules[0].action, L"desktop_show");
    EXPECT_EQ(rtBr.rules[1].triggerKey, L"Alt");
    EXPECT_EQ(rtBr.rules[1].action, L"screenshot_annotate");

    // 2. Clearing all rules persists empty rules array (no resurrection from hoverAction)
    rt.monitors[0].zones[static_cast<size_t>(HotZoneId::BottomRight)].rules.clear();
    rt.monitors[0].zones[static_cast<size_t>(HotZoneId::BottomRight)].hoverAction = L"desktop_show";
    const std::wstring clearedJson = WindowEnhanceConfigToJson(rt);
    WindowEnhanceConfig afterClear;
    ASSERT_TRUE(WindowEnhanceConfigFromJson(clearedJson, afterClear));
    const auto& acBr = afterClear.monitors[0].zones[static_cast<size_t>(HotZoneId::BottomRight)];
    EXPECT_TRUE(acBr.rules.empty());
    EXPECT_EQ(acBr.hoverAction, L"none");

    // 3. Legacy hoverAction without "rules" array auto-migrates into rules: [{triggerKey:"", action:"desktop_show"}]
    const std::wstring legacyJson = LR"({"version":1,"monitors":[{"deviceName":"default","zones":[{"hoverAction":"none","clickAction":"none","wheelUpAction":"none","wheelDownAction":"none"},{"hoverAction":"none","clickAction":"none","wheelUpAction":"none","wheelDownAction":"none"},{"hoverAction":"none","clickAction":"none","wheelUpAction":"none","wheelDownAction":"none"},{"hoverAction":"none","clickAction":"none","wheelUpAction":"none","wheelDownAction":"none"},{"hoverAction":"desktop_show","clickAction":"none","wheelUpAction":"none","wheelDownAction":"none"},{"hoverAction":"none","clickAction":"none","wheelUpAction":"none","wheelDownAction":"none"},{"hoverAction":"none","clickAction":"none","wheelUpAction":"none","wheelDownAction":"none"},{"hoverAction":"none","clickAction":"none","wheelUpAction":"none","wheelDownAction":"none"}]}]})";
    WindowEnhanceConfig migrated;
    ASSERT_TRUE(WindowEnhanceConfigFromJson(legacyJson, migrated));
    const auto& migBr = migrated.monitors[0].zones[static_cast<size_t>(HotZoneId::BottomRight)];
    ASSERT_EQ(migBr.rules.size(), 1u);
    EXPECT_EQ(migBr.rules[0].triggerKey, L"");
    EXPECT_EQ(migBr.rules[0].action, L"desktop_show");

    // 4. Default BottomRight requires Shift and does not trigger on bare hover or un-shifted click
    const HotCornerMonitorConfig defMon = DefaultHotCornerMonitorConfig(L"default");
    const auto& defBr = defMon.zones[static_cast<size_t>(HotZoneId::BottomRight)];
    ASSERT_EQ(defBr.rules.size(), 1u);
    EXPECT_EQ(defBr.rules[0].triggerKey, L"Shift");
    EXPECT_EQ(defBr.rules[0].action, L"desktop_show");
    EXPECT_EQ(defBr.hoverAction, L"none");
    EXPECT_EQ(defBr.clickAction, L"none");
    EXPECT_FALSE(TriggerKeyMatchesState(ParseTriggerKeyString(defBr.rules[0].triggerKey), 0, true));
    EXPECT_TRUE(TriggerKeyMatchesState(ParseTriggerKeyString(defBr.rules[0].triggerKey), MOD_SHIFT, true));
}
