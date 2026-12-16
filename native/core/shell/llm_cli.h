// Local CLI discovery, zero-token model probing, read-only sandboxed execution,
// and pre-warmed CodeBuddy ACP session management (mirrored from LLM_in_Work).
#pragma once

#include <windows.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace atrium {

inline constexpr ULONGLONG kWarmAcpIdleTimeoutMs = 5ULL * 60ULL * 1000ULL;

inline bool ShouldReclaimWarmSession(ULONGLONG lastUsedMs, ULONGLONG nowMs, ULONGLONG timeoutMs = kWarmAcpIdleTimeoutMs)
{
    return lastUsedMs > 0 && nowMs >= lastUsedMs && (nowMs - lastUsedMs) >= timeoutMs;
}

struct TranslateRequest {
    std::wstring backend = L"codebuddy"; // codebuddy | claude | codex | agy | grok
    std::wstring model = L"(default)";
    std::wstring effort = L"low"; // low | medium | high | xhigh | max
    std::wstring targetLang = L"auto"; // auto | zh-CN | en
    std::wstring text;
    std::wstring customPrompt;         // optional full prompt override for structured/layout OCR translation
    bool usePrewarm = true;
};

struct TranslateUpdate {
    uint64_t requestId = 0;
    std::wstring textChunk;
    std::wstring status;
    std::wstring actualModel;
    std::wstring error;
    bool done = false;
    bool ok = false;
};

class LlmCliManager {
public:
    using TranslateCallback = std::function<void(const TranslateUpdate&)>;

    struct ChildProc;

    LlmCliManager();
    ~LlmCliManager();
    LlmCliManager(const LlmCliManager&) = delete;
    LlmCliManager& operator=(const LlmCliManager&) = delete;

    // Discovers CLIs and probes live model catalogs (cached 5 minutes unless force == true).
    // Returns JSON string: {"op":"ok","clis":{...},"fetchedAt":...}
    std::wstring ProbeAllModelsJson(bool force = false);

    // Pre-warms a headless CodeBuddy ACP session when prewarm + codebuddy backend are active.
    void ConfigurePrewarm(bool enabled, const std::wstring& backend, const std::wstring& model, bool wakeFromIdle = false);
    bool IsPrewarmReady() const;

    // Runs a sandboxed read-only translation asynchronously; returns non-zero requestId.
    uint64_t StartTranslate(const TranslateRequest& req, TranslateCallback onUpdate);
    void CancelTranslate(uint64_t requestId);
    void Shutdown();

private:
    struct RuntimeInfo {
        std::wstring bin;
        std::wstring version;
        bool available = false;
    };
    struct ModelOption {
        std::wstring id;
        std::wstring label;
        std::vector<std::wstring> efforts;
    };
    struct CliCatalog {
        std::wstring backend;
        std::wstring bin;
        std::wstring version;
        std::wstring source = L"unavailable";
        std::wstring defaultModel;
        bool available = false;
        std::vector<ModelOption> models;
    };
    struct WarmAcp;

    RuntimeInfo DiscoverCli(const std::wstring& backend, bool allowCache = true);
    CliCatalog ProbeBackend(const std::wstring& backend);
    CliCatalog ProbeCodebuddy(const RuntimeInfo& rt);
    CliCatalog ProbeClaude(const RuntimeInfo& rt);
    CliCatalog ProbeCodex(const RuntimeInfo& rt);
    CliCatalog ProbeAgy(const RuntimeInfo& rt);
    CliCatalog ProbeGrok(const RuntimeInfo& rt);

    bool EnsureWarmAcp(const std::wstring& desiredModel);
    void DestroyWarmAcpLocked();
    void WarmIdleLoop();
    bool RunWarmCodebuddyTranslate(uint64_t id, const TranslateRequest& req, const std::shared_ptr<std::atomic_bool>& cancel,
                                   const TranslateCallback& onUpdate, std::wstring& errorOut);
    bool RunOneShotTranslate(uint64_t id, const TranslateRequest& req, const std::shared_ptr<std::atomic_bool>& cancel,
                             const TranslateCallback& onUpdate, std::wstring& errorOut);

    std::wstring ResolveBackendDefaultModel(const std::wstring& backend);

    std::atomic_bool shuttingDown_{false};
    std::atomic<uint64_t> nextRequestId_{1};

    mutable std::mutex runtimeMutex_;
    std::map<std::wstring, std::pair<ULONGLONG, RuntimeInfo>> runtimeCache_;

    std::mutex catalogMutex_;
    ULONGLONG catalogAtMs_ = 0;
    std::wstring cachedCatalogJson_;
    std::map<std::wstring, std::wstring> defaultModels_;

    mutable std::mutex warmMutex_;
    std::condition_variable warmCv_;
    std::unique_ptr<WarmAcp> warm_;
    bool prewarmEnabled_ = false;
    bool warmIdleReclaimed_ = false;
    std::wstring prewarmBackend_ = L"codebuddy";
    std::wstring prewarmModel_ = L"(default)";
    std::mutex prewarmSpawnMutex_;
    std::atomic_bool prewarmBusy_{false};
    std::thread prewarmThread_;
    std::thread warmIdleThread_;

    struct WorkerEntry {
        std::thread thread;
        std::shared_ptr<std::atomic_bool> done;
    };
    std::mutex jobsMutex_;
    std::map<uint64_t, std::shared_ptr<std::atomic_bool>> activeCancels_;
    std::vector<WorkerEntry> workers_;
};

} // namespace atrium
