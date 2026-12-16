#include "shell/mail_client.h"

#include "log.h"
#include "shell/ole_drag.h"
#include "shell/tls_socket.h"

#include <wincrypt.h>
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace json = winrt::Windows::Data::Json;

namespace atrium {

namespace {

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

std::wstring BytesToWideCharset(const std::string& bytes, const std::string& charset)
{
    if (bytes.empty())
        return {};
    std::string low = charset;
    for (char& c : low)
        c = char(tolower(static_cast<unsigned char>(c)));
    UINT cp = CP_UTF8;
    if (low == "gbk" || low == "gb2312" || low == "x-gbk")
        cp = 936;
    else if (low == "gb18030")
        cp = 54936;
    else if (low == "iso-8859-1" || low == "latin1" || low == "us-ascii")
        cp = 28591;
    const int n = MultiByteToWideChar(cp, 0, bytes.data(), int(bytes.size()), nullptr, 0);
    if (n <= 0)
        return Utf8ToWide(bytes);
    std::wstring out(size_t(n), L'\0');
    MultiByteToWideChar(cp, 0, bytes.data(), int(bytes.size()), out.data(), n);
    return out;
}

std::string Base64Encode(std::string_view raw)
{
    if (raw.empty())
        return {};
    DWORD len = 0;
    CryptBinaryToStringA(reinterpret_cast<const BYTE*>(raw.data()), DWORD(raw.size()), CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, nullptr, &len);
    if (len == 0)
        return {};
    std::string out(len, '\0');
    if (!CryptBinaryToStringA(reinterpret_cast<const BYTE*>(raw.data()), DWORD(raw.size()), CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, out.data(), &len))
        return {};
    out.resize(len);
    return out;
}

std::string Base64Decode(std::string_view b64)
{
    if (b64.empty())
        return {};
    DWORD len = 0;
    if (!CryptStringToBinaryA(b64.data(), DWORD(b64.size()), CRYPT_STRING_BASE64, nullptr, &len, nullptr, nullptr) || len == 0)
        return {};
    std::string out(len, '\0');
    if (!CryptStringToBinaryA(b64.data(), DWORD(b64.size()), CRYPT_STRING_BASE64, reinterpret_cast<BYTE*>(out.data()), &len, nullptr, nullptr))
        return {};
    out.resize(len);
    return out;
}

std::wstring ProtectSecret(const std::wstring& plain)
{
    if (plain.empty())
        return {};
    const std::string utf8 = WideToUtf8(plain);
    DATA_BLOB in{DWORD(utf8.size()), reinterpret_cast<BYTE*>(const_cast<char*>(utf8.data()))};
    DATA_BLOB out{};
    if (!CryptProtectData(&in, L"AtriumMail", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out))
        return {};
    const std::string b64 = Base64Encode(std::string_view(reinterpret_cast<const char*>(out.pbData), out.cbData));
    LocalFree(out.pbData);
    return Utf8ToWide(b64);
}

std::wstring UnprotectSecret(const std::wstring& enc)
{
    if (enc.empty())
        return {};
    const std::string raw = Base64Decode(WideToUtf8(enc));
    if (raw.empty())
        return {};
    DATA_BLOB in{DWORD(raw.size()), reinterpret_cast<BYTE*>(const_cast<char*>(raw.data()))};
    DATA_BLOB out{};
    if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out))
        return {};
    std::string plain(reinterpret_cast<const char*>(out.pbData), out.cbData);
    LocalFree(out.pbData);
    return Utf8ToWide(plain);
}

std::string DecodeQ(std::string_view in)
{
    std::string out;
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '_') {
            out.push_back(' ');
        } else if (in[i] == '=' && i + 2 < in.size() && isxdigit(static_cast<unsigned char>(in[i + 1])) &&
                   isxdigit(static_cast<unsigned char>(in[i + 2]))) {
            const char hex[3] = {in[i + 1], in[i + 2], '\0'};
            out.push_back(char(strtol(hex, nullptr, 16)));
            i += 2;
        } else {
            out.push_back(in[i]);
        }
    }
    return out;
}

