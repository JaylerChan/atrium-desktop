#include "shell/llm_cli.h"

#include "log.h"

#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cwchar>
#include <cwctype>
#include <fstream>
#include <set>
#include <sstream>

namespace json = winrt::Windows::Data::Json;

namespace atrium {

namespace {

constexpr ULONGLONG kRuntimeTtlMs = 10ULL * 60 * 1000;
constexpr ULONGLONG kCatalogTtlMs = 5ULL * 60 * 1000;
constexpr DWORD kProbeTimeoutMs = 20000;
constexpr DWORD kTranslateTimeoutMs = 90000;

std::wstring Utf8ToWide(const std::string& s)
{
    if (s.empty())
        return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    if (n <= 0)
        return {};
    std::wstring w(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
    return w;
}

std::string WideToUtf8(const std::wstring& w)
{
    if (w.empty())
        return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0)
        return {};
    std::string s(size_t(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring ToUpper(std::wstring s)
{
    for (wchar_t& ch : s)
        ch = wchar_t(std::towupper(ch));
    return s;
}

std::wstring ToLower(std::wstring s)
{
    for (wchar_t& ch : s)
        ch = wchar_t(std::towlower(ch));
    return s;
}

std::wstring Trim(const std::wstring& s)
{
    size_t b = 0;
    while (b < s.size() && std::iswspace(s[b]))
        ++b;
    size_t e = s.size();
    while (e > b && std::iswspace(s[e - 1]))
        --e;
    return s.substr(b, e - b);
}

std::string TrimUtf8(const std::string& s)
{
    size_t b = 0;
    while (b < s.size() && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n'))
        ++b;
    size_t e = s.size();
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n'))
        --e;
    return s.substr(b, e - b);
}

std::wstring EnvVar(const wchar_t* name)
{
    const DWORD need = GetEnvironmentVariableW(name, nullptr, 0);
    if (need <= 1)
        return {};
    std::wstring buf(need, L'\0');
    const DWORD got = GetEnvironmentVariableW(name, buf.data(), need);
    buf.resize(got);
    return buf;
}

std::wstring TempDir()
{
    wchar_t buf[MAX_PATH]{};
    const DWORD n = GetTempPathW(MAX_PATH, buf);
    if (n > 0 && n < MAX_PATH) {
        std::wstring d(buf, n);
        while (d.size() > 3 && (d.back() == L'\\' || d.back() == L'/'))
            d.pop_back();
        return d;
    }
    return L"C:\\Windows\\Temp";
}

bool FileExists(const std::wstring& path)
{
    const DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring CanonicalPath(const std::wstring& path)
{
    HANDLE f = CreateFileW(path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE)
        return ToLower(path);
    wchar_t buf[1024]{};
    const DWORD got = GetFinalPathNameByHandleW(f, buf, 1024, FILE_NAME_NORMALIZED);
    CloseHandle(f);
    if (got == 0 || got >= 1024)
        return ToLower(path);
    return ToLower(std::wstring(buf, got));
}

struct CaseLess {
    bool operator()(const std::wstring& a, const std::wstring& b) const { return _wcsicmp(a.c_str(), b.c_str()) < 0; }
};

std::vector<std::wstring> SplitPath(const std::wstring& list, wchar_t sep)
{
    std::vector<std::wstring> out;
    size_t start = 0;
    while (start <= list.size()) {
        size_t pos = list.find(sep, start);
        if (pos == std::wstring::npos)
            pos = list.size();
        std::wstring item = Trim(list.substr(start, pos - start));
        if (!item.empty())
            out.push_back(std::move(item));
        if (pos == list.size())
            break;
        start = pos + 1;
    }
    return out;
}

// Isolated child environment mirroring LLM_in_Work/server/config.js spawnEnv().
std::map<std::wstring, std::wstring, CaseLess> BuildCliEnvMap()
{
    std::map<std::wstring, std::wstring, CaseLess> env;
    LPWCH strings = GetEnvironmentStringsW();
    if (strings) {
        for (const wchar_t* p = strings; *p;) {
            const std::wstring entry(p);
            p += entry.size() + 1;
            if (entry.empty() || entry[0] == L'=')
                continue;
            const size_t eq = entry.find(L'=');
            if (eq == std::wstring::npos || eq == 0)
                continue;
            env[entry.substr(0, eq)] = entry.substr(eq + 1);
        }
        FreeEnvironmentStringsW(strings);
    }

    static const std::set<std::wstring> kStripExact = {
        L"CLAUDECODE",
        L"XAI_API_KEY",
        L"GROK_CODE_XAI_API_KEY",
        L"ACC_IDE_TYPE",
        L"ACC_USER_ID",
    };
    for (auto it = env.begin(); it != env.end();) {
        const std::wstring up = ToUpper(it->first);
        if (kStripExact.contains(up) || up.starts_with(L"WORKBUDDY_") || up.starts_with(L"ACC_PRODUCT_CONFIG") || up.starts_with(L"CODEBUDDY_")) {
            it = env.erase(it);
        } else {
            ++it;
        }
    }

    std::wstring pathVal;
    if (auto it = env.find(L"PATH"); it != env.end()) {
        pathVal = it->second;
        env.erase(it);
    }
    std::vector<std::wstring> pathParts = SplitPath(pathVal, L';');
    const std::wstring home = EnvVar(L"USERPROFILE");
    const std::wstring appData = EnvVar(L"APPDATA");
    const std::wstring localAppData = EnvVar(L"LOCALAPPDATA");
    if (!home.empty()) {
        pathParts.push_back(home + L"\\.local\\bin");
        pathParts.push_back(home + L"\\.gemini\\bin");
        pathParts.push_back(home + L"\\.grok\\bin");
    }
    if (!appData.empty())
        pathParts.push_back(appData + L"\\npm");
    if (!localAppData.empty()) {
        pathParts.push_back(localAppData + L"\\Programs\\OpenAI\\Codex\\bin");
        pathParts.push_back(localAppData + L"\\agy\\bin");
    }

    std::set<std::wstring> seenDirs;
    std::wstring mergedPath;
    for (const auto& dir : pathParts) {
        const std::wstring key = ToLower(dir);
        if (seenDirs.insert(key).second) {
            if (!mergedPath.empty())
                mergedPath += L';';
            mergedPath += dir;
        }
    }
    env[L"PATH"] = std::move(mergedPath);
    env[L"NO_COLOR"] = L"1";

    auto addNoProxy = [&](const wchar_t* key) {
        std::wstring cur = env.contains(key) ? env[key] : L"";
        std::vector<std::wstring> parts = SplitPath(cur, L',');
        for (const wchar_t* host : {L"localhost", L"127.0.0.1", L"::1"}) {
            bool present = false;
            for (const auto& p : parts)
                if (_wcsicmp(p.c_str(), host) == 0)
                    present = true;
            if (!present)
                parts.push_back(host);
        }
        std::wstring joined;
        for (const auto& p : parts) {
            if (!joined.empty())
                joined += L',';
            joined += p;
        }
        env[key] = std::move(joined);
    };
    addNoProxy(L"NO_PROXY");
    addNoProxy(L"no_proxy");
    return env;
}

std::wstring BuildEnvBlock(const std::map<std::wstring, std::wstring, CaseLess>& env)
{
    std::wstring block;
    for (const auto& [k, v] : env) {
        block += k;
        block += L'=';
        block += v;
        block += L'\0';
    }
    block += L'\0';
    return block;
}

std::wstring QuoteArg(const std::wstring& a)
{
    if (!a.empty() && a.find_first_of(L" \t\n\v\"") == std::wstring::npos)
        return a;
    std::wstring out = L"\"";
    size_t bs = 0;
    for (wchar_t ch : a) {
        if (ch == L'\\') {
            ++bs;
        } else if (ch == L'"') {
            out.append(bs * 2 + 1, L'\\');
            out.push_back(L'"');
            bs = 0;
        } else {
            out.append(bs, L'\\');
            bs = 0;
            out.push_back(ch);
        }
    }
    out.append(bs * 2, L'\\');
    out.push_back(L'"');
    return out;
}

std::wstring CmdExePath()
{
    wchar_t sys[MAX_PATH]{};
    const UINT n = GetSystemDirectoryW(sys, MAX_PATH);
    if (n > 0 && n < MAX_PATH)
        return std::wstring(sys, n) + L"\\cmd.exe";
    return L"C:\\Windows\\System32\\cmd.exe";
}

struct Semver {
    int major = 0, minor = 0, patch = 0;
    std::vector<std::wstring> pre;
    bool valid = false;
};

Semver ParseSemver(const std::wstring& text)
{
    Semver sv;
    for (size_t i = 0; i < text.size(); ++i) {
        if (!std::iswdigit(text[i]))
            continue;
        if (i > 0 && (std::iswalnum(text[i - 1]) || text[i - 1] == L'.'))
            continue;
        size_t p = i;
        int nums[3]{};
        bool ok = true;
        for (int idx = 0; idx < 3; ++idx) {
            if (p >= text.size() || !std::iswdigit(text[p])) {
                ok = false;
                break;
            }
            int val = 0;
            while (p < text.size() && std::iswdigit(text[p])) {
                val = val * 10 + (text[p] - L'0');
                ++p;
            }
            nums[idx] = val;
            if (idx < 2) {
                if (p >= text.size() || text[p] != L'.') {
                    ok = false;
                    break;
                }
                ++p;
            }
        }
        if (!ok)
            continue;
        sv.major = nums[0];
        sv.minor = nums[1];
        sv.patch = nums[2];
        sv.valid = true;
        if (p < text.size() && text[p] == L'-') {
            ++p;
            const size_t start = p;
            while (p < text.size() && (std::iswalnum(text[p]) || text[p] == L'.'))
                ++p;
            if (p > start)
                sv.pre = SplitPath(text.substr(start, p - start), L'.');
        }
        return sv;
    }
    return sv;
}

int CompareSemver(const Semver& a, const Semver& b)
{
    if (!a.valid || !b.valid)
        return a.valid ? 1 : b.valid ? -1 : 0;
    if (a.major != b.major)
        return a.major - b.major;
    if (a.minor != b.minor)
        return a.minor - b.minor;
    if (a.patch != b.patch)
        return a.patch - b.patch;
    if (a.pre.empty() || b.pre.empty())
        return b.pre.empty() ? (a.pre.empty() ? 0 : -1) : 1;
    const size_t n = std::max(a.pre.size(), b.pre.size());
    for (size_t i = 0; i < n; ++i) {
        if (i >= a.pre.size())
            return -1;
        if (i >= b.pre.size())
            return 1;
        const auto& pa = a.pre[i];
        const auto& pb = b.pre[i];
        if (pa == pb)
            continue;
        const bool na = !pa.empty() && std::all_of(pa.begin(), pa.end(), ::iswdigit);
        const bool nb = !pb.empty() && std::all_of(pb.begin(), pb.end(), ::iswdigit);
        if (na && nb)
            return std::stoi(pa) - std::stoi(pb);
        if (na != nb)
            return na ? -1 : 1;
        return pa < pb ? -1 : 1;
    }
    return 0;
}

std::wstring FormatVersionText(const Semver& sv)
{
    if (!sv.valid)
        return {};
    std::wstring out = std::to_wstring(sv.major) + L"." + std::to_wstring(sv.minor) + L"." + std::to_wstring(sv.patch);
    for (size_t i = 0; i < sv.pre.size(); ++i) {
        out += (i == 0 ? L"-" : L".");
        out += sv.pre[i];
    }
    return out;
}

std::wstring JsonStr(const json::JsonObject& o, const wchar_t* key)
{
    if (!o.HasKey(key))
        return {};
    const auto v = o.GetNamedValue(key);
    return v.ValueType() == json::JsonValueType::String ? std::wstring(v.GetString()) : std::wstring{};
}

json::JsonObject JsonObj(const json::JsonObject& o, const wchar_t* key)
{
    if (!o.HasKey(key))
        return json::JsonObject{nullptr};
    const auto v = o.GetNamedValue(key);
    return v.ValueType() == json::JsonValueType::Object ? v.GetObject() : json::JsonObject{nullptr};
}

std::wstring CodexConfigDefaultModel()
{
    std::wstring root = EnvVar(L"CODEX_HOME");
    if (root.empty()) {
        const std::wstring home = EnvVar(L"USERPROFILE");
        if (!home.empty())
            root = home + L"\\.codex";
    }
    if (root.empty())
        return {};
    std::ifstream in(root + L"\\config.toml", std::ios::binary);
    if (!in)
        return {};
    std::string line;
    while (std::getline(in, line)) {
        const std::string t = TrimUtf8(line);
        if (t.rfind("model", 0) != 0)
            continue;
        size_t pos = 5;
        while (pos < t.size() && (t[pos] == ' ' || t[pos] == '\t'))
            ++pos;
        if (pos >= t.size() || t[pos] != '=')
            continue;
        const size_t q1 = t.find('"', pos + 1);
        if (q1 == std::string::npos)
            continue;
        const size_t q2 = t.find('"', q1 + 1);
        if (q2 != std::string::npos && q2 > q1 + 1)
            return Utf8ToWide(t.substr(q1 + 1, q2 - q1 - 1));
    }
    return {};
}

bool ContainsCjk(const std::wstring& text)
{
    for (wchar_t ch : text) {
        if ((ch >= 0x4E00 && ch <= 0x9FFF) || (ch >= 0x3400 && ch <= 0x4DBF))
            return true;
    }
    return false;
}

std::wstring BuildTranslatePrompt(const TranslateRequest& req)
{
    if (!req.customPrompt.empty())
        return req.customPrompt;

    std::wstring targetDesc;
    if (req.targetLang == L"zh-CN")
        targetDesc = L"Simplified Chinese";
    else if (req.targetLang == L"en")
        targetDesc = L"natural English";
    else
        targetDesc = ContainsCjk(req.text) ? L"natural English" : L"natural Simplified Chinese";

    return L"Translate the following text into " + targetDesc +
           L". Output ONLY the translated text without explanations, quotes, markdown fences, or extra notes. "
           L"Do not run any tools or read any files.\n\nText:\n" +
           req.text;
}

constexpr wchar_t kSystemPrompt[] =
    L"You are a fast, accurate translation engine embedded in Atrium Desktop. Output ONLY the final translation without commentary, markdown wrappers, or tool calls.";

} // namespace

struct LlmCliManager::ChildProc {
    HANDLE job = nullptr;
    HANDLE process = nullptr;
    HANDLE stdinWrite = nullptr;
    HANDLE stdoutRead = nullptr;
    std::string readBuf;

    ~ChildProc() { Close(); }

    void Close()
    {
        if (stdinWrite) {
            CloseHandle(stdinWrite);
            stdinWrite = nullptr;
        }
        if (stdoutRead) {
            CloseHandle(stdoutRead);
            stdoutRead = nullptr;
        }
        if (process) {
            CloseHandle(process);
            process = nullptr;
        }
        if (job) {
            TerminateJobObject(job, 1);
            CloseHandle(job);
            job = nullptr;
        }
    }

    bool Alive() const { return process && WaitForSingleObject(process, 0) == WAIT_TIMEOUT; }

    bool WriteAll(const std::string& utf8)
    {
        if (!stdinWrite)
            return false;
        size_t off = 0;
        while (off < utf8.size()) {
            DWORD wrote = 0;
            const DWORD chunk = DWORD(std::min<size_t>(utf8.size() - off, 32768));
            if (!WriteFile(stdinWrite, utf8.data() + off, chunk, &wrote, nullptr) || wrote == 0)
                return false;
            off += wrote;
        }
        return true;
    }

    void CloseStdin()
    {
        if (stdinWrite) {
            CloseHandle(stdinWrite);
            stdinWrite = nullptr;
        }
    }

    enum class ReadStatus { Line, Timeout, Eof, Cancelled };

    ReadStatus ReadLine(std::string& lineOut, DWORD timeoutMs, const std::atomic_bool& cancel)
    {
        lineOut.clear();
        const ULONGLONG deadline = GetTickCount64() + timeoutMs;
        for (;;) {
            if (const size_t nl = readBuf.find('\n'); nl != std::string::npos) {
                lineOut = readBuf.substr(0, nl);
                readBuf.erase(0, nl + 1);
                if (!lineOut.empty() && lineOut.back() == '\r')
                    lineOut.pop_back();
                return ReadStatus::Line;
            }
            if (cancel.load(std::memory_order_relaxed))
                return ReadStatus::Cancelled;
            DWORD avail = 0;
            if (!PeekNamedPipe(stdoutRead, nullptr, 0, nullptr, &avail, nullptr)) {
                if (!readBuf.empty()) {
                    lineOut = std::move(readBuf);
                    readBuf.clear();
                    return ReadStatus::Line;
                }
                return ReadStatus::Eof;
            }
            if (avail > 0) {
                const DWORD toRead = std::min<DWORD>(avail, 32768);
                std::string chunk(toRead, '\0');
                DWORD got = 0;
                if (!ReadFile(stdoutRead, chunk.data(), toRead, &got, nullptr) || got == 0) {
                    if (!readBuf.empty()) {
                        lineOut = std::move(readBuf);
                        readBuf.clear();
                        return ReadStatus::Line;
                    }
                    return ReadStatus::Eof;
                }
                chunk.resize(got);
                readBuf += chunk;
                if (readBuf.size() > 4 * 1024 * 1024)
                    return ReadStatus::Eof;
                continue;
            }
            if (!Alive()) {
                if (!readBuf.empty()) {
                    lineOut = std::move(readBuf);
                    readBuf.clear();
                    return ReadStatus::Line;
                }
                return ReadStatus::Eof;
            }
            if (GetTickCount64() >= deadline)
                return ReadStatus::Timeout;
            Sleep(12);
        }
    }
};

struct LlmCliManager::WarmAcp {
    std::unique_ptr<ChildProc> proc;
    std::wstring bin;
    std::wstring sessionId;
    std::wstring activeModel = L"(default)";
    uint64_t nextRpcId = 10;
    ULONGLONG lastUsedMs = 0;
    bool ready = false;
};

namespace {

std::unique_ptr<LlmCliManager::ChildProc> SpawnCli(const std::wstring& bin, const std::vector<std::wstring>& args, const std::wstring& cwd)
{
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE inRead = nullptr, inWrite = nullptr, outRead = nullptr, outWrite = nullptr, nulErr = nullptr;
    if (!CreatePipe(&inRead, &inWrite, &sa, 0))
        return nullptr;
    SetHandleInformation(inWrite, HANDLE_FLAG_INHERIT, 0);
    if (!CreatePipe(&outRead, &outWrite, &sa, 0)) {
        CloseHandle(inRead);
        CloseHandle(inWrite);
        return nullptr;
    }
    SetHandleInformation(outRead, HANDLE_FLAG_INHERIT, 0);
    nulErr = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);

    std::wstring cmdLine;
    const std::wstring low = ToLower(bin);
    const bool isScript = low.ends_with(L".cmd") || low.ends_with(L".bat");
    std::wstring inner = QuoteArg(bin);
    for (const auto& a : args) {
        inner += L' ';
        inner += QuoteArg(a);
    }
    std::wstring appPath;
    if (isScript) {
        appPath = CmdExePath();
        cmdLine = QuoteArg(appPath) + L" /d /s /c \"" + inner + L"\"";
    } else {
        appPath = bin;
        cmdLine = inner;
    }

    auto envMap = BuildCliEnvMap();
    std::wstring envBlock = BuildEnvBlock(envMap);

    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
        jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));
    }

    STARTUPINFOW si{sizeof(si)};
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdInput = inRead;
    si.hStdOutput = outWrite;
    si.hStdError = nulErr ? nulErr : outWrite;

    PROCESS_INFORMATION pi{};
    const BOOL ok = CreateProcessW(appPath.c_str(), cmdLine.data(), nullptr, nullptr, TRUE,
                                   CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED,
                                   envBlock.data(), cwd.empty() ? TempDir().c_str() : cwd.c_str(), &si, &pi);
    CloseHandle(inRead);
    CloseHandle(outWrite);
    if (nulErr)
        CloseHandle(nulErr);

    if (!ok) {
        CloseHandle(inWrite);
        CloseHandle(outRead);
        if (job)
            CloseHandle(job);
        return nullptr;
    }

    if (job)
        AssignProcessToJobObject(job, pi.hProcess);
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);

    auto proc = std::make_unique<LlmCliManager::ChildProc>();
    proc->job = job;
    proc->process = pi.hProcess;
    proc->stdinWrite = inWrite;
    proc->stdoutRead = outRead;
    return proc;
}

struct SyncRunResult {
    int exitCode = -1;
    std::wstring stdoutText;
    bool ok = false;
};

SyncRunResult RunCliCollect(const std::wstring& bin, const std::vector<std::wstring>& args, const std::string& stdinUtf8, DWORD timeoutMs,
                            const std::atomic_bool& cancel)
{
    SyncRunResult res;
    auto proc = SpawnCli(bin, args, TempDir());
    if (!proc)
        return res;
    if (!stdinUtf8.empty())
        proc->WriteAll(stdinUtf8);
    proc->CloseStdin();

    std::string collected, line;
    const ULONGLONG deadline = GetTickCount64() + timeoutMs;
    while (GetTickCount64() < deadline) {
        const DWORD rem = DWORD(std::max<ULONGLONG>(1, deadline - GetTickCount64()));
        const auto st = proc->ReadLine(line, rem, cancel);
        if (st == LlmCliManager::ChildProc::ReadStatus::Line) {
            collected += line;
            collected += '\n';
        } else {
            break;
        }
    }
    DWORD code = 1;
    if (WaitForSingleObject(proc->process, 1500) == WAIT_OBJECT_0 && GetExitCodeProcess(proc->process, &code)) {
        res.exitCode = int(code);
        res.ok = code == 0;
    }
    res.stdoutText = Utf8ToWide(collected);
    proc->Close();
    return res;
}

} // namespace

LlmCliManager::LlmCliManager() = default;

LlmCliManager::~LlmCliManager() { Shutdown(); }

void LlmCliManager::Shutdown()
{
    shuttingDown_.store(true);
    {
        std::lock_guard g(jobsMutex_);
        for (const auto& [_, flag] : activeCancels_)
            flag->store(true);
    }
    warmCv_.notify_all();
    std::vector<WorkerEntry> toJoin;
    {
        std::lock_guard g(jobsMutex_);
        toJoin.swap(workers_);
    }
    for (auto& w : toJoin)
        if (w.thread.joinable())
            w.thread.join();
    {
        std::lock_guard g(prewarmSpawnMutex_);
        if (prewarmThread_.joinable())
            prewarmThread_.join();
    }
    warmCv_.notify_all();
    if (warmIdleThread_.joinable())
        warmIdleThread_.join();
    {
        std::lock_guard g(warmMutex_);
        DestroyWarmAcpLocked();
    }
}

void LlmCliManager::DestroyWarmAcpLocked()
{
    if (warm_) {
        if (warm_->proc)
            warm_->proc->Close();
        warm_.reset();
    }
}

void LlmCliManager::WarmIdleLoop()
{
    while (!shuttingDown_.load()) {
        std::unique_lock<std::mutex> lk(warmMutex_);
        warmCv_.wait(lk, [&] { return shuttingDown_.load() || warm_ != nullptr; });
        if (shuttingDown_.load())
            break;
        if (!warm_)
            continue;
        const ULONGLONG now = GetTickCount64();
        if (ShouldReclaimWarmSession(warm_->lastUsedMs, now, kWarmAcpIdleTimeoutMs)) {
            const ULONGLONG idleSec = (now >= warm_->lastUsedMs) ? ((now - warm_->lastUsedMs) / 1000ULL) : 0ULL;
            Log(L"llm: codebuddy warm ACP idle for %llus, releasing process", idleSec);
            DestroyWarmAcpLocked();
            warmIdleReclaimed_ = true;
            continue;
        }
        const ULONGLONG elapsed = (now >= warm_->lastUsedMs) ? (now - warm_->lastUsedMs) : 0ULL;
        const ULONGLONG remMs = std::max<ULONGLONG>(1000ULL, kWarmAcpIdleTimeoutMs - elapsed);
        warmCv_.wait_for(lk, std::chrono::milliseconds(remMs), [&] { return shuttingDown_.load() || !warm_; });
    }
}

bool LlmCliManager::IsPrewarmReady() const
{
    std::lock_guard g(warmMutex_);
    return warm_ && warm_->ready && warm_->proc && warm_->proc->Alive();
}

LlmCliManager::RuntimeInfo LlmCliManager::DiscoverCli(const std::wstring& backend, bool allowCache)
{
    const ULONGLONG now = GetTickCount64();
    if (allowCache) {
        std::lock_guard g(runtimeMutex_);
        if (const auto it = runtimeCache_.find(backend); it != runtimeCache_.end() && (now - it->second.first) < kRuntimeTtlMs)
            return it->second.second;
    }

    std::vector<std::wstring> rawCandidates;
    const std::wstring home = EnvVar(L"USERPROFILE");
    const std::wstring localApp = EnvVar(L"LOCALAPPDATA");
    if (backend == L"agy") {
        if (!home.empty())
            rawCandidates.push_back(home + L"\\.gemini\\bin\\agy.exe");
        if (!localApp.empty())
            rawCandidates.push_back(localApp + L"\\agy\\bin\\agy.exe");
    } else if (backend == L"grok") {
        if (!home.empty())
            rawCandidates.push_back(home + L"\\.grok\\bin\\grok.exe");
    }

    const auto envMap = BuildCliEnvMap();
    if (const auto pathIt = envMap.find(L"PATH"); pathIt != envMap.end()) {
        for (const auto& dir : SplitPath(pathIt->second, L';')) {
            for (const wchar_t* ext : {L".exe", L".cmd", L".bat", L""}) {
                const std::wstring candidate = dir + L"\\" + backend + ext;
                if (FileExists(candidate)) {
                    rawCandidates.push_back(candidate);
                    break;
                }
            }
        }
    }

    std::vector<std::wstring> uniqueBins;
    std::set<std::wstring> seenCanon;
    for (const auto& c : rawCandidates) {
        if (!FileExists(c))
            continue;
        const std::wstring canon = CanonicalPath(c);
        if (seenCanon.insert(canon).second)
            uniqueBins.push_back(c);
    }

    RuntimeInfo best;
    Semver bestVer;
    for (const auto& bin : uniqueBins) {
        if (shuttingDown_.load())
            break;
        const auto res = RunCliCollect(bin, {L"--version"}, "", 8000, shuttingDown_);
        if (!res.ok)
            continue;
        const Semver sv = ParseSemver(res.stdoutText);
        if (!sv.valid)
            continue;
        if (!best.available || CompareSemver(sv, bestVer) > 0) {
            best.bin = bin;
            best.version = FormatVersionText(sv);
            best.available = true;
            bestVer = sv;
        }
    }

    {
        std::lock_guard g(runtimeMutex_);
        runtimeCache_[backend] = {GetTickCount64(), best};
    }
    return best;
}

LlmCliManager::CliCatalog LlmCliManager::ProbeCodebuddy(const RuntimeInfo& rt)
{
    CliCatalog cat;
    cat.backend = L"codebuddy";
    cat.bin = rt.bin;
    cat.version = rt.version;
    if (!rt.available)
        return cat;
    cat.available = true;

    auto proc = SpawnCli(rt.bin, {L"--acp", L"--no-session-persistence", L"--strict-mcp-config", L"--mcp-config", L"{\"mcpServers\":{}}"}, TempDir());
    if (!proc) {
        cat.source = L"probe-failed";
        cat.models.push_back({L"(default)", L"Default (CLI)", {L"low", L"medium", L"high", L"xhigh", L"max"}});
        Log(L"llm: probe codebuddy spawn failed (bin=%s)", rt.bin.c_str());
        return cat;
    }

    const std::string initMsg =
        R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":1,"clientCapabilities":{},"clientInfo":{"name":"atrium-probe","version":"1.0"}}})"
        "\n";
    proc->WriteAll(initMsg);

    std::string line;
    json::JsonObject modelOpt{nullptr};
    std::vector<ModelOption> parsed;
    std::set<std::wstring> seen;
    std::wstring defaultId;
    const ULONGLONG deadline = GetTickCount64() + kProbeTimeoutMs;
    bool gotSession = false;

    auto appendOption = [&](const json::JsonObject& opt, const wchar_t* idKey, const wchar_t* nameKey) {
        const std::wstring id = Trim(JsonStr(opt, idKey));
        if (id.empty() || !seen.insert(id).second)
            return;
        std::wstring label = Trim(JsonStr(opt, nameKey));
        if (label.empty())
            label = id;
        std::wstring credits;
        const auto meta = JsonObj(opt, L"_meta");
        if (meta)
            credits = JsonStr(meta, L"credits");
        if (credits.empty())
            credits = JsonStr(opt, L"description");
        for (size_t pos = 0; pos + 1 < credits.size(); ++pos) {
            if ((credits[pos] == L'x' || credits[pos] == L'X') && std::iswdigit(credits[pos + 1])) {
                size_t k = pos + 1;
                while (k < credits.size() && (std::iswdigit(credits[k]) || credits[k] == L'.'))
                    ++k;
                const std::wstring num = credits.substr(pos + 1, k - (pos + 1));
                const double mult = std::wcstod(num.c_str(), nullptr);
                label += (mult <= 0.0) ? L" · Free 0x" : (L" · " + num + L"x");
                break;
            }
        }
        ModelOption mo{id, label, {}};
        if (meta && meta.HasKey(L"effortOptions") && meta.GetNamedValue(L"effortOptions").ValueType() == json::JsonValueType::Array) {
            for (const auto& eo : meta.GetNamedArray(L"effortOptions")) {
                std::wstring ev;
                if (eo.ValueType() == json::JsonValueType::String)
                    ev = std::wstring(eo.GetString());
                else if (eo.ValueType() == json::JsonValueType::Object)
                    ev = JsonStr(eo.GetObject(), L"value");
                if (!ev.empty())
                    mo.efforts.push_back(std::move(ev));
            }
        }
        parsed.push_back(std::move(mo));
    };

    while (GetTickCount64() < deadline) {
        const DWORD rem = DWORD(std::max<ULONGLONG>(1, deadline - GetTickCount64()));
        if (proc->ReadLine(line, rem, shuttingDown_) != ChildProc::ReadStatus::Line)
            break;
        json::JsonObject m{nullptr};
        if (!json::JsonObject::TryParse(Utf8ToWide(line), m))
            continue;
        const double idNum = m.HasKey(L"id") && m.GetNamedValue(L"id").ValueType() == json::JsonValueType::Number ? m.GetNamedNumber(L"id") : 0.0;
        if (m.HasKey(L"method") && JsonStr(m, L"method") == L"session/update") {
            const auto params = JsonObj(m, L"params");
            const auto update = params ? JsonObj(params, L"update") : json::JsonObject{nullptr};
            if (update && JsonStr(update, L"sessionUpdate") == L"config_option_update" && update.HasKey(L"configOptions") &&
                update.GetNamedValue(L"configOptions").ValueType() == json::JsonValueType::Array) {
                for (const auto& item : update.GetNamedArray(L"configOptions")) {
                    if (item.ValueType() == json::JsonValueType::Object && JsonStr(item.GetObject(), L"id") == L"model")
                        modelOpt = item.GetObject();
                }
            }
        } else if (idNum == 1.0) {
            if (m.HasKey(L"error"))
                break;
            std::string cwdUtf8 = WideToUtf8(TempDir());
            json::JsonObject p;
            p.SetNamedValue(L"jsonrpc", json::JsonValue::CreateStringValue(L"2.0"));
            p.SetNamedValue(L"id", json::JsonValue::CreateNumberValue(2));
            p.SetNamedValue(L"method", json::JsonValue::CreateStringValue(L"session/new"));
            json::JsonObject prm;
            prm.SetNamedValue(L"cwd", json::JsonValue::CreateStringValue(Utf8ToWide(cwdUtf8)));
            prm.SetNamedValue(L"mcpServers", json::JsonArray());
            p.SetNamedValue(L"params", prm);
            proc->WriteAll(WideToUtf8(std::wstring(p.Stringify())) + "\n");
        } else if (idNum == 2.0) {
            if (m.HasKey(L"error"))
                break;
            const auto result = JsonObj(m, L"result");
            if (result && result.HasKey(L"configOptions") && result.GetNamedValue(L"configOptions").ValueType() == json::JsonValueType::Array) {
                for (const auto& item : result.GetNamedArray(L"configOptions")) {
                    if (item.ValueType() == json::JsonValueType::Object && JsonStr(item.GetObject(), L"id") == L"model")
                        modelOpt = item.GetObject();
                }
            }
            if (modelOpt && modelOpt.HasKey(L"options") && modelOpt.GetNamedValue(L"options").ValueType() == json::JsonValueType::Array) {
                defaultId = JsonStr(modelOpt, L"currentValue");
                for (const auto& v : modelOpt.GetNamedArray(L"options")) {
                    if (v.ValueType() == json::JsonValueType::Object)
                        appendOption(v.GetObject(), L"value", L"name");
                }
            } else if (result) {
                const auto modelsObj = JsonObj(result, L"models");
                if (modelsObj && modelsObj.HasKey(L"availableModels") &&
                    modelsObj.GetNamedValue(L"availableModels").ValueType() == json::JsonValueType::Array) {
                    defaultId = JsonStr(modelsObj, L"currentModelId");
                    for (const auto& v : modelsObj.GetNamedArray(L"availableModels")) {
                        if (v.ValueType() == json::JsonValueType::Object)
                            appendOption(v.GetObject(), L"modelId", L"name");
                    }
                }
            }
            gotSession = true;
            break;
        }
    }
    proc->Close();
    if (!gotSession || parsed.empty()) {
        cat.source = L"probe-failed";
        cat.models.push_back({L"(default)", L"Default (CLI)", {L"low", L"medium", L"high", L"xhigh", L"max"}});
        Log(L"llm: probe codebuddy failed (gotSession=%d, bin=%s)", int(gotSession), rt.bin.c_str());
        return cat;
    }

    auto prio = [](const std::wstring& id) {
        if (id == L"hy4flash-free")
            return 0;
        if (id == L"deepseek-v4.1-flash")
            return 1;
        return 2;
    };
    std::stable_sort(parsed.begin(), parsed.end(), [&](const ModelOption& a, const ModelOption& b) { return prio(a.id) < prio(b.id); });

    std::wstring defaultLabel = defaultId;
    for (const auto& m : parsed)
        if (m.id == defaultId) {
            defaultLabel = m.label;
            break;
        }
    if (defaultLabel.empty())
        defaultLabel = L"CodeBuddy default";
    cat.models.push_back({L"(default)", L"Default · " + defaultLabel, {}});
    for (auto& m : parsed)
        cat.models.push_back(std::move(m));
    cat.source = L"cli";
    cat.defaultModel = defaultId;
    return cat;
}

LlmCliManager::CliCatalog LlmCliManager::ProbeClaude(const RuntimeInfo& rt)
{
    CliCatalog cat;
    cat.backend = L"claude";
    cat.bin = rt.bin;
    cat.version = rt.version;
    const std::vector<std::pair<std::wstring, std::wstring>> aliases = {
        {L"sonnet", L"Sonnet · auto"},
        {L"opus", L"Opus · auto"},
        {L"haiku", L"Haiku · auto"},
    };
    if (!rt.available)
        return cat;

    auto proc = SpawnCli(rt.bin,
                         {L"-p", L"--input-format", L"stream-json", L"--output-format", L"stream-json", L"--verbose", L"--permission-mode", L"dontAsk",
                          L"--strict-mcp-config", L"--mcp-config", L"{\"mcpServers\":{}}", L"--disable-slash-commands", L"--tools", L"", L"--no-session-persistence"},
                         TempDir());
    std::map<std::wstring, std::wstring> resolved;
    if (proc) {
        proc->WriteAll(R"({"type":"control_request","request_id":"models","request":{"subtype":"initialize"}})"
                       "\n");
        std::string line;
        const ULONGLONG deadline = GetTickCount64() + kProbeTimeoutMs;
        while (GetTickCount64() < deadline) {
            const DWORD rem = DWORD(std::max<ULONGLONG>(1, deadline - GetTickCount64()));
            if (proc->ReadLine(line, rem, shuttingDown_) != ChildProc::ReadStatus::Line)
                break;
            json::JsonObject m{nullptr};
            if (!json::JsonObject::TryParse(Utf8ToWide(line), m) || JsonStr(m, L"type") != L"control_response")
                continue;
            const auto resp = JsonObj(m, L"response");
            if (!resp || JsonStr(resp, L"request_id") != L"models")
                continue;
            const auto inner = JsonObj(resp, L"response");
            if (inner && inner.HasKey(L"models") && inner.GetNamedValue(L"models").ValueType() == json::JsonValueType::Array) {
                for (const auto& item : inner.GetNamedArray(L"models")) {
                    if (item.ValueType() != json::JsonValueType::Object)
                        continue;
                    const auto obj = item.GetObject();
                    const std::wstring val = JsonStr(obj, L"value");
                    const std::wstring rm = JsonStr(obj, L"resolvedModel");
                    if (!val.empty() && !rm.empty() && rm != val)
                        resolved[val] = rm;
                }
            }
            break;
        }
        proc->Close();
    }

    for (const auto& [alias, fallback] : aliases) {
        const auto it = resolved.find(alias);
        cat.models.push_back({alias, it != resolved.end() ? it->second : fallback, {L"low", L"medium", L"high", L"xhigh", L"max"}});
    }
    cat.available = true;
    cat.source = resolved.empty() ? L"aliases" : L"cli";
    return cat;
}

LlmCliManager::CliCatalog LlmCliManager::ProbeCodex(const RuntimeInfo& rt)
{
    CliCatalog cat;
    cat.backend = L"codex";
    cat.bin = rt.bin;
    cat.version = rt.version;
    if (!rt.available)
        return cat;
    cat.available = true;

    auto proc = SpawnCli(rt.bin, {L"app-server"}, TempDir());
    if (!proc) {
        cat.source = L"probe-failed";
        cat.models.push_back({L"(default)", L"Default (CLI)", {L"low", L"medium", L"high", L"xhigh", L"max"}});
        Log(L"llm: probe codex spawn failed (bin=%s)", rt.bin.c_str());
        return cat;
    }

    proc->WriteAll(R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"clientInfo":{"name":"atrium-probe","version":"1.0"}}})"
                   "\n");

    std::vector<ModelOption> list;
    std::wstring serverDefault;
    std::string line;
    const ULONGLONG deadline = GetTickCount64() + kProbeTimeoutMs;
    bool gotList = false;
    while (GetTickCount64() < deadline) {
        const DWORD rem = DWORD(std::max<ULONGLONG>(1, deadline - GetTickCount64()));
        if (proc->ReadLine(line, rem, shuttingDown_) != ChildProc::ReadStatus::Line)
            break;
        json::JsonObject m{nullptr};
        if (!json::JsonObject::TryParse(Utf8ToWide(line), m))
            continue;
        const double idNum = m.HasKey(L"id") && m.GetNamedValue(L"id").ValueType() == json::JsonValueType::Number ? m.GetNamedNumber(L"id") : 0.0;
        if (idNum == 1.0) {
            if (m.HasKey(L"error"))
                break;
            proc->WriteAll(R"({"jsonrpc":"2.0","method":"initialized"})"
                           "\n"
                           R"({"jsonrpc":"2.0","id":2,"method":"model/list","params":{"includeHidden":false}})"
                           "\n");
        } else if (idNum == 2.0) {
            const auto result = JsonObj(m, L"result");
            if (result && result.HasKey(L"data") && result.GetNamedValue(L"data").ValueType() == json::JsonValueType::Array) {
                for (const auto& v : result.GetNamedArray(L"data")) {
                    if (v.ValueType() != json::JsonValueType::Object)
                        continue;
                    const auto obj = v.GetObject();
                    if (obj.HasKey(L"hidden") && obj.GetNamedValue(L"hidden").ValueType() == json::JsonValueType::Boolean && obj.GetNamedBoolean(L"hidden"))
                        continue;
                    std::wstring id = JsonStr(obj, L"model");
                    if (id.empty())
                        id = JsonStr(obj, L"id");
                    if (id.empty())
                        continue;
                    if (obj.HasKey(L"isDefault") && obj.GetNamedValue(L"isDefault").ValueType() == json::JsonValueType::Boolean && obj.GetNamedBoolean(L"isDefault"))
                        serverDefault = id;
                    std::wstring label = JsonStr(obj, L"displayName");
                    if (label.empty())
                        label = id;
                    ModelOption mo{id, label, {}};
                    if (obj.HasKey(L"supportedReasoningEfforts") &&
                        obj.GetNamedValue(L"supportedReasoningEfforts").ValueType() == json::JsonValueType::Array) {
                        for (const auto& e : obj.GetNamedArray(L"supportedReasoningEfforts")) {
                            if (e.ValueType() == json::JsonValueType::String)
                                mo.efforts.push_back(std::wstring(e.GetString()));
                            else if (e.ValueType() == json::JsonValueType::Object) {
                                const std::wstring re = JsonStr(e.GetObject(), L"reasoningEffort");
                                if (!re.empty())
                                    mo.efforts.push_back(re);
                            }
                        }
                    }
                    list.push_back(std::move(mo));
                }
                gotList = true;
            }
            break;
        }
    }
    proc->Close();
    if (!gotList) {
        cat.source = L"probe-failed";
        cat.models.push_back({L"(default)", L"Default (CLI)", {L"low", L"medium", L"high", L"xhigh", L"max"}});
        Log(L"llm: probe codex failed (bin=%s)", rt.bin.c_str());
        return cat;
    }

    const std::wstring cfgModel = CodexConfigDefaultModel();
    const std::wstring defName = !cfgModel.empty() ? cfgModel : (!serverDefault.empty() ? serverDefault : L"Codex default");
    cat.models.push_back({L"(default)", L"Default · " + defName, {L"low", L"medium", L"high", L"xhigh", L"max"}});
    for (auto& m : list)
        cat.models.push_back(std::move(m));
    cat.source = L"cli";
    cat.defaultModel = defName;
    return cat;
}

