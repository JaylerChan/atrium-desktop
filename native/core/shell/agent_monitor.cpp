#include "shell/agent_monitor.h"

#include "log.h"
#include "win32_path.h"

#include <shlobj.h>
#include <tlhelp32.h>
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>

#include <algorithm>
#include <chrono>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>

namespace json = winrt::Windows::Data::Json;

namespace atrium {

namespace {

std::wstring AgentHookPipeName()
{
    DWORD session = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &session);
    return L"\\\\.\\pipe\\Atrium.AgentHook." + std::to_wstring(session);
}

std::string WideToUtf8(const std::wstring& w)
{
    if (w.empty())
        return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0)
        return {};
    std::string out(size_t(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::wstring Utf8ToWide(const std::string& s)
{
    if (s.empty())
        return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    if (n <= 0)
        return {};
    std::wstring out(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), out.data(), n);
    return out;
}

std::wstring UserProfileDir()
{
    PWSTR p = nullptr;
    std::wstring out;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Profile, 0, nullptr, &p)) && p) {
        out = p;
        CoTaskMemFree(p);
    }
    return out;
}

std::wstring BaseNameOf(const std::wstring& p)
{
    if (p.empty())
        return {};
    const std::filesystem::path fp(p);
    std::wstring name = fp.filename().wstring();
    return name.empty() ? p : name;
}

bool IsPidAlive(DWORD pid)
{
    if (pid == 0)
        return false;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h)
        return false;
    DWORD code = 0;
    const bool ok = GetExitCodeProcess(h, &code) && code == STILL_ACTIVE;
    CloseHandle(h);
    return ok;
}

std::wstring ReadTextFileUtf8(const std::filesystem::path& p, size_t maxBytes = 1024 * 1024)
{
    std::ifstream f(p, std::ios::binary);
    if (!f)
        return {};
    std::string bytes;
    bytes.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    if (bytes.size() > maxBytes)
        bytes.resize(maxBytes);
    if (bytes.size() >= 3 && static_cast<unsigned char>(bytes[0]) == 0xEF && static_cast<unsigned char>(bytes[1]) == 0xBB &&
        static_cast<unsigned char>(bytes[2]) == 0xBF)
        bytes.erase(0, 3);
    return Utf8ToWide(bytes);
}

std::wstring JsonStr(const json::JsonObject& o, const wchar_t* key, const std::wstring& def = L"")
{
    if (!o || !o.HasKey(key))
        return def;
    const auto v = o.GetNamedValue(key);
    return v && v.ValueType() == json::JsonValueType::String ? std::wstring(v.GetString()) : def;
}

std::wstring ToLower(std::wstring s)
{
    for (wchar_t& ch : s)
        ch = wchar_t(std::towlower(ch));
    return s;
}

