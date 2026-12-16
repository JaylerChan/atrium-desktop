#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <bcrypt.h>
#include <iphlpapi.h>
#include <shlobj.h>

#include "shell/quick_drop_http.h"
#include "shell/quick_drop_service.h"
#include "shell/tls_socket.h"

#include "log.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <iterator>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace atrium {

namespace {

constexpr unsigned short kQuickDropPort = 53317;
constexpr const char* kMulticastAddress = "224.0.0.167";
constexpr ULONGLONG kAnnounceIntervalMs = 10000;
constexpr ULONGLONG kPeerLifetimeMs = 120000;
constexpr ULONGLONG kSessionLifetimeMs = 15 * 60 * 1000;
// iOS LocalSend can take several seconds to accept a TLS connection from sleep; 1.5s was too short.
constexpr uint32_t kClientTimeoutMs = 8000;
// The person on the other device has to accept the transfer before /prepare-upload answers.
constexpr uint32_t kPrepareTimeoutMs = 120000;
constexpr uint32_t kUploadIoTimeoutMs = 30000;
constexpr uint32_t kIncomingConfirmTimeoutMs = 90000;
constexpr uint32_t kProbeTimeoutMs = 3500;
constexpr ULONGLONG kSendHistoryMs = 10 * 60 * 1000;
constexpr size_t kJsonBodyLimit = 512 * 1024;
constexpr double kMaxFileBytes = 64.0 * 1024 * 1024 * 1024;

std::string WideToUtf8(const std::wstring& text)
{
    if (text.empty())
        return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), int(text.size()), nullptr, 0, nullptr, nullptr);
    if (size <= 0)
        return {};
    std::string out(size_t(size), '\0');
    if (WideCharToMultiByte(CP_UTF8, 0, text.data(), int(text.size()), out.data(), size, nullptr, nullptr) != size)
        return {};
    return out;
}

std::wstring Utf8ToWide(const std::string& text)
{
    if (text.empty())
        return {};
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), nullptr, 0);
    if (size <= 0)
        return {};
    std::wstring out(size_t(size), L'\0');
    if (MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), out.data(), size) != size)
        return {};
    return out;
}

std::string JsonEscape(const std::string& text)
{
    std::string out;
    out.reserve(text.size() + 8);
    for (const char raw : text) {
        const unsigned char ch = static_cast<unsigned char>(raw);
        switch (raw) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (ch < 0x20) {
                char escape[8]{};
                std::snprintf(escape, sizeof(escape), "\\u%04x", ch);
                out += escape;
            } else {
                out.push_back(raw);
            }
        }
    }
    return out;
}

