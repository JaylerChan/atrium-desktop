#include "settings_server.h"

#include "localization.h"
#include "log.h"
#include "shell/pipe_io.h"
#include "shell/process_integrity.h"
#include "shell/logon_task.h"
#include "ui/desktop_widgets.h"

#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>

namespace json = winrt::Windows::Data::Json;

namespace atrium {

namespace {

constexpr int kProtocol = 1;
constexpr DWORD kBuffer = 64 * 1024;
constexpr size_t kMaxRequestBytes = 16 * 1024 * 1024;
constexpr size_t kMaxReplyBytes = 4 * 1024 * 1024;

std::wstring Widen(const std::string& s)
{
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    std::wstring w(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
    return w;
}

std::string Narrow(const std::wstring& w)
{
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(size_t(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::string Reply(const wchar_t* op, const wchar_t* message = nullptr)
{
    json::JsonObject o;
    o.SetNamedValue(L"op", json::JsonValue::CreateStringValue(op));
    if (message)
        o.SetNamedValue(L"message", json::JsonValue::CreateStringValue(message));
    return Narrow(std::wstring(o.Stringify()));
}

std::wstring MakeInstanceId()
{
    static std::atomic<uint64_t> seq{1};
    return std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()) + L"-" +
           std::to_wstring(seq.fetch_add(1, std::memory_order_relaxed));
}

bool MatchesExpected(const json::JsonObject& o, const std::wstring& instanceId, uint64_t revision)
{
    if (o.HasKey(L"instanceId")) {
        const auto v = o.GetNamedValue(L"instanceId");
        if (v.ValueType() != json::JsonValueType::String || std::wstring(v.GetString()) != instanceId)
            return false;
    }
    if (o.HasKey(L"expectedRevision")) {
        const auto v = o.GetNamedValue(L"expectedRevision");
        if (v.ValueType() != json::JsonValueType::Number || v.GetNumber() != double(revision))
            return false;
    }
    return true;
}

std::string ConflictReply(const std::wstring& instanceId, uint64_t revision, const Settings& saved, const Settings& current)
{
    json::JsonObject r;
    r.SetNamedValue(L"op", json::JsonValue::CreateStringValue(L"conflict"));
    r.SetNamedValue(L"instanceId", json::JsonValue::CreateStringValue(instanceId));
    r.SetNamedValue(L"revision", json::JsonValue::CreateNumberValue(double(revision)));
    r.SetNamedValue(L"saved", json::JsonObject::Parse(saved.ToJson()));
    r.SetNamedValue(L"current", json::JsonObject::Parse(current.ToJson()));
    r.SetNamedValue(L"message", json::JsonValue::CreateStringValue(L"settings changed since last read"));
    return Narrow(std::wstring(r.Stringify()));
}

struct ScopedEvent {
    HANDLE handle = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    ~ScopedEvent()
    {
        if (handle)
            CloseHandle(handle);
    }
    ScopedEvent() = default;
    ScopedEvent(const ScopedEvent&) = delete;
    ScopedEvent& operator=(const ScopedEvent&) = delete;
};

} // namespace

std::wstring SettingsPipeName()
{
    DWORD session = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &session);
    return L"\\\\.\\pipe\\Atrium.Core." + std::to_wstring(session);
}

SettingsServer::SettingsServer(HWND host, const Settings& saved, std::wstring pipeName, std::wstring settingsPath,
                               std::function<void(bool)> onAutoUpdateCommitted)
    : host_(host),
      pipeName_(pipeName.empty() ? SettingsPipeName() : std::move(pipeName)),
      settingsPath_(std::move(settingsPath)),
      instanceId_(MakeInstanceId()),
      saved_(saved),
      current_(saved),
      onAutoUpdateCommitted_(std::move(onAutoUpdateCommitted)),
      quit_(CreateEventW(nullptr, TRUE, FALSE, nullptr))
{
    thread_ = std::thread([this] { Run(); });
}

SettingsServer::~SettingsServer()
{
    SetEvent(quit_);
    if (thread_.joinable())
        thread_.join();
    CloseHandle(quit_);
}

Settings SettingsServer::Current()
{
    std::lock_guard g(lock_);
    return current_;
}

Settings SettingsServer::Saved()
{
    std::lock_guard g(lock_);
    return saved_;
}

bool SettingsServer::Save(const Settings& s, std::wstring* warning, std::wstring* error) const
{
    if (warning)
        warning->clear();
    bool startupChanged = false;
    const bool ok = settingsPath_.empty() ? SaveSettings(s, error, &startupChanged) : SaveSettingsTo(settingsPath_, s, error);
    if (ok && settingsPath_.empty() && startupChanged && !UpdateLogonTask(s.startOnLogin, s.startupMode, s.startupElevated, false)) {
        Log(L"settings: settings saved, but Windows startup could not be changed");
        if (warning)
            *warning = Tr(L"Settings were saved, but Windows startup could not be changed. Toggle Start with Windows again, then save.");
    }
    return ok;
}

std::wstring SettingsServer::EffectiveSettingsPath() const { return settingsPath_.empty() ? SettingsPath() : settingsPath_; }

bool SettingsServer::Modify(const std::function<void(Settings&)>& change)
{
    std::lock_guard t(txn_);
    Settings saved, current;
    {
        std::lock_guard g(lock_);
        saved = saved_;
        current = current_;
    }
    change(saved);
    saved.Clamp();
    if (!Save(saved)) {
        Log(L"settings: could not save %s", EffectiveSettingsPath().c_str());
        return false;
    }
    change(current);
    current.Clamp();
    std::function<void(bool)> onAutoUpdateCommitted;
    {
        std::lock_guard g(lock_);
        saved_ = saved;
        ++revision_;
        onAutoUpdateCommitted = onAutoUpdateCommitted_;
    }
    if (onAutoUpdateCommitted)
        onAutoUpdateCommitted(saved.autoUpdate);
    SetCurrent(current);
    return true;
}

void SettingsServer::SetCurrent(const Settings& s)
{
    {
        std::lock_guard g(lock_);
        current_ = s;
    }
    if (host_)
        PostMessageW(host_, WM_ATRIUM_SETTINGS, 0, 0);
}

void SettingsServer::Run()
{
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    KernelObjectSecurity security = KernelObjectSecurity::CreateSameUserPipe();
    if (!security.Valid()) {
        Log(L"pipe: could not build pipe security descriptor (%lu); failing closed", GetLastError());
        winrt::uninit_apartment();
        return;
    }
    ScopedEvent connectEvent;
    if (!connectEvent.handle) {
        Log(L"pipe: could not create connect event (%lu)", GetLastError());
        winrt::uninit_apartment();
        return;
    }
    bool readyNotified = false;
    HANDLE pipe = INVALID_HANDLE_VALUE;
    while (WaitForSingleObject(quit_, 0) == WAIT_TIMEOUT) {
        if (pipe == INVALID_HANDLE_VALUE) {
            // First instance only: another process cannot pre-create our pipe name.
            pipe = CreateNamedPipeW(pipeName_.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                    PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, kBuffer, kBuffer, 0, security.Get());
            if (pipe == INVALID_HANDLE_VALUE) {
                Log(L"pipe: CreateNamedPipe failed (%lu)", GetLastError());
                if (WaitForSingleObject(quit_, 2000) != WAIT_TIMEOUT)
                    break;
                continue;
            }
            ready_ = true;
            if (!readyNotified) {
                readyNotified = true;
                if (host_)
                    PostMessageW(host_, WM_ATRIUM_SERVER_READY, 0, 0);
            }
        }
        OVERLAPPED ov{};
        ov.hEvent = connectEvent.handle;
        const PipeConnectResult conn = ConnectPipeOverlapped(pipe, ov, quit_);
        if (conn == PipeConnectResult::Cancelled)
            break;
        if (conn == PipeConnectResult::ClientClosedEarly)
            continue;
        if (conn == PipeConnectResult::Error) {
            CloseHandle(pipe);
            pipe = INVALID_HANDLE_VALUE;
            continue;
        }
        Serve(pipe);

        // A client that leaves without committing gets its preview reverted.
        std::lock_guard t(txn_);
        Settings saved, current;
        {
            std::lock_guard g(lock_);
            saved = saved_;
            current = current_;
        }
        if (current.ToJson() != saved.ToJson()) {
            Log(L"pipe: client left with an unsaved preview, reverted");
            SetCurrent(saved);
        }
    }
    if (pipe != INVALID_HANDLE_VALUE)
        CloseHandle(pipe);
    winrt::uninit_apartment();
}

void SettingsServer::Serve(HANDLE pipe)
{
    PipeDisconnectGuard disconnect{pipe};
    ScopedEvent event;
    if (!event.handle)
        return;
    OVERLAPPED ov{};
    ov.hEvent = event.handle;

    for (;;) {
        std::string message;
        bool disconnected = false;
        DWORD lastErr = ERROR_SUCCESS;
        if (!ReadPipeMessageOverlappedTimed(pipe, ov, quit_, INFINITE, kBuffer, kMaxRequestBytes, message, disconnected, &lastErr)) {
            if (lastErr == ERROR_INSUFFICIENT_BUFFER)
                Log(L"pipe: request exceeded 1 MB, disconnecting");
            return;
        }

        const std::string reply = Handle(message);
        if (!WritePipeMessageOverlappedTimed(pipe, ov, quit_, INFINITE, kMaxReplyBytes, reply))
            return;
    }
}

void SettingsServer::FinishPick(uint64_t id, std::string reply)
{
    std::lock_guard g(pickLock_);
    if (const auto it = picks_.find(id); it != picks_.end())
        it->second = std::move(reply);
}

// pick-apps and pick-result (no settings change: no txn_); nullopt for any other request.
std::optional<std::string> SettingsServer::HandlePick(const std::wstring& op, const json::JsonObject& o)
{
    if (op == L"pick-apps") {
        // Launchpad opens to choose apps; the answer is asked for with pick-result (a pick takes the user's time).
        if (!host_)
            return Reply(L"error", L"no host window");
        const PickPurpose purpose = o.GetNamedString(L"for", L"") == L"stage" ? PickPurpose::Stage : PickPurpose::MenuBar;
        uint64_t id = 0;
        {
            std::lock_guard g(pickLock_);
            id = ++pickSeq_;
            while (picks_.size() >= 16)
                picks_.erase(picks_.begin());
            picks_[id] = std::nullopt;
        }
        PostMessageW(host_, WM_ATRIUM_PICK_APPS, WPARAM(id), LPARAM(purpose));
        json::JsonObject r;
        r.SetNamedValue(L"op", json::JsonValue::CreateStringValue(L"ok"));
        r.SetNamedValue(L"id", json::JsonValue::CreateNumberValue(double(id)));
        return Narrow(std::wstring(r.Stringify()));
    }
    if (op == L"pick-result") {
        const auto id = uint64_t(o.GetNamedNumber(L"id", 0));
        std::lock_guard g(pickLock_);
        const auto it = picks_.find(id);
        if (it == picks_.end())
            return Reply(L"error", L"unknown pick");
        if (!it->second)
            return Reply(L"pending");
        std::string reply = std::move(*it->second);
        picks_.erase(it);
        return reply;
    }
    return std::nullopt;
}

std::string SettingsServer::Handle(const std::string& request)
{
    json::JsonObject o{nullptr};
    if (!json::JsonObject::TryParse(Widen(request), o) || !o.HasKey(L"op"))
        return Reply(L"error", L"malformed request");
    std::wstring op(o.GetNamedString(L"op", L""));

    if (op == L"add-widget") {
        // Not a settings change (no txn_: the UI thread may be waiting for it in Modify).
        if (!host_)
            return Reply(L"error", L"no room for another widget");
        std::wstring kind(o.GetNamedString(L"kind", L"")), size(o.GetNamedString(L"size", L"small"));
        WidgetKind widgetKind;
        WidgetSize widgetSize;
        if (!DesktopWidgets::ParseNames(kind, size, widgetKind, widgetSize))
            return Reply(L"error", L"unknown widget kind");
        DWORD_PTR added = 0;
        SendMessageTimeoutW(host_, WM_ATRIUM_ADD_WIDGET, WPARAM(widgetKind), LPARAM(widgetSize), SMTO_ABORTIFHUNG, 3000, &added);
        return added ? Reply(L"ok") : Reply(L"error", L"no room for another widget");
    }
    if (op == L"cli-models") {
        if (!onQueryCliModels)
            return Reply(L"error", L"cli manager unavailable");
        const bool force = o.HasKey(L"force") && o.GetNamedValue(L"force").ValueType() == json::JsonValueType::Boolean && o.GetNamedBoolean(L"force");
        return Narrow(onQueryCliModels(force));
    }
    if (op == L"open-translate") {
        if (!host_)
            return Reply(L"error", L"no host window");
        PostMessageW(host_, WM_ATRIUM_OPEN_TRANSLATE, 0, 0);
        return Reply(L"ok");
    }
    if (op == L"open-clipboard") {
        if (!host_)
            return Reply(L"error", L"no host window");
        PostMessageW(host_, WM_ATRIUM_OPEN_CLIPBOARD, 0, 0);
        return Reply(L"ok");
    }
    if (op == L"open-screenshot") {
        if (!host_)
            return Reply(L"error", L"no host window");
        PostMessageW(host_, WM_ATRIUM_OPEN_SCREENSHOT, 0, 0);
        return Reply(L"ok");
    }
    if (op == L"open-workspace") {
        if (!host_)
            return Reply(L"error", L"no host window");
        PostMessageW(host_, WM_ATRIUM_OPEN_WORKSPACE, 0, 0);
        return Reply(L"ok");
    }
    if (op == L"agent-status" || op == L"agent-hooks" || op == L"mail-list" || op == L"mail-save" || op == L"mail-test" ||
        op == L"mail-delete" || op == L"mail-sync" || op.rfind(L"cw-", 0) == 0 || op.rfind(L"memclean-", 0) == 0 ||
        op.rfind(L"ime-", 0) == 0 || op.rfind(L"ai-", 0) == 0 || op.rfind(L"quick-drop-", 0) == 0 ||
        op.rfind(L"wallpaper-", 0) == 0 || op.rfind(L"stage-", 0) == 0) {
        if (!onIslandRpc)
            return Reply(L"error", L"island rpc unavailable");
        return Narrow(onIslandRpc(op, o));
    }
    if (std::optional<std::string> reply = HandlePick(op, o))
        return *reply;

    std::lock_guard t(txn_);
    Settings saved, current;
    uint64_t revision = 1;
    {
        std::lock_guard g(lock_);
        saved = saved_;
        current = current_;
        revision = revision_;
    }
    if (op == L"get") {
        json::JsonObject r;
        r.SetNamedValue(L"op", json::JsonValue::CreateStringValue(L"state"));
        r.SetNamedValue(L"protocol", json::JsonValue::CreateNumberValue(kProtocol));
        r.SetNamedValue(L"instanceId", json::JsonValue::CreateStringValue(instanceId_));
        r.SetNamedValue(L"revision", json::JsonValue::CreateNumberValue(double(revision)));
        const PrivilegeMode privilegeMode = CurrentPrivilegeMode();
        r.SetNamedValue(L"elevated", json::JsonValue::CreateBooleanValue(IsElevatedProcess()));
        r.SetNamedValue(L"privilegeMode", json::JsonValue::CreateStringValue(PrivilegeModeWireName(privilegeMode)));
        r.SetNamedValue(L"canDeElevate", json::JsonValue::CreateBooleanValue(CanDeElevateToShell(privilegeMode)));
        r.SetNamedValue(L"saved", json::JsonObject::Parse(saved.ToJson()));
        r.SetNamedValue(L"current", json::JsonObject::Parse(current.ToJson()));
        r.SetNamedValue(L"path", json::JsonValue::CreateStringValue(EffectiveSettingsPath()));
        return Narrow(std::wstring(r.Stringify()));
    }
    if (op == L"quit") {
        if (!host_)
            return Reply(L"error", L"no host window");
        PostMessageW(host_, WM_CLOSE, 0, 0);
        return Reply(L"ok");
    }
    if (op == L"cancel") {
        Log(L"pipe: cancel, back to the saved settings");
        SetCurrent(saved);
        return Reply(L"ok");
    }
    if (op == L"preview" || op == L"commit") {
        if (!o.HasKey(L"settings") || o.GetNamedValue(L"settings").ValueType() != json::JsonValueType::Object)
            return Reply(L"error", L"missing settings object");
        Settings next;
        if (!Settings::FromJson(std::wstring(o.GetNamedObject(L"settings").Stringify()), current, next))
            return Reply(L"error", L"invalid settings");
        if (op == L"commit") {
            if (!MatchesExpected(o, instanceId_, revision))
                return ConflictReply(instanceId_, revision, saved, current);
            std::wstring warning, error;
            if (!Save(next, &warning, &error)) {
                Log(L"pipe: could not save settings (%s)", EffectiveSettingsPath().c_str());
                return Reply(L"error", error.empty() ? L"could not save settings" : error.c_str());
            }
            Log(L"pipe: commit saved");
            uint64_t nextRevision = 0;
            std::function<void(bool)> onAutoUpdateCommitted;
            {
                std::lock_guard g(lock_);
                saved_ = next;
                nextRevision = ++revision_;
                onAutoUpdateCommitted = onAutoUpdateCommitted_;
            }
            if (onAutoUpdateCommitted)
                onAutoUpdateCommitted(next.autoUpdate);
            SetCurrent(next);
            json::JsonObject reply;
            reply.SetNamedValue(L"op", json::JsonValue::CreateStringValue(L"ok"));
            reply.SetNamedValue(L"instanceId", json::JsonValue::CreateStringValue(instanceId_));
            reply.SetNamedValue(L"revision", json::JsonValue::CreateNumberValue(double(nextRevision)));
            if (!warning.empty())
                reply.SetNamedValue(L"warning", json::JsonValue::CreateStringValue(warning));
            return Narrow(std::wstring(reply.Stringify()));
        } // lock released before SetCurrent takes it again
        SetCurrent(next);
        return Reply(L"ok");
    }
    return Reply(L"error", L"unknown op");
}

} // namespace atrium