LlmCliManager::CliCatalog LlmCliManager::ProbeAgy(const RuntimeInfo& rt)
{
    CliCatalog cat;
    cat.backend = L"agy";
    cat.bin = rt.bin;
    cat.version = rt.version;
    if (!rt.available)
        return cat;
    cat.available = true;

    const auto isModelIdChar = [](wchar_t ch) {
        return (ch >= L'a' && ch <= L'z') || (ch >= L'A' && ch <= L'Z') || (ch >= L'0' && ch <= L'9') || ch == L'.' || ch == L'_' || ch == L'-';
    };

    const auto res = RunCliCollect(rt.bin, {L"models"}, "", kProbeTimeoutMs, shuttingDown_);
    std::vector<ModelOption> parsed;
    if (res.ok) {
        std::wstringstream ss(res.stdoutText);
        std::wstring line;
        std::set<std::wstring> seen;
        while (std::getline(ss, line)) {
            const std::wstring t = Trim(line);
            if (t.empty() || ToLower(t).starts_with(L"fetching"))
                continue;
            std::wstring id;
            std::wstring label;
            if (const size_t tab = t.find(L'\t'); tab != std::wstring::npos && tab > 0) {
                id = Trim(t.substr(0, tab));
                label = Trim(t.substr(tab + 1));
            } else if (const size_t gap = t.find(L"  "); gap != std::wstring::npos && gap > 0) {
                id = Trim(t.substr(0, gap));
                label = Trim(t.substr(gap + 2));
            }
            if (id.empty() || !std::ranges::all_of(id, isModelIdChar) || !seen.insert(id).second)
                continue;
            if (label.empty())
                label = id;
            parsed.push_back({id, label, {L"low", L"medium", L"high", L"xhigh", L"max"}});
        }
    }
    if (!res.ok || parsed.empty()) {
        cat.source = L"probe-failed";
        cat.models.push_back({L"(default)", L"Default (CLI)", {L"low", L"medium", L"high", L"xhigh", L"max"}});
        Log(L"llm: probe agy failed (ok=%d exit=%d bin=%s)", int(res.ok), res.exitCode, rt.bin.c_str());
        return cat;
    }

    size_t preferredIdx = 0;
    for (size_t i = 0; i < parsed.size(); ++i) {
        const std::wstring lowerId = ToLower(parsed[i].id);
        if (lowerId == L"gemini-4-hydrogen-low") {
            preferredIdx = i;
            break;
        }
        if (preferredIdx == 0 && lowerId.find(L"hydrogen") != std::wstring::npos && lowerId.find(L"low") != std::wstring::npos)
            preferredIdx = i;
    }

    cat.defaultModel = parsed[preferredIdx].id;
    cat.models.push_back({L"(default)", L"Default · " + parsed[preferredIdx].label, {L"low", L"medium", L"high", L"xhigh", L"max"}});
    for (auto& m : parsed)
        cat.models.push_back(std::move(m));
    cat.source = L"cli";
    return cat;
}