void AppendUtf8(std::string& out, unsigned cp)
{
    if (cp <= 0x7F) {
        out.push_back(char(cp));
    } else if (cp <= 0x7FF) {
        out.push_back(char(0xC0 | (cp >> 6)));
        out.push_back(char(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out.push_back(char(0xE0 | (cp >> 12)));
        out.push_back(char(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(char(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(char(0xF0 | (cp >> 18)));
        out.push_back(char(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(char(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(char(0x80 | (cp & 0x3F)));
    }
}

// A small JSON tree: the LocalSend messages nest one level (info plus a files map), and an upload
// announces many files, so this needs a real parser rather than a flat scanner.
struct JsonNode {
    enum class Kind { Null, Bool, Number, String, Object, Array };

    Kind kind = Kind::Null;
    bool boolean = false;
    double number = 0;
    std::string text;
    std::map<std::string, JsonNode> members;
    std::vector<JsonNode> items;

    const JsonNode* Get(const char* key) const
    {
        if (kind != Kind::Object)
            return nullptr;
        const auto it = members.find(key);
        return it == members.end() ? nullptr : &it->second;
    }
    std::string Str(const char* key, const std::string& fallback = {}) const
    {
        const JsonNode* node = Get(key);
        return node && node->kind == Kind::String ? node->text : fallback;
    }
    double Num(const char* key, double fallback) const
    {
        const JsonNode* node = Get(key);
        return node && node->kind == Kind::Number ? node->number : fallback;
    }
    bool Flag(const char* key, bool fallback) const
    {
        const JsonNode* node = Get(key);
        return node && node->kind == Kind::Bool ? node->boolean : fallback;
    }
};

class JsonParser {
public:
    explicit JsonParser(const std::string& text) : text_(text) {}

    bool Parse(JsonNode& out) { return Value(out, 0); }

private:
    char Peek() const { return pos_ < text_.size() ? text_[pos_] : '\0'; }
    void SkipSpace()
    {
        while (pos_ < text_.size() && (text_[pos_] == ' ' || text_[pos_] == '\t' || text_[pos_] == '\r' || text_[pos_] == '\n'))
            ++pos_;
    }
    bool Consume(char expected)
    {
        SkipSpace();
        if (Peek() != expected)
            return false;
        ++pos_;
        return true;
    }
    bool Match(const char* literal)
    {
        const size_t length = std::strlen(literal);
        if (text_.compare(pos_, length, literal) != 0)
            return false;
        pos_ += length;
        return true;
    }

    bool Value(JsonNode& out, int depth)
    {
        if (depth > 32)
            return false;
        SkipSpace();
        const char lead = Peek();
        if (lead == '{')
            return Object(out, depth);
        if (lead == '[')
            return Array(out, depth);
        if (lead == '"') {
            out.kind = JsonNode::Kind::String;
            return ReadString(out.text);
        }
        if (Match("true")) {
            out.kind = JsonNode::Kind::Bool;
            out.boolean = true;
            return true;
        }
        if (Match("false")) {
            out.kind = JsonNode::Kind::Bool;
            out.boolean = false;
            return true;
        }
        if (Match("null")) {
            out.kind = JsonNode::Kind::Null;
            return true;
        }
        out.kind = JsonNode::Kind::Number;
        return ReadNumber(out.number);
    }

    bool Object(JsonNode& out, int depth)
    {
        out.kind = JsonNode::Kind::Object;
        if (!Consume('{'))
            return false;
        SkipSpace();
        if (Consume('}'))
            return true;
        for (;;) {
            std::string key;
            SkipSpace();
            if (Peek() != '"' || !ReadString(key))
                return false;
            if (!Consume(':'))
                return false;
            JsonNode& child = out.members[key];
            if (!Value(child, depth + 1))
                return false;
            SkipSpace();
            if (Consume(','))
                continue;
            return Consume('}');
        }
    }

    bool Array(JsonNode& out, int depth)
    {
        out.kind = JsonNode::Kind::Array;
        if (!Consume('['))
            return false;
        SkipSpace();
        if (Consume(']'))
            return true;
        for (;;) {
            out.items.emplace_back();
            if (!Value(out.items.back(), depth + 1))
                return false;
            SkipSpace();
            if (Consume(','))
                continue;
            return Consume(']');
        }
    }

    bool ReadString(std::string& out)
    {
        if (Peek() != '"')
            return false;
        ++pos_;
        out.clear();
        while (pos_ < text_.size()) {
            const char ch = text_[pos_++];
            if (ch == '"')
                return true;
            if (ch != '\\') {
                out.push_back(ch);
                continue;
            }
            if (pos_ >= text_.size())
                return false;
            const char escape = text_[pos_++];
            switch (escape) {
            case '"': out.push_back('"'); break;
            case '\\': out.push_back('\\'); break;
            case '/': out.push_back('/'); break;
            case 'b': out.push_back('\b'); break;
            case 'f': out.push_back('\f'); break;
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            case 'u': {
                unsigned cp = 0;
                if (!ReadHex4(cp))
                    return false;
                if (cp >= 0xD800 && cp <= 0xDBFF && text_.compare(pos_, 2, "\\u") == 0) {
                    const size_t save = pos_;
                    pos_ += 2;
                    unsigned low = 0;
                    if (ReadHex4(low) && low >= 0xDC00 && low <= 0xDFFF)
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                    else
                        pos_ = save;
                }
                AppendUtf8(out, cp);
                break;
            }
            default: return false;
            }
        }
        return false;
    }

    bool ReadHex4(unsigned& value)
    {
        if (pos_ + 4 > text_.size())
            return false;
        value = 0;
        for (int i = 0; i < 4; ++i) {
            const char ch = text_[pos_++];
            value <<= 4;
            if (ch >= '0' && ch <= '9')
                value |= unsigned(ch - '0');
            else if (ch >= 'a' && ch <= 'f')
                value |= unsigned(ch - 'a' + 10);
            else if (ch >= 'A' && ch <= 'F')
                value |= unsigned(ch - 'A' + 10);
            else
                return false;
        }
        return true;
    }

    bool ReadNumber(double& value)
    {
        const size_t start = pos_;
        while (pos_ < text_.size()) {
            const char ch = text_[pos_];
            if ((ch >= '0' && ch <= '9') || ch == '-' || ch == '+' || ch == '.' || ch == 'e' || ch == 'E')
                ++pos_;
            else
                break;
        }
        if (pos_ == start)
            return false;
        value = std::strtod(text_.substr(start, pos_ - start).c_str(), nullptr);
        return true;
    }

    const std::string& text_;
    size_t pos_ = 0;
};

bool ParseJson(const std::string& text, JsonNode& out)
{
    JsonParser parser(text);
    return parser.Parse(out);
}

std::wstring ComputerName()
{
    wchar_t name[MAX_COMPUTERNAME_LENGTH + 1]{};
    DWORD size = DWORD(sizeof(name) / sizeof(name[0]));
    if (GetComputerNameW(name, &size) && size > 0)
        return std::wstring(name, size);
    return L"Atrium";
}

// Every IPv4 address that is up, so discovery leaves through each NIC: a proxy TUN adapter often
// owns the default route, and a multicast sent there never reaches the Wi-Fi network.
std::vector<in_addr> Ipv4Interfaces()
{
    std::vector<in_addr> addresses;
    ULONG size = 15000;
    std::vector<char> storage(size);
    auto* adapters = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(storage.data());
    ULONG result = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, nullptr, adapters, &size);
    if (result == ERROR_BUFFER_OVERFLOW) {
        storage.assign(size, '\0');
        adapters = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(storage.data());
        result = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, nullptr, adapters, &size);
    }
    if (result != NO_ERROR)
        return addresses;

    for (const IP_ADAPTER_ADDRESSES* adapter = adapters; adapter; adapter = adapter->Next) {
        if (adapter->OperStatus != IfOperStatusUp)
            continue;
        for (const IP_ADAPTER_UNICAST_ADDRESS* unicast = adapter->FirstUnicastAddress; unicast; unicast = unicast->Next) {
            if (!unicast->Address.lpSockaddr || unicast->Address.lpSockaddr->sa_family != AF_INET)
                continue;
            const auto* address = reinterpret_cast<const sockaddr_in*>(unicast->Address.lpSockaddr);
            bool known = false;
            for (const in_addr& existing : addresses)
                known = known || existing.s_addr == address->sin_addr.s_addr;
            if (!known)
                addresses.push_back(address->sin_addr);
        }
    }
    return addresses;
}

bool StartsWithNoCase(const std::string& text, const char* prefix)
{
    const size_t length = std::strlen(prefix);
    if (text.size() < length)
        return false;
    for (size_t i = 0; i < length; ++i) {
        char left = text[i];
        char right = prefix[i];
        if (left >= 'A' && left <= 'Z')
            left = char(left - 'A' + 'a');
        if (right >= 'A' && right <= 'Z')
            right = char(right - 'A' + 'a');
        if (left != right)
            return false;
    }
    return true;
}

// Reads a reply the peer may frame either way: LocalSend answers JSON with Content-Length, but a
// proxy in between is free to chunk it or close on EOF.
bool ReadHttpReply(TlsSocket& socket, uint32_t timeoutMs, int& statusOut, std::string& bodyOut, std::wstring& error)
{
    statusOut = 0;
    bodyOut.clear();
    uint64_t length = 0;
    bool hasLength = false;
    bool chunked = false;
    std::string line;
    for (int guard = 0; guard < 64; ++guard) {
        if (!socket.ReadLine(line, timeoutMs, error))
            return false;
        if (line.empty())
            break;
        if (StartsWithNoCase(line, "HTTP/")) {
            const size_t space = line.find(' ');
            if (space != std::string::npos)
                statusOut = std::atoi(line.c_str() + space + 1);
        } else if (StartsWithNoCase(line, "content-length:")) {
            length = _strtoui64(line.c_str() + 15, nullptr, 10);
            hasLength = true;
        } else if (StartsWithNoCase(line, "transfer-encoding:") && line.find("chunked") != std::string::npos) {
            chunked = true;
        }
    }
    if (statusOut == 0) {
        error = L"the other device did not answer with HTTP";
        return false;
    }
    if (chunked) {
        for (int guard = 0; guard < 65536; ++guard) {
            if (!socket.ReadLine(line, timeoutMs, error))
                return false;
            const size_t chunk = size_t(_strtoui64(line.c_str(), nullptr, 16));
            if (chunk == 0)
                return true;
            if (chunk > 8 * 1024 * 1024) {
                error = L"the reply is malformed";
                return false;
            }
            std::string part;
            if (!socket.ReadExact(chunk, part, timeoutMs, error))
                return false;
            bodyOut += part;
            if (!socket.ReadLine(line, timeoutMs, error)) // the CRLF that closes the chunk
                return false;
        }
        error = L"the reply is malformed";
        return false;
    }
    if (length > 8 * 1024 * 1024) {
        error = L"the reply is too large";
        return false;
    }
    if (length > 0) {
        std::string payload;
        if (!socket.ReadExact(size_t(length), payload, timeoutMs, error))
            return false;
        bodyOut = std::move(payload);
    } else if (!hasLength && statusOut != 204 && statusOut != 304) {
        std::string payload;
        if (!socket.ReadToEnd(payload, 8 * 1024 * 1024, timeoutMs, error))
            return false;
        bodyOut = std::move(payload);
    }
    return true;
}

// A peer pins a self-signed certificate, so the connection is trusted because we reached it on the
// local network with a fingerprint we already know, not because a CA signed anything.
bool OpenPeer(const std::string& host, unsigned short port, bool useTls, uint32_t connectTimeoutMs, uint32_t ioTimeoutMs, TlsSocket& socket,
              std::wstring& error)
{
    if (!socket.Connect(host, int(port), L"", connectTimeoutMs, error, true, useTls))
        return false;
    if (ioTimeoutMs != connectTimeoutMs)
        socket.SetIoTimeout(ioTimeoutMs);
    return true;
}

// Streams one file out: the header announces the exact byte count, then the file goes out in chunks
// so a 4 GB video never sits in memory. sent is advanced as bytes leave, which is what the progress
// column reads.
bool PostFile(const std::string& host, unsigned short port, bool useTls, const std::string& path, const std::wstring& file, unsigned long long size,
              const std::atomic_bool& cancel, std::atomic<unsigned long long>& sent, int& statusOut, std::string& bodyOut, std::wstring& error)
{
    statusOut = 0;
    bodyOut.clear();
    TlsSocket socket;
    if (!OpenPeer(host, port, useTls, kClientTimeoutMs, kUploadIoTimeoutMs, socket, error))
        return false;

    HANDLE handle = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL,
                                nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        error = L"cannot read " + file;
        return false;
    }

    std::string header = "POST " + path + " HTTP/1.1\r\n";
    header += "Host: " + host + ":" + std::to_string(unsigned(port)) + "\r\n";
    header += "User-Agent: Atrium-QuickDrop/2.1\r\nContent-Type: application/octet-stream\r\n";
    header += "Content-Length: " + std::to_string(size) + "\r\nConnection: close\r\n\r\n";
    bool ok = socket.SendAll(header, error);

    std::vector<char> buffer(64 * 1024);
    unsigned long long remaining = size;
    while (ok && remaining > 0) {
        if (cancel) {
            error = L"cancelled";
            ok = false;
            break;
        }
        const DWORD want = DWORD(std::min<unsigned long long>(remaining, buffer.size()));
        DWORD read = 0;
        if (!ReadFile(handle, buffer.data(), want, &read, nullptr) || read == 0) {
            error = L"the file became shorter while sending";
            ok = false;
            break;
        }
        if (!socket.SendAll(std::string_view(buffer.data(), read), error)) {
            ok = false;
            break;
        }
        sent += read;
        remaining -= read;
    }
    CloseHandle(handle);
    if (!ok)
        return false;
    return ReadHttpReply(socket, kUploadIoTimeoutMs, statusOut, bodyOut, error);
}

// One HTTP/HTTPS request to a peer. connectTimeoutMs bounds the TCP/TLS open separately from
// ioTimeoutMs so an offline peer fails fast while /prepare-upload can still wait for user accept.
bool CallPeer(const std::string& host, unsigned short port, bool useTls, const std::string& method, const std::string& path, const std::string& body,
              int& statusOut, std::string& bodyOut, std::wstring& error, uint32_t ioTimeoutMs = kClientTimeoutMs,
              uint32_t connectTimeoutMs = kClientTimeoutMs)
{
    statusOut = 0;
    bodyOut.clear();
    TlsSocket socket;
    if (!OpenPeer(host, port, useTls, (std::min)(connectTimeoutMs, ioTimeoutMs), ioTimeoutMs, socket, error))
        return false;

    std::string request = method + " " + path + " HTTP/1.1\r\n";
    request += "Host: " + host + ":" + std::to_string(unsigned(port)) + "\r\n";
    request += "Accept: application/json\r\nUser-Agent: Atrium-QuickDrop/2.1\r\n";
    if (!body.empty())
        request += "Content-Type: application/json\r\n";
    request += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    request += "Connection: close\r\n\r\n";
    request += body;
    if (!socket.SendAll(request, error))
        return false;
    return ReadHttpReply(socket, ioTimeoutMs, statusOut, bodyOut, error);
}

std::string UrlDecode(const std::string& text)
{
    std::string out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '+') {
            out.push_back(' ');
        } else if (text[i] == '%' && i + 2 < text.size()) {
            const auto hex = [](char ch) -> int {
                if (ch >= '0' && ch <= '9')
                    return ch - '0';
                if (ch >= 'a' && ch <= 'f')
                    return ch - 'a' + 10;
                if (ch >= 'A' && ch <= 'F')
                    return ch - 'A' + 10;
                return -1;
            };
            const int high = hex(text[i + 1]);
            const int low = hex(text[i + 2]);
            if (high >= 0 && low >= 0) {
                out.push_back(char((high << 4) | low));
                i += 2;
                continue;
            }
            out.push_back(text[i]);
        } else {
            out.push_back(text[i]);
        }
    }
    return out;
}

std::string QueryValue(const std::string& query, const char* key)
{
    const std::string target = key;
    size_t start = 0;
    while (start <= query.size()) {
        const size_t end = query.find('&', start);
        const std::string pair = end == std::string::npos ? query.substr(start) : query.substr(start, end - start);
        const size_t equals = pair.find('=');
        const std::string name = equals == std::string::npos ? pair : pair.substr(0, equals);
        if (name == target)
            return equals == std::string::npos ? std::string() : UrlDecode(pair.substr(equals + 1));
        if (end == std::string::npos)
            break;
        start = end + 1;
    }
    return {};
}

bool ReadBody(const QuickDropRequest& request, size_t limit, std::string& out)
{
    out.clear();
    if (request.contentLength == 0)
        return true;
    if (!request.read || request.contentLength > limit)
        return false;
    out.reserve(request.contentLength);
    std::vector<char> buffer(8192);
    while (out.size() < request.contentLength) {
        const int got = request.read(buffer.data(), buffer.size());
        if (got <= 0)
            return false;
        out.append(buffer.data(), size_t(got));
    }
    return true;
}

std::string RandomHex(size_t bytes)
{
    std::vector<unsigned char> raw(bytes);
    if (BCryptGenRandom(nullptr, raw.data(), ULONG(raw.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
        return {};
    static const char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes * 2);
    for (const unsigned char byte : raw) {
        out.push_back(kHex[byte >> 4]);
        out.push_back(kHex[byte & 0x0F]);
    }
    return out;
}

// Downloads\QuickDrop: a place the user can find later without knowing where Atrium keeps things.
std::wstring IncomingDirectory()
{
    std::wstring root;
    PWSTR raw = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Downloads, 0, nullptr, &raw)) && raw)
        root = raw;
    if (raw)
        CoTaskMemFree(raw);
    if (root.empty()) {
        wchar_t profile[MAX_PATH]{};
        if (GetEnvironmentVariableW(L"USERPROFILE", profile, MAX_PATH))
            root = std::wstring(profile) + L"\\Downloads";
    }
    if (root.empty())
        return {};
    const std::wstring directory = root + L"\\QuickDrop";
    CreateDirectoryW(directory.c_str(), nullptr);
    return directory;
}

std::wstring SafeFileName(const std::wstring& raw)
{
    std::wstring name = raw;
    const size_t slash = name.find_last_of(L"\\/");
    if (slash != std::wstring::npos)
        name = name.substr(slash + 1);
    std::wstring out;
    out.reserve(name.size());
    for (const wchar_t ch : name) {
        if (ch < 0x20 || ch == L':' || ch == L'*' || ch == L'?' || ch == L'"' || ch == L'<' || ch == L'>' || ch == L'|')
            continue;
        out.push_back(ch);
    }
    while (!out.empty() && (out.back() == L' ' || out.back() == L'.'))
        out.pop_back();
    if (out.empty() || out == L"." || out == L"..")
        out = L"quickdrop-file";
    if (out.size() > 180) {
        const size_t dot = out.find_last_of(L'.');
        const std::wstring extension = dot == std::wstring::npos || dot + 8 < out.size() ? std::wstring() : out.substr(dot);
        out = out.substr(0, 180 - extension.size()) + extension;
    }
    return out;
}

bool FileExists(const std::wstring& path) { return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES; }

// Never overwrite: an iPhone sending "IMG_0001.JPG" twice must not lose the first copy.
std::wstring UniquePath(const std::wstring& directory, const std::wstring& name)
{
    std::wstring candidate = directory + L"\\" + name;
    if (!FileExists(candidate))
        return candidate;
    const size_t dot = name.find_last_of(L'.');
    const std::wstring stem = dot == std::wstring::npos || dot == 0 ? name : name.substr(0, dot);
    const std::wstring extension = dot == std::wstring::npos || dot == 0 ? std::wstring() : name.substr(dot);
    for (int index = 1; index < 1000; ++index) {
        candidate = directory + L"\\" + stem + L" (" + std::to_wstring(index) + L")" + extension;
        if (!FileExists(candidate))
            return candidate;
    }
    return candidate;
}

// Streams the request body straight to disk; a truncated or over-long transfer leaves no file.
bool SaveUpload(const QuickDropRequest& request, const std::wstring& path, unsigned long long expected, std::wstring& error)
{
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        error = L"cannot create " + path;
        return false;
    }
    if (expected == 0 && request.contentLength == 0) {
        CloseHandle(file);
        return true;
    }
    std::vector<char> buffer(64 * 1024);
    unsigned long long total = 0;
    bool ok = true;
    for (;;) {
        if (!request.read) {
            error = L"no body";
            ok = false;
            break;
        }
        const int got = request.read(buffer.data(), buffer.size());
        if (got < 0) {
            error = L"transfer interrupted";
            ok = false;
            break;
        }
        if (got == 0)
            break;
        total += static_cast<unsigned long long>(got);
        if (total > expected) {
            error = L"peer sent more than announced";
            ok = false;
            break;
        }
        DWORD written = 0;
        if (!WriteFile(file, buffer.data(), DWORD(got), &written, nullptr) || written != DWORD(got)) {
            error = L"cannot write to disk";
            ok = false;
            break;
        }
        // The announced size is the end of the body: the connection stays open for the reply.
        if (total >= expected)
            break;
    }
    CloseHandle(file);
    if (ok && total != expected) {
        error = L"transfer truncated";
        ok = false;
    }
    if (!ok)
        DeleteFileW(path.c_str());
    return ok;
}

std::wstring FormatBytesShort(unsigned long long bytes)
{
    wchar_t buf[64]{};
    if (bytes >= (1ULL << 30))
        std::swprintf(buf, 64, L"%.2f GB", double(bytes) / double(1ULL << 30));
    else if (bytes >= (1ULL << 20))
        std::swprintf(buf, 64, L"%.1f MB", double(bytes) / double(1ULL << 20));
    else if (bytes >= 1024)
        std::swprintf(buf, 64, L"%.0f KB", double(bytes) / 1024.0);
    else
        std::swprintf(buf, 64, L"%llu B", bytes);
    return buf;
}

struct QuickDropPeer {
    std::string alias;
    std::string deviceModel;
    std::string deviceType;
    std::string fingerprint;
    std::string ip;
    unsigned short port = kQuickDropPort;
    bool https = true;
    bool download = false;
    bool probed = false;
    ULONGLONG lastSeen = 0;
};

struct IncomingWait {
    QuickDropApproval info;
    bool decided = false;
    bool allowed = false;
};

struct UploadFile {
    std::string id;
    std::string token;
    std::wstring name;
    unsigned long long size = 0;
    bool received = false;
    std::wstring savedPath;
};

struct UploadSession {
    std::string id;
    std::string sender;
    std::wstring alias;
    ULONGLONG created = 0;
    std::map<std::string, UploadFile> files;
};

// An outgoing push. It lives in the map by shared_ptr because the transfer thread and the pipe both
// read it, and the pipe may prune finished entries while the thread is still unwinding.
enum class SendState { Queued, Preparing, Uploading, Done, Failed, Cancelled };

struct SendJob {
    std::string id;
    std::string fingerprint;
    std::string alias;
    std::string ip;
    unsigned short port = kQuickDropPort;
    bool https = true;
    bool protocolKnown = false;
    std::vector<std::wstring> paths;
    std::vector<unsigned long long> sizes;
    unsigned long long total = 0;
    std::atomic<unsigned long long> sent{0};
    std::atomic_bool cancel{false};
    size_t filesDone = 0;
    SendState state = SendState::Queued;
    std::wstring error;
    ULONGLONG started = 0;
    ULONGLONG finished = 0;
};

const char* SendStateName(SendState state)
{
    switch (state) {
    case SendState::Queued: return "queued";
    case SendState::Preparing: return "preparing";
    case SendState::Uploading: return "uploading";
    case SendState::Done: return "done";
    case SendState::Failed: return "failed";
    case SendState::Cancelled: return "cancelled";
    }
    return "queued";
}

std::wstring FileNameOf(const std::wstring& path)
{
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

struct ProbeTarget {
    std::string ip;
    unsigned short port = kQuickDropPort;
    bool https = true;
};

} // namespace

struct QuickDropService::Impl {
    QuickDropService* owner = nullptr; // protected by ownerMutex; cleared on Shutdown()
    std::mutex ownerMutex;
    mutable std::mutex mutex;
    std::condition_variable sendCv;
    std::condition_variable probeCv;
    std::condition_variable confirmCv;
    std::map<std::string, QuickDropPeer> peers;
    std::map<std::string, UploadSession> sessions;
    std::map<std::string, std::shared_ptr<SendJob>> sends;
    std::deque<ProbeTarget> probeQueue;
    std::set<std::string> queuedProbeKeys;
    std::vector<std::shared_ptr<IncomingWait>> approvals;
    uint64_t nextApprovalId = 1;
    std::shared_ptr<QuickDropHttpServer> http;
    std::string fingerprint;
    std::string alias = "Atrium";
    std::wstring aliasWide = L"Atrium";
    bool enabled = false;
    bool autoAccept = false;
    bool canPrompt = true;
    bool listening = false;
    std::wstring error;
    unsigned short port = kQuickDropPort;
    SOCKET discovery = INVALID_SOCKET;
    std::vector<in_addr> interfaces;
    std::atomic_bool stop{false};
    std::thread worker;
    std::thread probeWorker;
    std::thread sender;
    std::atomic<ULONGLONG> lastAnnounce{0};

    bool Start();
    void StopAll();
    std::string InfoJson(bool announce) const;
    std::string StatusText(bool withPeers) const;
    std::string TransfersText() const;
    std::string QueueSend(const std::wstring& target, const std::vector<std::wstring>& paths);
    void SenderWorker();
    void ProbeWorker();
    void EnqueueProbe(const std::string& ip, unsigned short peerPort, bool useTls);
    void RunSend(const std::shared_ptr<SendJob>& job);
    void FinishSend(const std::shared_ptr<SendJob>& job, SendState state, const std::wstring& failure);
    void CancelRemote(const SendJob& job, const std::string& sessionId);
    bool WaitForIncomingApproval(const std::wstring& fromAlias, size_t fileCount, unsigned long long totalBytes, const std::wstring& firstFile);
    void NotifyApprovalsChanged();
    QuickDropReply Handle(const QuickDropRequest& request);
    QuickDropReply HandlePrepareUpload(const QuickDropRequest& request);
    QuickDropReply HandleUpload(const QuickDropRequest& request);
    void Worker();
    void Announce(bool multicast, const sockaddr_in* target);
    void OnDatagram(const char* data, int size, const sockaddr_in& from);
    bool Remember(const JsonNode& info, const std::string& ip, bool* outHttps = nullptr);
    void ProbePeer(const std::string& ip, unsigned short peerPort, bool useTls);
    bool OpenDiscovery();
    void JoinMulticastGroups();
    void PrunePeers();
};

std::string QuickDropService::Impl::InfoJson(bool announce) const
{
    std::lock_guard<std::mutex> lock(mutex);
    std::string json = "{\"alias\":\"" + JsonEscape(alias) + "\",\"version\":\"2.1\",\"deviceModel\":\"Atrium\",";
    json += "\"deviceType\":\"desktop\",\"fingerprint\":\"" + JsonEscape(fingerprint) + "\",";
    json += "\"port\":" + std::to_string(unsigned(port)) + ",\"protocol\":\"https\",\"download\":";
    // "download" is the protocol's way of saying "this device accepts transfers"; we do, on 53317.
    json += listening ? "true" : "false";
    if (announce)
        json += ",\"announce\":true";
    json += "}";
    return json;
}

std::string QuickDropService::Impl::StatusText(bool withPeers) const
{
    std::string json;
    {
        std::lock_guard<std::mutex> lock(mutex);
        const ULONGLONG now = GetTickCount64();
        json = "{\"enabled\":";
        json += enabled ? "true" : "false";
        json += ",\"listening\":";
        json += listening ? "true" : "false";
        json += ",\"port\":" + std::to_string(unsigned(port));
        json += ",\"alias\":\"" + JsonEscape(alias) + "\"";
        json += ",\"fingerprint\":\"" + JsonEscape(fingerprint) + "\"";
        json += ",\"error\":\"" + JsonEscape(WideToUtf8(error)) + "\"";
        if (withPeers) {
            json += ",\"peers\":[";
            bool first = true;
            for (const auto& entry : peers) {
                const QuickDropPeer& peer = entry.second;
                if (now > peer.lastSeen && now - peer.lastSeen > kPeerLifetimeMs)
                    continue;
                if (!first)
                    json += ",";
                first = false;
                json += "{\"alias\":\"" + JsonEscape(peer.alias) + "\"";
                json += ",\"fingerprint\":\"" + JsonEscape(peer.fingerprint) + "\"";
                json += ",\"ip\":\"" + JsonEscape(peer.ip) + "\"";
        json += ",\"port\":" + std::to_string(unsigned(peer.port));
        json += ",\"protocol\":\"";
        json += peer.https ? "https" : "http";
        json += "\"";
        json += ",\"deviceModel\":\"" + JsonEscape(peer.deviceModel) + "\"";
                json += ",\"deviceType\":\"" + JsonEscape(peer.deviceType) + "\"";
                json += ",\"download\":";
                json += peer.download ? "true" : "false";
                json += ",\"verified\":";
                json += peer.probed ? "true" : "false";
                json += ",\"lastSeenMs\":" + std::to_string(unsigned long long(now - peer.lastSeen)) + "}";
            }
            json += "]";
        }
    }
    json += "}";
    return json;
}

bool QuickDropService::Impl::Remember(const JsonNode& info, const std::string& ip, bool* outHttps)
{
    const std::string fp = info.Str("fingerprint");
    if (fp.empty())
        return false;

    QuickDropPeer peer;
    peer.fingerprint = fp;
    peer.ip = ip;
    peer.alias = info.Str("alias");
    if (peer.alias.empty())
        peer.alias = ip;
    peer.deviceModel = info.Str("deviceModel");
    peer.deviceType = info.Str("deviceType");
    std::string proto = info.Str("protocol", "https");
    for (char& ch : proto)
        if (ch >= 'A' && ch <= 'Z')
            ch = char(ch - 'A' + 'a');
    peer.https = (proto != "http");
    if (outHttps)
        *outHttps = peer.https;
    peer.download = info.Flag("download", false);
    const double announcedPort = info.Num("port", double(kQuickDropPort));
    if (announcedPort > 0 && announcedPort < 65536)
        peer.port = static_cast<unsigned short>(announcedPort);
    peer.lastSeen = GetTickCount64();

    std::lock_guard<std::mutex> lock(mutex);
    if (fp == fingerprint)
        return false;

    const auto it = peers.find(fp);
    if (it != peers.end()) {
        const bool sameAddress = it->second.ip == ip && it->second.port == peer.port && it->second.https == peer.https;
        peer.probed = it->second.probed && sameAddress;
        it->second = peer;
        return !sameAddress;
    }
    peer.probed = false;
    peers.emplace(fp, peer);
    return true;
}

void QuickDropService::Impl::ProbePeer(const std::string& ip, unsigned short peerPort, bool useTls)
{
    int status = 0;
    std::string body;
    std::wstring failure;
    const std::string payload = InfoJson(false);
    if (!CallPeer(ip, peerPort, useTls, "POST", "/api/localsend/v2/register", payload, status, body, failure, kProbeTimeoutMs,
                  kProbeTimeoutMs) ||
        status / 100 != 2) {
        Log(L"quick drop: %s did not answer /register (%s)", Utf8ToWide(ip).c_str(), failure.empty() ? L"http error" : failure.c_str());
        return;
    }
    JsonNode info;
    if (ParseJson(body, info))
        Remember(info, ip);
    {
        std::lock_guard<std::mutex> lock(mutex);
        for (auto& entry : peers)
            if (entry.second.ip == ip)
                entry.second.probed = true;
    }
    Log(L"quick drop: %s answered over %s", Utf8ToWide(ip).c_str(), useTls ? L"HTTPS" : L"HTTP");
}

void QuickDropService::Impl::EnqueueProbe(const std::string& ip, unsigned short peerPort, bool useTls)
{
    const std::string key = ip + ":" + std::to_string(unsigned(peerPort)) + (useTls ? ":s" : ":h");
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (stop || !queuedProbeKeys.insert(key).second)
            return;
        if (probeQueue.size() >= 64) {
            const ProbeTarget dropped = probeQueue.front();
            probeQueue.pop_front();
            queuedProbeKeys.erase(dropped.ip + ":" + std::to_string(unsigned(dropped.port)) + (dropped.https ? ":s" : ":h"));
        }
        probeQueue.push_back({ip, peerPort, useTls});
    }
    probeCv.notify_one();
}

void QuickDropService::Impl::ProbeWorker()
{
    for (;;) {
        ProbeTarget target;
        {
            std::unique_lock<std::mutex> lock(mutex);
            probeCv.wait(lock, [&] { return stop.load() || !probeQueue.empty(); });
            if (stop.load())
                break;
            target = probeQueue.front();
            probeQueue.pop_front();
            queuedProbeKeys.erase(target.ip + ":" + std::to_string(unsigned(target.port)) + (target.https ? ":s" : ":h"));
        }
        ProbePeer(target.ip, target.port, target.https);
    }
}

void QuickDropService::Impl::NotifyApprovalsChanged()
{
    std::function<void()> cb;
    {
        std::lock_guard<std::mutex> ol(ownerMutex);
        if (owner)
            cb = owner->onApprovalsChanged;
    }
    if (cb)
        cb();
}

bool QuickDropService::Impl::WaitForIncomingApproval(const std::wstring& fromAlias, size_t fileCount, unsigned long long totalBytes,
                                                   const std::wstring& firstFile)
{
    bool needPrompt = false;
    bool promptAvailable = false;
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (stop.load())
            return false;
        if (autoAccept)
            return true;
        needPrompt = true;
        promptAvailable = canPrompt;
    }
    if (needPrompt && !promptAvailable) {
        Log(L"quick drop: declined %u file(s) from %s (auto-accept is off and Dynamic Island is disabled)", unsigned(fileCount), fromAlias.c_str());
        return false;
    }

    auto wait = std::make_shared<IncomingWait>();
    wait->info.alias = fromAlias;
    wait->info.firstFile = firstFile;
    wait->info.fileCount = fileCount;
    wait->info.totalBytes = totalBytes;
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (stop.load())
            return false;
        wait->info.id = nextApprovalId++;
        approvals.push_back(wait);
    }
    NotifyApprovalsChanged();

    bool accepted = false;
    {
        std::unique_lock<std::mutex> lock(mutex);
        confirmCv.wait_for(lock, std::chrono::milliseconds(kIncomingConfirmTimeoutMs), [&] { return wait->decided || stop.load(); });
        accepted = wait->decided && wait->allowed && !stop.load();
        std::erase(approvals, wait);
    }
    NotifyApprovalsChanged();
    return accepted;
}