std::wstring DecodeRfc2047(std::string raw)
{
    std::wstring out;
    size_t pos = 0;
    while (pos < raw.size()) {
        const size_t start = raw.find("=?", pos);
        if (start == std::string::npos) {
            out += Utf8ToWide(raw.substr(pos));
            break;
        }
        if (start > pos) {
            const std::string gap = raw.substr(pos, start - pos);
            bool onlyWs = std::all_of(gap.begin(), gap.end(), [](char c) { return c == ' ' || c == '\t'; });
            if (!onlyWs || out.empty())
                out += Utf8ToWide(gap);
        }
        const size_t q1 = raw.find('?', start + 2);
        const size_t q2 = q1 != std::string::npos ? raw.find('?', q1 + 1) : std::string::npos;
        const size_t end = q2 != std::string::npos ? raw.find("?=", q2 + 1) : std::string::npos;
        if (q1 == std::string::npos || q2 == std::string::npos || end == std::string::npos) {
            out += Utf8ToWide(raw.substr(start));
            break;
        }
        const std::string charset = raw.substr(start + 2, q1 - (start + 2));
        const char enc = char(toupper(static_cast<unsigned char>(raw[q1 + 1])));
        const std::string payload = raw.substr(q2 + 1, end - (q2 + 1));
        const std::string decoded = enc == 'B' ? Base64Decode(payload) : DecodeQ(payload);
        out += BytesToWideCharset(decoded, charset);
        pos = end + 2;
    }
    while (!out.empty() && (out.back() == L' ' || out.back() == L'\r' || out.back() == L'\n'))
        out.pop_back();
    return out;
}

std::string ImapQuote(const std::string& s)
{
    std::string out = "\"";
    for (char c : s) {
        if (c == '\\' || c == '"')
            out.push_back('\\');
        if (c != '\r' && c != '\n')
            out.push_back(c);
    }
    out.push_back('"');
    return out;
}

void ApplyProviderDefaults(MailAccountInput& in)
{
    if (in.provider == L"qq") {
        if (in.imapHost.empty())
            in.imapHost = L"imap.qq.com";
        if (in.imapPort <= 0)
            in.imapPort = 993;
        if (in.smtpHost.empty())
            in.smtpHost = L"smtp.qq.com";
        if (in.smtpPort <= 0)
            in.smtpPort = 465;
    } else if (in.provider == L"163") {
        if (in.imapHost.empty())
            in.imapHost = L"imap.163.com";
        if (in.imapPort <= 0)
            in.imapPort = 993;
        if (in.smtpHost.empty())
            in.smtpHost = L"smtp.163.com";
        if (in.smtpPort <= 0)
            in.smtpPort = 465;
    } else if (in.provider == L"gmail") {
        if (in.imapHost.empty())
            in.imapHost = L"imap.gmail.com";
        if (in.imapPort <= 0)
            in.imapPort = 993;
        if (in.smtpHost.empty())
            in.smtpHost = L"smtp.gmail.com";
        if (in.smtpPort <= 0)
            in.smtpPort = 465;
    }
}

std::wstring MakeAccountId(const std::wstring& provider, const std::wstring& email)
{
    uint64_t h = 14695981039346656037ULL;
    const std::string s = WideToUtf8(provider + L":" + email);
    for (uint8_t b : s) {
        h ^= b;
        h *= 1099511628211ULL;
    }
    wchar_t buf[20]{};
    swprintf_s(buf, L"m_%016llx", static_cast<unsigned long long>(h));
    return buf;
}

std::wstring JsonStr(const json::JsonObject& o, const wchar_t* k, const std::wstring& def = L"")
{
    if (!o || !o.HasKey(k))
        return def;
    const auto v = o.GetNamedValue(k);
    return v && v.ValueType() == json::JsonValueType::String ? std::wstring(v.GetString()) : def;
}

bool ImapWaitTagged(TlsSocket& sock, const std::string& tag, std::vector<std::string>& linesOut, std::wstring& errorOut)
{
    linesOut.clear();
    for (int iter = 0; iter < 512; ++iter) {
        std::string line;
        if (!sock.ReadLine(line, 12000, errorOut))
            return false;
        // Handle literal {NNN} if present at end of line
        if (line.size() >= 3 && line.back() == '}') {
            const size_t lbrace = line.rfind('{');
            if (lbrace != std::string::npos) {
                const size_t litLen = size_t(strtoull(line.c_str() + lbrace + 1, nullptr, 10));
                if (litLen > 0 && litLen <= 512 * 1024) {
                    std::string lit;
                    if (!sock.ReadExact(litLen, lit, 12000, errorOut))
                        return false;
                    line += "\n" + lit;
                    std::string tail;
                    if (sock.ReadLine(tail, 12000, errorOut))
                        line += "\n" + tail;
                }
            }
        }
        linesOut.push_back(line);
        if (line.starts_with(tag + " OK"))
            return true;
        if (line.starts_with(tag + " NO") || line.starts_with(tag + " BAD")) {
            errorOut = Utf8ToWide(line);
            return false;
        }
    }
    errorOut = L"IMAP response exceeded limit";
    return false;
}