LlmCliManager::CliCatalog LlmCliManager::ProbeGrok(const RuntimeInfo& rt)
{
    CliCatalog cat;
    cat.backend = L"grok";
    cat.bin = rt.bin;
    cat.version = rt.version;
    if (!rt.available)
        return cat;
    cat.available = true;

    const auto res = RunCliCollect(rt.bin, {L"--no-auto-update", L"models"}, "", kProbeTimeoutMs, shuttingDown_);
    std::vector<ModelOption> parsed;
    if (res.ok) {
        std::wstringstream ss(res.stdoutText);
        std::wstring line;
        std::set<std::wstring> seen;
        while (std::getline(ss, line)) {
            const std::wstring t = Trim(line);
            if (t.size() < 3 || (t[0] != L'*' && t[0] != L'-') || !std::iswspace(t[1]))
                continue;
            std::wstring rest = Trim(t.substr(2));
            const size_t sp = rest.find_first_of(L" \t(");
            const std::wstring id = sp == std::wstring::npos ? rest : rest.substr(0, sp);
            if (!id.empty() && seen.insert(id).second)
                parsed.push_back({id, id, {L"low", L"medium", L"high", L"xhigh"}});
        }
    }
    if (!res.ok || parsed.empty()) {
        cat.source = L"probe-failed";
        cat.models.push_back({L"(default)", L"Default (CLI)", {L"low", L"medium", L"high", L"xhigh"}});
        Log(L"llm: probe grok failed (ok=%d exit=%d bin=%s)", int(res.ok), res.exitCode, rt.bin.c_str());
        return cat;
    }

    size_t preferredIdx = 0;
    for (size_t i = 0; i < parsed.size(); ++i) {
        const std::wstring lowerId = ToLower(parsed[i].id);
        if (lowerId == L"grok-4.7-build-fast") {
            preferredIdx = i;
            break;
        }
        if (preferredIdx == 0 && lowerId.find(L"fast") != std::wstring::npos)
            preferredIdx = i;
    }

    cat.defaultModel = parsed[preferredIdx].id;
    cat.models.push_back({L"(default)", L"Default · " + parsed[preferredIdx].label, {L"low", L"medium", L"high", L"xhigh"}});
    for (auto& m : parsed)
        cat.models.push_back(std::move(m));
    cat.source = L"cli";
    return cat;
}

