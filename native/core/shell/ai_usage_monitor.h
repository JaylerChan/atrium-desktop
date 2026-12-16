#pragma once

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

struct sqlite3;

namespace atrium {

namespace ai_usage_detail {

struct PricingEntry {
    std::string modelId;
    std::string displayName;
    double inputPerMillion = 0.0;
    double outputPerMillion = 0.0;
    double cacheReadPerMillion = 0.0;
    double cacheCreatePerMillion = 0.0;
};

struct ParsedUsageEvent {
    std::string requestId;
    std::string appType;
    std::string dataSource;
    std::string providerId;
    std::string sessionId;
    std::string model;
    int64_t inputTokens = 0;
    int64_t outputTokens = 0;
    int64_t cacheReadTokens = 0;
    int64_t cacheCreateTokens = 0;
    int64_t latencyMs = 0;
    int statusCode = 200;
    int64_t createdAt = 0;
    int inputTokenSemantics = 0;
};

using PricingRates = PricingEntry;

struct ComputedUsageCost {
    double inputCost = 0.0;
    double outputCost = 0.0;
    double cacheReadCost = 0.0;
    double cacheCreateCost = 0.0;
    double totalCost = 0.0;
};

struct RootWatchSpec {
    const wchar_t* toolKind;
    std::wstring dir;
};

struct ParsedCursorCsvRow {
    ParsedUsageEvent event;
    bool hasExplicitCost = false;
    double explicitCostUsd = 0.0;
};

struct CatalogModelCandidate {
    std::string modelId;
    std::string providerId;
    std::string releaseDate;
    bool reasoning = false;
    bool hasCost = false;
};

struct CursorPlanEstimateInput {
    std::string dataSource;
    std::string appType;
    std::string model;
    int64_t inputTokens = 0;
    int64_t outputTokens = 0;
    int64_t cacheReadTokens = 0;
    int64_t cacheCreateTokens = 0;
    double actualCostUsd = 0.0;
};

struct CursorPlanEstimateResult {
    double extraEstimatedUsd = 0.0;
    double totalEstimatedUsd = 0.0;
    std::string pricingModelId;
    bool isEstimated = false;
};

std::string SelectLatestGrokModelFromCatalog(const std::vector<CatalogModelCandidate>& candidates);
std::string ResolveCursorBenchmarkModel(const std::map<std::string, PricingRates>& pricing,
                                        const std::string& preferredLatestGrokId,
                                        const PricingRates** outRates = nullptr);
CursorPlanEstimateResult ComputeCursorPlanEstimate(const CursorPlanEstimateInput& item,
                                                   const std::map<std::string, PricingRates>& pricing,
                                                   const std::string& latestGrokModelId,
                                                   double cacheHitPercent);

ComputedUsageCost CalculateUsageCost(int64_t inputTokens, int64_t outputTokens, int64_t cacheReadTokens,
                                       int64_t cacheCreateTokens, int inputTokenSemantics, const PricingRates& p);
bool IsTargetRelativeUsagePath(std::wstring_view toolKind, std::wstring_view relPath);
bool ParseCursorUsageCsv(const std::string& csvText, std::vector<ParsedCursorCsvRow>& outRows, std::string& outError);
bool InitUsageSchemaForTest(sqlite3* db);
bool ScanUsageFileForTest(sqlite3* db, const std::wstring& toolKind, const std::wstring& fullPath,
                          const std::map<std::string, PricingRates>& pricing, int* insertedCount = nullptr);

} // namespace ai_usage_detail

/// Native SQLite usage ledger, one-time CC Switch migrator, incremental log watcher,
/// Claude Code direct provider switcher, and safe quota/balance cache manager.
class AiUsageMonitor {
public:
    AiUsageMonitor();
    ~AiUsageMonitor();

    AiUsageMonitor(const AiUsageMonitor&) = delete;
    AiUsageMonitor& operator=(const AiUsageMonitor&) = delete;

    void Start();
    void Shutdown();