std::map<std::wstring, std::vector<DWORD>> SnapshotProcesses()
{
    std::map<std::wstring, std::vector<DWORD>> out;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE)
        return out;
    PROCESSENTRY32W pe{sizeof(pe)};
    if (Process32FirstW(snap, &pe)) {
        do {
            out[ToLower(pe.szExeFile)].push_back(pe.th32ProcessID);
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return out;
}

std::wstring FormatPrettyJson(const json::JsonObject& obj)
{
    // WinRT JsonObject::Stringify writes compact valid JSON; compact JSON is valid settings.json for Claude Code.
    return std::wstring(obj.Stringify());
}

bool ContainsAtriumHook(const json::JsonObject& hooksObj)
{
    if (!hooksObj)
        return false;
    for (const wchar_t* ev : {L"PreToolUse", L"PostToolUse", L"Notification", L"Stop"}) {
        if (!hooksObj.HasKey(ev))
            continue;
        const auto val = hooksObj.GetNamedValue(ev);
        if (!val || val.ValueType() != json::JsonValueType::Array)
            continue;
        const auto arr = val.GetArray();
        for (const auto& entryVal : arr) {
            if (!entryVal || entryVal.ValueType() != json::JsonValueType::Object)
                continue;
            const auto entryObj = entryVal.GetObject();
            if (!entryObj.HasKey(L"hooks") || entryObj.GetNamedValue(L"hooks").ValueType() != json::JsonValueType::Array)
                continue;
            for (const auto& hVal : entryObj.GetNamedArray(L"hooks")) {
                if (!hVal || hVal.ValueType() != json::JsonValueType::Object)
                    continue;
                const std::wstring cmd = JsonStr(hVal.GetObject(), L"command");
                if (cmd.find(L"--agent-hook") != std::wstring::npos)
                    return true;
            }
        }
    }
    return false;
}

void StripAtriumHooksFromArray(const json::JsonArray& arr)
{
    for (int i = int(arr.Size()) - 1; i >= 0; --i) {
        const auto item = arr.GetAt(uint32_t(i));
        if (!item || item.ValueType() != json::JsonValueType::Object)
            continue;
        const auto obj = item.GetObject();
        if (!obj.HasKey(L"hooks") || obj.GetNamedValue(L"hooks").ValueType() != json::JsonValueType::Array)
            continue;
        bool hasAtrium = false;
        for (const auto& hVal : obj.GetNamedArray(L"hooks")) {
            if (hVal && hVal.ValueType() == json::JsonValueType::Object) {
                if (JsonStr(hVal.GetObject(), L"command").find(L"--agent-hook") != std::wstring::npos) {
                    hasAtrium = true;
                    break;
                }
            }
        }
        if (hasAtrium)
            arr.RemoveAt(uint32_t(i));
    }
}

std::wstring BuildToolSummary(const json::JsonObject& payload)
{
    const std::wstring toolName = JsonStr(payload, L"tool_name");
    std::wstring summary = toolName;
    if (payload && payload.HasKey(L"tool_input") && payload.GetNamedValue(L"tool_input").ValueType() == json::JsonValueType::Object) {
        const auto inp = payload.GetNamedObject(L"tool_input");
        for (const wchar_t* k : {L"command", L"file_path", L"path", L"pattern", L"query", L"url", L"description"}) {
            const std::wstring v = JsonStr(inp, k);
            if (!v.empty()) {
                if (!summary.empty())
                    summary += L": ";
                summary += v.size() > 140 ? v.substr(0, 140) + L"…" : v;
                break;
            }
        }
    }
    if (summary.empty())
        summary = JsonStr(payload, L"message", L"Agent permission request");
    return summary;
}

} // namespace