QuickDropReply QuickDropService::Impl::HandlePrepareUpload(const QuickDropRequest& request)
{
    QuickDropReply reply;
    std::string body;
    if (!ReadBody(request, kJsonBodyLimit, body)) {
        reply.status = 400;
        reply.body = "{\"message\":\"unreadable body\"}";
        return reply;
    }
    JsonNode root;
    if (!ParseJson(body, root)) {
        reply.status = 400;
        reply.body = "{\"message\":\"malformed json\"}";
        return reply;
    }
    const JsonNode* info = root.Get("info");
    if (info && !request.remote.empty())
        Remember(*info, request.remote);

    const JsonNode* filesNode = root.Get("files");
    if (!filesNode || filesNode->kind != JsonNode::Kind::Object || filesNode->members.empty()) {
        reply.status = 400;
        reply.body = "{\"message\":\"no files\"}";
        return reply;
    }

    UploadSession session;
    session.id = RandomHex(16);
    session.sender = info ? info->Str("fingerprint") : std::string();
    session.alias = Utf8ToWide(info ? info->Str("alias") : std::string());
    session.created = GetTickCount64();

    unsigned long long totalIncomingBytes = 0;
    std::wstring firstFileName;
    for (const auto& entry : filesNode->members) {
        const JsonNode& node = entry.second;
        if (node.kind != JsonNode::Kind::Object)
            continue;
        const JsonNode* sizeNode = node.Get("size");
        if (!sizeNode || sizeNode->kind != JsonNode::Kind::Number)
            continue;
        const double size = sizeNode->number;
        if (size < 0 || size > kMaxFileBytes)
            continue;
        UploadFile file;
        file.id = entry.first;
        file.token = RandomHex(8);
        file.name = SafeFileName(Utf8ToWide(node.Str("fileName")));
        file.size = static_cast<unsigned long long>(size);
        totalIncomingBytes += file.size;
        if (firstFileName.empty())
            firstFileName = file.name;
        session.files.emplace(file.id, file);
    }
    if (session.files.empty()) {
        reply.status = 403;
        reply.body = "{\"message\":\"no files accepted\"}";
        return reply;
    }

    const unsigned accepted = unsigned(session.files.size());
    const std::wstring from = session.alias.empty() ? Utf8ToWide(request.remote.empty() ? std::string("a peer") : request.remote) : session.alias;
    if (!WaitForIncomingApproval(from, session.files.size(), totalIncomingBytes, firstFileName)) {
        reply.status = 403;
        reply.body = "{\"message\":\"transfer declined\"}";
        Log(L"quick drop: declined %u file(s) from %s", accepted, from.c_str());
        return reply;
    }

    std::string json = "{\"sessionId\":\"" + session.id + "\",\"files\":{";
    bool first = true;
    for (const auto& entry : session.files) {
        if (!first)
            json += ",";
        first = false;
        json += "\"" + JsonEscape(entry.first) + "\":\"" + entry.second.token + "\"";
    }
    json += "}}";
    reply.body = json;

    {
        std::lock_guard<std::mutex> lock(mutex);
        sessions.emplace(session.id, session);
    }
    Log(L"quick drop: accepted %u file(s) (%s) from %s", accepted, FormatBytesShort(totalIncomingBytes).c_str(), from.c_str());
    return reply;
}