    std::wstring SummaryJson(const std::wstring& period, const std::wstring& appFilter);
    std::wstring LogsJson(int page, int pageSize, const std::wstring& appFilter,
                          const std::wstring& modelSearch, const std::wstring& period);
    std::wstring SyncNowJson(const std::wstring& period, const std::wstring& appFilter);
    std::wstring RefreshQuotaJson(const std::wstring& target);
    std::wstring SwitchClaudeProviderJson(const std::wstring& providerId);
    std::wstring SaveSettingsJson(const std::wstring& currency, double exchangeRate,
                                  const std::wstring& quotaDisplay, int agyKeepaliveEnabled = -1,
                                  int cursorEstEnabled = -1, const std::wstring& cursorEstCachePct = L"__UNCHANGED__");
    std::wstring SaveProviderBalanceJson(const std::wstring& providerId, const std::wstring& appType,
                                         const std::wstring& tmpl, const std::wstring& url,
                                         const std::wstring& jsonPath, const std::wstring& currency, double divisor);
    std::wstring ImportCcSwitchJson();
    std::wstring ImportCursorCsvJson(const std::wstring& filePath, bool deleteAfter = true);
    std::wstring ImportCursorCsvTextJson(const std::wstring& csvText);
    std::wstring SyncPricingJson(bool force = true);

private:
    using PricingEntry = ai_usage_detail::PricingEntry;
    using ParsedUsageEvent = ai_usage_detail::ParsedUsageEvent;
    using RootWatchSpec = ai_usage_detail::RootWatchSpec;

    bool EnsureInitializedLocked();
    void LoadPricingCacheLocked();
    bool ImportFromCcSwitchLocked(bool force, std::string& summaryMsg);
    bool SyncPricingFromCcSwitchLocked(int& outAdded);
    int BackfillMissingCostsLocked();
    std::wstring ImportCursorCsvBytesJson(const std::string& csvBytes, const std::wstring& filePath, bool deleteAfter);
    bool SyncPricingFromModelsDev(bool force, std::string& summaryMsg, int& outSynced, int& outBackfilled,
                                  int* outCatalogCount = nullptr);
    void ScanAllRootsUnlocked(bool applyLimit);
    bool ScanSingleRootUnlocked(const RootWatchSpec& r, bool applyLimit, ULONGLONG startTick);
    void RecheckPendingTracesUnlocked();
    void SyncCursorLocalDbUnlocked(bool applyLimit);
    bool ScanFileUnlocked(const std::wstring& toolKind, const std::wstring& fullPath, int64_t fileSize, int64_t mtimeSec);
    const PricingEntry* FindPricingLocked(const std::string& model, std::string& outPricingModel) const;

    static bool ScanFileThreeStage(sqlite3* db, std::mutex* dbMutex, bool* initializedFlag,
                                   const std::map<std::string, PricingEntry>& pricing, const std::atomic_bool* stopping,
                                   const std::wstring& toolKind, const std::wstring& fullPath, int64_t fileSize,
                                   int64_t mtimeSec, bool& outTraceDone, int* outInsertedCount = nullptr);
    friend bool ai_usage_detail::ScanUsageFileForTest(sqlite3* db, const std::wstring& toolKind, const std::wstring& fullPath,
                                                       const std::map<std::string, ai_usage_detail::PricingRates>& pricing,
                                                       int* insertedCount);

    std::string GetMetaLocked(const std::string& key, const std::string& fallback = "") const;
    void SetMetaLocked(const std::string& key, const std::string& value);

    void WatcherLoop();

    // Lock order: scanMutex_ -> dbMutex_ (never reversed).
    // UI read/write ops (SummaryJson/LogsJson/settings) only take dbMutex_,
    // so directory walks and JSON file parsing never block the UI.
    std::mutex scanMutex_;
    std::mutex dbMutex_;
    sqlite3* db_ = nullptr;
    bool initialized_ = false;
    std::map<std::string, PricingEntry> pricing_;

    HANDLE stopEvent_ = nullptr;
    HANDLE syncNowEvent_ = nullptr;
    std::thread watcherThread_;
    std::atomic_bool stopping_{false};

    // CodeBuddy traces (~/.codebuddy/traces/<pid>/trace_*.jsonl): one file per model call.
    // Traces that have not reached their trace_end line are re-checked until they settle,
    // and the first full pass runs without the pid-directory age window so history is backfilled.
    std::set<std::wstring> pendingTraceFiles_;
    std::atomic_bool traceBackfillPending_{true};
    std::atomic_bool cursorBackfillPending_{true};
    std::atomic_bool agyKeepaliveEnabled_{false};
    std::atomic_bool agyKeepaliveImmediate_{false};
    std::atomic_bool pricingSyncInFlight_{false};
    std::atomic<int64_t> lastModelsDevCheck_{0};
    std::set<std::string> agyKeepaliveBackoff_;
};

} // namespace atrium