std::wstring ShortenSender(const std::wstring& rawFrom, std::wstring& addrOut)
{
    const size_t lt = rawFrom.find(L'<');
    const size_t gt = rawFrom.find(L'>');
    if (lt != std::wstring::npos && gt != std::wstring::npos && gt > lt) {
        addrOut = rawFrom.substr(lt + 1, gt - lt - 1);
        std::wstring name = rawFrom.substr(0, lt);
        while (!name.empty() && (name.back() == L' ' || name.back() == L'"' || name.back() == L'\''))
            name.pop_back();
        while (!name.empty() && (name.front() == L' ' || name.front() == L'"' || name.front() == L'\''))
            name.erase(name.begin());
        return name.empty() ? addrOut : name;
    }
    addrOut = rawFrom;
    return rawFrom;
}

void ParseImapFetchBlock(const std::string& rawBlock, const std::wstring& accId, const std::wstring& accEmail, const std::wstring& provider,
                         MailMessage& msgOut)
{
    msgOut = {};
    msgOut.accountId = accId;
    msgOut.accountEmail = accEmail;
    msgOut.provider = provider;

    if (const size_t uidPos = rawBlock.find("UID "); uidPos != std::string::npos)
        msgOut.uid = uint32_t(strtoul(rawBlock.c_str() + uidPos + 4, nullptr, 10));

    if (const size_t flPos = rawBlock.find("FLAGS ("); flPos != std::string::npos) {
        const size_t flEnd = rawBlock.find(')', flPos);
        const std::string flags = rawBlock.substr(flPos, flEnd == std::string::npos ? 32 : flEnd - flPos);
        msgOut.unread = flags.find("\\Seen") == std::string::npos;
    }

    // Parse unfolded email headers inside rawBlock
    std::string unfolded;
    std::istringstream iss(rawBlock);
    std::string line;
    bool inHeaders = false;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (!inHeaders) {
            if (line.find('{') != std::string::npos && (line.find("FETCH") != std::string::npos || line.find("BODY") != std::string::npos))
                inHeaders = true;
            continue;
        }
        if (line == ")")
            break;
        if (!line.empty() && (line[0] == ' ' || line[0] == '\t') && !unfolded.empty())
            unfolded += " " + line.substr(line.find_first_not_of(" \t"));
        else
            unfolded += "\n" + line;
    }

    std::string rawFrom, rawSubj, rawDate;
    std::istringstream hss(unfolded);
    while (std::getline(hss, line)) {
        std::string low = line;
        for (char& c : low)
            c = char(tolower(static_cast<unsigned char>(c)));
        if (low.starts_with("from:"))
            rawFrom = line.substr(line.find(':') + 1);
        else if (low.starts_with("subject:"))
            rawSubj = line.substr(line.find(':') + 1);
        else if (low.starts_with("date:"))
            rawDate = line.substr(line.find(':') + 1);
    }

    auto trimA = [](std::string s) {
        while (!s.empty() && (s.front() == ' ' || s.front() == '\t'))
            s.erase(s.begin());
        while (!s.empty() && (s.back() == ' ' || s.back() == '\r'))
            s.pop_back();
        return s;
    };

    const std::wstring decodedFrom = DecodeRfc2047(trimA(rawFrom));
    msgOut.fromName = ShortenSender(decodedFrom, msgOut.fromAddr);
    msgOut.subject = DecodeRfc2047(trimA(rawSubj));
    if (msgOut.subject.empty())
        msgOut.subject = L"(No subject)";
    msgOut.dateText = Utf8ToWide(trimA(rawDate));
    if (msgOut.dateText.size() > 22)
        msgOut.dateText.resize(22);
}

bool SmtpExpect(TlsSocket& sock, const char* expectedPrefix, std::wstring& errorOut)
{
    for (int i = 0; i < 64; ++i) {
        std::string line;
        if (!sock.ReadLine(line, 12000, errorOut))
            return false;
        if (line.size() >= 4 && line[3] == '-')
            continue;
        if (!line.starts_with(expectedPrefix)) {
            errorOut = Utf8ToWide(line);
            return false;
        }
        return true;
    }
    errorOut = L"SMTP multi-line reply exceeded limit";
    return false;
}

} // namespace

