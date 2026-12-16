#include "shell/window_enhance_config.h"
#include "ui/snap_zones.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>

namespace {

TEST(SnapZonesTest, DefaultPresetsAndJsonRoundTrip)
{
    const auto presets = atrium::DefaultSnapZoneLayouts();
    ASSERT_EQ(presets.size(), 7u);
    EXPECT_EQ(presets[0].id, L"preset-2col");
    EXPECT_EQ(presets[1].id, L"preset-3col");
    EXPECT_EQ(presets[2].id, L"preset-priority3");
    EXPECT_EQ(presets[3].id, L"preset-2x2");
    EXPECT_EQ(presets[4].id, L"preset-left-main");
    EXPECT_EQ(presets[5].id, L"preset-3x2");
    EXPECT_EQ(presets[6].id, L"preset-4x2");

    for (const auto& layout : presets) {
        EXPECT_TRUE(layout.isPreset);
        EXPECT_FALSE(layout.zones.empty());
        for (const auto& cell : layout.zones) {
            EXPECT_GE(cell.left, 0.0f);
            EXPECT_GE(cell.top, 0.0f);
            EXPECT_LE(cell.right, 1.001f);
            EXPECT_LE(cell.bottom, 1.001f);
            EXPECT_GT(cell.right, cell.left);
            EXPECT_GT(cell.bottom, cell.top);
        }
    }

    atrium::WindowEnhanceConfig cfg = atrium::DefaultWindowEnhanceConfig();
    cfg.activeSnapLayoutId = L"custom-1";
    cfg.snapLayouts.push_back({L"custom-1", L"Coding Split", false, {{0.0f, 0.0f, 0.65f, 1.0f}, {0.65f, 0.0f, 1.0f, 1.0f}}});

    const std::wstring raw = atrium::WindowEnhanceConfigToJson(cfg);
    atrium::WindowEnhanceConfig parsed;
    ASSERT_TRUE(atrium::WindowEnhanceConfigFromJson(raw, parsed));
    EXPECT_EQ(parsed.activeSnapLayoutId, L"custom-1");
    ASSERT_EQ(parsed.snapLayouts.size(), 8u);
    EXPECT_EQ(parsed.snapLayouts.back().id, L"custom-1");
    EXPECT_FALSE(parsed.snapLayouts.back().isPreset);
    ASSERT_EQ(parsed.snapLayouts.back().zones.size(), 2u);
    EXPECT_NEAR(parsed.snapLayouts.back().zones[0].right, 0.65f, 0.001f);
}

TEST(SnapZonesTest, ComputeWorkAreaExcludesBarsAndStageStrip)
{
    const RECT monitor{0, 0, 1920, 1080};
    const RECT monitorWork{0, 0, 1920, 1032};
    const RECT menuBar{0, 0, 1920, 32};
    const RECT dock{460, 960, 1460, 1032};
    const RECT leftStage{0, 120, 180, 900};
    const RECT rightStage{1740, 120, 1920, 900};
    const RECT otherMonitor{1920, 0, 3840, 1080};

    const RECT workLeft = atrium::ComputeSnapWorkArea(monitor, monitorWork, {menuBar, dock, leftStage, otherMonitor});
    EXPECT_EQ(workLeft.top, 34);
    EXPECT_EQ(workLeft.bottom, 956);
    EXPECT_EQ(workLeft.left, 184);
    EXPECT_EQ(workLeft.right, 1920);

    const RECT workRight = atrium::ComputeSnapWorkArea(monitor, monitorWork, {menuBar, dock, rightStage});
    EXPECT_EQ(workRight.top, 34);
    EXPECT_EQ(workRight.bottom, 956);
    EXPECT_EQ(workRight.left, 0);
    EXPECT_EQ(workRight.right, 1736);
}

TEST(SnapZonesTest, ZoneRectGapsAndBorderCornerMergeHitTest)
{
    const atrium::SnapZoneLayout grid2x2{
        L"preset-2x2",
        L"2x2",
        true,
        {{0.0f, 0.0f, 0.5f, 0.5f}, {0.5f, 0.0f, 1.0f, 0.5f}, {0.0f, 0.5f, 0.5f, 1.0f}, {0.5f, 0.5f, 1.0f, 1.0f}},
    };
    const RECT work{0, 0, 1000, 1000};
    const auto rects = atrium::ComputeSnapZoneRects(grid2x2, work, 10);
    ASSERT_EQ(rects.size(), 4u);
    EXPECT_EQ(rects[0].left, 10);
    EXPECT_EQ(rects[0].top, 10);
    EXPECT_EQ(rects[0].right, 495);
    EXPECT_EQ(rects[0].bottom, 495);
    EXPECT_EQ(rects[1].left, 505);
    EXPECT_EQ(rects[1].right, 990);

    const auto singleHit = atrium::HitTestSnapZones(grid2x2, work, 10, POINT{200, 200}, 28);
    ASSERT_TRUE(singleHit.valid);
    ASSERT_EQ(singleHit.zoneIndices.size(), 1u);
    EXPECT_EQ(singleHit.zoneIndices[0], 0u);

    const auto dualHit = atrium::HitTestSnapZones(grid2x2, work, 10, POINT{500, 200}, 28);
    ASSERT_TRUE(dualHit.valid);
    EXPECT_EQ(dualHit.zoneIndices.size(), 2u);
    EXPECT_EQ(dualHit.unionRect.left, 10);
    EXPECT_EQ(dualHit.unionRect.right, 990);
    EXPECT_EQ(dualHit.unionRect.bottom, 495);

    const auto quadHit = atrium::HitTestSnapZones(grid2x2, work, 10, POINT{500, 500}, 28);
    ASSERT_TRUE(quadHit.valid);
    EXPECT_EQ(quadHit.zoneIndices.size(), 4u);
    EXPECT_EQ(quadHit.unionRect.left, 10);
    EXPECT_EQ(quadHit.unionRect.top, 10);
    EXPECT_EQ(quadHit.unionRect.right, 990);
    EXPECT_EQ(quadHit.unionRect.bottom, 990);
}

TEST(SnapZonesTest, DwmInvisibleBorderCompensation)
{
    const RECT targetVisible{100, 50, 900, 850};
    const RECT currentWindow{93, 50, 907, 857};
    const RECT currentExtended{100, 50, 900, 850};
    const RECT pos = atrium::ComputeDwmCompensatedWindowRect(targetVisible, currentWindow, currentExtended);
    EXPECT_EQ(pos.left, 93);
    EXPECT_EQ(pos.top, 50);
    EXPECT_EQ(pos.right, 907);
    EXPECT_EQ(pos.bottom, 857);
}

} // namespace