QuickDropReply QuickDropService::Impl::HandleUpload(const QuickDropRequest& request)
{
    QuickDropReply reply;
    const std::string sessionId = QueryValue(request.query, "sessionId");
    const std::string fileId = QueryValue(request.query, "fileId");
    const std::string token = QueryValue(request.query, "token");

    UploadFile file;
    {
        std::lock_guard<std::mutex> lock(mutex);
        const auto session = sessions.find(sessionId);
        if (session == sessions.end() || fileId.empty()) {
            reply.status = 403;
            reply.body = "{\"message\":\"unknown session\"}";
            return reply;
        }
        const auto entry = session->second.files.find(fileId);
        if (entry == session->second.files.end()) {
            reply.status = 404;
            reply.body = "{\"message\":\"unknown file\"}";
            return reply;
        }
        if (entry->second.token != token) {
            reply.status = 403;
            reply.body = "{\"message\":\"bad token\"}";
            return reply;
        }
        if (entry->second.received) {
            reply.body = "{}";
            return reply;
        }
        file = entry->second;
    }

    const std::wstring directory = IncomingDirectory();
    if (directory.empty()) {
        reply.status = 500;
        reply.body = "{\"message\":\"no download folder\"}";
        return reply;
    }
    const std::wstring target = UniquePath(directory, file.name);
    std::wstring failure;
    if (!SaveUpload(request, target, file.size, failure)) {
        Log(L"quick drop: %s failed (%s)", file.name.c_str(), failure.c_str());
        reply.status = 500;
        reply.body = "{\"message\":\"" + JsonEscape(WideToUtf8(failure)) + "\"}";
        return reply;
    }

    std::vector<std::wstring> completed;
    bool accepted = false;
    {
        std::lock_guard<std::mutex> lock(mutex);
        const auto session = sessions.find(sessionId);
        if (session != sessions.end()) {
            const auto entry = session->second.files.find(fileId);
            if (entry != session->second.files.end()) {
                entry->second.received = true;
                entry->second.savedPath = target;
                accepted = true;
                const bool all = std::all_of(session->second.files.begin(), session->second.files.end(),
                                             [](const std::pair<const std::string, UploadFile>& item) { return item.second.received; });
                if (all) {
                    for (const auto& item : session->second.files)
                        completed.push_back(item.second.savedPath);
                    sessions.erase(session);
                }
            }
        }
    }
    if (!accepted) {
        // The sender cancelled while this file was still in flight.
        DeleteFileW(target.c_str());
        reply.status = 403;
        reply.body = "{\"message\":\"session gone\"}";
        return reply;
    }

    if (!completed.empty()) {
        Log(L"quick drop: received %u file(s) into %s", unsigned(completed.size()), directory.c_str());
        std::function<void(const std::vector<std::wstring>&)> cb;
        {
            std::lock_guard<std::mutex> ol(ownerMutex);
            if (owner)
                cb = owner->onFilesReceived;
        }
        if (cb)
            cb(completed);
    }
    reply.body = "{}";
    return reply;
}