MailManager::MailManager() : wakeEvent_(CreateEventW(nullptr, FALSE, FALSE, nullptr))
{
    std::lock_guard g(mutex_);
    LoadAccountsLocked();
}

MailManager::~MailManager()
{
    Shutdown();
    if (wakeEvent_) {
        CloseHandle(wakeEvent_);
        wakeEvent_ = nullptr;
    }
}

void MailManager::Apply(bool enabled, const std::wstring& proxyUrl)
{
    {
        std::lock_guard g(mutex_);
        proxyUrl_ = proxyUrl;
    }
    const bool prev = enabled_.exchange(enabled);
    if (enabled) {
        std::lock_guard g(workerMutex_);
        if (!shuttingDown_.load() && !worker_.joinable())
            worker_ = std::thread([this] { RunWorker(); });
        else if (!prev)
            SyncNow();
    }
}

void MailManager::Shutdown()
{
    shuttingDown_.store(true);
    if (wakeEvent_)
        SetEvent(wakeEvent_);
    std::lock_guard g(workerMutex_);
    if (worker_.joinable())
        worker_.join();
}

void MailManager::SyncNow()
{
    if (wakeEvent_)
        SetEvent(wakeEvent_);
}

void MailManager::LoadAccountsLocked()
{
    accounts_.clear();
    const auto p = std::filesystem::path(AtriumDataDir()) / L"mail_accounts.json";
    std::error_code ec;
    if (!std::filesystem::exists(p, ec))
        return;
    std::ifstream f(p, std::ios::binary);
    if (!f)
        return;
    std::string bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    json::JsonArray arr{nullptr};
    if (!json::JsonArray::TryParse(Utf8ToWide(bytes), arr))
        return;
    for (const auto& item : arr) {
        if (!item || item.ValueType() != json::JsonValueType::Object)
            continue;
        const auto o = item.GetObject();
        AccountRecord r;
        r.id = JsonStr(o, L"id");
        r.provider = JsonStr(o, L"provider", L"qq");
        r.email = JsonStr(o, L"email");
        r.secretEnc = JsonStr(o, L"secretEnc");
        r.imapHost = JsonStr(o, L"imapHost");
        r.imapPort = o.HasKey(L"imapPort") ? int(o.GetNamedNumber(L"imapPort")) : 993;
        r.smtpHost = JsonStr(o, L"smtpHost");
        r.smtpPort = o.HasKey(L"smtpPort") ? int(o.GetNamedNumber(L"smtpPort")) : 465;
        r.useProxy = o.HasKey(L"useProxy") && o.GetNamedBoolean(L"useProxy");
        if (!r.id.empty() && !r.email.empty())
            accounts_.push_back(std::move(r));
    }
}

bool MailManager::SaveAccountsLocked() const
{
    const auto dir = std::filesystem::path(AtriumDataDir());
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    const auto p = dir / L"mail_accounts.json";
    json::JsonArray arr;
    for (const auto& r : accounts_) {
        json::JsonObject o;
        o.SetNamedValue(L"id", json::JsonValue::CreateStringValue(r.id));
        o.SetNamedValue(L"provider", json::JsonValue::CreateStringValue(r.provider));
        o.SetNamedValue(L"email", json::JsonValue::CreateStringValue(r.email));
        o.SetNamedValue(L"secretEnc", json::JsonValue::CreateStringValue(r.secretEnc));
        o.SetNamedValue(L"imapHost", json::JsonValue::CreateStringValue(r.imapHost));
        o.SetNamedValue(L"imapPort", json::JsonValue::CreateNumberValue(double(r.imapPort)));
        o.SetNamedValue(L"smtpHost", json::JsonValue::CreateStringValue(r.smtpHost));
        o.SetNamedValue(L"smtpPort", json::JsonValue::CreateNumberValue(double(r.smtpPort)));
        o.SetNamedValue(L"useProxy", json::JsonValue::CreateBooleanValue(r.useProxy));
        arr.Append(o);
    }
    const std::string outBytes = WideToUtf8(std::wstring(arr.Stringify())) + "\n";
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    if (!f)
        return false;
    f.write(outBytes.data(), std::streamsize(outBytes.size()));
    return f.good();
}