int RunAgentHookClient(const std::wstring& tool, const std::wstring& event)
{
    // Read stdin JSON only if redirected (pipe or disk file) so manual execution never hangs.
    std::string stdinJson;
    HANDLE hIn = GetStdHandle(STD_INPUT_HANDLE);
    if (hIn && hIn != INVALID_HANDLE_VALUE) {
        const DWORD ftype = GetFileType(hIn);
        if (ftype == FILE_TYPE_PIPE || ftype == FILE_TYPE_DISK) {
            char buf[4096];
            DWORD read = 0;
            while (stdinJson.size() < 262144 && ReadFile(hIn, buf, sizeof(buf), &read, nullptr) && read > 0)
                stdinJson.append(buf, buf + read);
        }
    }

    json::JsonObject env;
    env.SetNamedValue(L"tool", json::JsonValue::CreateStringValue(tool.empty() ? L"claude" : tool));
    env.SetNamedValue(L"event", json::JsonValue::CreateStringValue(event));
    json::JsonObject payload{nullptr};
    if (!stdinJson.empty() && json::JsonObject::TryParse(Utf8ToWide(stdinJson), payload))
        env.SetNamedValue(L"payload", payload);

    const std::wstring pipeName = AgentHookPipeName();
    HANDLE pipe = CreateFileW(pipeName.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (pipe == INVALID_HANDLE_VALUE && GetLastError() == ERROR_PIPE_BUSY) {
        if (WaitNamedPipeW(pipeName.c_str(), 1500))
            pipe = CreateFileW(pipeName.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    }
    if (pipe == INVALID_HANDLE_VALUE)
        return 0;

    std::string reqLine = WideToUtf8(std::wstring(env.Stringify())) + "\n";
    DWORD written = 0;
    WriteFile(pipe, reqLine.data(), DWORD(reqLine.size()), &written, nullptr);

    std::string reply;
    char ch = 0;
    DWORD got = 0;
    while (reply.size() < 131072 && ReadFile(pipe, &ch, 1, &got, nullptr) && got == 1) {
        if (ch == '\n')
            break;
        reply.push_back(ch);
    }
    CloseHandle(pipe);

    if (!reply.empty()) {
        json::JsonObject rep{nullptr};
        if (json::JsonObject::TryParse(Utf8ToWide(reply), rep)) {
            const std::wstring outStr = JsonStr(rep, L"stdout");
            if (!outStr.empty()) {
                const std::string outUtf8 = WideToUtf8(outStr);
                HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
                if (hOut && hOut != INVALID_HANDLE_VALUE) {
                    DWORD w2 = 0;
                    WriteFile(hOut, outUtf8.data(), DWORD(outUtf8.size()), &w2, nullptr);
                }
            }
        }
    }
    return 0;
}

AgentMonitor::AgentMonitor() : stopEvent_(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}

AgentMonitor::~AgentMonitor()
{
    Shutdown();
    if (stopEvent_) {
        CloseHandle(stopEvent_);
        stopEvent_ = nullptr;
    }
}

void AgentMonitor::Apply(bool enabled)
{
    const bool prev = enabled_.exchange(enabled);
    if (enabled && (!scanThread_.joinable() || !prev)) {
        std::lock_guard g(startMutex_);
        if (!shuttingDown_.load()) {
            ResetEvent(stopEvent_);
            if (!scanThread_.joinable())
                scanThread_ = std::thread([this] { RunScanner(); });
            if (!pipeThread_.joinable())
                pipeThread_ = std::thread([this] { RunPipeServer(); });
        }
    } else if (!enabled && prev) {
        if (onUpdated)
            onUpdated();
    }
}

void AgentMonitor::Shutdown()
{
    shuttingDown_.store(true);
    if (stopEvent_)
        SetEvent(stopEvent_);

    {
        std::lock_guard g(stateMutex_);
        for (const auto& w : pending_) {
            std::lock_guard wg(w->m);
            w->resolved = true;
            w->allow = true;
            w->cv.notify_all();
        }
        pending_.clear();
    }

    // Wake blocking ConnectNamedPipe cleanly by opening a dummy connection.
    HANDLE wake = CreateFileW(AgentHookPipeName().c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (wake != INVALID_HANDLE_VALUE)
        CloseHandle(wake);

    std::lock_guard g(startMutex_);
    if (scanThread_.joinable())
        scanThread_.join();
    if (pipeThread_.joinable())
        pipeThread_.join();
    for (auto& t : clientThreads_) {
        if (t.joinable())
            t.join();
    }
    clientThreads_.clear();
}

void AgentMonitor::RunScanner()
{
    while (!shuttingDown_.load()) {
        if (enabled_.load()) {
            auto scanned = ScanOnce();
            bool changed = false;
            {
                std::lock_guard g(stateMutex_);
                if (scanned.size() != scannedSessions_.size()) {
                    changed = true;
                } else {
                    for (size_t i = 0; i < scanned.size(); ++i) {
                        if (scanned[i].tool != scannedSessions_[i].tool || scanned[i].status != scannedSessions_[i].status ||
                            scanned[i].detail != scannedSessions_[i].detail) {
                            changed = true;
                            break;
                        }
                    }
                }
                scannedSessions_ = std::move(scanned);
            }
            if (changed && onUpdated)
                onUpdated();
        }
        bool isIdle = true;
        {
            std::lock_guard g(stateMutex_);
            isIdle = scannedSessions_.empty();
            if (isIdle && !hookActivity_.empty()) {
                const uint64_t nowTick = GetTickCount64();
                for (const auto& [tool, entry] : hookActivity_) {
                    (void)tool;
                    if (nowTick >= entry.second && (nowTick - entry.second) < 60000ULL) {
                        isIdle = false;
                        break;
                    }
                }
            }
        }
        const DWORD waitMs = (enabled_.load() && !isIdle) ? 4000u : 8000u;
        if (WaitForSingleObject(stopEvent_, waitMs) == WAIT_OBJECT_0)
            break;
    }
}

void AgentMonitor::RunPipeServer()
{
    const std::wstring pipeName = AgentHookPipeName();
    while (!shuttingDown_.load()) {
        HANDLE pipe = CreateNamedPipeW(pipeName.c_str(), PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
                                       PIPE_UNLIMITED_INSTANCES, 16384, 65536, 0, nullptr);
        if (pipe == INVALID_HANDLE_VALUE) {
            Sleep(300);
            continue;
        }
        const BOOL connected = ConnectNamedPipe(pipe, nullptr) ? TRUE : (GetLastError() == ERROR_PIPE_CONNECTED);
        if (!connected || shuttingDown_.load()) {
            CloseHandle(pipe);
            if (shuttingDown_.load())
                break;
            continue;
        }
        std::lock_guard g(startMutex_);
        if (shuttingDown_.load()) {
            CloseHandle(pipe);
            break;
        }
        // Reap older client threads if list grows.
        if (clientThreads_.size() > 16) {
            for (auto& t : clientThreads_)
                if (t.joinable())
                    t.detach();
            clientThreads_.clear();
        }
        clientThreads_.emplace_back([this, pipe] { HandleHookClient(pipe); });
    }
}

void AgentMonitor::HandleHookClient(HANDLE pipe)
{
    std::string line;
    char ch = 0;
    DWORD got = 0;
    while (line.size() < 262144 && ReadFile(pipe, &ch, 1, &got, nullptr) && got == 1) {
        if (ch == '\n')
            break;
        line.push_back(ch);
    }

    const std::wstring replyJson = ProcessHookJson(Utf8ToWide(line)) + L"\n";
    const std::string replyUtf8 = WideToUtf8(replyJson);
    DWORD wrote = 0;
    WriteFile(pipe, replyUtf8.data(), DWORD(replyUtf8.size()), &wrote, nullptr);
    FlushFileBuffers(pipe);
    DisconnectNamedPipe(pipe);
    CloseHandle(pipe);
}

std::wstring AgentMonitor::ProcessHookJson(const std::wstring& jsonLine)
{
    json::JsonObject env{nullptr};
    if (!json::JsonObject::TryParse(jsonLine, env))
        return L"{}";

    const std::wstring tool = JsonStr(env, L"tool", L"claude");
    const std::wstring event = JsonStr(env, L"event");
    json::JsonObject payload{nullptr};
    if (env.HasKey(L"payload") && env.GetNamedValue(L"payload").ValueType() == json::JsonValueType::Object)
        payload = env.GetNamedObject(L"payload");

    const std::wstring detail = BuildToolSummary(payload);
    {
        std::lock_guard g(stateMutex_);
        hookActivity_[tool] = {event + L": " + detail, GetTickCount64()};
    }

    if (event == L"PreToolUse" && enabled_.load() && !shuttingDown_.load()) {
        auto wait = std::make_shared<PendingWait>();
        wait->info.id = nextApprovalId_.fetch_add(1);
        wait->info.tool = tool;
        wait->info.toolName = JsonStr(payload, L"tool_name", L"Tool");
        wait->info.summary = detail;
        wait->info.cwd = BaseNameOf(JsonStr(payload, L"cwd"));
        wait->info.createdAtMs = GetTickCount64();

        {
            std::lock_guard g(stateMutex_);
            pending_.push_back(wait);
        }
        if (onUpdated)
            onUpdated();

        bool allow = true;
        bool answered = false;
        {
            std::unique_lock lk(wait->m);
            answered = wait->cv.wait_for(lk, std::chrono::seconds(60), [&] { return wait->resolved || shuttingDown_.load(); });
            allow = wait->allow;
        }

        {
            std::lock_guard g(stateMutex_);
            std::erase_if(pending_, [&](const std::shared_ptr<PendingWait>& p) { return p->info.id == wait->info.id; });
        }
        if (onUpdated)
            onUpdated();

        if (answered && !shuttingDown_.load()) {
            json::JsonObject hookSpec;
            hookSpec.SetNamedValue(L"hookEventName", json::JsonValue::CreateStringValue(L"PreToolUse"));
            hookSpec.SetNamedValue(L"permissionDecision", json::JsonValue::CreateStringValue(allow ? L"allow" : L"deny"));
            hookSpec.SetNamedValue(L"permissionDecisionReason",
                                   json::JsonValue::CreateStringValue(allow ? L"Approved from Atrium Dynamic Island" : L"Denied from Atrium Dynamic Island"));
            json::JsonObject outObj;
            outObj.SetNamedValue(L"hookSpecificOutput", hookSpec);

            json::JsonObject rep;
            rep.SetNamedValue(L"stdout", json::JsonValue::CreateStringValue(outObj.Stringify()));
            return std::wstring(rep.Stringify());
        }
        return L"{}";
    }

    if (onUpdated)
        onUpdated();
    return L"{}";
}

std::vector<AgentSession> AgentMonitor::ScanOnce() const
{
    std::vector<AgentSession> out;
    const std::wstring home = UserProfileDir();
    if (home.empty())
        return out;
    const std::filesystem::path homePath(home);
    const auto procs = SnapshotProcesses();
    const uint64_t nowMs = GetTickCount64();
    std::error_code ec;

    // 1. Claude Code (~/.claude/sessions/*.json)
    {
        const auto dir = homePath / L".claude" / L"sessions";
        if (std::filesystem::exists(dir, ec)) {
            for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
                if (!entry.is_regular_file() || entry.path().extension() != L".json")
                    continue;
                json::JsonObject obj{nullptr};
                if (!json::JsonObject::TryParse(ReadTextFileUtf8(entry.path(), 32768), obj))
                    continue;
                const DWORD pid = obj.HasKey(L"pid") && obj.GetNamedValue(L"pid").ValueType() == json::JsonValueType::Number
                                      ? DWORD(obj.GetNamedNumber(L"pid"))
                                      : 0;
                if (!IsPidAlive(pid))
                    continue;
                AgentSession s;
                s.tool = L"claude";
                s.displayName = L"Claude Code";
                s.detail = BaseNameOf(JsonStr(obj, L"cwd"));
                s.version = JsonStr(obj, L"version");
                s.pid = pid;
                s.supportsHooks = true;
                s.status = L"running";
                s.updatedAtMs = nowMs;
                out.push_back(std::move(s));
            }
        }
    }

    // 2. CodeBuddy (~/.codebuddy/sessions/*.json)
    {
        const auto dir = homePath / L".codebuddy" / L"sessions";
        if (std::filesystem::exists(dir, ec)) {
            for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
                if (!entry.is_regular_file() || entry.path().extension() != L".json")
                    continue;
                json::JsonObject obj{nullptr};
                if (!json::JsonObject::TryParse(ReadTextFileUtf8(entry.path(), 32768), obj))
                    continue;
                const DWORD pid = obj.HasKey(L"pid") && obj.GetNamedValue(L"pid").ValueType() == json::JsonValueType::Number
                                      ? DWORD(obj.GetNamedNumber(L"pid"))
                                      : 0;
                if (!IsPidAlive(pid))
                    continue;
                AgentSession s;
                s.tool = L"codebuddy";
                s.displayName = L"CodeBuddy";
                s.detail = BaseNameOf(JsonStr(obj, L"cwd"));
                s.pid = pid;
                s.status = L"running";
                s.updatedAtMs = nowMs;
                out.push_back(std::move(s));
            }
        }
    }

    // 3. Codex (codex.exe / ~/.codex/sessions)
    if (procs.contains(L"codex.exe")) {
        AgentSession s;
        s.tool = L"codex";
        s.displayName = L"Codex";
        s.pid = procs.at(L"codex.exe").front();
        s.status = L"running";
        s.detail = L"Active process";
        s.updatedAtMs = nowMs;
        out.push_back(std::move(s));
    }

    // 4. Antigravity (agy.exe / Antigravity.exe)
    if (procs.contains(L"antigravity.exe") || procs.contains(L"agy.exe")) {
        const auto& pids = procs.contains(L"antigravity.exe") ? procs.at(L"antigravity.exe") : procs.at(L"agy.exe");
        AgentSession s;
        s.tool = L"agy";
        s.displayName = L"Antigravity";
        s.pid = pids.front();
        s.status = L"running";
        s.detail = L"Active session";
        s.updatedAtMs = nowMs;
        out.push_back(std::move(s));
    }

    // 5. WorkBuddy (WorkBuddy.exe in older builds, WorkBuddy-app.exe in current ones)
    const auto wbExe = procs.find(L"workbuddy.exe");
    const auto wbAppExe = procs.find(L"workbuddy-app.exe");
    if (wbExe != procs.end() || wbAppExe != procs.end()) {
        const auto& wbPids = (wbExe != procs.end()) ? wbExe->second : wbAppExe->second;
        AgentSession s;
        s.tool = L"workbuddy";
        s.displayName = L"WorkBuddy";
        s.pid = wbPids.front();
        s.status = L"running";
        s.detail = L"Active desktop";
        s.updatedAtMs = nowMs;
        out.push_back(std::move(s));
    }

    return out;
}

std::vector<AgentSession> AgentMonitor::Sessions() const
{
    std::lock_guard g(stateMutex_);
    auto res = scannedSessions_;
    for (auto& s : res) {
        if (const auto it = hookActivity_.find(s.tool); it != hookActivity_.end() && (GetTickCount64() - it->second.second) < 60000)
            s.detail = it->second.first;
        for (const auto& p : pending_) {
            if (p->info.tool == s.tool) {
                s.status = L"waiting";
                s.detail = p->info.summary;
                break;
            }
        }
    }
    return res;
}

std::vector<AgentApproval> AgentMonitor::PendingApprovals() const
{
    std::vector<AgentApproval> out;
    std::lock_guard g(stateMutex_);
    out.reserve(pending_.size());
    for (const auto& p : pending_)
        out.push_back(p->info);
    return out;
}

void AgentMonitor::ResolveApproval(uint64_t id, bool allow)
{
    std::shared_ptr<PendingWait> target;
    {
        std::lock_guard g(stateMutex_);
        for (const auto& p : pending_) {
            if (p->info.id == id) {
                target = p;
                break;
            }
        }
    }
    if (target) {
        std::lock_guard wg(target->m);
        target->allow = allow;
        target->resolved = true;
        target->cv.notify_all();
    }
}

bool AgentMonitor::IsClaudeHooksInstalled() const
{
    const std::wstring home = UserProfileDir();
    if (home.empty())
        return false;
    const auto cfg = std::filesystem::path(home) / L".claude" / L"settings.json";
    std::error_code ec;
    if (!std::filesystem::exists(cfg, ec))
        return false;
    json::JsonObject root{nullptr};
    if (!json::JsonObject::TryParse(ReadTextFileUtf8(cfg), root))
        return false;
    if (!root.HasKey(L"hooks") || root.GetNamedValue(L"hooks").ValueType() != json::JsonValueType::Object)
        return false;
    return ContainsAtriumHook(root.GetNamedObject(L"hooks"));
}

bool AgentMonitor::SetClaudeHooks(bool install, std::wstring& messageOut)
{
    const std::wstring home = UserProfileDir();
    if (home.empty()) {
        messageOut = L"Profile folder not found";
        return false;
    }
    const auto dir = std::filesystem::path(home) / L".claude";
    const auto cfg = dir / L"settings.json";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);

    json::JsonObject root;
    if (std::filesystem::exists(cfg, ec)) {
        const std::wstring raw = ReadTextFileUtf8(cfg);
        if (!raw.empty() && !json::JsonObject::TryParse(raw, root)) {
            messageOut = L"Existing .claude/settings.json is not valid JSON";
            return false;
        }
        const auto bak = dir / L"settings.json.atrium.bak";
        if (!std::filesystem::exists(bak, ec))
            std::filesystem::copy_file(cfg, bak, ec);
    }

    json::JsonObject hooks;
    if (root.HasKey(L"hooks") && root.GetNamedValue(L"hooks").ValueType() == json::JsonValueType::Object)
        hooks = root.GetNamedObject(L"hooks");

    const std::wstring exePath = ModulePath();
    auto ensureArr = [&](const wchar_t* ev) {
        json::JsonArray arr;
        if (hooks.HasKey(ev) && hooks.GetNamedValue(ev).ValueType() == json::JsonValueType::Array)
            arr = hooks.GetNamedArray(ev);
        StripAtriumHooksFromArray(arr);
        if (install) {
            json::JsonObject cmdObj;
            cmdObj.SetNamedValue(L"type", json::JsonValue::CreateStringValue(L"command"));
            cmdObj.SetNamedValue(L"command", json::JsonValue::CreateStringValue(L"\"" + exePath + L"\" --agent-hook claude " + ev));

            json::JsonArray innerHooks;
            innerHooks.Append(cmdObj);

            json::JsonObject entryObj;
            entryObj.SetNamedValue(L"hooks", innerHooks);
            arr.Append(entryObj);
        }
        if (arr.Size() > 0)
            hooks.SetNamedValue(ev, arr);
        else if (hooks.HasKey(ev))
            hooks.Remove(ev);
    };

    for (const wchar_t* ev : {L"PreToolUse", L"PostToolUse", L"Notification", L"Stop"})
        ensureArr(ev);

    root.SetNamedValue(L"hooks", hooks);
    const std::string outUtf8 = WideToUtf8(FormatPrettyJson(root)) + "\n";
    std::ofstream out(cfg, std::ios::binary | std::ios::trunc);
    if (!out) {
        messageOut = L"Could not write .claude/settings.json";
        return false;
    }
    out.write(outUtf8.data(), std::streamsize(outUtf8.size()));
    messageOut = install ? L"Claude Code hooks installed" : L"Claude Code hooks removed";
    if (onUpdated)
        onUpdated();
    return true;
}

std::wstring AgentMonitor::StatusJson() const
{
    const auto sessions = Sessions();
    const auto pending = PendingApprovals();
    json::JsonObject root;
    root.SetNamedValue(L"op", json::JsonValue::CreateStringValue(L"ok"));
    root.SetNamedValue(L"claudeHooks", json::JsonValue::CreateBooleanValue(IsClaudeHooksInstalled()));
    root.SetNamedValue(L"pendingCount", json::JsonValue::CreateNumberValue(double(pending.size())));
    json::JsonArray arr;
    for (const auto& s : sessions) {
        json::JsonObject o;
        o.SetNamedValue(L"tool", json::JsonValue::CreateStringValue(s.tool));
        o.SetNamedValue(L"name", json::JsonValue::CreateStringValue(s.displayName));
        o.SetNamedValue(L"status", json::JsonValue::CreateStringValue(s.status));
        o.SetNamedValue(L"detail", json::JsonValue::CreateStringValue(s.detail));
        o.SetNamedValue(L"hooks", json::JsonValue::CreateBooleanValue(s.supportsHooks));
        arr.Append(o);
    }
    root.SetNamedValue(L"sessions", arr);
    return std::wstring(root.Stringify());
}

} // namespace atrium