std::string QuickDropService::Impl::TransfersText() const
{
    const ULONGLONG now = GetTickCount64();
    std::string json = "{\"transfers\":[";
    bool first = true;
    {
        std::lock_guard<std::mutex> lock(mutex);
        for (const auto& entry : sends) {
            const SendJob& job = *entry.second;
            if (!first)
                json += ",";
            first = false;
            json += "{\"id\":\"" + JsonEscape(job.id) + "\"";
            json += ",\"alias\":\"" + JsonEscape(job.alias.empty() ? job.ip : job.alias) + "\"";
            json += ",\"ip\":\"" + JsonEscape(job.ip) + "\"";
            json += ",\"fingerprint\":\"" + JsonEscape(job.fingerprint) + "\"";
            json += ",\"state\":\"";
            json += SendStateName(job.state);
            json += "\"";
            json += ",\"name\":\"" + JsonEscape(WideToUtf8(job.paths.empty() ? std::wstring() : FileNameOf(job.paths.front()))) + "\"";
            json += ",\"files\":" + std::to_string(job.paths.size());
            json += ",\"done\":" + std::to_string(job.filesDone);
            json += ",\"total\":" + std::to_string(job.total);
            json += ",\"sent\":" + std::to_string(job.sent.load());
            json += ",\"ageMs\":" + std::to_string(job.started == 0 || now < job.started ? 0 : unsigned long long(now - job.started));
            json += ",\"error\":\"" + JsonEscape(WideToUtf8(job.error)) + "\"}";
        }
    }
    json += "]}";
    return json;
}

