// AI Agent session scanner (Claude Code, CodeBuddy, Codex, Antigravity, WorkBuddy)
// plus Named Pipe hook bridge & interactive PreToolUse approvals for Claude Code.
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

struct AgentSession {
    std::wstring tool;        // "claude" | "codebuddy" | "codex" | "agy" | "workbuddy"
    std::wstring displayName; // "Claude Code" | "CodeBuddy" | ...
    std::wstring status;      // "running" | "waiting" | "idle"
    std::wstring detail;
    std::wstring version;
    DWORD pid = 0;
    uint64_t updatedAtMs = 0;
    bool supportsHooks = false;
};

struct AgentApproval {
    uint64_t id = 0;
    std::wstring tool;
    std::wstring toolName;
    std::wstring summary;
    std::wstring cwd;
    uint64_t createdAtMs = 0;
};

// Headless CLI hook entrypoint invoked via: Atrium.exe --agent-hook <tool> <event>
int RunAgentHookClient(const std::wstring& tool, const std::wstring& event);

class AgentMonitor {
public:
    AgentMonitor();
    ~AgentMonitor();
    AgentMonitor(const AgentMonitor&) = delete;
    AgentMonitor& operator=(const AgentMonitor&) = delete;

    std::function<void()> onUpdated;

    void Apply(bool enabled);
    void Shutdown();

    std::vector<AgentSession> Sessions() const;
    std::vector<AgentApproval> PendingApprovals() const;
    void ResolveApproval(uint64_t id, bool allow);

    bool IsClaudeHooksInstalled() const;
    bool SetClaudeHooks(bool install, std::wstring& messageOut);
    std::wstring StatusJson() const;

private:
    struct PendingWait {
        AgentApproval info;
        std::mutex m;
        std::condition_variable cv;
        bool resolved = false;
        bool allow = true;
    };

    void RunScanner();
    void RunPipeServer();
    void HandleHookClient(HANDLE pipe);
    std::wstring ProcessHookJson(const std::wstring& jsonLine);
    std::vector<AgentSession> ScanOnce() const;

    std::atomic_bool shuttingDown_{false};
    std::atomic_bool enabled_{true};
    std::atomic<uint64_t> nextApprovalId_{1};

    mutable std::mutex stateMutex_;
    std::vector<AgentSession> scannedSessions_;
    std::map<std::wstring, std::pair<std::wstring, uint64_t>> hookActivity_; // tool -> (detail, tick)
    std::vector<std::shared_ptr<PendingWait>> pending_;

    std::mutex startMutex_;
    HANDLE stopEvent_ = nullptr;
    std::thread scanThread_;
    std::thread pipeThread_;
    std::vector<std::thread> clientThreads_;
};

} // namespace atrium