std::wstring MailManager::AccountsJson() const
{
    std::lock_guard g(mutex_);
    json::JsonObject root;
    root.SetNamedValue(L"op", json::JsonValue::CreateStringValue(L"ok"));
    root.SetNamedValue(L"unread", json::JsonValue::CreateNumberValue(double(UnreadCountLocked())));
    root.SetNamedValue(L"lastError", json::JsonValue::CreateStringValue(lastError_));
    json::JsonArray arr;
    for (const auto& r : accounts_) {
        json::JsonObject o;
        o.SetNamedValue(L"id", json::JsonValue::CreateStringValue(r.id));
        o.SetNamedValue(L"provider", json::JsonValue::CreateStringValue(r.provider));
        o.SetNamedValue(L"email", json::JsonValue::CreateStringValue(r.email));
        o.SetNamedValue(L"imapHost", json::JsonValue::CreateStringValue(r.imapHost));
        o.SetNamedValue(L"imapPort", json::JsonValue::CreateNumberValue(double(r.imapPort)));
        o.SetNamedValue(L"smtpHost", json::JsonValue::CreateStringValue(r.smtpHost));
        o.SetNamedValue(L"smtpPort", json::JsonValue::CreateNumberValue(double(r.smtpPort)));
        o.SetNamedValue(L"useProxy", json::JsonValue::CreateBooleanValue(r.useProxy));
        o.SetNamedValue(L"status", json::JsonValue::CreateStringValue(r.lastSyncStatus));
        arr.Append(o);
    }
    root.SetNamedValue(L"accounts", arr);
    return std::wstring(root.Stringify());
}

std::vector<MailMessage> MailManager::RecentMessages() const
{
    std::lock_guard g(mutex_);
    return messages_;
}

int MailManager::UnreadCountLocked() const
{
    int count = 0;
    for (const auto& m : messages_) {
        if (m.unread)
            ++count;
    }
    return count;
}

int MailManager::UnreadCount() const
{
    std::lock_guard g(mutex_);
    return UnreadCountLocked();
}

void MailManager::MarkReadAsync(const std::wstring& accountId, uint32_t uid)
{
    {
        std::lock_guard g(mutex_);
        for (auto& m : messages_) {
            if (m.accountId == accountId && m.uid == uid)
                m.unread = false;
        }
        pendingMarkRead_.emplace_back(accountId, uid);
    }
    if (onUpdated)
        onUpdated();
    SyncNow();
}

std::wstring MailManager::LastError() const
{
    std::lock_guard g(mutex_);
    return lastError_;
}

bool MailManager::TestConnection(const MailAccountInput& rawIn, std::wstring& infoOut, std::wstring& errorOut) const
{
    MailAccountInput in = rawIn;
    ApplyProviderDefaults(in);
    std::wstring proxy;
    std::wstring pwd = in.password;
    {
        std::lock_guard g(mutex_);
        proxy = in.useProxy ? proxyUrl_ : L"";
        if (pwd.empty() && !in.id.empty()) {
            for (const auto& a : accounts_) {
                if (a.id == in.id) {
                    pwd = UnprotectSecret(a.secretEnc);
                    break;
                }
            }
        }
    }
    if (in.email.empty() || pwd.empty() || in.imapHost.empty()) {
        errorOut = L"Email, password/auth code, and IMAP host are required";
        return false;
    }

    TlsSocket sock;
    if (!sock.Connect(WideToUtf8(in.imapHost), in.imapPort, proxy, 10000, errorOut))
        return false;

    std::string greet;
    if (!sock.ReadLine(greet, 10000, errorOut))
        return false;

    std::vector<std::string> lines;
    const std::string loginCmd = "A1 LOGIN " + ImapQuote(WideToUtf8(in.email)) + " " + ImapQuote(WideToUtf8(pwd)) + "\r\n";
    if (!sock.SendAll(loginCmd, errorOut) || !ImapWaitTagged(sock, "A1", lines, errorOut))
        return false;

    if (in.provider == L"163" || in.imapHost.find(L"163.com") != std::wstring::npos || in.imapHost.find(L"126.com") != std::wstring::npos) {
        const std::string idCmd = "A2 ID (\"name\" \"Atrium\" \"version\" \"1.0\" \"vendor\" \"Atrium\")\r\n";
        sock.SendAll(idCmd, errorOut);
        ImapWaitTagged(sock, "A2", lines, errorOut);
    }

    if (!sock.SendAll("A3 SELECT INBOX\r\n", errorOut) || !ImapWaitTagged(sock, "A3", lines, errorOut))
        return false;

    std::wstring existsStr = L"0";
    for (const auto& l : lines) {
        if (l.find("EXISTS") != std::string::npos) {
            const size_t sp = l.find('*');
            if (sp != std::string::npos)
                existsStr = std::to_wstring(strtoul(l.c_str() + sp + 1, nullptr, 10));
        }
    }
    sock.SendAll("A4 LOGOUT\r\n", errorOut);
    infoOut = L"INBOX ready (" + existsStr + L" messages)";
    return true;
}