std::string QuickDropService::Impl::QueueSend(const std::wstring& target, const std::vector<std::wstring>& paths)
{
    const std::string key = WideToUtf8(target);
    if (key.empty())
        return "{\"ok\":\"missing target\"}";
    if (paths.empty())
        return "{\"ok\":\"no files\"}";

    auto job = std::make_shared<SendJob>();
    job->id = RandomHex(8);

    // A target is a fingerprint from the device list, an address we already know, or "[http[s]://]address[:port]".
    std::string ip = key;
    unsigned short peerPort = kQuickDropPort;
    bool useHttps = true;
    bool protocolKnown = false;
    {
        std::lock_guard<std::mutex> lock(mutex);
        const auto known = peers.find(key);
        if (known != peers.end()) {
            ip = known->second.ip;
            peerPort = known->second.port;
            useHttps = known->second.https;
            protocolKnown = true;
            job->alias = known->second.alias;
            job->fingerprint = known->second.fingerprint;
        } else {
            if (StartsWithNoCase(ip, "http://")) {
                ip = ip.substr(7);
                useHttps = false;
                protocolKnown = true;
            } else if (StartsWithNoCase(ip, "https://")) {
                ip = ip.substr(8);
                useHttps = true;
                protocolKnown = true;
            }
            const size_t colon = ip.rfind(':');
            if (colon != std::string::npos && colon > 0 && ip.find(':') == colon) {
                const int typed = std::atoi(ip.c_str() + colon + 1);
                if (typed > 0 && typed < 65536) {
                    peerPort = static_cast<unsigned short>(typed);
                    ip = ip.substr(0, colon);
                }
            }
            for (const auto& entry : peers) {
                if (entry.second.ip != ip)
                    continue;
                job->alias = entry.second.alias;
                job->fingerprint = entry.second.fingerprint;
                peerPort = entry.second.port;
                if (!protocolKnown) {
                    useHttps = entry.second.https;
                    protocolKnown = true;
                }
                break;
            }
        }
    }

    // Sizes are taken now: the announced length is what the other side trusts, so a file that grows
    // while it is being sent would break the transfer halfway.
    for (const std::wstring& path : paths) {
        WIN32_FILE_ATTRIBUTE_DATA data{};
        if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data) || (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
            return "{\"ok\":\"not a file: " + JsonEscape(WideToUtf8(path)) + "\"}";
        const unsigned long long size = (static_cast<unsigned long long>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
        if (double(size) > kMaxFileBytes)
            return "{\"ok\":\"too large: " + JsonEscape(WideToUtf8(path)) + "\"}";
        job->paths.push_back(path);
        job->sizes.push_back(size);
        job->total += size;
    }
    job->ip = ip;
    job->port = peerPort;
    job->https = useHttps;
    job->protocolKnown = protocolKnown;

    {
        std::lock_guard<std::mutex> lock(mutex);
        sends.emplace(job->id, job);
    }
    sendCv.notify_one();
    Log(L"quick drop: queued %u file(s), %llu bytes for %s", unsigned(job->paths.size()), job->total,
        Utf8ToWide(job->alias.empty() ? job->ip : job->alias).c_str());
    return "{\"ok\":\"\",\"id\":\"" + job->id + "\"}";
}

void QuickDropService::Impl::FinishSend(const std::shared_ptr<SendJob>& job, SendState state, const std::wstring& failure)
{
    size_t count = 0;
    std::wstring target;
    {
        std::lock_guard<std::mutex> lock(mutex);
        job->state = state;
        job->error = failure;
        job->finished = GetTickCount64();
        count = job->filesDone;
        target = Utf8ToWide(job->alias.empty() ? job->ip : job->alias);
    }
    if (state == SendState::Done)
        Log(L"quick drop: sent %u file(s) to %s", unsigned(count), target.c_str());
    else if (state == SendState::Failed)
        Log(L"quick drop: sending to %s failed (%s)", target.c_str(), failure.c_str());
    // A cancelled transfer is the user's own doing: no notice, no log line.
    if (state != SendState::Cancelled) {
        std::function<void(const std::wstring&, size_t, const std::wstring&)> cb;
        {
            std::lock_guard<std::mutex> ol(ownerMutex);
            if (owner)
                cb = owner->onTransferFinished;
        }
        if (cb)
            cb(target, count, failure);
    }
}

void QuickDropService::Impl::CancelRemote(const SendJob& job, const std::string& sessionId)
{
    if (sessionId.empty())
        return;
    int status = 0;
    std::string body;
    std::wstring failure;
    CallPeer(job.ip, job.port, job.https, "POST", "/api/localsend/v2/cancel?sessionId=" + sessionId, "{\"sessionId\":\"" + sessionId + "\"}",
             status, body, failure);
}

void QuickDropService::Impl::RunSend(const std::shared_ptr<SendJob>& job)
{
    {
        std::lock_guard<std::mutex> lock(mutex);
        job->state = SendState::Preparing;
        job->started = GetTickCount64();
    }

    // What LocalSend expects: our own info, then one entry per file under an id we invent. The peer
    // turns those ids into tokens; a file it does not want simply never gets a token.
    std::string payload = "{\"info\":" + InfoJson(false) + ",\"files\":{";
    for (size_t i = 0; i < job->paths.size(); ++i) {
        if (i > 0)
            payload += ",";
        payload += "\"" + std::to_string(i) + "\":{\"fileName\":\"" + JsonEscape(WideToUtf8(FileNameOf(job->paths[i]))) + "\"";
        payload += ",\"size\":" + std::to_string(job->sizes[i]) + ",\"fileType\":\"application/octet-stream\"}";
    }
    payload += "}}";

    int status = 0;
    std::string body;
    std::wstring failure;
    if (!CallPeer(job->ip, job->port, job->https, "POST", "/api/localsend/v2/prepare-upload", payload, status, body, failure, kPrepareTimeoutMs,
                  kClientTimeoutMs)) {
        if (!job->cancel && !job->protocolKnown && job->https &&
            (failure.find(L"TLS") != std::wstring::npos || failure.find(L"did not answer with HTTP") != std::wstring::npos)) {
            int httpStatus = 0;
            std::string httpBody;
            std::wstring httpErr;
            if (CallPeer(job->ip, job->port, false, "POST", "/api/localsend/v2/prepare-upload", payload, httpStatus, httpBody, httpErr,
                         kPrepareTimeoutMs, kClientTimeoutMs)) {
                job->https = false;
                status = httpStatus;
                body = std::move(httpBody);
                failure.clear();
            }
        }
        if (status == 0) {
            const bool stopped = job->cancel;
            FinishSend(job, stopped ? SendState::Cancelled : SendState::Failed,
                       stopped ? std::wstring() : L"the other device did not answer: " + failure);
            return;
        }
    }
    if (status != 200) {
        // 403 is "declined" (or blocked), 429 is "busy with another transfer", 204 is "accepted
        // without needing files" which we have nothing to send for.
        FinishSend(job, SendState::Failed, L"the other device refused the transfer (HTTP " + std::to_wstring(status) + L")");
        return;
    }

    JsonNode reply;
    if (!ParseJson(body, reply)) {
        FinishSend(job, SendState::Failed, L"the other device answered with something unreadable");
        return;
    }
    const std::string sessionId = reply.Str("sessionId");
    const JsonNode* tokens = reply.Get("files");
    if (sessionId.empty() || !tokens || tokens->kind != JsonNode::Kind::Object) {
        FinishSend(job, SendState::Failed, L"the other device did not open a transfer");
        return;
    }

    size_t accepted = 0;
    for (size_t i = 0; i < job->paths.size(); ++i) {
        if (job->cancel) {
            CancelRemote(*job, sessionId);
            FinishSend(job, SendState::Cancelled, std::wstring());
            return;
        }
        const std::string id = std::to_string(i);
        const std::string token = tokens->Str(id.c_str());
        if (token.empty())
            continue; // the peer dropped this file from the batch
        {
            std::lock_guard<std::mutex> lock(mutex);
            job->state = SendState::Uploading;
        }
        const std::string path = "/api/localsend/v2/upload?sessionId=" + sessionId + "&fileId=" + id + "&token=" + token;
        if (!PostFile(job->ip, job->port, job->https, path, job->paths[i], job->sizes[i], job->cancel, job->sent, status, body, failure) ||
            status / 100 != 2) {
            std::wstring reason = failure;
            if (reason.empty())
                reason = Utf8ToWide(body);
            if (reason.empty())
                reason = L"the other device did not take " + FileNameOf(job->paths[i]) + L" (HTTP " + std::to_wstring(status) + L")";
            CancelRemote(*job, sessionId);
            FinishSend(job, job->cancel ? SendState::Cancelled : SendState::Failed, reason);
            return;
        }
        ++accepted;
        std::lock_guard<std::mutex> lock(mutex);
        ++job->filesDone;
    }

    if (accepted == 0) {
        FinishSend(job, SendState::Failed, L"the other device accepted none of the files");
        return;
    }
    FinishSend(job, SendState::Done, std::wstring());
}

void QuickDropService::Impl::SenderWorker()
{
    while (!stop) {
        std::shared_ptr<SendJob> job;
        {
            std::unique_lock<std::mutex> lock(mutex);
            sendCv.wait(lock, [&] {
                if (stop.load())
                    return true;
                for (const auto& entry : sends) {
                    if (entry.second->state == SendState::Queued)
                        return true;
                }
                return false;
            });
            if (stop.load())
                break;
            for (const auto& entry : sends) {
                if (entry.second->state == SendState::Queued) {
                    job = entry.second;
                    break;
                }
            }
        }
        if (job)
            RunSend(job);
    }
}

QuickDropReply QuickDropService::Impl::Handle(const QuickDropRequest& request)
{
    QuickDropReply reply;
    if (request.method == "GET" && request.path == "/api/localsend/v2/info") {
        reply.body = InfoJson(false);
        return reply;
    }
    if (request.method == "POST" && request.path == "/api/localsend/v2/register") {
        std::string body;
        JsonNode info;
        if (ReadBody(request, kJsonBodyLimit, body) && ParseJson(body, info) && !request.remote.empty()) {
            if (Remember(info, request.remote))
                Log(L"quick drop: registered %s", Utf8ToWide(info.Str("alias")).c_str());
        }
        reply.body = InfoJson(false);
        return reply;
    }
    if (request.method == "POST" && request.path == "/api/localsend/v2/prepare-upload")
        return HandlePrepareUpload(request);
    if (request.method == "POST" && request.path == "/api/localsend/v2/upload")
        return HandleUpload(request);
    if (request.method == "POST" && request.path == "/api/localsend/v2/cancel") {
        // LocalSend puts the session in the query string, newer builds put it in the body; honour both.
        std::string sessionId = QueryValue(request.query, "sessionId");
        if (sessionId.empty()) {
            std::string body;
            JsonNode node;
            if (ReadBody(request, kJsonBodyLimit, body) && ParseJson(body, node))
                sessionId = node.Str("sessionId");
        }
        if (!sessionId.empty()) {
            std::lock_guard<std::mutex> lock(mutex);
            sessions.erase(sessionId);
        }
        reply.body = "{}";
        return reply;
    }
    if (request.path.rfind("/api/localsend/v2/", 0) == 0) {
        reply.status = 501;
        reply.body = "{\"message\":\"Atrium QuickDrop does not support this request yet\"}";
        return reply;
    }
    reply.status = 404;
    reply.body = "{\"message\":\"not found\"}";
    return reply;
}

void QuickDropService::Impl::Announce(bool multicast, const sockaddr_in* target)
{
    if (discovery == INVALID_SOCKET)
        return;
    const std::string payload = InfoJson(true);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    if (target) {
        address.sin_addr = target->sin_addr;
        sendto(discovery, payload.data(), int(payload.size()), 0, reinterpret_cast<const sockaddr*>(&address), int(sizeof(address)));
        return;
    }
    if (!multicast || inet_pton(AF_INET, kMulticastAddress, &address.sin_addr) != 1)
        return;
    if (interfaces.empty()) {
        sendto(discovery, payload.data(), int(payload.size()), 0, reinterpret_cast<const sockaddr*>(&address), int(sizeof(address)));
        return;
    }
    for (const in_addr& local : interfaces) {
        setsockopt(discovery, IPPROTO_IP, IP_MULTICAST_IF, reinterpret_cast<const char*>(&local), int(sizeof(local)));
        sendto(discovery, payload.data(), int(payload.size()), 0, reinterpret_cast<const sockaddr*>(&address), int(sizeof(address)));
    }
}

void QuickDropService::Impl::OnDatagram(const char* data, int size, const sockaddr_in& from)
{
    if (size <= 0)
        return;
    JsonNode info;
    if (!ParseJson(std::string(data, size_t(size)), info))
        return;
    const std::string fp = info.Str("fingerprint");
    if (fp.empty() || fp == fingerprint)
        return;

    char text[INET_ADDRSTRLEN]{};
    if (!inet_ntop(AF_INET, &from.sin_addr, text, int(sizeof(text))))
        return;
    const std::string ip = text;

    bool peerHttps = true;
    if (Remember(info, ip, &peerHttps)) {
        sockaddr_in replyAddress = from;
        replyAddress.sin_port = htons(port);
        Log(L"quick drop: found %s (%s) via discovery", Utf8ToWide(info.Str("alias")).c_str(), Utf8ToWide(ip).c_str());
        Announce(false, &replyAddress);
        unsigned short peerPort = kQuickDropPort;
        const double announcedPort = info.Num("port", double(kQuickDropPort));
        if (announcedPort > 0 && announcedPort < 65536)
            peerPort = static_cast<unsigned short>(announcedPort);
        EnqueueProbe(ip, peerPort, peerHttps);
    }
}

void QuickDropService::Impl::PrunePeers()
{
    const ULONGLONG now = GetTickCount64();
    std::lock_guard<std::mutex> lock(mutex);
    for (auto it = peers.begin(); it != peers.end();) {
        const bool stale = now > it->second.lastSeen && now - it->second.lastSeen > kPeerLifetimeMs;
        it = stale ? peers.erase(it) : std::next(it);
    }
    for (auto it = sessions.begin(); it != sessions.end();) {
        const bool stale = now > it->second.created && now - it->second.created > kSessionLifetimeMs;
        it = stale ? sessions.erase(it) : std::next(it);
    }
    // Finished transfers linger for a while so the settings page can still show the outcome.
    for (auto it = sends.begin(); it != sends.end();) {
        const SendJob& job = *it->second;
        const bool finished = job.state == SendState::Done || job.state == SendState::Failed || job.state == SendState::Cancelled;
        const bool stale = finished && job.finished != 0 && now > job.finished && now - job.finished > kSendHistoryMs;
        it = stale ? sends.erase(it) : std::next(it);
    }
}

void QuickDropService::Impl::Worker()
{
    while (!stop) {
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(discovery, &readable);
        timeval wait{0, 100 * 1000};
        const int ready = select(0, &readable, nullptr, nullptr, &wait);
        if (stop)
            break;
        if (ready > 0) {
            char buffer[8192];
            sockaddr_in from{};
            int fromLength = int(sizeof(from));
            const int received = recvfrom(discovery, buffer, int(sizeof(buffer)), 0, reinterpret_cast<sockaddr*>(&from), &fromLength);
            if (received > 0)
                OnDatagram(buffer, received, from);
        }
        const ULONGLONG now = GetTickCount64();
        const ULONGLONG prev = lastAnnounce.load();
        if (now - prev >= kAnnounceIntervalMs) {
            lastAnnounce.store(now);
            Announce(true, nullptr);
            PrunePeers();
        }
    }
}

void QuickDropService::Impl::JoinMulticastGroups()
{
    ip_mreq group{};
    if (inet_pton(AF_INET, kMulticastAddress, &group.imr_multiaddr) != 1)
        return;
    group.imr_interface.s_addr = htonl(INADDR_ANY);
    setsockopt(discovery, IPPROTO_IP, IP_ADD_MEMBERSHIP, reinterpret_cast<const char*>(&group), int(sizeof(group)));

    for (const in_addr& local : interfaces) {
        ip_mreq perInterface = group;
        perInterface.imr_interface = local;
        setsockopt(discovery, IPPROTO_IP, IP_ADD_MEMBERSHIP, reinterpret_cast<const char*>(&perInterface), int(sizeof(perInterface)));
    }
}

bool QuickDropService::Impl::OpenDiscovery()
{
    discovery = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (discovery == INVALID_SOCKET) {
        error = L"cannot create the discovery socket";
        return false;
    }
    BOOL yes = TRUE;
    setsockopt(discovery, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&yes), int(sizeof(yes)));
    setsockopt(discovery, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&yes), int(sizeof(yes)));

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(discovery, reinterpret_cast<const sockaddr*>(&address), int(sizeof(address))) == SOCKET_ERROR) {
        closesocket(discovery);
        discovery = INVALID_SOCKET;
        error = L"discovery port " + std::to_wstring(unsigned(port)) + L" is already in use";
        return false;
    }
    interfaces = Ipv4Interfaces();
    JoinMulticastGroups();
    return true;
}