LlmCliManager::CliCatalog LlmCliManager::ProbeBackend(const std::wstring& backend)
{
    const RuntimeInfo rt = DiscoverCli(backend, false);
    if (backend == L"codebuddy")
        return ProbeCodebuddy(rt);
    if (backend == L"claude")
        return ProbeClaude(rt);
    if (backend == L"codex")
        return ProbeCodex(rt);
    if (backend == L"agy")
        return ProbeAgy(rt);
    if (backend == L"grok")
        return ProbeGrok(rt);
    return {};
}

std::wstring LlmCliManager::ProbeAllModelsJson(bool force)
{
    static ULONGLONG s_catalogTtlMs = kCatalogTtlMs;
    const ULONGLONG now = GetTickCount64();
    if (!force) {
        std::lock_guard g(catalogMutex_);
        if (!cachedCatalogJson_.empty() && (now - catalogAtMs_) < s_catalogTtlMs)
            return cachedCatalogJson_;
    }

    const std::vector<std::wstring> backends = {L"codebuddy", L"claude", L"codex", L"agy", L"grok"};
    std::vector<CliCatalog> results(backends.size());
    std::vector<std::thread> threads;
    for (size_t i = 0; i < backends.size(); ++i) {
        threads.emplace_back([&, i] { results[i] = ProbeBackend(backends[i]); });
    }
    for (auto& t : threads)
        t.join();

    bool anyProbeFailed = false;
    json::JsonObject root;
    root.SetNamedValue(L"op", json::JsonValue::CreateStringValue(L"ok"));
    json::JsonObject clis;
    for (const auto& cat : results) {
        if (cat.source == L"probe-failed")
            anyProbeFailed = true;
        Log(L"llm: probe %s avail=%d ver=%s src=%s models=%zu", cat.backend.c_str(), int(cat.available),
            cat.version.empty() ? L"-" : cat.version.c_str(), cat.source.c_str(), cat.models.size());
        json::JsonObject c;
        c.SetNamedValue(L"available", json::JsonValue::CreateBooleanValue(cat.available));
        c.SetNamedValue(L"version", json::JsonValue::CreateStringValue(cat.version));
        c.SetNamedValue(L"bin", json::JsonValue::CreateStringValue(cat.bin));
        c.SetNamedValue(L"source", json::JsonValue::CreateStringValue(cat.source));
        json::JsonArray models;
        for (const auto& m : cat.models) {
            json::JsonObject mo;
            mo.SetNamedValue(L"id", json::JsonValue::CreateStringValue(m.id));
            mo.SetNamedValue(L"label", json::JsonValue::CreateStringValue(m.label));
            json::JsonArray eff;
            for (const auto& e : m.efforts)
                eff.Append(json::JsonValue::CreateStringValue(e));
            mo.SetNamedValue(L"efforts", eff);
            models.Append(mo);
        }
        c.SetNamedValue(L"models", models);
        clis.SetNamedValue(cat.backend, c);
    }
    root.SetNamedValue(L"clis", clis);
    const std::wstring serialized(root.Stringify());

    {
        std::lock_guard g(catalogMutex_);
        cachedCatalogJson_ = serialized;
        catalogAtMs_ = GetTickCount64();
        s_catalogTtlMs = anyProbeFailed ? 15000ULL : kCatalogTtlMs;
        for (const auto& cat : results) {
            if (!cat.defaultModel.empty())
                defaultModels_[cat.backend] = cat.defaultModel;
        }
    }
    return serialized;
}