bool MailManager::SaveAccount(const MailAccountInput& rawIn, std::wstring& errorOut)
{
    MailAccountInput in = rawIn;
    ApplyProviderDefaults(in);
    if (in.email.empty() || in.imapHost.empty() || in.smtpHost.empty()) {
        errorOut = L"Email and IMAP/SMTP hosts are required";
        return false;
    }

    {
        std::lock_guard g(mutex_);
        AccountRecord* existing = nullptr;
        const std::wstring id = in.id.empty() ? MakeAccountId(in.provider, in.email) : in.id;
        for (auto& a : accounts_) {
            if (a.id == id) {
                existing = &a;
                break;
            }
        }
        std::wstring enc = in.password.empty() ? (existing ? existing->secretEnc : L"") : ProtectSecret(in.password);
        if (enc.empty()) {
            errorOut = L"Password or App Password is required";
            return false;
        }
        if (existing) {
            existing->provider = in.provider;
            existing->email = in.email;
            existing->secretEnc = std::move(enc);
            existing->imapHost = in.imapHost;
            existing->imapPort = in.imapPort;
            existing->smtpHost = in.smtpHost;
            existing->smtpPort = in.smtpPort;
            existing->useProxy = in.useProxy;
        } else {
            AccountRecord r;
            r.id = id;
            r.provider = in.provider;
            r.email = in.email;
            r.secretEnc = std::move(enc);
            r.imapHost = in.imapHost;
            r.imapPort = in.imapPort;
            r.smtpHost = in.smtpHost;
            r.smtpPort = in.smtpPort;
            r.useProxy = in.useProxy;
            accounts_.push_back(std::move(r));
        }
        if (!SaveAccountsLocked()) {
            errorOut = L"Failed to save mail_accounts.json";
            return false;
        }
    }
    SyncNow();
    return true;
}

bool MailManager::DeleteAccount(const std::wstring& id)
{
    bool removed = false;
    {
        std::lock_guard g(mutex_);
        const size_t n = std::erase_if(accounts_, [&](const AccountRecord& r) { return r.id == id; });
        std::erase_if(messages_, [&](const MailMessage& m) { return m.accountId == id; });
        removed = n > 0;
        if (removed)
            SaveAccountsLocked();
    }
    if (removed && onUpdated)
        onUpdated();
    return removed;
}

void MailManager::RunWorker()
{
    while (!shuttingDown_.load()) {
        std::vector<std::pair<std::wstring, uint32_t>> markTasks;
        {
            std::lock_guard g(mutex_);
            markTasks.swap(pendingMarkRead_);
        }
        for (const auto& [accId, uid] : markTasks) {
            if (shuttingDown_.load())
                break;
            std::wstring err;
            MarkRead(accId, uid, err);
        }
        if (enabled_.load())
            PollAllAccounts();
        if (WaitForSingleObject(wakeEvent_, 60000) == WAIT_OBJECT_0 && shuttingDown_.load())
            break;
    }
}