bool QuickDropService::Impl::Start()
{
    const bool alreadyActive = sender.joinable() || probeWorker.joinable() || worker.joinable() || listening;
    if (alreadyActive)
        return listening;
    error.clear();

    if (!http) {
        std::wstring reason;
        http = QuickDropHttpServer::Create(reason);
        if (http) {
            fingerprint = http->Fingerprint();
        } else {
            if (fingerprint.empty())
                fingerprint = RandomHex(32);
            error = reason;
            Log(L"quick drop: %s", reason.c_str());
        }
    }

    stop = false;
    bool httpOk = false;
    if (http) {
        std::wstring reason;
        std::weak_ptr<Impl> weak;
        {
            std::lock_guard<std::mutex> ol(ownerMutex);
            if (owner)
                weak = owner->impl_;
        }
        httpOk = http->Start(
            port,
            [weak](const QuickDropRequest& request) {
                const auto self = weak.lock();
                if (!self || self->stop.load()) {
                    QuickDropReply stopped;
                    stopped.status = 503;
                    stopped.body = "{\"message\":\"service stopped\"}";
                    return stopped;
                }
                return self->Handle(request);
            },
            reason);
        if (!httpOk) {
            if (error.empty())
                error = reason;
            Log(L"quick drop: %s", reason.c_str());
        }
    }

    bool discOk = false;
    if (httpOk) {
        discOk = OpenDiscovery();
        if (!discOk)
            Log(L"quick drop: %s", error.c_str());
    }

    lastAnnounce.store(GetTickCount64() - kAnnounceIntervalMs);
    if (discOk)
        worker = std::thread([this] { Worker(); });
    probeWorker = std::thread([this] { ProbeWorker(); });
    sender = std::thread([this] { SenderWorker(); });
    {
        std::lock_guard<std::mutex> lock(mutex);
        listening = httpOk && discOk;
    }
    if (listening)
        Log(L"quick drop: listening on https://0.0.0.0:%u as %s over %u interfaces", unsigned(port), aliasWide.c_str(), unsigned(interfaces.size()));
    else
        Log(L"quick drop: outbound sender active without incoming listener (%s)", error.c_str());
    return listening;
}