std::wstring LlmCliManager::ResolveBackendDefaultModel(const std::wstring& backend)
{
    {
        std::lock_guard g(catalogMutex_);
        if (const auto it = defaultModels_.find(backend); it != defaultModels_.end() && !it->second.empty())
            return it->second;
    }
    if (backend == L"agy")
        return L"gemini-4-hydrogen-low";
    if (backend == L"grok")
        return L"grok-4.7-build-fast";
    return {};
}

void LlmCliManager::ConfigurePrewarm(bool enabled, const std::wstring& backend, const std::wstring& model, bool wakeFromIdle)
{
    const bool wantWarm = enabled && backend == L"codebuddy";
    const std::wstring normModel = model.empty() ? L"(default)" : model;
    bool needSpawn = false;
    {
        std::lock_guard g(warmMutex_);
        const bool configChanged = (prewarmEnabled_ != enabled || prewarmBackend_ != backend || prewarmModel_ != normModel);
        prewarmEnabled_ = enabled;
        prewarmBackend_ = backend;
        prewarmModel_ = normModel;
        if (!wantWarm) {
            DestroyWarmAcpLocked();
            warmIdleReclaimed_ = false;
            warmCv_.notify_all();
        } else {
            if (wakeFromIdle || configChanged)
                warmIdleReclaimed_ = false;
            if (!warmIdleReclaimed_ && (!warm_ || !warm_->ready || !warm_->proc || !warm_->proc->Alive()))
                needSpawn = true;
        }
    }
    if (wantWarm && needSpawn && !shuttingDown_.load() && !prewarmBusy_.exchange(true)) {
        std::lock_guard sg(prewarmSpawnMutex_);
        if (prewarmThread_.joinable())
            prewarmThread_.join();
        if (shuttingDown_.load()) {
            prewarmBusy_.store(false);
            return;
        }
        const std::wstring targetModel = model.empty() ? L"(default)" : model;
        prewarmThread_ = std::thread([this, targetModel] {
            struct Guard {
                std::atomic_bool& flag;
                ~Guard() { flag.store(false); }
            } guard{prewarmBusy_};
            if (!shuttingDown_.load())
                EnsureWarmAcp(targetModel);
        });
    }
}