void MailManager::PollAllAccounts()
{
    std::vector<AccountRecord> snapshot;
    std::wstring proxyUrl;
    {
        std::lock_guard g(mutex_);
        snapshot = accounts_;
        proxyUrl = proxyUrl_;
    }
    if (snapshot.empty())
        return;

    std::vector<MailMessage> nextMessages;
    std::vector<MailMessage> newlyArrived;
    std::wstring firstError;

    for (auto& acc : snapshot) {
        if (shuttingDown_.load())
            return;
        const std::wstring pwd = UnprotectSecret(acc.secretEnc);
        if (pwd.empty()) {
            acc.lastSyncStatus = L"Missing secret";
            continue;
        }
        TlsSocket sock;
        std::wstring err;
        if (!sock.Connect(WideToUtf8(acc.imapHost), acc.imapPort, acc.useProxy ? proxyUrl : L"", 10000, err)) {
            acc.lastSyncStatus = err;
            if (firstError.empty())
                firstError = acc.email + L": " + err;
            continue;
        }
        std::string greet;
        if (!sock.ReadLine(greet, 10000, err)) {
            acc.lastSyncStatus = err;
            continue;
        }
        std::vector<std::string> lines;
        const std::string loginCmd = "A1 LOGIN " + ImapQuote(WideToUtf8(acc.email)) + " " + ImapQuote(WideToUtf8(pwd)) + "\r\n";
        if (!sock.SendAll(loginCmd, err) || !ImapWaitTagged(sock, "A1", lines, err)) {
            acc.lastSyncStatus = err;
            if (firstError.empty())
                firstError = acc.email + L": " + err;
            continue;
        }
        if (acc.provider == L"163" || acc.imapHost.find(L"163.com") != std::wstring::npos || acc.imapHost.find(L"126.com") != std::wstring::npos) {
            sock.SendAll("A2 ID (\"name\" \"Atrium\" \"version\" \"1.0\" \"vendor\" \"Atrium\")\r\n", err);
            ImapWaitTagged(sock, "A2", lines, err);
        }
        if (!sock.SendAll("A3 SELECT INBOX\r\n", err) || !ImapWaitTagged(sock, "A3", lines, err)) {
            acc.lastSyncStatus = err;
            continue;
        }

        uint32_t exists = 0;
        for (const auto& l : lines) {
            if (l.find("EXISTS") != std::string::npos) {
                const size_t sp = l.find('*');
                if (sp != std::string::npos)
                    exists = uint32_t(strtoul(l.c_str() + sp + 1, nullptr, 10));
            }
        }
        acc.lastSyncStatus = L"Synced";
        if (exists > 0) {
            const uint32_t start = exists > 18 ? (exists - 17) : 1;
            const std::string fetchCmd = "A4 FETCH " + std::to_string(start) + ":" + std::to_string(exists) +
                                         " (UID FLAGS BODY.PEEK[HEADER.FIELDS (FROM SUBJECT DATE)])\r\n";
            if (sock.SendAll(fetchCmd, err) && ImapWaitTagged(sock, "A4", lines, err)) {
                std::vector<MailMessage> fetched;
                for (const auto& blk : lines) {
                    if (blk.find("FETCH") == std::string::npos)
                        continue;
                    MailMessage m;
                    ParseImapFetchBlock(blk, acc.id, acc.email, acc.provider, m);
                    if (m.uid != 0)
                        fetched.push_back(std::move(m));
                }
                std::reverse(fetched.begin(), fetched.end());
                for (const auto& m : fetched) {
                    if (acc.seeded && m.unread && !acc.seenUids.contains(m.uid))
                        newlyArrived.push_back(m);
                    acc.seenUids.insert(m.uid);
                    nextMessages.push_back(m);
                }
                acc.seeded = true;
            }
        }
        sock.SendAll("A5 LOGOUT\r\n", err);
    }

    {
        std::lock_guard g(mutex_);
        for (const auto& sAcc : snapshot) {
            for (auto& dst : accounts_) {
                if (dst.id == sAcc.id) {
                    dst.lastSyncStatus = sAcc.lastSyncStatus;
                    dst.seenUids = sAcc.seenUids;
                    dst.seeded = sAcc.seeded;
                }
            }
        }
        messages_ = std::move(nextMessages);
        lastError_ = firstError;
    }

    if (onNewMail) {
        for (const auto& m : newlyArrived)
            onNewMail(m);
    }
    if (onUpdated)
        onUpdated();
}