void QuickDropService::Impl::StopAll()
{
    const bool active = listening || discovery != INVALID_SOCKET || worker.joinable() || probeWorker.joinable() || sender.joinable() || (http && http->Running());
    if (!active)
        return;
    stop = true;
    {
        // Whoever is waiting on a phone's "accept" or our own accept banner gets aborted below, so the exit does not stall.
        std::lock_guard<std::mutex> lock(mutex);
        for (const auto& entry : sends)
            entry.second->cancel = true;
        for (const auto& wait : approvals) {
            wait->decided = true;
            wait->allowed = false;
        }
    }
    sendCv.notify_all();
    probeCv.notify_all();
    confirmCv.notify_all();
    if (sender.joinable()) {
        CancelSynchronousIo(sender.native_handle());
        sender.join();
    }
    if (probeWorker.joinable()) {
        CancelSynchronousIo(probeWorker.native_handle());
        probeWorker.join();
    }
    if (worker.joinable())
        worker.join();
    if (discovery != INVALID_SOCKET) {
        closesocket(discovery);
        discovery = INVALID_SOCKET;
    }
    if (http) {
        http->Stop();
        // Force a fresh listener object next time: reusing one after Stop has been observed
        // to keep port 53317 reserved, making an immediate restart report "already in use".
        http.reset();
    }
    {
        std::lock_guard<std::mutex> lock(mutex);
        listening = false;
        sessions.clear();
        sends.clear();
        probeQueue.clear();
        queuedProbeKeys.clear();
        approvals.clear();
    }
    NotifyApprovalsChanged();
    Log(L"quick drop: stopped");
}

QuickDropService::QuickDropService() : impl_(std::make_shared<Impl>()) { impl_->owner = this; }

QuickDropService::~QuickDropService() { Shutdown(); }

void QuickDropService::Apply(const Settings& settings)
{
    const std::wstring alias = settings.quickDropAlias.empty() ? ComputerName() : settings.quickDropAlias;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        // InfoJson() reads alias and autoAccept under this same lock, so a live listener updates immediately.
        impl_->enabled = settings.quickDropEnabled;
        impl_->autoAccept = settings.quickDropAutoAccept;
        impl_->canPrompt = settings.islandEnabled;
        impl_->aliasWide = alias;
        impl_->alias = WideToUtf8(alias);
    }
    if (!settings.quickDropEnabled) {
        impl_->StopAll();
        return;
    }
    impl_->Start();
}

void QuickDropService::Shutdown()
{
    if (!impl_)
        return;
    impl_->StopAll();
    {
        std::lock_guard<std::mutex> ol(impl_->ownerMutex);
        impl_->owner = nullptr;
    }
    impl_->http.reset();
}

std::vector<QuickDropApproval> QuickDropService::PendingApprovals() const
{
    std::vector<QuickDropApproval> out;
    if (!impl_)
        return out;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    for (const auto& wait : impl_->approvals)
        if (!wait->decided)
            out.push_back(wait->info);
    return out;
}

void QuickDropService::ResolveApproval(uint64_t id, bool allow)
{
    if (!impl_)
        return;
    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        for (const auto& wait : impl_->approvals) {
            if (wait->info.id == id && !wait->decided) {
                wait->decided = true;
                wait->allowed = allow;
                changed = true;
                break;
            }
        }
    }
    if (changed) {
        impl_->confirmCv.notify_all();
        impl_->NotifyApprovalsChanged();
    }
}

std::wstring QuickDropService::StatusJson() const { return Utf8ToWide(impl_->StatusText(false)); }

std::wstring QuickDropService::PeersJson() const { return Utf8ToWide(impl_->StatusText(true)); }

std::vector<QuickDropService::PeerView> QuickDropService::PeerList() const
{
    std::vector<PeerView> result;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    const ULONGLONG now = GetTickCount64();
    for (const auto& entry : impl_->peers) {
        const QuickDropPeer& peer = entry.second;
        if (now > peer.lastSeen && now - peer.lastSeen > kPeerLifetimeMs)
            continue;
        if (peer.fingerprint == impl_->fingerprint)
            continue;
        std::wstring detail = Utf8ToWide(peer.deviceModel.empty() ? peer.deviceType : peer.deviceModel);
        if (!detail.empty())
            detail += L" · ";
        detail += Utf8ToWide(peer.ip);
        result.push_back({Utf8ToWide(peer.alias), Utf8ToWide(peer.fingerprint), detail});
    }
    return result;
}

void QuickDropService::SendTo(const std::wstring& fingerprint, const std::vector<std::wstring>& paths)
{
    bool isEnabled = false;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        isEnabled = impl_->enabled;
    }
    if (!isEnabled || fingerprint.empty() || paths.empty())
        return;
    (void)impl_->QueueSend(fingerprint, paths);
}

std::wstring QuickDropService::AnnounceJson()
{
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        if (!impl_->listening)
            return L"{\"ok\":\"not listening\"}";
    }
    impl_->lastAnnounce.store(0);
    return L"{\"ok\":\"\"}";
}

std::wstring QuickDropService::ProbeJson(const std::wstring& host)
{
    std::string ip = WideToUtf8(host);
    if (ip.empty())
        return L"{\"ok\":\"missing host\"}";
    unsigned short peerPort = impl_->port;
    bool tryHttps = true;
    bool tryHttpFallback = true;
    if (StartsWithNoCase(ip, "http://")) {
        ip = ip.substr(7);
        tryHttps = false;
        tryHttpFallback = false;
    } else if (StartsWithNoCase(ip, "https://")) {
        ip = ip.substr(8);
        tryHttps = true;
        tryHttpFallback = false;
    }
    const size_t colon = ip.rfind(':');
    if (colon != std::string::npos && colon > 0 && ip.find(':') == colon) {
        const int typed = std::atoi(ip.c_str() + colon + 1);
        if (typed > 0 && typed < 65536) {
            peerPort = static_cast<unsigned short>(typed);
            ip = ip.substr(0, colon);
        }
    }
    int status = 0;
    std::string body;
    std::wstring failure;
    if (!CallPeer(ip, peerPort, tryHttps, "GET", "/api/localsend/v2/info", std::string(), status, body, failure, kProbeTimeoutMs,
                  kProbeTimeoutMs)) {
        if (tryHttpFallback) {
            int httpStatus = 0;
            std::string httpBody;
            std::wstring httpErr;
            if (CallPeer(ip, peerPort, false, "GET", "/api/localsend/v2/info", std::string(), httpStatus, httpBody, httpErr, kProbeTimeoutMs,
                         kProbeTimeoutMs)) {
                status = httpStatus;
                body = std::move(httpBody);
                failure.clear();
            }
        }
        if (!failure.empty()) {
            const std::string json = "{\"ok\":\"" + JsonEscape(WideToUtf8(failure)) + "\"}";
            return Utf8ToWide(json);
        }
    }
    JsonNode info;
    const bool parsed = ParseJson(body, info);
    if (parsed)
        impl_->Remember(info, ip);
    std::string json = "{\"ok\":\"\",\"status\":" + std::to_string(status);
    json += ",\"alias\":\"" + JsonEscape(parsed ? info.Str("alias") : std::string()) + "\"";
    json += ",\"fingerprint\":\"" + JsonEscape(parsed ? info.Str("fingerprint") : std::string()) + "\"}";
    return Utf8ToWide(json);
}

std::wstring QuickDropService::SendJson(const std::wstring& target, const std::vector<std::wstring>& paths)
{
    bool isEnabled = false;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        isEnabled = impl_->enabled;
    }
    if (!isEnabled)
        return L"{\"ok\":\"quick drop is turned off\"}";
    return Utf8ToWide(impl_->QueueSend(target, paths));
}

std::wstring QuickDropService::TransfersJson() const { return Utf8ToWide(impl_->TransfersText()); }

std::wstring QuickDropService::CancelSendJson(const std::wstring& id)
{
    const std::string key = WideToUtf8(id);
    std::lock_guard<std::mutex> lock(impl_->mutex);
    const auto job = impl_->sends.find(key);
    if (job == impl_->sends.end())
        return L"{\"ok\":\"unknown transfer\"}";
    if (job->second->state == SendState::Done)
        return L"{\"ok\":\"already done\"}";
    // The transfer thread notices at the next chunk and tells the peer to drop the session.
    job->second->cancel = true;
    return L"{\"ok\":\"\"}";
}

} // namespace atrium