bool LlmCliManager::EnsureWarmAcp(const std::wstring& desiredModel)
{
    const RuntimeInfo rt = DiscoverCli(L"codebuddy");
    if (!rt.available || shuttingDown_.load())
        return false;

    auto proc = SpawnCli(rt.bin, {L"--acp", L"--no-session-persistence", L"--strict-mcp-config", L"--mcp-config", L"{\"mcpServers\":{}}"}, TempDir());
    if (!proc)
        return false;

    proc->WriteAll(
        R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":1,"clientCapabilities":{},"clientInfo":{"name":"atrium-warm","version":"1.0"}}})"
        "\n");

    std::string line;
    std::wstring sid;
    const ULONGLONG deadline = GetTickCount64() + kProbeTimeoutMs;
    bool ok = false;
    bool sentSetModel = false;
    while (GetTickCount64() < deadline && !shuttingDown_.load()) {
        const DWORD rem = DWORD(std::max<ULONGLONG>(1, deadline - GetTickCount64()));
        if (proc->ReadLine(line, rem, shuttingDown_) != ChildProc::ReadStatus::Line)
            break;
        json::JsonObject m{nullptr};
        if (!json::JsonObject::TryParse(Utf8ToWide(line), m))
            continue;
        const double idNum = m.HasKey(L"id") && m.GetNamedValue(L"id").ValueType() == json::JsonValueType::Number ? m.GetNamedNumber(L"id") : 0.0;
        if (idNum == 1.0) {
            if (m.HasKey(L"error"))
                break;
            json::JsonObject req, prm;
            req.SetNamedValue(L"jsonrpc", json::JsonValue::CreateStringValue(L"2.0"));
            req.SetNamedValue(L"id", json::JsonValue::CreateNumberValue(2));
            req.SetNamedValue(L"method", json::JsonValue::CreateStringValue(L"session/new"));
            prm.SetNamedValue(L"cwd", json::JsonValue::CreateStringValue(TempDir()));
            prm.SetNamedValue(L"mcpServers", json::JsonArray());
            req.SetNamedValue(L"params", prm);
            proc->WriteAll(WideToUtf8(std::wstring(req.Stringify())) + "\n");
        } else if (idNum == 2.0) {
            const auto res = JsonObj(m, L"result");
            sid = res ? JsonStr(res, L"sessionId") : L"";
            if (sid.empty())
                break;
            if (!desiredModel.empty() && desiredModel != L"(default)") {
                json::JsonObject req, prm;
                req.SetNamedValue(L"jsonrpc", json::JsonValue::CreateStringValue(L"2.0"));
                req.SetNamedValue(L"id", json::JsonValue::CreateNumberValue(3));
                req.SetNamedValue(L"method", json::JsonValue::CreateStringValue(L"session/set_config_option"));
                prm.SetNamedValue(L"sessionId", json::JsonValue::CreateStringValue(sid));
                prm.SetNamedValue(L"configId", json::JsonValue::CreateStringValue(L"model"));
                prm.SetNamedValue(L"value", json::JsonValue::CreateStringValue(desiredModel));
                req.SetNamedValue(L"params", prm);
                proc->WriteAll(WideToUtf8(std::wstring(req.Stringify())) + "\n");
                sentSetModel = true;
            } else {
                ok = true;
                break;
            }
        } else if (idNum == 3.0 && sentSetModel) {
            ok = !m.HasKey(L"error");
            break;
        }
    }

    if (!ok) {
        proc->Close();
        return false;
    }

    std::lock_guard g(warmMutex_);
    if (!prewarmEnabled_ || prewarmBackend_ != L"codebuddy" || shuttingDown_.load()) {
        proc->Close();
        return false;
    }
    DestroyWarmAcpLocked();
    warm_ = std::make_unique<WarmAcp>();
    warm_->proc = std::move(proc);
    warm_->bin = rt.bin;
    warm_->sessionId = sid;
    warm_->activeModel = desiredModel.empty() ? L"(default)" : desiredModel;
    warm_->lastUsedMs = GetTickCount64();
    warm_->ready = true;
    warmIdleReclaimed_ = false;
    if (!warmIdleThread_.joinable() && !shuttingDown_.load())
        warmIdleThread_ = std::thread([this] { WarmIdleLoop(); });
    warmCv_.notify_all();
    Log(L"llm: codebuddy warm ACP session ready (%s)", warm_->activeModel.c_str());
    return true;
}