bool MailManager::MarkRead(const std::wstring& accountId, uint32_t uid, std::wstring& errorOut)
{
    AccountRecord acc;
    std::wstring proxy;
    {
        std::lock_guard g(mutex_);
        proxy = proxyUrl_;
        bool found = false;
        for (const auto& a : accounts_) {
            if (a.id == accountId) {
                acc = a;
                found = true;
                break;
            }
        }
        if (!found) {
            errorOut = L"Account not found";
            return false;
        }
        for (auto& m : messages_) {
            if (m.accountId == accountId && m.uid == uid)
                m.unread = false;
        }
    }
    if (onUpdated)
        onUpdated();

    const std::wstring pwd = UnprotectSecret(acc.secretEnc);
    TlsSocket sock;
    if (!sock.Connect(WideToUtf8(acc.imapHost), acc.imapPort, acc.useProxy ? proxy : L"", 10000, errorOut))
        return false;
    std::string greet;
    if (!sock.ReadLine(greet, 10000, errorOut))
        return false;
    std::vector<std::string> lines;
    const std::string loginCmd = "A1 LOGIN " + ImapQuote(WideToUtf8(acc.email)) + " " + ImapQuote(WideToUtf8(pwd)) + "\r\n";
    if (!sock.SendAll(loginCmd, errorOut) || !ImapWaitTagged(sock, "A1", lines, errorOut))
        return false;
    if (acc.provider == L"163") {
        sock.SendAll("A2 ID (\"name\" \"Atrium\" \"version\" \"1.0\" \"vendor\" \"Atrium\")\r\n", errorOut);
        ImapWaitTagged(sock, "A2", lines, errorOut);
    }
    if (!sock.SendAll("A3 SELECT INBOX\r\n", errorOut) || !ImapWaitTagged(sock, "A3", lines, errorOut))
        return false;
    const std::string storeCmd = "A4 UID STORE " + std::to_string(uid) + " +FLAGS (\\Seen)\r\n";
    const bool ok = sock.SendAll(storeCmd, errorOut) && ImapWaitTagged(sock, "A4", lines, errorOut);
    sock.SendAll("A5 LOGOUT\r\n", errorOut);
    return ok;
}

bool MailManager::SendMail(const std::wstring& accountId, const std::wstring& to, const std::wstring& subject, const std::wstring& body,
                           std::wstring& errorOut)
{
    AccountRecord acc;
    std::wstring proxy;
    {
        std::lock_guard g(mutex_);
        proxy = proxyUrl_;
        bool found = false;
        for (const auto& a : accounts_) {
            if (a.id == accountId || (accountId.empty() && !accounts_.empty())) {
                acc = a;
                found = true;
                break;
            }
        }
        if (!found) {
            errorOut = L"No mail account configured";
            return false;
        }
    }
    const std::wstring pwd = UnprotectSecret(acc.secretEnc);
    if (pwd.empty()) {
        errorOut = L"Missing account password";
        return false;
    }

    TlsSocket sock;
    if (!sock.Connect(WideToUtf8(acc.smtpHost), acc.smtpPort, acc.useProxy ? proxy : L"", 12000, errorOut))
        return false;
    if (!SmtpExpect(sock, "220", errorOut))
        return false;
    if (!sock.SendAll("EHLO localhost\r\n", errorOut) || !SmtpExpect(sock, "250", errorOut))
        return false;
    if (!sock.SendAll("AUTH LOGIN\r\n", errorOut) || !SmtpExpect(sock, "334", errorOut))
        return false;
    if (!sock.SendAll(Base64Encode(WideToUtf8(acc.email)) + "\r\n", errorOut) || !SmtpExpect(sock, "334", errorOut))
        return false;
    if (!sock.SendAll(Base64Encode(WideToUtf8(pwd)) + "\r\n", errorOut) || !SmtpExpect(sock, "235", errorOut))
        return false;

    const std::string fromA = WideToUtf8(acc.email);
    const std::string toA = WideToUtf8(to);
    if (!sock.SendAll("MAIL FROM:<" + fromA + ">\r\n", errorOut) || !SmtpExpect(sock, "250", errorOut))
        return false;
    if (!sock.SendAll("RCPT TO:<" + toA + ">\r\n", errorOut) || !SmtpExpect(sock, "250", errorOut))
        return false;
    if (!sock.SendAll("DATA\r\n", errorOut) || !SmtpExpect(sock, "354", errorOut))
        return false;

    const std::string subjHdr = "=?UTF-8?B?" + Base64Encode(WideToUtf8(subject)) + "?=";
    const std::string bodyB64 = Base64Encode(WideToUtf8(body));
    std::string mime = "From: <" + fromA + ">\r\n"
                       "To: <" + toA + ">\r\n"
                       "Subject: " + subjHdr + "\r\n"
                       "MIME-Version: 1.0\r\n"
                       "Content-Type: text/plain; charset=utf-8\r\n"
                       "Content-Transfer-Encoding: base64\r\n\r\n" +
                       bodyB64 + "\r\n.\r\n";
    if (!sock.SendAll(mime, errorOut) || !SmtpExpect(sock, "250", errorOut))
        return false;
    sock.SendAll("QUIT\r\n", errorOut);
    return true;
}

} // namespace atrium
