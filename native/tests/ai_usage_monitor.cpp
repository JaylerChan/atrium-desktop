#include "shell/ai_usage_monitor.h"
#include "shell/llm_cli.h"

#include <winsqlite/winsqlite3.h>
#include <gtest/gtest.h>

#include <atomic>
#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;
using namespace atrium;

namespace {

class TempUsageDir {
public:
    TempUsageDir()
    {
        static std::atomic<int> seq{1};
        wchar_t tmp[MAX_PATH] = {};
        GetTempPathW(MAX_PATH, tmp);
        path = fs::path(tmp) / (L"atrium_ai_usage_test_" + std::to_wstring(GetCurrentProcessId()) + L"_" +
                                std::to_wstring(seq.fetch_add(1)));
        std::error_code ec;
        fs::create_directories(path, ec);
    }

    ~TempUsageDir()
    {
        std::error_code ec;
        fs::remove_all(path, ec);
    }

    fs::path path;
};

struct TestDb {
    sqlite3* db = nullptr;
    TestDb() { sqlite3_open_v2(":memory:", &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr); }
    ~TestDb()
    {
        if (db)
            sqlite3_close_v2(db);
    }
};

std::string QuerySingleText(sqlite3* db, const char* sql)
{
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db, sql, -1, &st, nullptr) != SQLITE_OK || !st)
        return {};
    std::string out;
    if (sqlite3_step(st) == SQLITE_ROW) {
        const unsigned char* p = sqlite3_column_text(st, 0);
        const int n = sqlite3_column_bytes(st, 0);
        if (p && n > 0)
            out.assign(reinterpret_cast<const char*>(p), static_cast<size_t>(n));
    }
    sqlite3_finalize(st);
    return out;
}

int64_t QuerySingleInt64(sqlite3* db, const char* sql)
{
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db, sql, -1, &st, nullptr) != SQLITE_OK || !st)
        return -1;
    int64_t val = -1;
    if (sqlite3_step(st) == SQLITE_ROW)
        val = static_cast<int64_t>(sqlite3_column_int64(st, 0));
    sqlite3_finalize(st);
    return val;
}

} // namespace