bool LlmCliManager::RunWarmCodebuddyTranslate(uint64_t id, const TranslateRequest& req, const std::shared_ptr<std::atomic_bool>& cancel,
                                              const TranslateCallback& onUpdate, std::wstring& errorOut)
{
    std::lock_guard g(warmMutex_);
    if (!warm_ || !warm_->ready || !warm_->proc || !warm_->proc->Alive()) {
        DestroyWarmAcpLocked();
        return false;
    }
    warm_->lastUsedMs = GetTickCount64();

    const std::wstring wantModel = req.model.empty() ? L"(default)" : req.model;
    if (wantModel != L"(default)" && wantModel != warm_->activeModel) {
        const uint64_t setId = warm_->nextRpcId++;
        json::JsonObject r, p;
        r.SetNamedValue(L"jsonrpc", json::JsonValue::CreateStringValue(L"2.0"));
        r.SetNamedValue(L"id", json::JsonValue::CreateNumberValue(double(setId)));
        r.SetNamedValue(L"method", json::JsonValue::CreateStringValue(L"session/set_config_option"));
        p.SetNamedValue(L"sessionId", json::JsonValue::CreateStringValue(warm_->sessionId));
        p.SetNamedValue(L"configId", json::JsonValue::CreateStringValue(L"model"));
        p.SetNamedValue(L"value", json::JsonValue::CreateStringValue(wantModel));
        r.SetNamedValue(L"params", p);
        if (!warm_->proc->WriteAll(WideToUtf8(std::wstring(r.Stringify())) + "\n")) {
            DestroyWarmAcpLocked();
            return false;
        }
        std::string line;
        const ULONGLONG ackDeadline = GetTickCount64() + 6000;
        bool acked = false;
        while (GetTickCount64() < ackDeadline) {
            const DWORD rem = DWORD(std::max<ULONGLONG>(1, ackDeadline - GetTickCount64()));
            if (warm_->proc->ReadLine(line, rem, *cancel) != ChildProc::ReadStatus::Line)
                break;
            json::JsonObject msg{nullptr};
            if (json::JsonObject::TryParse(Utf8ToWide(line), msg) && msg.HasKey(L"id") &&
                msg.GetNamedValue(L"id").ValueType() == json::JsonValueType::Number && msg.GetNamedNumber(L"id") == double(setId)) {
                acked = !msg.HasKey(L"error");
                break;
            }
        }
        if (!acked) {
            DestroyWarmAcpLocked();
            return false;
        }
        warm_->activeModel = wantModel;
    }

    const uint64_t promptId = warm_->nextRpcId++;
    json::JsonObject reqObj, prmObj, chunkObj;
    chunkObj.SetNamedValue(L"type", json::JsonValue::CreateStringValue(L"text"));
    chunkObj.SetNamedValue(L"text", json::JsonValue::CreateStringValue(BuildTranslatePrompt(req)));
    json::JsonArray promptArr;
    promptArr.Append(chunkObj);
    prmObj.SetNamedValue(L"sessionId", json::JsonValue::CreateStringValue(warm_->sessionId));
    prmObj.SetNamedValue(L"prompt", promptArr);
    reqObj.SetNamedValue(L"jsonrpc", json::JsonValue::CreateStringValue(L"2.0"));
    reqObj.SetNamedValue(L"id", json::JsonValue::CreateNumberValue(double(promptId)));
    reqObj.SetNamedValue(L"method", json::JsonValue::CreateStringValue(L"session/prompt"));
    reqObj.SetNamedValue(L"params", prmObj);

    if (!warm_->proc->WriteAll(WideToUtf8(std::wstring(reqObj.Stringify())) + "\n")) {
        DestroyWarmAcpLocked();
        return false;
    }

    bool sawText = false;
    std::string line;
    const ULONGLONG deadline = GetTickCount64() + kTranslateTimeoutMs;
    while (GetTickCount64() < deadline) {
        const DWORD rem = DWORD(std::max<ULONGLONG>(1, deadline - GetTickCount64()));
        const auto st = warm_->proc->ReadLine(line, rem, *cancel);
        if (st == ChildProc::ReadStatus::Cancelled) {
            DestroyWarmAcpLocked();
            errorOut = L"Cancelled";
            return false;
        }
        if (st != ChildProc::ReadStatus::Line) {
            DestroyWarmAcpLocked();
            return false;
        }
        json::JsonObject m{nullptr};
        if (!json::JsonObject::TryParse(Utf8ToWide(line), m))
            continue;
        if (m.HasKey(L"method") && JsonStr(m, L"method") == L"session/request_permission" && m.HasKey(L"id")) {
            json::JsonObject deny, res, out;
            deny.SetNamedValue(L"jsonrpc", json::JsonValue::CreateStringValue(L"2.0"));
            deny.SetNamedValue(L"id", m.GetNamedValue(L"id"));
            out.SetNamedValue(L"outcome", json::JsonValue::CreateStringValue(L"cancelled"));
            res.SetNamedValue(L"outcome", out);
            deny.SetNamedValue(L"result", res);
            warm_->proc->WriteAll(WideToUtf8(std::wstring(deny.Stringify())) + "\n");
            continue;
        }
        if (m.HasKey(L"method") && JsonStr(m, L"method") == L"session/update") {
            const auto params = JsonObj(m, L"params");
            const auto update = params ? JsonObj(params, L"update") : json::JsonObject{nullptr};
            if (update && JsonStr(update, L"sessionUpdate") == L"agent_message_chunk") {
                const auto content = JsonObj(update, L"content");
                const std::wstring text = content ? JsonStr(content, L"text") : L"";
                if (!text.empty()) {
                    sawText = true;
                    TranslateUpdate ev;
                    ev.requestId = id;
                    ev.textChunk = text;
                    onUpdate(ev);
                }
            }
        } else if (m.HasKey(L"id") && m.GetNamedValue(L"id").ValueType() == json::JsonValueType::Number &&
                   m.GetNamedNumber(L"id") == double(promptId)) {
            if (m.HasKey(L"error")) {
                const auto errObj = JsonObj(m, L"error");
                errorOut = errObj ? JsonStr(errObj, L"message") : L"CodeBuddy ACP error";
                DestroyWarmAcpLocked();
                return false;
            }
            if (warm_)
                warm_->lastUsedMs = GetTickCount64();
            warmCv_.notify_all();
            return sawText;
        }
    }
    DestroyWarmAcpLocked();
    return false;
}

