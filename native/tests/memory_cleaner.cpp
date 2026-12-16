#include "settings.h"
#include "shell/memory_cleaner.h"

#include <gtest/gtest.h>

using namespace atrium;

TEST(MemoryCleanerTest, ParseProcessListDedupesNormalizesAndSplitsSeparators)
{
    const auto list = ParseMemoryProcessList(L" WeChat.exe, qq.exe ; Feishu.exe\r\nWECHAT.EXE , , dingtalk.exe ");
    ASSERT_EQ(list.size(), 4u);
    EXPECT_EQ(list[0], L"wechat.exe");
    EXPECT_EQ(list[1], L"qq.exe");
    EXPECT_EQ(list[2], L"feishu.exe");
    EXPECT_EQ(list[3], L"dingtalk.exe");

    EXPECT_TRUE(ParseMemoryProcessList(L"").empty());
    EXPECT_TRUE(ParseMemoryProcessList(L" , ; \n ").empty());
}

TEST(MemoryCleanerTest, BuiltInProtectedIncludesWindowsAndAtriumProcesses)
{
    EXPECT_TRUE(IsBuiltInProtectedProcess(L"Atrium.exe"));
    EXPECT_TRUE(IsBuiltInProtectedProcess(L"  ATRIUM.SETTINGS.EXE "));
    EXPECT_TRUE(IsBuiltInProtectedProcess(L"Explorer.exe"));
    EXPECT_TRUE(IsBuiltInProtectedProcess(L"dwm.exe"));
    EXPECT_TRUE(IsBuiltInProtectedProcess(L"Memory Compression"));
    EXPECT_FALSE(IsBuiltInProtectedProcess(L"notepad.exe"));
}