TEST(AiUsageMonitorTest, CalculateUsageCostHandlesAllTokenSemanticsAndClamping)
{
    ai_usage_detail::PricingRates rates;
    rates.inputPerMillion = 2.0;
    rates.outputPerMillion = 8.0;
    rates.cacheReadPerMillion = 0.25;
    rates.cacheCreatePerMillion = 2.5;

    // Semantics 0 (Claude): inputTokens is uncached billable input directly.
    const auto sem0 = ai_usage_detail::CalculateUsageCost(1'000'000, 500'000, 2'000'000, 400'000, 0, rates);
    EXPECT_NEAR(sem0.inputCost, 2.0, 1e-9);
    EXPECT_NEAR(sem0.outputCost, 4.0, 1e-9);
    EXPECT_NEAR(sem0.cacheReadCost, 0.5, 1e-9);
    EXPECT_NEAR(sem0.cacheCreateCost, 1.0, 1e-9);
    EXPECT_NEAR(sem0.totalCost, 7.5, 1e-9);

    // Semantics 1 (Codex/Grok): inputTokens includes cacheReadTokens and subtracts them.
    const auto sem1 = ai_usage_detail::CalculateUsageCost(1'500'000, 250'000, 1'000'000, 0, 1, rates);
    EXPECT_NEAR(sem1.inputCost, 1.0, 1e-9);
    EXPECT_NEAR(sem1.outputCost, 2.0, 1e-9);
    EXPECT_NEAR(sem1.cacheReadCost, 0.25, 1e-9);
    EXPECT_NEAR(sem1.totalCost, 3.25, 1e-9);

    // Semantics 2 (Agy/Budddy) + clamping when cacheRead > input (sem1) or negative tokens.
    const auto clamped = ai_usage_detail::CalculateUsageCost(100, -50, 500, -10, 1, rates);
    EXPECT_DOUBLE_EQ(clamped.inputCost, 0.0);
    EXPECT_DOUBLE_EQ(clamped.outputCost, 0.0);
    EXPECT_DOUBLE_EQ(clamped.cacheCreateCost, 0.0);
    EXPECT_GT(clamped.cacheReadCost, 0.0);
}

TEST(AiUsageMonitorTest, TargetRelativeUsagePathFiltersRootsAndExcludesPayloads)
{
    using ai_usage_detail::IsTargetRelativeUsagePath;

    EXPECT_TRUE(IsTargetRelativeUsagePath(L"agy", L"conv-1\\.system_generated\\logs\\transcript_full.jsonl"));
    EXPECT_FALSE(IsTargetRelativeUsagePath(L"agy", L"conv-1\\.system_generated\\logs\\transcript.jsonl"));
    EXPECT_FALSE(IsTargetRelativeUsagePath(L"agy", L"conv-1\\notes.md"));

    EXPECT_TRUE(IsTargetRelativeUsagePath(L"codex", L"2026\\12\\14\\rollout-2026-12-14-uuid.jsonl"));
    EXPECT_FALSE(IsTargetRelativeUsagePath(L"codex", L"2026\\12\\14\\other.jsonl"));

    EXPECT_TRUE(IsTargetRelativeUsagePath(L"grok", L"abc\\updates.jsonl"));
    EXPECT_FALSE(IsTargetRelativeUsagePath(L"grok", L"abc\\session.jsonl"));

    EXPECT_TRUE(IsTargetRelativeUsagePath(L"codebuddy_trace", L"12345\\trace_abcdef.jsonl"));
    EXPECT_FALSE(IsTargetRelativeUsagePath(L"codebuddy_trace", L"12345\\payloads\\trace_abcdef.jsonl"));
    EXPECT_FALSE(IsTargetRelativeUsagePath(L"codebuddy_trace", L"12345\\Payloads\\sub\\trace_abcdef.jsonl"));
    EXPECT_FALSE(IsTargetRelativeUsagePath(L"codebuddy_trace", L"12345\\span_abcdef.jsonl"));

    EXPECT_TRUE(IsTargetRelativeUsagePath(L"claude", L"proj\\sess.jsonl"));
    EXPECT_FALSE(IsTargetRelativeUsagePath(L"claude", L"proj\\sess.txt"));
}

TEST(AiUsageMonitorTest, ChunkedScannerSkipsOversizedLineOver16MiBAndResumesOnNextLine)
{
    TempUsageDir tmp;
    TestDb dbh;
    ASSERT_NE(dbh.db, nullptr);
    ASSERT_TRUE(ai_usage_detail::InitUsageSchemaForTest(dbh.db));

    const fs::path convFile = tmp.path / L"conv-123" / L".system_generated" / L"logs" / L"transcript_full.jsonl";
    fs::create_directories(convFile.parent_path());

    const std::string line1 =
        "{\"source\":\"MODEL\",\"model\":\"gemini-4-hydrogen-low\",\"step_index\":1,"
        "\"input_tokens\":100,\"output_tokens\":20,\"cache_read_tokens\":10,\"created_at\":\"2026-12-14T10:00:00Z\"}\n";
    const std::string bigBlob = "{\"source\":\"TOOL\",\"blob\":\"" + std::string(17 * 1024 * 1024, 'x') + "\"}\n";
    const std::string line2 =
        "{\"source\":\"MODEL\",\"model\":\"gemini-4-hydrogen-low\",\"step_index\":2,"
        "\"input_tokens\":200,\"output_tokens\":40,\"cache_read_tokens\":20,\"created_at\":\"2026-12-14T10:01:00Z\"}\n";
    const std::string partialLine3 =
        "{\"source\":\"MODEL\",\"model\":\"gemini-4-hydrogen-low\",\"step_index\":3,"
        "\"input_tokens\":300,\"output_tokens\":60,\"cache_read_tokens\":0,\"created_at\":\"2026-12-14T10:02:00Z\"}";

    {
        std::ofstream f(convFile, std::ios::binary);
        f.write(line1.data(), static_cast<std::streamsize>(line1.size()));
        f.write(bigBlob.data(), static_cast<std::streamsize>(bigBlob.size()));
        f.write(line2.data(), static_cast<std::streamsize>(line2.size()));
        f.write(partialLine3.data(), static_cast<std::streamsize>(partialLine3.size()));
    }

    std::map<std::string, ai_usage_detail::PricingRates> pricing;
    ai_usage_detail::PricingRates rate;
    rate.modelId = "gemini-4-hydrogen-low";
    rate.inputPerMillion = 1.0;
    rate.outputPerMillion = 2.0;
    rate.cacheReadPerMillion = 0.1;
    pricing["gemini-4-hydrogen-low"] = rate;

    int inserted = 0;
    ASSERT_TRUE(ai_usage_detail::ScanUsageFileForTest(dbh.db, L"agy", convFile.wstring(), pricing, &inserted));
    EXPECT_EQ(inserted, 2);
    EXPECT_EQ(QuerySingleInt64(dbh.db, "SELECT COUNT(*) FROM request_logs"), 2);

    const int64_t expectedCursorAfterPass1 =
        static_cast<int64_t>(line1.size() + bigBlob.size() + line2.size());
    EXPECT_EQ(QuerySingleInt64(dbh.db, "SELECT last_byte_offset FROM session_log_sync"), expectedCursorAfterPass1);

    // Finish line 3 by appending '\n' and re-scan incrementally.
    {
        std::ofstream f(convFile, std::ios::binary | std::ios::app);
        f.put('\n');
    }
    int inserted2 = 0;
    ASSERT_TRUE(ai_usage_detail::ScanUsageFileForTest(dbh.db, L"agy", convFile.wstring(), pricing, &inserted2));
    EXPECT_EQ(inserted2, 1);
    EXPECT_EQ(QuerySingleInt64(dbh.db, "SELECT COUNT(*) FROM request_logs"), 3);
}

TEST(AiUsageMonitorTest, SqliteScanTransactionRollsBackCleanlyOnInjectedInsertError)
{
    TempUsageDir tmp;
    TestDb dbh;
    ASSERT_NE(dbh.db, nullptr);
    ASSERT_TRUE(ai_usage_detail::InitUsageSchemaForTest(dbh.db));

    const fs::path traceFile = tmp.path / L"42" / L"trace_0001.jsonl";
    fs::create_directories(traceFile.parent_path());

    const std::string t1 =
        "{\"type\":\"span_end\",\"span\":{\"spanId\":\"span_1\",\"type\":\"generation\","
        "\"model\":\"hy4flash-free\",\"inputTokens\":120,\"outputTokens\":30,\"duration\":500,"
        "\"status\":\"ok\",\"startedAt\":\"2026-12-14T11:00:00Z\"}}\n";
    {
        std::ofstream f(traceFile, std::ios::binary);
        f.write(t1.data(), static_cast<std::streamsize>(t1.size()));
    }

    const std::map<std::string, ai_usage_detail::PricingRates> emptyPricing;
    int inserted = 0;
    ASSERT_TRUE(ai_usage_detail::ScanUsageFileForTest(dbh.db, L"codebuddy_trace", traceFile.wstring(), emptyPricing, &inserted));
    EXPECT_EQ(inserted, 1);
    const int64_t cursor1 = QuerySingleInt64(dbh.db, "SELECT last_byte_offset FROM session_log_sync");
    EXPECT_EQ(cursor1, static_cast<int64_t>(t1.size()));

    // Inject a DB insert failure on request_logs and append a second event.
    char* err = nullptr;
    ASSERT_EQ(sqlite3_exec(dbh.db,
                           "CREATE TRIGGER fail_req_insert BEFORE INSERT ON request_logs "
                           "BEGIN SELECT RAISE(ABORT, 'injected failure'); END;",
                           nullptr, nullptr, &err),
              SQLITE_OK);
    if (err)
        sqlite3_free(err);

    const std::string t2 =
        "{\"type\":\"span_end\",\"span\":{\"spanId\":\"span_2\",\"type\":\"generation\","
        "\"model\":\"hy4flash-free\",\"inputTokens\":220,\"outputTokens\":40,\"duration\":600,"
        "\"status\":\"ok\",\"startedAt\":\"2026-12-14T11:01:00Z\"}}\n";
    {
        std::ofstream f(traceFile, std::ios::binary | std::ios::app);
        f.write(t2.data(), static_cast<std::streamsize>(t2.size()));
    }

    int failedInserted = 0;
    EXPECT_FALSE(ai_usage_detail::ScanUsageFileForTest(dbh.db, L"codebuddy_trace", traceFile.wstring(), emptyPricing, &failedInserted));
    // Transaction must have rolled back: cursor stays at t1 and count stays 1.
    EXPECT_EQ(QuerySingleInt64(dbh.db, "SELECT COUNT(*) FROM request_logs"), 1);
    EXPECT_EQ(QuerySingleInt64(dbh.db, "SELECT last_byte_offset FROM session_log_sync"), cursor1);

    // Clear the injected failure and retry: span_2 is recovered cleanly without data loss.
    ASSERT_EQ(sqlite3_exec(dbh.db, "DROP TRIGGER fail_req_insert;", nullptr, nullptr, &err), SQLITE_OK);
    if (err)
        sqlite3_free(err);

    int recovered = 0;
    EXPECT_TRUE(ai_usage_detail::ScanUsageFileForTest(dbh.db, L"codebuddy_trace", traceFile.wstring(), emptyPricing, &recovered));
    EXPECT_EQ(recovered, 1);
    EXPECT_EQ(QuerySingleInt64(dbh.db, "SELECT COUNT(*) FROM request_logs"), 2);
    EXPECT_EQ(QuerySingleInt64(dbh.db, "SELECT last_byte_offset FROM session_log_sync"),
              static_cast<int64_t>(t1.size() + t2.size()));
    EXPECT_EQ(QuerySingleText(dbh.db, "SELECT model FROM request_logs WHERE request_id='codebuddy-trace:span_2'"),
              "hy4flash-free");
}

TEST(AiUsageMonitorTest, WarmAcpIdleReclaimBoundary)
{
    constexpr ULONGLONG kBase = 10'000'000ULL;
    EXPECT_FALSE(ShouldReclaimWarmSession(0, kBase + kWarmAcpIdleTimeoutMs));
    EXPECT_FALSE(ShouldReclaimWarmSession(kBase, kBase + kWarmAcpIdleTimeoutMs - 1ULL));
    EXPECT_TRUE(ShouldReclaimWarmSession(kBase, kBase + kWarmAcpIdleTimeoutMs));
    EXPECT_TRUE(ShouldReclaimWarmSession(kBase, kBase + kWarmAcpIdleTimeoutMs + 60'000ULL));
    EXPECT_FALSE(ShouldReclaimWarmSession(kBase, kBase - 1ULL));
}

TEST(AiUsageMonitorTest, ParseCursorUsageCsvStandardAndDedup)
{
    const std::string csv =
        "\xEF\xBB\xBF"
        "Date,Kind,Model,\"Input (w/ Cache Write)\",\"Input (w/o Cache Write)\",\"Cache Read\",\"Output Tokens\",\"Total Tokens\",Cost\r\n"
        "2026-12-15T10:00:00Z,Usage-based,claude-4.5-sonnet,100,250,500,80,930,$0.042\r\n"
        "2026-12-15T10:00:00Z,Usage-based,claude-4.5-sonnet,100,250,500,80,930,$0.042\r\n"
        "2026-12-15T10:05:00Z,Included,cursor-small,0,400,0,120,520,Included\r\n"
        "\"2026-12-15T10:10:00Z\",\"Errored, Not Charged\",gpt-5,0,0,0,0,0,$0.00\r\n";

    std::vector<ai_usage_detail::ParsedCursorCsvRow> rows;
    std::string err;
    ASSERT_TRUE(ai_usage_detail::ParseCursorUsageCsv(csv, rows, err)) << err;
    ASSERT_EQ(rows.size(), 3u);

    EXPECT_EQ(rows[0].event.appType, "cursor");
    EXPECT_EQ(rows[0].event.dataSource, "cursor_csv");
    EXPECT_EQ(rows[0].event.model, "claude-4.5-sonnet");
    EXPECT_EQ(rows[0].event.cacheCreateTokens, 100);
    EXPECT_EQ(rows[0].event.inputTokens, 250);
    EXPECT_EQ(rows[0].event.cacheReadTokens, 500);
    EXPECT_EQ(rows[0].event.outputTokens, 80);
    EXPECT_EQ(rows[0].event.inputTokenSemantics, 2);
    EXPECT_TRUE(rows[0].hasExplicitCost);
    EXPECT_NEAR(rows[0].explicitCostUsd, 0.042, 1e-9);

    // Duplicate rows inside the same CSV get distinct request IDs so neither is dropped.
    EXPECT_NE(rows[0].event.requestId, rows[1].event.requestId);

    // Re-importing the exact same CSV produces identical deterministic request IDs.
    std::vector<ai_usage_detail::ParsedCursorCsvRow> rowsRepeat;
    ASSERT_TRUE(ai_usage_detail::ParseCursorUsageCsv(csv, rowsRepeat, err));
    ASSERT_EQ(rowsRepeat.size(), 3u);
    EXPECT_EQ(rows[0].event.requestId, rowsRepeat[0].event.requestId);
    EXPECT_EQ(rows[1].event.requestId, rowsRepeat[1].event.requestId);

    EXPECT_EQ(rows[2].event.model, "cursor-small");
    EXPECT_FALSE(rows[2].hasExplicitCost);

    // Unrelated CSV fails without producing rows.
    std::vector<ai_usage_detail::ParsedCursorCsvRow> badRows;
    EXPECT_FALSE(ai_usage_detail::ParseCursorUsageCsv("Foo,Bar\n1,2\n", badRows, err));
}

TEST(AiUsageMonitorTest, ParseCursorUsageCsvUnifiedGrokDailyAndBillingV2)
{
    const std::string dailyCsv =
        "period_start,period_end,product,usd,tokens\n"
        "2026-12-01,2026-12-01,Grok Build,0,49744690\n"
        "2026-12-04,2026-12-04,Grok Bot,0.2635184400,10046293\n"
        "2026-12-04,2026-12-04,Chat,0.0000000000,0\n"
        "2026-12-09,2026-12-09,Chat,0.0000000000,51896\n";

    std::vector<ai_usage_detail::ParsedCursorCsvRow> rows;
    std::string err;
    ASSERT_TRUE(ai_usage_detail::ParseCursorUsageCsv(dailyCsv, rows, err)) << err;
    ASSERT_EQ(rows.size(), 3u);

    EXPECT_EQ(rows[0].event.appType, "cursor");
    EXPECT_EQ(rows[0].event.dataSource, "cursor_daily_csv");
    EXPECT_EQ(rows[0].event.model, "Grok Build");
    EXPECT_EQ(rows[0].event.inputTokens, 49744690);
    EXPECT_GT(rows[0].event.createdAt, 0);
    EXPECT_TRUE(rows[0].hasExplicitCost);
    EXPECT_NEAR(rows[0].explicitCostUsd, 0.0, 1e-9);

    EXPECT_EQ(rows[1].event.appType, "grokbot");
    EXPECT_EQ(rows[1].event.dataSource, "cursor_daily_csv");
    EXPECT_EQ(rows[1].event.model, "Grok Bot");
    EXPECT_EQ(rows[1].event.inputTokens, 10046293);
    EXPECT_NEAR(rows[1].explicitCostUsd, 0.26351844, 1e-9);

    EXPECT_EQ(rows[2].event.appType, "grokchat");
    EXPECT_EQ(rows[2].event.inputTokens, 51896);

    // Same day updated token totals keep identical deterministic requestId so re-import upserts.
    const std::string dailyUpdatedCsv =
        "period_start,period_end,product,usd,tokens\n"
        "2026-12-01,2026-12-01,Grok Build,0.12,50000000\n";
    std::vector<ai_usage_detail::ParsedCursorCsvRow> updatedRows;
    ASSERT_TRUE(ai_usage_detail::ParseCursorUsageCsv(dailyUpdatedCsv, updatedRows, err)) << err;
    ASSERT_EQ(updatedRows.size(), 1u);
    EXPECT_EQ(rows[0].event.requestId, updatedRows[0].event.requestId);

    // v2/export-billing-items-csv style rows keep billing_item_id and cursor_csv source.
    const std::string billingCsv =
        "billing_item_id,event_time,product,model,tokens,usd\n"
        "bi_001,2026-12-16T08:00:00Z,grok-build,grok-4.7,12345,0.015\n";
    std::vector<ai_usage_detail::ParsedCursorCsvRow> v2Rows;
    ASSERT_TRUE(ai_usage_detail::ParseCursorUsageCsv(billingCsv, v2Rows, err)) << err;
    ASSERT_EQ(v2Rows.size(), 1u);
    EXPECT_EQ(v2Rows[0].event.requestId, "cursor-csv:id:bi_001");
    EXPECT_EQ(v2Rows[0].event.appType, "cursor");
    EXPECT_EQ(v2Rows[0].event.dataSource, "cursor_csv");
    EXPECT_EQ(v2Rows[0].event.model, "grok-4.7");
    EXPECT_EQ(v2Rows[0].event.inputTokens, 12345);
    EXPECT_NEAR(v2Rows[0].explicitCostUsd, 0.015, 1e-9);
}

TEST(AiUsageMonitorTest, SelectLatestGrokModelAndXHighPlanEstimate)
{
    using namespace ai_usage_detail;

    std::vector<CatalogModelCandidate> catalog = {
        {"grok-4.20-0309-reasoning", "xai", "2026-03-09", true, true},
        {"grok-4.6", "xai", "2026-08-12", true, true},
        {"grok-4.7", "xai", "2026-09-21", true, true},
        {"grok-imagine-video-1.5-lite", "xai", "2026-10-01", false, true},
        {"grok-4.7-fast", "xai", "2026-10-05", true, true},
    };
    EXPECT_EQ(SelectLatestGrokModelFromCatalog(catalog), "grok-4.7");

    catalog.push_back({"grok-5", "xai", "2027-01-15", true, true});
    EXPECT_EQ(SelectLatestGrokModelFromCatalog(catalog), "grok-5");

    std::map<std::string, PricingRates> pricing;
    pricing["grok-4.7"] = {"grok-4.7", "Grok 4.7", 2.0, 6.0, 0.5, 0.0};
    pricing["grok-5"] = {"grok-5", "Grok 5", 2.0, 6.0, 0.5, 0.0};
    pricing["grok-5-xhigh"] = {"grok-5-xhigh", "Grok 5 XHigh", 3.0, 9.0, 0.75, 0.0};

    CursorPlanEstimateInput dailyIn;
    dailyIn.dataSource = "cursor_daily_csv";
    dailyIn.appType = "cursor";
    dailyIn.model = "Grok Build";
    dailyIn.inputTokens = 1'000'000;
    dailyIn.actualCostUsd = 0.0;

    // Default 85% cache + xhigh (12.75% in, 85% cr, 2.25% out) on grok-4.7 ($2/$0.5/$6):
    // 0.1275 * 2 + 0.85 * 0.5 + 0.0225 * 6 = 0.255 + 0.425 + 0.135 = $0.815
    const auto est85 = ComputeCursorPlanEstimate(dailyIn, pricing, "grok-4.7", 85.0);
    EXPECT_TRUE(est85.isEstimated);
    EXPECT_EQ(est85.pricingModelId, "grok-4.7");
    EXPECT_NEAR(est85.extraEstimatedUsd, 0.815, 1e-6);
    EXPECT_NEAR(est85.totalEstimatedUsd, 0.815, 1e-6);

    // Custom 90% cache (8.5% in, 90% cr, 1.5% out) on grok-4.7:
    // 0.085 * 2 + 0.90 * 0.5 + 0.015 * 6 = 0.17 + 0.45 + 0.09 = $0.71
    const auto est90 = ComputeCursorPlanEstimate(dailyIn, pricing, "grok-4.7", 90.0);
    EXPECT_TRUE(est90.isEstimated);
    EXPECT_NEAR(est90.totalEstimatedUsd, 0.71, 1e-6);

    // When explicit -xhigh pricing exists for the latest Grok model, prefer it automatically.
    const auto estV5 = ComputeCursorPlanEstimate(dailyIn, pricing, "grok-5", 85.0);
    EXPECT_TRUE(estV5.isEstimated);
    EXPECT_EQ(estV5.pricingModelId, "grok-5-xhigh");
    EXPECT_NEAR(estV5.totalEstimatedUsd, 0.815 * 1.5, 1e-6);

    // Non-aggregate rows (with real component breakdown) are not re-estimated.
    CursorPlanEstimateInput splitIn = dailyIn;
    splitIn.dataSource = "cursor_csv";
    splitIn.cacheReadTokens = 500'000;
    const auto estSplit = ComputeCursorPlanEstimate(splitIn, pricing, "grok-4.7", 85.0);
    EXPECT_FALSE(estSplit.isEstimated);
}