bool LlmCliManager::RunOneShotTranslate(uint64_t id, const TranslateRequest& req, const std::shared_ptr<std::atomic_bool>& cancel,
                                        const TranslateCallback& onUpdate, std::wstring& errorOut)
{
    const RuntimeInfo rt = DiscoverCli(req.backend);
    if (!rt.available) {
        errorOut = req.backend + L" CLI not found";
        return false;
    }

    const std::wstring prompt = BuildTranslatePrompt(req);
    const std::wstring effort = req.effort.empty() ? L"low" : req.effort;
    const bool hasModel = !req.model.empty() && req.model != L"(default)" && req.model != L"default";

    std::vector<std::wstring> args;
    std::string stdinPayload = WideToUtf8(prompt);
    if (req.backend == L"codebuddy") {
        args = {L"-p",
                L"--output-format",
                L"stream-json",
                L"--include-partial-messages",
                L"--verbose",
                L"--effort",
                effort,
                L"--permission-mode",
                L"dontAsk",
                L"--strict-mcp-config",
                L"--mcp-config",
                L"{\"mcpServers\":{}}",
                L"--setting-sources",
                L"user",
                L"--tools",
                L"none",
                L"--system-prompt",
                kSystemPrompt};
        if (hasModel) {
            args.push_back(L"--model");
            args.push_back(req.model);
        }
    } else if (req.backend == L"claude") {
        args = {L"-p",
                L"--output-format",
                L"stream-json",
                L"--include-partial-messages",
                L"--verbose",
                L"--model",
                hasModel ? req.model : L"sonnet",
                L"--effort",
                effort,
                L"--permission-mode",
                L"dontAsk",
                L"--strict-mcp-config",
                L"--mcp-config",
                L"{\"mcpServers\":{}}",
                L"--disable-slash-commands",
                L"--tools",
                L"",
                L"--system-prompt",
                kSystemPrompt};
    } else if (req.backend == L"codex") {
        args = {L"exec",
                L"--json",
                L"--color",
                L"never",
                L"-C",
                TempDir(),
                L"--skip-git-repo-check",
                L"-c",
                L"sandbox_mode=\"read-only\"",
                L"-c",
                L"approval_policy=\"never\"",
                L"-c",
                L"model_reasoning_effort=\"" + effort + L"\""};
        if (hasModel) {
            args.push_back(L"-m");
            args.push_back(req.model);
        }
        args.push_back(L"-");
    } else if (req.backend == L"agy") {
        const std::wstring effectiveModel = hasModel ? req.model : ResolveBackendDefaultModel(L"agy");
        const std::wstring effectiveEffort =
            (ToLower(effectiveModel).ends_with(L"-low") && req.effort.empty()) ? L"low" : effort;
        args = {L"--input-format",
                L"stream-json",
                L"--output-format",
                L"stream-json",
                L"--effort",
                effectiveEffort,
                L"--mode",
                L"plan",
                L"--print-timeout",
                L"0s",
                L"--settings",
                L"{\"toolPermission\":\"strict\",\"allowNonWorkspaceAccess\":false,\"permissions\":{\"allow\":[],\"ask\":[],\"deny\":[\"write_file(*)\",\"command(*)\",\"read_url(*)\",\"execute_url(*)\",\"mcp(*)\"]}}"};
        if (!effectiveModel.empty()) {
            args.push_back(L"--model");
            args.push_back(effectiveModel);
        }
        json::JsonObject u, msg;
        msg.SetNamedValue(L"content", json::JsonValue::CreateStringValue(prompt));
        u.SetNamedValue(L"event", json::JsonValue::CreateStringValue(L"user"));
        u.SetNamedValue(L"message", msg);
        stdinPayload = WideToUtf8(std::wstring(u.Stringify())) + "\n";
    } else if (req.backend == L"grok") {
        const std::wstring effectiveModel = hasModel ? req.model : ResolveBackendDefaultModel(L"grok");
        args = {L"--no-auto-update",
                L"--output-format",
                L"streaming-json",
                L"--effort",
                effort,
                L"--permission-mode",
                L"dontAsk",
                L"--disable-web-search",
                L"--no-subagents",
                L"--no-plan",
                L"--no-memory",
                L"--disallowed-tools",
                L"run_terminal_command,read_file,search_replace,list_dir,grep,write,search_tool,use_tool,workflow"};
        if (!effectiveModel.empty()) {
            args.push_back(L"--model");
            args.push_back(effectiveModel);
        }
        args.push_back(L"-p");
    }

    auto proc = SpawnCli(rt.bin, args, TempDir());
    if (!proc) {
        errorOut = L"Failed to launch " + req.backend;
        return false;
    }
    proc->WriteAll(stdinPayload);
    proc->CloseStdin();

    bool sawText = false;
    std::wstring finalFallback;
    std::map<std::wstring, std::wstring> codexEmitted;
    std::string line;
    const ULONGLONG deadline = GetTickCount64() + kTranslateTimeoutMs;
    while (GetTickCount64() < deadline) {
        const DWORD rem = DWORD(std::max<ULONGLONG>(1, deadline - GetTickCount64()));
        const auto st = proc->ReadLine(line, rem, *cancel);
        if (st == ChildProc::ReadStatus::Cancelled) {
            errorOut = L"Cancelled";
            proc->Close();
            return false;
        }
        if (st == ChildProc::ReadStatus::Timeout) {
            errorOut = L"Request timed out";
            proc->Close();
            return false;
        }
        if (st != ChildProc::ReadStatus::Line)
            break;

        json::JsonObject m{nullptr};
        if (!json::JsonObject::TryParse(Utf8ToWide(line), m))
            continue;

        if (req.backend == L"codebuddy" || req.backend == L"claude") {
            const std::wstring typ = JsonStr(m, L"type");
            if (typ == L"stream_event") {
                const auto ev = JsonObj(m, L"event");
                if (ev && JsonStr(ev, L"type") == L"content_block_delta") {
                    const auto delta = JsonObj(ev, L"delta");
                    if (delta && JsonStr(delta, L"type") == L"text_delta") {
                        const std::wstring chunk = JsonStr(delta, L"text");
                        if (!chunk.empty()) {
                            sawText = true;
                            onUpdate(TranslateUpdate{.requestId = id, .textChunk = chunk});
                        }
                    }
                }
            } else if (typ == L"result") {
                if (m.HasKey(L"is_error") && m.GetNamedValue(L"is_error").ValueType() == json::JsonValueType::Boolean && m.GetNamedBoolean(L"is_error"))
                    errorOut = JsonStr(m, L"result");
                else
                    finalFallback = JsonStr(m, L"result");
            } else if (typ == L"error") {
                errorOut = JsonStr(m, L"message");
            }
        } else if (req.backend == L"codex") {
            const std::wstring typ = JsonStr(m, L"type");
            if ((typ == L"item.completed" || typ == L"item.updated" || typ == L"item.started") && m.HasKey(L"item")) {
                const auto item = JsonObj(m, L"item");
                if (item && JsonStr(item, L"type") == L"agent_message") {
                    const std::wstring text = JsonStr(item, L"text");
                    const std::wstring key = L"m:" + JsonStr(item, L"id");
                    const std::wstring prev = codexEmitted[key];
                    if (text.size() > prev.size() && text.starts_with(prev)) {
                        const std::wstring chunk = text.substr(prev.size());
                        codexEmitted[key] = text;
                        sawText = true;
                        onUpdate(TranslateUpdate{.requestId = id, .textChunk = chunk});
                    }
                }
            } else if (typ == L"turn.failed") {
                const auto errObj = JsonObj(m, L"error");
                errorOut = errObj ? JsonStr(errObj, L"message") : JsonStr(m, L"message");
            }
        } else if (req.backend == L"agy") {
            if (JsonStr(m, L"event") == L"result") {
                if (const auto res = JsonObj(m, L"result")) {
                    const std::wstring status = JsonStr(res, L"status");
                    if (status == L"SUCCESS")
                        finalFallback = JsonStr(res, L"response");
                    else
                        errorOut = JsonStr(res, L"error");
                }
            }
        } else if (req.backend == L"grok") {
            const std::wstring typ = JsonStr(m, L"type");
            if (typ == L"text") {
                const std::wstring data = JsonStr(m, L"data");
                if (!data.empty()) {
                    sawText = true;
                    onUpdate(TranslateUpdate{.requestId = id, .textChunk = data});
                }
            } else if (typ == L"error") {
                errorOut = JsonStr(m, L"message");
            }
        }
    }

    DWORD code = 1;
    if (WaitForSingleObject(proc->process, 1500) == WAIT_OBJECT_0)
        GetExitCodeProcess(proc->process, &code);
    proc->Close();

    if (!sawText && !finalFallback.empty() && errorOut.empty()) {
        sawText = true;
        onUpdate(TranslateUpdate{.requestId = id, .textChunk = finalFallback});
    }
    if (!sawText && errorOut.empty())
        errorOut = req.backend + L" returned empty output (exit " + std::to_wstring(code) + L")";
    return sawText && errorOut.empty();
}

uint64_t LlmCliManager::StartTranslate(const TranslateRequest& req, TranslateCallback onUpdate)
{
    const uint64_t id = nextRequestId_.fetch_add(1);
    auto cancel = std::make_shared<std::atomic_bool>(false);
    auto done = std::make_shared<std::atomic_bool>(false);
    {
        std::lock_guard g(jobsMutex_);
        std::erase_if(workers_, [](WorkerEntry& w) {
            if (!w.done || !w.done->load())
                return false;
            if (w.thread.joinable())
                w.thread.join();
            return true;
        });
        activeCancels_[id] = cancel;
        workers_.push_back(WorkerEntry{
            std::thread([this, id, req, cancel, done, onUpdate] {
                struct DoneGuard {
                    std::shared_ptr<std::atomic_bool> flag;
                    ~DoneGuard() { flag->store(true); }
                } doneGuard{done};

                std::wstring error;
                bool ok = false;
                if (req.backend == L"codebuddy" && req.usePrewarm)
                    ok = RunWarmCodebuddyTranslate(id, req, cancel, onUpdate, error);
                if (!ok && !cancel->load() && error.empty())
                    ok = RunOneShotTranslate(id, req, cancel, onUpdate, error);

                {
                    std::lock_guard lock(jobsMutex_);
                    activeCancels_.erase(id);
                }
                onUpdate(TranslateUpdate{.requestId = id, .error = error, .done = true, .ok = ok});
                if (req.backend == L"codebuddy" && req.usePrewarm && !shuttingDown_.load())
                    ConfigurePrewarm(true, L"codebuddy", req.model, true);
            }),
            done,
        });
    }
    return id;
}

void LlmCliManager::CancelTranslate(uint64_t requestId)
{
    std::lock_guard g(jobsMutex_);
    if (const auto it = activeCancels_.find(requestId); it != activeCancels_.end())
        it->second->store(true);
}

} // namespace atrium