TEST(MemoryCleanerTest, EvaluateAutoCleanHonorsGuardConditionsAndTriggers)
{
    MemoryCleanerConfig cfg;
    cfg.enabled = true;
    cfg.autoCleanEnabled = true;
    cfg.thresholdPercent = 75;
    cfg.intervalMinutes = 10;
    cfg.cooldownSeconds = 90;
    cfg.pauseInGame = true;
    cfg.autoCleanOnGameExit = true;

    constexpr ULONGLONG kLast = 1'000'000ULL;

    // Master disabled / auto disabled
    cfg.enabled = false;
    EXPECT_EQ(EvaluateAutoClean(cfg, 90, false, false, kLast + 1'000'000ULL, kLast), AutoCleanTrigger::None);
    cfg.enabled = true;
    cfg.autoCleanEnabled = false;
    EXPECT_EQ(EvaluateAutoClean(cfg, 90, false, false, kLast + 1'000'000ULL, kLast), AutoCleanTrigger::None);
    cfg.autoCleanEnabled = true;

    // Paused in game
    EXPECT_EQ(EvaluateAutoClean(cfg, 95, true, false, kLast + 1'000'000ULL, kLast), AutoCleanTrigger::None);

    // Cooldown prevents cleanup even under pressure
    EXPECT_EQ(EvaluateAutoClean(cfg, 95, false, false, kLast + 89'999ULL, kLast), AutoCleanTrigger::None);

    // Game exit trigger requires >= 60% load
    EXPECT_EQ(EvaluateAutoClean(cfg, 59, false, true, kLast + 100'000ULL, kLast), AutoCleanTrigger::None);
    EXPECT_EQ(EvaluateAutoClean(cfg, 65, false, true, kLast + 100'000ULL, kLast), AutoCleanTrigger::GameExit);

    // Threshold trigger
    EXPECT_EQ(EvaluateAutoClean(cfg, 75, false, false, kLast + 90'000ULL, kLast), AutoCleanTrigger::Threshold);

    // Periodic interval trigger (10 min = 600,000 ms)
    EXPECT_EQ(EvaluateAutoClean(cfg, 50, false, false, kLast + 599'999ULL, kLast), AutoCleanTrigger::None);
    EXPECT_EQ(EvaluateAutoClean(cfg, 50, false, false, kLast + 600'000ULL, kLast), AutoCleanTrigger::Interval);

    // Interval = 0 means threshold only
    cfg.intervalMinutes = 0;
    EXPECT_EQ(EvaluateAutoClean(cfg, 50, false, false, kLast + 3'600'000ULL, kLast), AutoCleanTrigger::None);
}

TEST(MemoryCleanerTest, FormatMemoryBytesFormatsReadableUnits)
{
    EXPECT_EQ(FormatMemoryBytes(512 * 1024ULL), L"512 KB");
    EXPECT_EQ(FormatMemoryBytes(5 * 1024ULL * 1024ULL), L"5.0 MB");
    EXPECT_EQ(FormatMemoryBytes(2ULL * 1024ULL * 1024ULL * 1024ULL + 512ULL * 1024ULL * 1024ULL), L"2.50 GB");
}

TEST(MemoryCleanerTest, QueryMemorySnapshotReturnsValidBounds)
{
    const MemorySnapshot snap = QueryMemorySnapshot();
    EXPECT_GT(snap.totalPhys, 0ULL);
    EXPECT_LE(snap.availPhys, snap.totalPhys);
    EXPECT_EQ(snap.usedPhys, snap.totalPhys - snap.availPhys);
    EXPECT_LE(snap.loadPercent, 100u);
}

TEST(MemoryCleanerTest, SettingsMemCleanJsonRoundTripAndClamp)
{
    Settings base;
    Settings src = base;
    src.memCleanEnabled = false;
    src.memCleanAutoEnabled = false;
    src.memCleanThresholdPercent = 82;
    src.memCleanIntervalMinutes = 15;
    src.memCleanCooldownSeconds = 180;
    src.memCleanPauseInGame = true;
    src.memCleanOnGameExit = false;
    src.memCleanShowNotification = false;
    src.memCleanProtectedProcesses = L"WeChat.exe, code.exe";
    src.memCleanExtraGameProcesses = L"cs2.exe";
    src.memCleanHotkey = L"";

    Settings rt;
    ASSERT_TRUE(Settings::FromJson(src.ToJson(), base, rt));
    EXPECT_FALSE(rt.memCleanEnabled);
    EXPECT_FALSE(rt.memCleanAutoEnabled);
    EXPECT_EQ(rt.memCleanThresholdPercent, 82);
    EXPECT_EQ(rt.memCleanIntervalMinutes, 15);
    EXPECT_EQ(rt.memCleanCooldownSeconds, 180);
    EXPECT_TRUE(rt.memCleanPauseInGame);
    EXPECT_FALSE(rt.memCleanOnGameExit);
    EXPECT_FALSE(rt.memCleanShowNotification);
    EXPECT_EQ(rt.memCleanProtectedProcesses, L"WeChat.exe, code.exe");
    EXPECT_EQ(rt.memCleanExtraGameProcesses, L"cs2.exe");
    EXPECT_EQ(rt.memCleanHotkey, L"");

    Settings clamped;
    clamped.memCleanThresholdPercent = 10;
    clamped.memCleanIntervalMinutes = 2;
    clamped.memCleanCooldownSeconds = 999;
    clamped.Clamp();
    EXPECT_EQ(clamped.memCleanThresholdPercent, 50);
    EXPECT_EQ(clamped.memCleanIntervalMinutes, 5);
    EXPECT_EQ(clamped.memCleanCooldownSeconds, 600);

    clamped.memCleanThresholdPercent = 99;
    clamped.memCleanIntervalMinutes = 0;
    clamped.memCleanCooldownSeconds = 5;
    clamped.Clamp();
    EXPECT_EQ(clamped.memCleanThresholdPercent, 95);
    EXPECT_EQ(clamped.memCleanIntervalMinutes, 0);
    EXPECT_EQ(clamped.memCleanCooldownSeconds, 30);
}

TEST(MemoryCleanerTest, AggregateAppMemoryRollsUpHelpersAndCompression)
{
    std::vector<RawProcessMemorySample> samples{
        {100, 4, 10, L"Antigravity.exe", 200ULL * 1024 * 1024, 400ULL * 1024 * 1024, reinterpret_cast<HWND>(0x1001)},
        {101, 100, 20, L"language_server.exe", 500ULL * 1024 * 1024, 900ULL * 1024 * 1024, nullptr},
        {102, 100, 25, L"msedgewebview2.exe", 100ULL * 1024 * 1024, 200ULL * 1024 * 1024, nullptr},
        {200, 1, 5, L"Memory Compression", 300ULL * 1024 * 1024, 0ULL, nullptr},
        {300, 4, 30, L"vmmemWSL", 600ULL * 1024 * 1024, 3000ULL * 1024 * 1024, nullptr},
        {400, 50, 40, L"node.exe", 40ULL * 1024 * 1024, 80ULL * 1024 * 1024, nullptr},
        {50, 1, 15, L"explorer.exe", 90ULL * 1024 * 1024, 120ULL * 1024 * 1024, nullptr},
    };

    uint64_t compBytes = 0;
    const auto byPriv = AggregateAppMemory(samples, compBytes, false);
    EXPECT_EQ(compBytes, 300ULL * 1024 * 1024);
    ASSERT_GE(byPriv.size(), 4u);
    EXPECT_EQ(byPriv[0].appName, L"Antigravity");
    EXPECT_EQ(byPriv[0].processCount, 3);
    EXPECT_EQ(byPriv[0].privateWorkingSetBytes, 800ULL * 1024 * 1024);
    EXPECT_EQ(byPriv[0].privateCommitBytes, 1500ULL * 1024 * 1024);
    EXPECT_TRUE(byPriv[0].canFreeze);
    EXPECT_EQ(byPriv[0].primaryPid, 100u);

    const auto byCommit = AggregateAppMemory(samples, compBytes, true);
    ASSERT_GE(byCommit.size(), 4u);
    EXPECT_EQ(byCommit[0].appName, L"WSL 2 (vmmemWSL)");
    EXPECT_FALSE(byCommit[0].canFreeze);

    // node.exe whose parent is shell boundary explorer.exe must not merge into explorer
    bool foundNode = false;
    for (const auto& g : byPriv) {
        if (g.appName == L"node")
            foundNode = true;
    }
    EXPECT_TRUE(foundNode);
}

TEST(MemoryCleanerTest, SettingsSuppressSystemSnapJsonRoundTrip)
{
    Settings base;
    EXPECT_TRUE(base.cwSuppressSystemSnap);
    Settings src = base;
    src.cwSuppressSystemSnap = false;
    Settings rt;
    ASSERT_TRUE(Settings::FromJson(src.ToJson(), base, rt));
    EXPECT_FALSE(rt.cwSuppressSystemSnap);
}
