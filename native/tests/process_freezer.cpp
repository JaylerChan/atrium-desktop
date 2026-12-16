#include "shell/process_freezer.h"

#include <gtest/gtest.h>
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>

namespace json = winrt::Windows::Data::Json;

namespace {

TEST(ProcessFreezerTest, ProtectedProcessBlocklist)
{
    EXPECT_TRUE(atrium::IsProtectedFreezeProcess(L"atrium.exe"));
    EXPECT_TRUE(atrium::IsProtectedFreezeProcess(L"explorer.exe"));
    EXPECT_TRUE(atrium::IsProtectedFreezeProcess(L"dwm.exe"));
    EXPECT_TRUE(atrium::IsProtectedFreezeProcess(L"csrss.exe"));
    EXPECT_TRUE(atrium::IsProtectedFreezeProcess(L"lsass.exe"));
    EXPECT_TRUE(atrium::IsProtectedFreezeProcess(L"audiodg.exe"));
    EXPECT_TRUE(atrium::IsProtectedFreezeProcess(L"msmpeng.exe"));
    EXPECT_TRUE(atrium::IsProtectedFreezeProcess(L"conhost.exe"));
    EXPECT_TRUE(atrium::IsProtectedFreezeProcess(L"textinputhost.exe"));

    EXPECT_FALSE(atrium::IsProtectedFreezeProcess(L"notepad.exe"));
    EXPECT_FALSE(atrium::IsProtectedFreezeProcess(L"chrome.exe"));
    EXPECT_FALSE(atrium::IsProtectedFreezeProcess(L"eldenring.exe"));
}

TEST(ProcessFreezerTest, RecoveryJsonRoundTrip)
{
    std::vector<atrium::FrozenRecoveryItem> items;
    atrium::FrozenRecoveryItem a;
    a.pid = 4321;
    a.createTime = 133800000000000000ULL;
    a.exe = L"notepad.exe";
    a.children = {{4322, 133800000001234567ULL}, {4325, 133800000002345678ULL}};
    items.push_back(a);

    atrium::FrozenRecoveryItem b;
    b.pid = 9876;
    b.createTime = 133800000099999999ULL;
    b.exe = L"game.exe";
    items.push_back(b);

    const std::wstring serialized = atrium::SerializeFrozenRecoveryJson(items);
    std::vector<atrium::FrozenRecoveryItem> parsed;
    ASSERT_TRUE(atrium::ParseFrozenRecoveryJson(serialized, parsed));
    ASSERT_EQ(parsed.size(), 2u);
    EXPECT_EQ(parsed[0].pid, 4321u);
    EXPECT_EQ(parsed[0].createTime, 133800000000000000ULL);
    EXPECT_EQ(parsed[0].exe, L"notepad.exe");
    ASSERT_EQ(parsed[0].children.size(), 2u);
    EXPECT_EQ(parsed[0].children[0].first, 4322u);
    EXPECT_EQ(parsed[0].children[0].second, 133800000001234567ULL);
    EXPECT_EQ(parsed[1].pid, 9876u);
    EXPECT_TRUE(parsed[1].children.empty());

    std::vector<atrium::FrozenRecoveryItem> invalidOut;
    EXPECT_FALSE(atrium::ParseFrozenRecoveryJson(L"{not valid json", invalidOut));
}

TEST(ProcessFreezerTest, BreathIntervalClamping)
{
    EXPECT_EQ(atrium::ComputeNextBreathDelayMs(0, 250), 5250ULL);
    EXPECT_EQ(atrium::ComputeNextBreathDelayMs(2, 250), 5250ULL);
    EXPECT_EQ(atrium::ComputeNextBreathDelayMs(30, 250), 30250ULL);
    EXPECT_EQ(atrium::ComputeNextBreathDelayMs(999, 250), 300250ULL);
    EXPECT_EQ(atrium::ComputeNextBreathDelayMs(30, 10), 30050ULL);
    EXPECT_EQ(atrium::ComputeNextBreathDelayMs(30, 9999), 32000ULL);
}

TEST(ProcessFreezerTest, InvalidWindowAndInitialStatus)
{
    atrium::ProcessFreezer freezer;
    EXPECT_EQ(freezer.FreezeWindow(nullptr, false), atrium::FreezeOutcome::InvalidTarget);
    EXPECT_EQ(freezer.GetWindowFreezeState(nullptr), atrium::FreezeState::None);

    json::JsonObject status{nullptr};
    ASSERT_TRUE(json::JsonObject::TryParse(freezer.StatusJson(), status));
    EXPECT_EQ(status.GetNamedString(L"op", L""), L"ok");
    ASSERT_TRUE(status.HasKey(L"items"));
    EXPECT_EQ(status.GetNamedArray(L"items").Size(), 0u);
}

} // namespace
