#include "shell/ai_quota_client.h"

#include "log.h"

#include <windows.h>
#include <shlobj.h>
#include <tlhelp32.h>
#include <wincred.h>
#include <wincrypt.h>
#include <dpapi.h>
#include <winhttp.h>
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>
#include <sstream>
#include <string_view>
#include <vector>

namespace json = winrt::Windows::Data::Json;
namespace fs = std::filesystem;

namespace atrium {

namespace {

std::wstring WidenUtf8(const std::string& s)
{
    if (s.empty())
        return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0)
        return {};
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string NarrowUtf8(const std::wstring& w)
{
    if (w.empty())
        return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0)
        return {};
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

int64_t NowEpochSec()
{
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

std::wstring KnownFolderPath(REFKNOWNFOLDERID id)
{
    PWSTR raw = nullptr;
    if (FAILED(SHGetKnownFolderPath(id, 0, nullptr, &raw)) || !raw)
        return {};
    std::wstring out(raw);
    CoTaskMemFree(raw);
    return out;
}

std::wstring UserProfileDir() { return KnownFolderPath(FOLDERID_Profile); }
std::wstring LocalAppDataDir() { return KnownFolderPath(FOLDERID_LocalAppData); }

bool ReadFileUtf8(const std::wstring& path, std::wstring& outText)
{
    outText.clear();
    if (path.empty())
        return false;
    std::ifstream in(fs::path(path), std::ios::binary);
    if (!in)
        return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    std::string bytes = ss.str();
    if (bytes.size() >= 3 && static_cast<unsigned char>(bytes[0]) == 0xEF &&
        static_cast<unsigned char>(bytes[1]) == 0xBB && static_cast<unsigned char>(bytes[2]) == 0xBF)
        bytes.erase(0, 3);
    outText = WidenUtf8(bytes);
    return !outText.empty();
}

bool TryParseJsonObj(const std::wstring& text, json::JsonObject& out)
{
    return !text.empty() && json::JsonObject::TryParse(text, out) && out;
}

std::wstring GetStr(const json::JsonObject& o, const wchar_t* k, const std::wstring& fallback = {})
{
    if (!o.HasKey(k))
        return fallback;
    const auto v = o.GetNamedValue(k);
    return v.ValueType() == json::JsonValueType::String ? std::wstring(v.GetString()) : fallback;
}

bool GetObj(const json::JsonObject& o, const wchar_t* k, json::JsonObject& out)
{
    if (!o.HasKey(k))
        return false;
    const auto v = o.GetNamedValue(k);
    if (v.ValueType() != json::JsonValueType::Object)
        return false;
    out = v.GetObject();
    return true;
}

bool GetArr(const json::JsonObject& o, const wchar_t* k, json::JsonArray& out)
{
    if (!o.HasKey(k))
        return false;
    const auto v = o.GetNamedValue(k);
    if (v.ValueType() != json::JsonValueType::Array)
        return false;
    out = v.GetArray();
    return true;
}

double GetNum(const json::JsonObject& o, const wchar_t* k, double fallback = 0.0)
{
    if (!o.HasKey(k))
        return fallback;
    const auto v = o.GetNamedValue(k);
    if (v.ValueType() == json::JsonValueType::Number)
        return v.GetNumber();
    if (v.ValueType() == json::JsonValueType::String) {
        const std::wstring s(v.GetString());
        wchar_t* end = nullptr;
        const double val = std::wcstod(s.c_str(), &end);
        if (end && end != s.c_str())
            return val;
    }
    return fallback;
}

bool GetBool(const json::JsonObject& o, const wchar_t* k, bool fallback = false)
{
    if (!o.HasKey(k))
        return fallback;
    const auto v = o.GetNamedValue(k);
    return v.ValueType() == json::JsonValueType::Boolean ? v.GetBoolean() : fallback;
}

std::wstring ErrorReply(const wchar_t* code, const std::wstring& msg)
{
    json::JsonObject r;
    r.SetNamedValue(L"ok", json::JsonValue::CreateBooleanValue(false));
    if (code && *code)
        r.SetNamedValue(L"code", json::JsonValue::CreateStringValue(code));
    r.SetNamedValue(L"message", json::JsonValue::CreateStringValue(msg));
    return std::wstring(r.Stringify());
}

bool IsProcessRunning(const wchar_t* exeName)
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE)
        return false;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    bool found = false;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, exeName) == 0) {
                found = true;
                break;
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return found;
}

bool ReadCredentialBytes(const wchar_t* targetName, std::string& outBytes)
{
    outBytes.clear();
    PCREDENTIALW cred = nullptr;
    if (!CredReadW(targetName, CRED_TYPE_GENERIC, 0, &cred) || !cred)
        return false;
    if (cred->CredentialBlob && cred->CredentialBlobSize > 0)
        outBytes.assign(reinterpret_cast<const char*>(cred->CredentialBlob), cred->CredentialBlobSize);
    CredFree(cred);
    return !outBytes.empty();
}

bool CredentialTargetExists(const wchar_t* targetName)
{
    PCREDENTIALW cred = nullptr;
    if (!CredReadW(targetName, CRED_TYPE_GENERIC, 0, &cred) || !cred)
        return false;
    CredFree(cred);
    return true;
}

bool WriteCredentialBytes(const wchar_t* targetName, const wchar_t* userName, const std::string& bytes)
{
    if (bytes.empty() || bytes.size() > 512 * 1024)
        return false;
    std::wstring tName(targetName);
    std::wstring uName(userName ? userName : L"");
    CREDENTIALW c{};
    c.Type = CRED_TYPE_GENERIC;
    c.TargetName = tName.data();
    c.UserName = uName.empty() ? nullptr : uName.data();
    c.CredentialBlobSize = static_cast<DWORD>(bytes.size());
    c.CredentialBlob = reinterpret_cast<LPBYTE>(const_cast<char*>(bytes.data()));
    c.Persist = CRED_PERSIST_LOCAL_MACHINE;
    return CredWriteW(&c, 0) != FALSE;
}

bool DpapiUnprotectBytes(const std::vector<uint8_t>& enc, std::string& outPlain)
{
    outPlain.clear();
    if (enc.empty())
        return false;
    DATA_BLOB inBlob{static_cast<DWORD>(enc.size()), const_cast<BYTE*>(enc.data())};
    DATA_BLOB outBlob{};
    if (!CryptUnprotectData(&inBlob, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &outBlob))
        return false;
    if (outBlob.pbData && outBlob.cbData > 0)
        outPlain.assign(reinterpret_cast<const char*>(outBlob.pbData), outBlob.cbData);
    if (outBlob.pbData)
        LocalFree(outBlob.pbData);
    return !outPlain.empty();
}

bool DpapiProtectBytes(const std::string& plain, std::vector<uint8_t>& outEnc)
{
    outEnc.clear();
    if (plain.empty())
        return false;
    DATA_BLOB inBlob{static_cast<DWORD>(plain.size()), reinterpret_cast<BYTE*>(const_cast<char*>(plain.data()))};
    DATA_BLOB outBlob{};
    if (!CryptProtectData(&inBlob, L"Antigravity Account Switcher profile credential", nullptr, nullptr, nullptr,
                          CRYPTPROTECT_UI_FORBIDDEN, &outBlob))
        return false;
    if (outBlob.pbData && outBlob.cbData > 0)
        outEnc.assign(outBlob.pbData, outBlob.pbData + outBlob.cbData);
    if (outBlob.pbData)
        LocalFree(outBlob.pbData);
    return !outEnc.empty();
}

bool ReadWholeBinaryFile(const std::wstring& path, std::vector<uint8_t>& out)
{
    out.clear();
    std::ifstream in(fs::path(path), std::ios::binary | std::ios::ate);
    if (!in)
        return false;
    const auto sz = in.tellg();
    if (sz <= 0 || sz > 4LL * 1024 * 1024)
        return false;
    out.resize(static_cast<size_t>(sz));
    in.seekg(0, std::ios::beg);
    return static_cast<bool>(in.read(reinterpret_cast<char*>(out.data()), sz));
}

bool AtomicWriteFileBytes(const std::wstring& path, const void* data, size_t len)
{
    const std::wstring tmp = path + L".tmp." + std::to_wstring(GetCurrentProcessId());
    {
        std::ofstream out(fs::path(tmp), std::ios::binary | std::ios::trunc);
        if (!out)
            return false;
        if (len > 0)
            out.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(len));
        out.flush();
        if (!out) {
            DeleteFileW(tmp.c_str());
            return false;
        }
    }
    if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    return true;
}

std::wstring EpochToRfc3339Utc(int64_t epoch)
{
    std::tm tmUtc{};
    __time64_t t = static_cast<__time64_t>(epoch);
    if (_gmtime64_s(&tmUtc, &t) != 0)
        return {};
    wchar_t buf[64] = {};
    swprintf_s(buf, L"%04d-%02d-%02dT%02d:%02d:%02dZ",
               tmUtc.tm_year + 1900, tmUtc.tm_mon + 1, tmUtc.tm_mday,
               tmUtc.tm_hour, tmUtc.tm_min, tmUtc.tm_sec);
    return buf;
}

bool EqualsIgnoreCaseAscii(const std::wstring& a, const std::wstring& b)
{
    return !a.empty() && _wcsicmp(a.c_str(), b.c_str()) == 0;
}

bool ParseIso8601Utc(const std::wstring& text, int64_t& outEpoch)
{
    int y = 0, mo = 0, d = 0, h = 0, mi = 0, sec = 0;
    if (swscanf_s(text.c_str(), L"%d-%d-%dT%d:%d:%d", &y, &mo, &d, &h, &mi, &sec) < 6)
        return false;
    std::tm tm{};
    tm.tm_year = y - 1900;
    tm.tm_mon = mo - 1;
    tm.tm_mday = d;
    tm.tm_hour = h;
    tm.tm_min = mi;
    tm.tm_sec = sec;
    const __time64_t t = _mkgmtime64(&tm);
    if (t < 0)
        return false;

    int64_t utcEpoch = static_cast<int64_t>(t);
    const size_t tPos = text.find(L'T');
    if (tPos != std::wstring::npos) {
        const size_t tzPos = text.find_first_of(L"Zz+-", tPos + 1);
        if (tzPos != std::wstring::npos && (text[tzPos] == L'+' || text[tzPos] == L'-')) {
            int tzH = 0, tzM = 0;
            if (swscanf_s(text.c_str() + tzPos + 1, L"%2d:%2d", &tzH, &tzM) >= 1 ||
                swscanf_s(text.c_str() + tzPos + 1, L"%2d%2d", &tzH, &tzM) >= 1) {
                if (tzH >= 0 && tzH <= 23 && tzM >= 0 && tzM <= 59) {
                    const int64_t offsetSec = static_cast<int64_t>(tzH) * 3600 + static_cast<int64_t>(tzM) * 60;
                    utcEpoch = (text[tzPos] == L'+') ? (utcEpoch - offsetSec) : (utcEpoch + offsetSec);
                }
            }
        }
    }
    if (utcEpoch < 0)
        return false;
    outEpoch = utcEpoch;
    return true;
}

bool ParseExpiryEpoch(const json::JsonObject& obj, int64_t& outEpoch)
{
    json::JsonValue val{nullptr};
    if (obj.HasKey(L"expiry"))
        val = obj.GetNamedValue(L"expiry");
    else if (obj.HasKey(L"expires_at"))
        val = obj.GetNamedValue(L"expires_at");
    else
        return false;

    if (val.ValueType() == json::JsonValueType::Number) {
        int64_t n = static_cast<int64_t>(val.GetNumber());
        if (n > 100'000'000'000LL)
            n /= 1000;
        outEpoch = n;
        return n > 0;
    }
    if (val.ValueType() == json::JsonValueType::String) {
        const std::wstring s(val.GetString());
        if (ParseIso8601Utc(s, outEpoch))
            return true;
        wchar_t* end = nullptr;
        int64_t n = _wcstoi64(s.c_str(), &end, 10);
        if (end && end != s.c_str() && n > 0) {
            if (n > 100'000'000'000LL)
                n /= 1000;
            outEpoch = n;
            return true;
        }
    }
    return false;
}

struct HttpResult {
    bool transportOk = false;
    DWORD statusCode = 0;
    std::string body;
    DWORD win32Err = 0;
};

struct WinHttpHandle {
    HINTERNET h = nullptr;
    WinHttpHandle() = default;
    explicit WinHttpHandle(HINTERNET handle) : h(handle) {}
    ~WinHttpHandle()
    {
        if (h)
            WinHttpCloseHandle(h);
    }
    WinHttpHandle(const WinHttpHandle&) = delete;
    WinHttpHandle& operator=(const WinHttpHandle&) = delete;
    operator HINTERNET() const { return h; }
};

HttpResult HttpRequest(const std::wstring& url, const wchar_t* method, const std::wstring& extraHeaders,
                       const std::string& bodyUtf8, const std::wstring& userAgent)
{
    HttpResult res;
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256] = {};
    wchar_t path[2048] = {};
    uc.lpszHostName = host;
    uc.dwHostNameLength = static_cast<DWORD>(std::size(host));
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = static_cast<DWORD>(std::size(path));
    if (!WinHttpCrackUrl(url.c_str(), static_cast<DWORD>(url.size()), 0, &uc)) {
        res.win32Err = GetLastError();
        return res;
    }

    const wchar_t* ua = userAgent.empty() ? L"Atrium/1.0" : userAgent.c_str();
    WinHttpHandle session(WinHttpOpen(ua, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session) {
        res.win32Err = GetLastError();
        return res;
    }
    WinHttpSetTimeouts(session, 10000, 10000, 10000, 10000);

    WinHttpHandle conn(WinHttpConnect(session, host, uc.nPort, 0));
    if (!conn) {
        res.win32Err = GetLastError();
        return res;
    }

    const DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    const wchar_t* reqPath = path[0] ? path : L"/";
    WinHttpHandle req(WinHttpOpenRequest(conn, method, reqPath, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags));
    if (!req) {
        res.win32Err = GetLastError();
        return res;
    }

    if (!extraHeaders.empty())
        WinHttpAddRequestHeaders(req, extraHeaders.c_str(), static_cast<DWORD>(extraHeaders.size()), WINHTTP_ADDREQ_FLAG_ADD);

    LPVOID bodyPtr = bodyUtf8.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(bodyUtf8.data());
    const DWORD bodyLen = static_cast<DWORD>(bodyUtf8.size());
    if (!WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, bodyPtr, bodyLen, bodyLen, 0) ||
        !WinHttpReceiveResponse(req, nullptr)) {
        res.win32Err = GetLastError();
        return res;
    }

    DWORD status = 0;
    DWORD statusSize = sizeof(status);
    WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status,
                        &statusSize, WINHTTP_NO_HEADER_INDEX);
    res.statusCode = status;
    res.transportOk = true;

    for (;;) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(req, &avail) || avail == 0)
            break;
        std::vector<char> chunk(avail);
        DWORD read = 0;
        if (!WinHttpReadData(req, chunk.data(), avail, &read) || read == 0)
            break;
        res.body.append(chunk.data(), read);
        if (res.body.size() > 2 * 1024 * 1024)
            break;
    }
    return res;
}

HttpResult HttpRequestLocalDaemon(uint16_t port, const wchar_t* reqPath, const std::wstring& csrfToken,
                                  const std::string& bodyUtf8)
{
    HttpResult res;
    WinHttpHandle session(WinHttpOpen(L"Atrium/1.0", WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME,
                                      WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session) {
        res.win32Err = GetLastError();
        return res;
    }
    WinHttpSetTimeouts(session, 600, 600, 1500, 1500);

    WinHttpHandle conn(WinHttpConnect(session, L"127.0.0.1", port, 0));
    if (!conn) {
        res.win32Err = GetLastError();
        return res;
    }

    WinHttpHandle req(WinHttpOpenRequest(conn, L"POST", reqPath, nullptr, WINHTTP_NO_REFERER,
                                         WINHTTP_DEFAULT_ACCEPT_TYPES, 0));
    if (!req) {
        res.win32Err = GetLastError();
        return res;
    }

    const std::wstring extraHeaders =
        L"Content-Type: application/json\r\nConnect-Protocol-Version: 1\r\nx-codeium-csrf-token: " +
        csrfToken + L"\r\n";
    WinHttpAddRequestHeaders(req, extraHeaders.c_str(), static_cast<DWORD>(extraHeaders.size()), WINHTTP_ADDREQ_FLAG_ADD);

    LPVOID bodyPtr = bodyUtf8.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(bodyUtf8.data());
    const DWORD bodyLen = static_cast<DWORD>(bodyUtf8.size());
    if (!WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, bodyPtr, bodyLen, bodyLen, 0) ||
        !WinHttpReceiveResponse(req, nullptr)) {
        res.win32Err = GetLastError();
        return res;
    }

    DWORD status = 0;
    DWORD statusSize = sizeof(status);
    WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status,
                        &statusSize, WINHTTP_NO_HEADER_INDEX);
    res.statusCode = status;
    res.transportOk = true;

    for (;;) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(req, &avail) || avail == 0)
            break;
        std::vector<char> chunk(avail);
        DWORD read = 0;
        if (!WinHttpReadData(req, chunk.data(), avail, &read) || read == 0)
            break;
        res.body.append(chunk.data(), read);
        if (res.body.size() > 2 * 1024 * 1024)
            break;
    }
    return res;
}

std::wstring ReadAntigravityVersion()
{
    const std::wstring local = LocalAppDataDir();
    if (local.empty())
        return L"2.38.0";
    std::wstring text;
    if (!ReadFileUtf8(local + L"\\Programs\\Antigravity\\resources\\app\\package.json", text))
        return L"2.38.0";
    json::JsonObject o{nullptr};
    if (!TryParseJsonObj(text, o))
        return L"2.38.0";
    const std::wstring ver = GetStr(o, L"version", L"2.38.0");
    return ver.empty() ? L"2.38.0" : ver;
}

std::wstring OriginFromUrl(const std::wstring& url)
{
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t scheme[32] = {};
    wchar_t host[256] = {};
    uc.lpszScheme = scheme;
    uc.dwSchemeLength = static_cast<DWORD>(std::size(scheme));
    uc.lpszHostName = host;
    uc.dwHostNameLength = static_cast<DWORD>(std::size(host));
    if (!WinHttpCrackUrl(url.c_str(), static_cast<DWORD>(url.size()), 0, &uc) || !host[0])
        return {};
    std::wstring out = std::wstring(scheme) + L"://" + host;
    const bool stdPort = (uc.nScheme == INTERNET_SCHEME_HTTPS && uc.nPort == 443) ||
                         (uc.nScheme == INTERNET_SCHEME_HTTP && uc.nPort == 80);
    if (!stdPort && uc.nPort != 0)
        out += L":" + std::to_wstring(uc.nPort);
    return out;
}

bool ResolveJsonPathValue(const json::IJsonValue& root, const std::wstring& pathExpr, double& outNum, std::wstring& outText)
{
    if (pathExpr.empty() || !root)
        return false;
    json::IJsonValue cur = root;
    size_t pos = 0;
    while (pos <= pathExpr.size()) {
        const size_t dot = pathExpr.find(L'.', pos);
        const std::wstring seg = (dot == std::wstring::npos) ? pathExpr.substr(pos) : pathExpr.substr(pos, dot - pos);
        if (seg.empty())
            return false;
        if (cur.ValueType() == json::JsonValueType::Object) {
            const auto o = cur.GetObject();
            if (!o.HasKey(seg.c_str()))
                return false;
            cur = o.GetNamedValue(seg.c_str());
        } else if (cur.ValueType() == json::JsonValueType::Array) {
            wchar_t* end = nullptr;
            const long idx = std::wcstol(seg.c_str(), &end, 10);
            if (!end || *end != L'\0' || idx < 0)
                return false;
            const auto arr = cur.GetArray();
            if (static_cast<uint32_t>(idx) >= arr.Size())
                return false;
            cur = arr.GetAt(static_cast<uint32_t>(idx));
        } else {
            return false;
        }
        if (dot == std::wstring::npos)
            break;
        pos = dot + 1;
    }

    if (cur.ValueType() == json::JsonValueType::Number) {
        outNum = cur.GetNumber();
        outText = std::to_wstring(outNum);
        return true;
    }
    if (cur.ValueType() == json::JsonValueType::String) {
        outText = std::wstring(cur.GetString());
        wchar_t* end = nullptr;
        outNum = std::wcstod(outText.c_str(), &end);
        return end && end != outText.c_str();
    }
    return false;
}

std::wstring FormatNumberClean(double val)
{
    wchar_t buf[64] = {};
    swprintf_s(buf, L"%.2f", val);
    return buf;
}

std::string UrlEncodeAscii(const std::string& s)
{
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size() * 2);
    for (unsigned char c : s) {
        const bool unreserved = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                                (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~';
        if (unreserved) {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[(c >> 4) & 0xF]);
            out.push_back(kHex[c & 0xF]);
        }
    }
    return out;
}

struct OAuthClientPair {
    std::string clientId;
    std::string clientSecret;
};

struct AgyInMemoryToken {
    std::wstring refreshToken;
    std::wstring accessToken;
    int64_t expiresAtEpoch = 0;
};

std::mutex g_agyOAuthMu;
std::vector<OAuthClientPair> g_agyOAuthPairs;
AgyInMemoryToken g_agyTokenCache;

bool ReadWholeFileShared(const std::wstring& path, std::vector<uint8_t>& outBuf)
{
    outBuf.clear();
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0 || sz.QuadPart > 512LL * 1024 * 1024) {
        CloseHandle(h);
        return false;
    }
    outBuf.resize(static_cast<size_t>(sz.QuadPart));
    size_t totalRead = 0;
    while (totalRead < outBuf.size()) {
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(16 * 1024 * 1024, outBuf.size() - totalRead));
        DWORD got = 0;
        if (!ReadFile(h, outBuf.data() + totalRead, chunk, &got, nullptr) || got == 0)
            break;
        totalRead += got;
    }
    CloseHandle(h);
    outBuf.resize(totalRead);
    return totalRead == static_cast<size_t>(sz.QuadPart);
}

bool TryExtractOAuthPairFromFunc(const std::vector<uint8_t>& buf,
                                 const std::vector<IMAGE_SECTION_HEADER>& secs,
                                 uint64_t imageBase,
                                 uint64_t va0,
                                 uint64_t va1,
                                 OAuthClientPair& outPair)
{
    auto vaToOff = [&](uint64_t va, size_t& offOut) -> bool {
        for (const auto& s : secs) {
            const uint64_t sva = imageBase + s.VirtualAddress;
            const uint64_t span = std::max<uint64_t>(s.Misc.VirtualSize, s.SizeOfRawData);
            if (va >= sva && va < sva + span) {
                const uint64_t rel = va - sva;
                if (rel < s.SizeOfRawData && s.PointerToRawData + rel < buf.size()) {
                    offOut = static_cast<size_t>(s.PointerToRawData + rel);
                    return true;
                }
            }
        }
        return false;
    };

    size_t o0 = 0, o1 = 0;
    if (!vaToOff(va0, o0) || !vaToOff(va1 - 1, o1))
        return false;
    ++o1;
    if (o1 <= o0 + 7 || o1 > buf.size())
        return false;

    std::string foundCid, foundSec;
    for (size_t off = o0; off + 7 <= o1; ++off) {
        if ((buf[off] == 0x48 || buf[off] == 0x4C) && buf[off + 1] == 0x8D && (buf[off + 2] & 0xC7) == 0x05) {
            int32_t rel32 = 0;
            std::memcpy(&rel32, buf.data() + off + 3, sizeof(rel32));
            const int64_t instrVa = static_cast<int64_t>(va0 + (off - o0) + 7);
            const uint64_t targetVa = static_cast<uint64_t>(instrVa + rel32);
            size_t fo = 0;
            if (!vaToOff(targetVa, fo))
                continue;

            const size_t avail = std::min<size_t>(128, buf.size() - fo);
            std::string_view sv(reinterpret_cast<const char*>(buf.data() + fo), avail);
            if (foundSec.empty() && sv.rfind("GOCSPX-", 0) == 0 && sv.size() >= 35) {
                bool valid = true;
                for (size_t k = 7; k < 35; ++k) {
                    const unsigned char ch = static_cast<unsigned char>(sv[k]);
                    if (!((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '-')) {
                        valid = false;
                        break;
                    }
                }
                if (valid)
                    foundSec.assign(sv.substr(0, 35));
            }
            if (foundCid.empty() && avail > 32 && sv[0] >= '1' && sv[0] <= '9') {
                const size_t endPos = sv.find(".apps.googleusercontent.com");
                if (endPos != std::string_view::npos && endPos > 10 && endPos < 90) {
                    bool okCid = true;
                    for (size_t k = 0; k < endPos; ++k) {
                        const unsigned char ch = static_cast<unsigned char>(sv[k]);
                        if (!((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-')) {
                            okCid = false;
                            break;
                        }
                    }
                    if (okCid)
                        foundCid.assign(sv.substr(0, endPos + 26));
                }
            }
            if (!foundCid.empty() && !foundSec.empty()) {
                outPair.clientId = std::move(foundCid);
                outPair.clientSecret = std::move(foundSec);
                return true;
            }
        }
    }
    return false;
}

std::vector<OAuthClientPair> GetAntigravityOAuthConfigs()
{
    std::lock_guard g(g_agyOAuthMu);
    if (!g_agyOAuthPairs.empty())
        return g_agyOAuthPairs;

    const std::wstring local = LocalAppDataDir();
    if (local.empty())
        return {};
    std::vector<uint8_t> buf;
    if (!ReadWholeFileShared(local + L"\\Programs\\Antigravity\\resources\\bin\\language_server.exe", buf))
        return {};
    if (buf.size() < sizeof(IMAGE_DOS_HEADER) + sizeof(IMAGE_NT_HEADERS64))
        return {};

    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(buf.data());
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0 ||
        static_cast<size_t>(dos->e_lfanew) + sizeof(IMAGE_NT_HEADERS64) > buf.size())
        return {};
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(buf.data() + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC)
        return {};

    const uint64_t imageBase = nt->OptionalHeader.ImageBase;
    const uint16_t numSecs = nt->FileHeader.NumberOfSections;
    const size_t secOff = static_cast<size_t>(dos->e_lfanew) + 4 + sizeof(IMAGE_FILE_HEADER) + nt->FileHeader.SizeOfOptionalHeader;
    if (secOff + static_cast<size_t>(numSecs) * sizeof(IMAGE_SECTION_HEADER) > buf.size())
        return {};

    std::vector<IMAGE_SECTION_HEADER> secs(numSecs);
    std::memcpy(secs.data(), buf.data() + secOff, static_cast<size_t>(numSecs) * sizeof(IMAGE_SECTION_HEADER));

    // Locate Go 1.20+ gopclntab header
    size_t pcOff = 0;
    uint64_t nfunc = 0, textStart = 0, funcnameOff = 0, pclnOff = 0;
    for (size_t i = 0; i + 72 <= buf.size(); i += 4) {
        if (buf[i] == 0xF1 && buf[i + 1] == 0xFF && buf[i + 2] == 0xFF && buf[i + 3] == 0xFF &&
            buf[i + 4] == 0x00 && buf[i + 5] == 0x00 && (buf[i + 6] == 1 || buf[i + 6] == 4) && buf[i + 7] == 8) {
            uint64_t candN = 0, candTs = 0, candFn = 0, candPl = 0;
            std::memcpy(&candN, buf.data() + i + 8, 8);
            std::memcpy(&candTs, buf.data() + i + 8 + 16, 8);
            std::memcpy(&candFn, buf.data() + i + 8 + 24, 8);
            std::memcpy(&candPl, buf.data() + i + 8 + 56, 8);
            if (candN > 5000 && candN < 500000 && i + candFn < buf.size() && i + candPl + candN * 8 + 8 <= buf.size()) {
                pcOff = i;
                nfunc = candN;
                textStart = candTs;
                funcnameOff = candFn;
                pclnOff = candPl;
                break;
            }
        }
    }
    if (pcOff == 0)
        return {};

    const size_t fnBase = pcOff + static_cast<size_t>(funcnameOff);
    const size_t ftBase = pcOff + static_cast<size_t>(pclnOff);
    uint64_t textBaseVa = textStart ? textStart : (imageBase + 0x1000);
    if (!textStart) {
        for (const auto& s : secs) {
            if (std::memcmp(s.Name, ".text", 5) == 0) {
                textBaseVa = imageBase + s.VirtualAddress;
                break;
            }
        }
    }

    OAuthClientPair primary, unified;
    bool hasPrimary = false, hasUnified = false;
    for (uint64_t j = 0; j + 1 < nfunc; ++j) {
        uint32_t entryOff = 0, funcOff = 0, nextEntryOff = 0;
        std::memcpy(&entryOff, buf.data() + ftBase + static_cast<size_t>(j) * 8, 4);
        std::memcpy(&funcOff, buf.data() + ftBase + static_cast<size_t>(j) * 8 + 4, 4);
        std::memcpy(&nextEntryOff, buf.data() + ftBase + static_cast<size_t>(j + 1) * 8, 4);
        if (ftBase + funcOff + 8 > buf.size())
            continue;
        int32_t nameOff = 0;
        std::memcpy(&nameOff, buf.data() + ftBase + funcOff + 4, 4);
        if (nameOff < 0 || fnBase + static_cast<size_t>(nameOff) >= buf.size())
            continue;

        const char* fnPtr = reinterpret_cast<const char*>(buf.data() + fnBase + static_cast<size_t>(nameOff));
        const size_t maxLen = buf.size() - (fnBase + static_cast<size_t>(nameOff));
        const size_t nulLen = strnlen(fnPtr, maxLen);
        std::string_view fn(fnPtr, nulLen);
        const uint64_t va0 = textBaseVa + entryOff;
        const uint64_t va1 = textBaseVa + nextEntryOff;
        if (va1 <= va0)
            continue;

        if (!hasPrimary && fn.find("codeassistclient.getOAuth2Config") != std::string_view::npos &&
            fn.find(".func") == std::string_view::npos) {
            hasPrimary = TryExtractOAuthPairFromFunc(buf, secs, imageBase, va0, va1, primary);
        } else if (!hasUnified && fn.find("codeassistclient.UnifiedOAuthConfig") != std::string_view::npos &&
                   fn.find(".func") == std::string_view::npos) {
            hasUnified = TryExtractOAuthPairFromFunc(buf, secs, imageBase, va0, va1, unified);
        }
        if (hasPrimary && hasUnified)
            break;
    }

    if (hasPrimary)
        g_agyOAuthPairs.push_back(std::move(primary));
    if (hasUnified)
        g_agyOAuthPairs.push_back(std::move(unified));

    // Proximity fallback by known unified client_id if Go function names change in future releases
    if (!hasUnified) {
        static constexpr std::string_view kUnifiedCid =
            "884354919052-36trc1jjb3tguiac32ov6cod268c5blh.apps.googleusercontent.com";
        auto offToRva = [&](uint64_t off, uint64_t& rvaOut) -> bool {
            for (const auto& s : secs) {
                if (off >= s.PointerToRawData && off < static_cast<uint64_t>(s.PointerToRawData) + s.SizeOfRawData) {
                    rvaOut = s.VirtualAddress + (off - s.PointerToRawData);
                    return true;
                }
            }
            return false;
        };
        const IMAGE_SECTION_HEADER* textSec = nullptr;
        for (const auto& s : secs) {
            if (std::memcmp(s.Name, ".text", 5) == 0) {
                textSec = &s;
                break;
            }
        }
        if (textSec && textSec->SizeOfRawData > 7 &&
            static_cast<size_t>(textSec->PointerToRawData) + textSec->SizeOfRawData <= buf.size()) {
            std::string_view whole(reinterpret_cast<const char*>(buf.data()), buf.size());
            std::vector<uint64_t> cidRvas;
            for (size_t pos = 0; (pos = whole.find(kUnifiedCid, pos)) != std::string_view::npos; pos += kUnifiedCid.size()) {
                uint64_t rva = 0;
                if (offToRva(pos, rva))
                    cidRvas.push_back(rva);
            }
            std::vector<std::pair<uint64_t, std::string>> secCands;
            for (size_t pos = 0; (pos = whole.find("GOCSPX-", pos)) != std::string_view::npos; pos += 7) {
                if (pos + 35 <= buf.size()) {
                    bool ok = true;
                    for (size_t k = 7; k < 35; ++k) {
                        const unsigned char ch = buf[pos + k];
                        if (!((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ||
                              ch == '_' || ch == '-')) {
                            ok = false;
                            break;
                        }
                    }
                    uint64_t rva = 0;
                    if (ok && offToRva(pos, rva))
                        secCands.emplace_back(rva, std::string(whole.substr(pos, 35)));
                }
            }
            if (!cidRvas.empty() && !secCands.empty()) {
                std::vector<uint64_t> cidHits;
                std::vector<std::pair<uint64_t, size_t>> secHits;
                const size_t tStart = textSec->PointerToRawData;
                const size_t tEnd = tStart + textSec->SizeOfRawData - 7;
                for (size_t p = tStart; p < tEnd; ++p) {
                    if ((buf[p] == 0x48 || buf[p] == 0x4C) && buf[p + 1] == 0x8D && (buf[p + 2] & 0xC7) == 0x05) {
                        int32_t disp = 0;
                        std::memcpy(&disp, buf.data() + p + 3, 4);
                        const int64_t instrRva = static_cast<int64_t>(textSec->VirtualAddress) + static_cast<int64_t>(p - tStart);
                        const int64_t targetSigned = instrRva + 7 + disp;
                        if (targetSigned < 0)
                            continue;
                        const uint64_t target = static_cast<uint64_t>(targetSigned);
                        if (std::find(cidRvas.begin(), cidRvas.end(), target) != cidRvas.end())
                            cidHits.push_back(static_cast<uint64_t>(instrRva));
                        for (size_t si = 0; si < secCands.size(); ++si) {
                            if (secCands[si].first == target)
                                secHits.emplace_back(static_cast<uint64_t>(instrRva), si);
                        }
                    }
                }
                uint64_t bestDist = 129;
                size_t bestIdx = SIZE_MAX;
                for (uint64_t cr : cidHits) {
                    for (const auto& [sr, idx] : secHits) {
                        const uint64_t d = (cr > sr) ? (cr - sr) : (sr - cr);
                        if (d < bestDist) {
                            bestDist = d;
                            bestIdx = idx;
                        }
                    }
                }
                if (bestIdx != SIZE_MAX) {
                    g_agyOAuthPairs.push_back({std::string(kUnifiedCid), secCands[bestIdx].second});
                }
            }
        }
    }
    return g_agyOAuthPairs;
}

bool RefreshAntigravityTokenInMemory(const std::wstring& refreshToken,
                                     const std::wstring& ua,
                                     bool preferUnified,
                                     std::wstring& outAccessToken,
                                     std::wstring& outRotatedRefreshToken,
                                     int64_t& outNewExpiryEpoch,
                                     std::wstring& outErrCode,
                                     std::wstring& outErrMsg)
{
    outAccessToken.clear();
    outRotatedRefreshToken.clear();
    outNewExpiryEpoch = 0;
    outErrCode.clear();
    outErrMsg.clear();

    std::vector<OAuthClientPair> configs = GetAntigravityOAuthConfigs();
    if (configs.empty()) {
        outErrCode = L"OAUTH_CONFIG_UNAVAILABLE";
        outErrMsg = L"Antigravity OAuth configuration unavailable locally";
        return false;
    }

    if (preferUnified) {
        std::stable_partition(configs.begin(), configs.end(), [](const OAuthClientPair& p) {
            return p.clientId.rfind("884354919052-", 0) == 0;
        });
    }

    const std::string rtEnc = UrlEncodeAscii(NarrowUtf8(refreshToken));
    for (const auto& cfg : configs) {
        const std::string body =
            "client_id=" + UrlEncodeAscii(cfg.clientId) +
            "&client_secret=" + UrlEncodeAscii(cfg.clientSecret) +
            "&refresh_token=" + rtEnc +
            "&grant_type=refresh_token";
        const HttpResult res = HttpRequest(
            L"https://oauth2.googleapis.com/token",
            L"POST",
            L"Content-Type: application/x-www-form-urlencoded\r\nAccept: application/json\r\n",
            body,
            ua);

        if (!res.transportOk) {
            outErrCode = L"NETWORK_ERROR";
            outErrMsg = L"OAuth refresh request failed (error " + std::to_wstring(res.win32Err) + L")";
            return false;
        }
        if (res.statusCode >= 200 && res.statusCode < 300) {
            json::JsonObject obj{nullptr};
            if (!TryParseJsonObj(WidenUtf8(res.body), obj)) {
                outErrCode = L"PARSE_ERROR";
                outErrMsg = L"Invalid OAuth token response";
                return false;
            }
            const std::wstring tok = GetStr(obj, L"access_token");
            if (tok.empty()) {
                outErrCode = L"TOKEN_EXPIRED";
                outErrMsg = L"OAuth response missing access_token";
                return false;
            }
            const int64_t expiresIn = std::clamp<int64_t>(static_cast<int64_t>(GetNum(obj, L"expires_in", 3599.0)), 60, 7200);
            const int64_t expiryEpoch = NowEpochSec() + expiresIn;
            {
                std::lock_guard g(g_agyOAuthMu);
                g_agyTokenCache.refreshToken = refreshToken;
                g_agyTokenCache.accessToken = tok;
                g_agyTokenCache.expiresAtEpoch = expiryEpoch;
            }
            outAccessToken = tok;
            outRotatedRefreshToken = GetStr(obj, L"refresh_token");
            outNewExpiryEpoch = expiryEpoch;
            return true;
        }
        if (res.statusCode == 400 || res.statusCode == 401) {
            if (res.body.find("invalid_client") != std::string::npos ||
                res.body.find("unauthorized_client") != std::string::npos) {
                outErrCode = L"TOKEN_EXPIRED";
                outErrMsg = L"OAuth client rejected refresh (HTTP " + std::to_wstring(res.statusCode) + L")";
                continue;
            }
            outErrCode = (res.body.find("invalid_grant") != std::string::npos) ? L"INVALID_GRANT" : L"TOKEN_EXPIRED";
            outErrMsg = L"Antigravity refresh token expired or revoked (HTTP " + std::to_wstring(res.statusCode) + L")";
            return false;
        }
        outErrCode = L"HTTP_ERROR";
        outErrMsg = L"OAuth refresh endpoint returned HTTP " + std::to_wstring(res.statusCode);
        return false;
    }

    if (outErrCode.empty()) {
        outErrCode = L"TOKEN_EXPIRED";
        outErrMsg = L"Active Antigravity token expired or unavailable";
    }
    return false;
}

std::wstring FormatQuotaGroupsReply(const json::JsonArray& rawGroups, const std::wstring& tier)
{
    json::JsonArray outGroups;
    for (const auto& gv : rawGroups) {
        if (gv.ValueType() != json::JsonValueType::Object)
            continue;
        const auto g = gv.GetObject();
        const std::wstring gName = GetStr(g, L"displayName");
        if (EqualsIgnoreCaseAscii(gName, L"All Models"))
            continue;
        json::JsonObject og;
        og.SetNamedValue(L"displayName", json::JsonValue::CreateStringValue(gName));
        og.SetNamedValue(L"description", json::JsonValue::CreateStringValue(GetStr(g, L"description")));
        json::JsonArray outBuckets;
        if (json::JsonArray buckets{nullptr}; GetArr(g, L"buckets", buckets)) {
            for (const auto& bv : buckets) {
                if (bv.ValueType() != json::JsonValueType::Object)
                    continue;
                const auto b = bv.GetObject();
                double frac = GetNum(b, L"remainingFraction", 0.0);
                if (!std::isfinite(frac))
                    frac = 0.0;
                frac = std::clamp(frac, 0.0, 1.0);
                json::JsonObject ob;
                ob.SetNamedValue(L"bucketId", json::JsonValue::CreateStringValue(GetStr(b, L"bucketId")));
                ob.SetNamedValue(L"displayName", json::JsonValue::CreateStringValue(GetStr(b, L"displayName")));
                ob.SetNamedValue(L"window", json::JsonValue::CreateStringValue(GetStr(b, L"window")));
                ob.SetNamedValue(L"remainingFraction", json::JsonValue::CreateNumberValue(frac));
                ob.SetNamedValue(L"resetTime", json::JsonValue::CreateStringValue(GetStr(b, L"resetTime")));
                outBuckets.Append(ob);
            }
        }
        og.SetNamedValue(L"buckets", outBuckets);
        outGroups.Append(og);
    }

    json::JsonObject out;
    out.SetNamedValue(L"ok", json::JsonValue::CreateBooleanValue(true));
    out.SetNamedValue(L"fetchedAt", json::JsonValue::CreateNumberValue(static_cast<double>(NowEpochSec())));
    out.SetNamedValue(L"tier", json::JsonValue::CreateStringValue(tier.empty() ? L"Google AI Pro" : tier));
    out.SetNamedValue(L"groups", outGroups);
    return std::wstring(out.Stringify());
}

bool TryQueryLocalAntigravityDaemon(const std::wstring& expectedEmail, std::wstring& outQuotaJson)
{
    outQuotaJson.clear();
    const std::wstring profile = UserProfileDir();
    if (profile.empty())
        return false;
    const fs::path daemonDir = fs::path(profile) / L".gemini" / L"antigravity" / L"daemon";
    std::error_code ec;
    if (!fs::is_directory(daemonDir, ec))
        return false;

    struct HubCand {
        fs::file_time_type mtime;
        uint16_t httpPort = 0;
        std::wstring csrfToken;
    };
    std::vector<HubCand> hubs;
    for (const auto& entry : fs::directory_iterator(daemonDir, ec)) {
        if (ec || !entry.is_regular_file())
            continue;
        const std::wstring name = entry.path().filename().wstring();
        if (name.rfind(L"hub_", 0) != 0 || name.size() < 9 || name.substr(name.size() - 5) != L".json")
            continue;
        std::wstring text;
        if (!ReadFileUtf8(entry.path().wstring(), text))
            continue;
        json::JsonObject ho{nullptr};
        if (!TryParseJsonObj(text, ho))
            continue;
        const uint16_t port = static_cast<uint16_t>(GetNum(ho, L"httpPort", 0.0));
        const std::wstring csrf = GetStr(ho, L"csrfToken");
        if (port == 0 || csrf.empty())
            continue;
        hubs.push_back({entry.last_write_time(ec), port, csrf});
    }
    std::sort(hubs.begin(), hubs.end(), [](const HubCand& a, const HubCand& b) { return a.mtime > b.mtime; });

    for (const auto& hub : hubs) {
        const HttpResult stHttp = HttpRequestLocalDaemon(
            hub.httpPort, L"/exa.language_server_pb.LanguageServerService/GetUserStatus", hub.csrfToken, "{}");
        if (!stHttp.transportOk || stHttp.statusCode < 200 || stHttp.statusCode >= 300)
            continue;
        json::JsonObject stObj{nullptr};
        json::JsonObject userStatus{nullptr};
        if (!TryParseJsonObj(WidenUtf8(stHttp.body), stObj) || !GetObj(stObj, L"userStatus", userStatus))
            continue;
        const std::wstring actualEmail = GetStr(userStatus, L"email");
        if (!expectedEmail.empty() && !actualEmail.empty() && !EqualsIgnoreCaseAscii(expectedEmail, actualEmail))
            continue;

        std::wstring tier = L"Google AI Pro";
        if (json::JsonObject ut{nullptr}; GetObj(userStatus, L"userTier", ut)) {
            const std::wstring tn = GetStr(ut, L"name");
            if (!tn.empty())
                tier = tn;
        }

        const HttpResult qHttp = HttpRequestLocalDaemon(
            hub.httpPort, L"/exa.language_server_pb.LanguageServerService/RetrieveUserQuotaSummary",
            hub.csrfToken, "{}");
        if (qHttp.transportOk && qHttp.statusCode >= 200 && qHttp.statusCode < 300) {
            json::JsonObject qObj{nullptr};
            if (TryParseJsonObj(WidenUtf8(qHttp.body), qObj)) {
                json::JsonObject inner{nullptr};
                json::JsonArray groups{nullptr};
                if ((GetObj(qObj, L"response", inner) && GetArr(inner, L"groups", groups)) ||
                    GetArr(qObj, L"groups", groups)) {
                    outQuotaJson = FormatQuotaGroupsReply(groups, tier);
                    return true;
                }
            }
        }
    }
    return false;
}

} // namespace

std::wstring QueryAntigravityQuotaSafe()
{
    if (!IsProcessRunning(L"Antigravity.exe"))
        return ErrorReply(L"ANTIGRAVITY_NOT_RUNNING", L"Antigravity is not running");

    std::string rawCred;
    const bool hasActiveCred =
        ReadCredentialBytes(L"gemini:antigravity-unified", rawCred) ||
        ReadCredentialBytes(L"LegacyGeneric:target=gemini:antigravity-unified", rawCred) ||
        ReadCredentialBytes(L"gemini:antigravity", rawCred) ||
        ReadCredentialBytes(L"LegacyGeneric:target=gemini:antigravity", rawCred);

    json::JsonObject root{nullptr};
    std::wstring expectedEmail;
    if (hasActiveCred && TryParseJsonObj(WidenUtf8(rawCred), root))
        expectedEmail = GetStr(root, L"id_token_email");

    std::wstring daemonQuotaJson;
    if (TryQueryLocalAntigravityDaemon(expectedEmail, daemonQuotaJson))
        return daemonQuotaJson;

    if (!hasActiveCred)
        return ErrorReply(L"CREDENTIAL_UNAVAILABLE", L"Active Antigravity credential unavailable");
    if (!root)
        return ErrorReply(L"TOKEN_EXPIRED", L"Active Antigravity token unavailable");

    const bool isUnified = GetBool(root, L"unified", false);
    json::JsonObject tokenObj = root;
    if (json::JsonObject nested{nullptr}; GetObj(root, L"token", nested))
        tokenObj = nested;

    std::wstring accessToken = GetStr(tokenObj, L"access_token");
    const std::wstring refreshToken = GetStr(tokenObj, L"refresh_token");
    const std::wstring ver = ReadAntigravityVersion();
    const std::wstring ua = L"antigravity/hub/" + ver + L" (os_type=windows; arch=amd64)";

    int64_t expiryEpoch = 0;
    const int64_t nowSec = NowEpochSec();
    bool tokenValid = !accessToken.empty() && ParseExpiryEpoch(tokenObj, expiryEpoch) && expiryEpoch >= nowSec + 60;
    bool usedFreshRefresh = false;

    if (!tokenValid && !refreshToken.empty()) {
        std::wstring cachedAccess;
        {
            std::lock_guard g(g_agyOAuthMu);
            if (g_agyTokenCache.refreshToken == refreshToken &&
                !g_agyTokenCache.accessToken.empty() &&
                g_agyTokenCache.expiresAtEpoch >= nowSec + 60) {
                cachedAccess = g_agyTokenCache.accessToken;
            }
        }
        if (!cachedAccess.empty()) {
            accessToken = std::move(cachedAccess);
            tokenValid = true;
        } else {
            std::wstring rotatedRt, errCode, errMsg;
            int64_t unusedExp = 0;
            if (!RefreshAntigravityTokenInMemory(refreshToken, ua, isUnified, accessToken, rotatedRt, unusedExp, errCode, errMsg))
                return ErrorReply(errCode.c_str(), errMsg);
            tokenValid = true;
            usedFreshRefresh = true;
        }
    }

    if (!tokenValid || accessToken.empty())
        return ErrorReply(L"TOKEN_EXPIRED", L"Active Antigravity token expired or unavailable");

    auto callQuota = [&](const std::wstring& tok) {
        const std::wstring headers = L"Authorization: Bearer " + tok + L"\r\nContent-Type: application/json\r\n";
        return HttpRequest(
            L"https://daily-cloudcode-pa.googleapis.com/v1internal:retrieveUserQuotaSummary",
            L"POST", headers, "{}", ua);
    };

    HttpResult http = callQuota(accessToken);
    if (http.transportOk && http.statusCode == 401 && !usedFreshRefresh && !refreshToken.empty()) {
        {
            std::lock_guard g(g_agyOAuthMu);
            if (g_agyTokenCache.refreshToken == refreshToken)
                g_agyTokenCache = {};
        }
        std::wstring rotatedRt, errCode, errMsg;
        int64_t unusedExp = 0;
        if (!RefreshAntigravityTokenInMemory(refreshToken, ua, isUnified, accessToken, rotatedRt, unusedExp, errCode, errMsg))
            return ErrorReply(errCode.c_str(), errMsg);
        http = callQuota(accessToken);
    }

    if (!http.transportOk)
        return ErrorReply(L"NETWORK_ERROR", L"Failed to query Antigravity quota (error " + std::to_wstring(http.win32Err) + L")");
    if (http.statusCode == 401)
        return ErrorReply(L"TOKEN_EXPIRED", L"Antigravity token rejected (HTTP 401)");
    if (http.statusCode < 200 || http.statusCode >= 300)
        return ErrorReply(L"HTTP_ERROR", L"Antigravity quota endpoint returned HTTP " + std::to_wstring(http.statusCode));

    json::JsonObject api{nullptr};
    if (!TryParseJsonObj(WidenUtf8(http.body), api))
        return ErrorReply(L"PARSE_ERROR", L"Invalid Antigravity quota response");

    json::JsonArray groups{nullptr};
    if (!GetArr(api, L"groups", groups))
        groups = json::JsonArray();
    return FormatQuotaGroupsReply(groups, L"Google AI Pro");
}

int RunAntigravityKeepalivePass(void* stopEventHandle, std::set<std::string>& backoffIds)
{
    const std::wstring local = LocalAppDataDir();
    if (local.empty())
        return 0;
    const fs::path profilesRoot = fs::path(local) / L"AntigravitySwitcher" / L"profiles";
    std::error_code ec;
    if (!fs::is_directory(profilesRoot, ec))
        return 0;

    std::wstring activeEmail;
    {
        std::string rawActive;
        if (ReadCredentialBytes(L"gemini:antigravity-unified", rawActive) ||
            ReadCredentialBytes(L"LegacyGeneric:target=gemini:antigravity-unified", rawActive)) {
            json::JsonObject ao{nullptr};
            if (TryParseJsonObj(WidenUtf8(rawActive), ao))
                activeEmail = GetStr(ao, L"id_token_email");
        }
    }
    const bool agyRunning = IsProcessRunning(L"Antigravity.exe");
    const std::wstring ver = ReadAntigravityVersion();
    const std::wstring ua = L"antigravity/hub/" + ver + L" (os_type=windows; arch=amd64)";
    const int64_t nowSec = NowEpochSec();
    constexpr int64_t kKeepaliveIntervalSec = 7LL * 86400LL;

    struct DueProfile {
        int64_t refEpoch = 0;
        std::string idUtf8;
        fs::path dir;
        json::JsonObject meta;
        json::JsonObject cred;
        std::wstring refreshToken;
        bool isActive = false;
    };
    std::vector<DueProfile> due;

    for (const auto& entry : fs::directory_iterator(profilesRoot, ec)) {
        if (ec || !entry.is_directory())
            continue;
        const std::string pidUtf8 = NarrowUtf8(entry.path().filename().wstring());
        if (pidUtf8.empty() || backoffIds.count(pidUtf8) > 0)
            continue;

        std::wstring metaText;
        json::JsonObject metaObj{nullptr};
        const fs::path metaPath = entry.path() / L"metadata.json";
        if (!ReadFileUtf8(metaPath.wstring(), metaText) || !TryParseJsonObj(metaText, metaObj))
            continue;

        std::vector<uint8_t> encBytes;
        std::string plainCred;
        json::JsonObject credObj{nullptr};
        const fs::path credPath = entry.path() / L"credentials.enc";
        if (!ReadWholeBinaryFile(credPath.wstring(), encBytes) || !DpapiUnprotectBytes(encBytes, plainCred) ||
            !TryParseJsonObj(WidenUtf8(plainCred), credObj))
            continue;
        if (!GetBool(credObj, L"unified", false))
            continue;

        json::JsonObject tokObj{nullptr};
        if (!GetObj(credObj, L"token", tokObj))
            continue;
        const std::wstring rt = GetStr(tokObj, L"refresh_token");
        if (rt.empty())
            continue;

        const std::wstring email = GetStr(metaObj, L"accountEmail", GetStr(credObj, L"id_token_email"));
        const bool isActive = !activeEmail.empty() && EqualsIgnoreCaseAscii(email, activeEmail);
        if (agyRunning && isActive)
            continue;

        int64_t bestTs = 0;
        for (const wchar_t* key : {L"lastKeepaliveAt", L"lastActivatedAt", L"createdAt"}) {
            int64_t t = 0;
            const std::wstring s = GetStr(metaObj, key);
            if (!s.empty() && ParseIso8601Utc(s, t) && t > bestTs)
                bestTs = t;
        }
        {
            int64_t exp = 0;
            const std::wstring s = GetStr(metaObj, L"tokenExpiry");
            if (!s.empty() && ParseIso8601Utc(s, exp) && (exp - 3600) > bestTs)
                bestTs = exp - 3600;
        }
        if (bestTs <= 0 || (nowSec - bestTs) < kKeepaliveIntervalSec)
            continue;

        due.push_back({bestTs, pidUtf8, entry.path(), metaObj, credObj, rt, isActive});
    }

    std::sort(due.begin(), due.end(), [](const DueProfile& a, const DueProfile& b) { return a.refEpoch < b.refEpoch; });

    int refreshedCount = 0;
    for (size_t i = 0; i < due.size(); ++i) {
        if (stopEventHandle && WaitForSingleObject(static_cast<HANDLE>(stopEventHandle), 0) == WAIT_OBJECT_0)
            break;

        auto& item = due[i];
        std::wstring newAccess, rotatedRt, errCode, errMsg;
        int64_t newExpiryEpoch = 0;
        if (RefreshAntigravityTokenInMemory(item.refreshToken, ua, true, newAccess, rotatedRt, newExpiryEpoch, errCode, errMsg)) {
            const std::wstring newExpIso = EpochToRfc3339Utc(newExpiryEpoch);
            const std::wstring nowIso = EpochToRfc3339Utc(NowEpochSec());

            json::JsonObject tokObj{nullptr};
            if (GetObj(item.cred, L"token", tokObj)) {
                tokObj.SetNamedValue(L"access_token", json::JsonValue::CreateStringValue(newAccess));
                tokObj.SetNamedValue(L"expiry", json::JsonValue::CreateStringValue(newExpIso));
                if (!rotatedRt.empty())
                    tokObj.SetNamedValue(L"refresh_token", json::JsonValue::CreateStringValue(rotatedRt));
                item.cred.SetNamedValue(L"token", tokObj);

                const std::string updatedCredUtf8 = NarrowUtf8(std::wstring(item.cred.Stringify()));
                std::vector<uint8_t> protectedBytes;
                if (DpapiProtectBytes(updatedCredUtf8, protectedBytes)) {
                    AtomicWriteFileBytes((item.dir / L"credentials.enc").wstring(), protectedBytes.data(), protectedBytes.size());
                    item.meta.SetNamedValue(L"tokenExpiry", json::JsonValue::CreateStringValue(newExpIso));
                    item.meta.SetNamedValue(L"lastKeepaliveAt", json::JsonValue::CreateStringValue(nowIso));
                    const std::string updatedMetaUtf8 = NarrowUtf8(std::wstring(item.meta.Stringify()));
                    AtomicWriteFileBytes((item.dir / L"metadata.json").wstring(), updatedMetaUtf8.data(), updatedMetaUtf8.size());

                    if (item.isActive && !IsProcessRunning(L"Antigravity.exe")) {
                        const wchar_t* target = CredentialTargetExists(L"LegacyGeneric:target=gemini:antigravity-unified") &&
                                                !CredentialTargetExists(L"gemini:antigravity-unified")
                                                    ? L"LegacyGeneric:target=gemini:antigravity-unified"
                                                    : L"gemini:antigravity-unified";
                        WriteCredentialBytes(target, L"antigravity-unified", updatedCredUtf8);
                    }
                    ++refreshedCount;
                    Log(L"ai-usage: 7-day keepalive refreshed token for profile.");
                }
            }
        } else {
            if (errCode == L"INVALID_GRANT")
                backoffIds.insert(item.idUtf8);
            Log(L"ai-usage: 7-day keepalive skipped/failed: %s", errMsg.c_str());
        }

        if (i + 1 < due.size() && stopEventHandle) {
            if (WaitForSingleObject(static_cast<HANDLE>(stopEventHandle), 8000) == WAIT_OBJECT_0)
                break;
        }
    }
    return refreshedCount;
}

std::wstring QueryCodexQuota()
{
    const std::wstring profile = UserProfileDir();
    if (profile.empty())
        return ErrorReply(L"CODEX_AUTH_MISSING", L"Codex auth file not found");

    std::wstring text;
    if (!ReadFileUtf8(profile + L"\\.codex\\auth.json", text))
        return ErrorReply(L"CODEX_AUTH_MISSING", L"Codex auth file not found");

    json::JsonObject auth{nullptr};
    json::JsonObject tokens{nullptr};
    if (!TryParseJsonObj(text, auth) || !GetObj(auth, L"tokens", tokens))
        return ErrorReply(L"CODEX_AUTH_MISSING", L"Codex auth tokens missing");

    const std::wstring accessToken = GetStr(tokens, L"access_token");
    const std::wstring accountId = GetStr(tokens, L"account_id");
    if (accessToken.empty())
        return ErrorReply(L"CODEX_AUTH_MISSING", L"Codex access token empty");

    std::wstring headers = L"Authorization: Bearer " + accessToken + L"\r\nAccept: application/json\r\n";
    if (!accountId.empty())
        headers += L"ChatGPT-Account-Id: " + accountId + L"\r\n";

    const HttpResult http = HttpRequest(L"https://chatgpt.com/backend-api/wham/usage", L"GET", headers, "", L"codex-cli");
    if (!http.transportOk)
        return ErrorReply(L"NETWORK_ERROR", L"Codex quota request failed (error " + std::to_wstring(http.win32Err) + L")");
    if (http.statusCode == 401)
        return ErrorReply(L"TOKEN_EXPIRED", L"Codex token expired or unauthorized (HTTP 401)");
    if (http.statusCode < 200 || http.statusCode >= 300)
        return ErrorReply(L"HTTP_ERROR", L"Codex quota endpoint returned HTTP " + std::to_wstring(http.statusCode));

    json::JsonObject api{nullptr};
    if (!TryParseJsonObj(WidenUtf8(http.body), api))
        return ErrorReply(L"PARSE_ERROR", L"Invalid Codex quota response");

    json::JsonArray windows;
    auto pushWindow = [&](const std::wstring& title, const json::JsonObject& w) {
        const double usedPct = std::clamp(GetNum(w, L"used_percent", 0.0), 0.0, 100.0);
        const double remainPct = std::clamp(100.0 - usedPct, 0.0, 100.0);
        const double winSecs = GetNum(w, L"limit_window_seconds", 0.0);
        const double resetAfter = GetNum(w, L"reset_after_seconds", 0.0);
        const double resetAt = GetNum(w, L"reset_at", 0.0);
        json::JsonObject item;
        item.SetNamedValue(L"title", json::JsonValue::CreateStringValue(title));
        item.SetNamedValue(L"usedPercent", json::JsonValue::CreateNumberValue(usedPct));
        item.SetNamedValue(L"remainingPercent", json::JsonValue::CreateNumberValue(remainPct));
        item.SetNamedValue(L"windowSeconds", json::JsonValue::CreateNumberValue(winSecs));
        item.SetNamedValue(L"resetAfterSeconds", json::JsonValue::CreateNumberValue(resetAfter));
        item.SetNamedValue(L"resetAt", json::JsonValue::CreateNumberValue(resetAt));
        windows.Append(item);
    };

    auto formatWindowLabel = [](double sec, const wchar_t* fallback) -> std::wstring {
        if (sec >= 518400.0)
            return L"Weekly";
        if (sec >= 80000.0) {
            const long long days = std::llround(sec / 86400.0);
            return days <= 1 ? L"Daily" : std::to_wstring(days) + L"-day";
        }
        if (sec >= 3600.0) {
            const long long hrs = std::llround(sec / 3600.0);
            return std::to_wstring(hrs) + L"-hour";
        }
        return fallback;
    };

    if (json::JsonObject rl{nullptr}; GetObj(api, L"rate_limit", rl)) {
        if (json::JsonObject pw{nullptr}; GetObj(rl, L"primary_window", pw)) {
            const double sec = GetNum(pw, L"limit_window_seconds", 0.0);
            pushWindow(formatWindowLabel(sec, L"5-hour"), pw);
        }
        if (json::JsonObject sw{nullptr}; GetObj(rl, L"secondary_window", sw)) {
            const double sec = GetNum(sw, L"limit_window_seconds", 0.0);
            pushWindow(formatWindowLabel(sec, L"Weekly"), sw);
        }
    }
    if (json::JsonArray extra{nullptr}; GetArr(api, L"additional_rate_limits", extra)) {
        for (const auto& ev : extra) {
            if (ev.ValueType() != json::JsonValueType::Object)
                continue;
            const auto eo = ev.GetObject();
            const std::wstring title = GetStr(eo, L"title", GetStr(eo, L"id", L"Additional"));
            if (json::JsonObject pw{nullptr}; GetObj(eo, L"primary_window", pw))
                pushWindow(title, pw);
        }
    }

    json::JsonObject out;
    out.SetNamedValue(L"ok", json::JsonValue::CreateBooleanValue(true));
    out.SetNamedValue(L"fetchedAt", json::JsonValue::CreateNumberValue(static_cast<double>(NowEpochSec())));
    out.SetNamedValue(L"planType", json::JsonValue::CreateStringValue(GetStr(api, L"plan_type")));
    if (json::JsonObject rl{nullptr}; GetObj(api, L"rate_limit", rl)) {
        out.SetNamedValue(L"allowed", json::JsonValue::CreateBooleanValue(GetBool(rl, L"allowed", true)));
        out.SetNamedValue(L"limitReached", json::JsonValue::CreateBooleanValue(GetBool(rl, L"limit_reached", false)));
    }
    out.SetNamedValue(L"windows", windows);
    return std::wstring(out.Stringify());
}

std::wstring QueryCopilotQuota()
{
    const std::wstring profile = UserProfileDir();
    if (profile.empty())
        return ErrorReply(L"COPILOT_AUTH_MISSING", L"Copilot auth not found");

    std::wstring text;
    if (!ReadFileUtf8(profile + L"\\.cc-switch\\copilot_auth.json", text))
        return ErrorReply(L"COPILOT_AUTH_MISSING", L"Copilot auth not found");

    json::JsonObject root{nullptr};
    json::JsonObject accounts{nullptr};
    if (!TryParseJsonObj(text, root) || !GetObj(root, L"accounts", accounts))
        return ErrorReply(L"COPILOT_AUTH_MISSING", L"Copilot auth accounts missing");

    const std::wstring defId = GetStr(root, L"default_account_id");
    json::JsonObject acc{nullptr};
    if (!defId.empty())
        GetObj(accounts, defId.c_str(), acc);
    if (!acc) {
        for (const auto& kv : accounts) {
            if (kv.Value().ValueType() == json::JsonValueType::Object) {
                acc = kv.Value().GetObject();
                break;
            }
        }
    }
    const std::wstring token = acc ? GetStr(acc, L"github_token") : L"";
    if (token.empty())
        return ErrorReply(L"COPILOT_AUTH_MISSING", L"Copilot GitHub token missing");

    const std::wstring headers =
        L"Authorization: token " + token +
        L"\r\nAccept: application/json\r\nEditor-Version: vscode/1.99.0\r\nCopilot-Integration-Id: vscode-chat\r\n";

    const HttpResult http = HttpRequest(L"https://api.github.com/copilot_internal/user", L"GET", headers, "", L"GitHubCopilotChat/0.26.0");
    if (!http.transportOk)
        return ErrorReply(L"NETWORK_ERROR", L"Copilot quota request failed (error " + std::to_wstring(http.win32Err) + L")");
    if (http.statusCode == 401)
        return ErrorReply(L"TOKEN_EXPIRED", L"Copilot token unauthorized (HTTP 401)");
    if (http.statusCode < 200 || http.statusCode >= 300)
        return ErrorReply(L"HTTP_ERROR", L"Copilot quota endpoint returned HTTP " + std::to_wstring(http.statusCode));

    json::JsonObject api{nullptr};
    if (!TryParseJsonObj(WidenUtf8(http.body), api))
        return ErrorReply(L"PARSE_ERROR", L"Invalid Copilot quota response");

    json::JsonArray outSnaps;
    if (json::JsonObject snaps{nullptr}; GetObj(api, L"quota_snapshots", snaps)) {
        for (const auto& kv : snaps) {
            if (kv.Value().ValueType() != json::JsonValueType::Object)
                continue;
            const auto so = kv.Value().GetObject();
            json::JsonObject item;
            item.SetNamedValue(L"name", json::JsonValue::CreateStringValue(kv.Key()));
            item.SetNamedValue(L"entitlement", json::JsonValue::CreateNumberValue(GetNum(so, L"entitlement", 0.0)));
            item.SetNamedValue(L"remaining", json::JsonValue::CreateNumberValue(GetNum(so, L"remaining", 0.0)));
            item.SetNamedValue(L"percentRemaining", json::JsonValue::CreateNumberValue(std::clamp(GetNum(so, L"percent_remaining", 0.0), 0.0, 100.0)));
            item.SetNamedValue(L"unlimited", json::JsonValue::CreateBooleanValue(GetBool(so, L"unlimited", false)));
            outSnaps.Append(item);
        }
    }

    json::JsonObject out;
    out.SetNamedValue(L"ok", json::JsonValue::CreateBooleanValue(true));
    out.SetNamedValue(L"fetchedAt", json::JsonValue::CreateNumberValue(static_cast<double>(NowEpochSec())));
    out.SetNamedValue(L"plan", json::JsonValue::CreateStringValue(GetStr(api, L"copilot_plan")));
    out.SetNamedValue(L"resetDate", json::JsonValue::CreateStringValue(GetStr(api, L"quota_reset_date_utc")));
    out.SetNamedValue(L"snapshots", outSnaps);
    return std::wstring(out.Stringify());
}

std::wstring QueryProviderBalance(const std::wstring& templateName, const std::wstring& settingsConfigJson,
                                  const std::wstring& customUrl, const std::wstring& customJsonPath,
                                  const std::wstring& currency, double divisor)
{
    if (templateName.empty() || templateName == L"none")
        return ErrorReply(L"NO_TEMPLATE", L"No balance query template configured");

    json::JsonObject cfg{nullptr};
    TryParseJsonObj(settingsConfigJson, cfg);

    std::wstring apiKey;
    std::wstring baseUrl;
    if (cfg) {
        if (json::JsonObject env{nullptr}; GetObj(cfg, L"env", env)) {
            apiKey = GetStr(env, L"ANTHROPIC_AUTH_TOKEN");
            if (apiKey.empty()) apiKey = GetStr(env, L"ANTHROPIC_API_KEY");
            if (apiKey.empty()) apiKey = GetStr(env, L"OPENAI_API_KEY");
            baseUrl = GetStr(env, L"ANTHROPIC_BASE_URL");
            if (baseUrl.empty()) baseUrl = GetStr(env, L"OPENAI_BASE_URL");
        }
        if (apiKey.empty()) {
            if (json::JsonObject auth{nullptr}; GetObj(cfg, L"auth", auth))
                apiKey = GetStr(auth, L"OPENAI_API_KEY");
        }
    }
    if (apiKey.empty())
        return ErrorReply(L"API_KEY_MISSING", L"Provider API key not found");

    const std::wstring headers = L"Authorization: Bearer " + apiKey + L"\r\nAccept: application/json\r\n";

    if (templateName == L"deepseek") {
        const HttpResult http = HttpRequest(L"https://api.deepseek.com/user/balance", L"GET", headers, "", L"Atrium/1.0");
        if (!http.transportOk)
            return ErrorReply(L"NETWORK_ERROR", L"DeepSeek balance request failed (error " + std::to_wstring(http.win32Err) + L")");
        if (http.statusCode < 200 || http.statusCode >= 300)
            return ErrorReply(L"HTTP_ERROR", L"DeepSeek returned HTTP " + std::to_wstring(http.statusCode));

        json::JsonObject api{nullptr};
        if (!TryParseJsonObj(WidenUtf8(http.body), api))
            return ErrorReply(L"PARSE_ERROR", L"Invalid DeepSeek balance response");
        json::JsonArray infos{nullptr};
        if (!GetArr(api, L"balance_infos", infos) || infos.Size() == 0)
            return ErrorReply(L"PARSE_ERROR", L"Missing balance_infos in DeepSeek response");
        const auto b0 = infos.GetAt(0).GetObject();
        const double bal = GetNum(b0, L"total_balance", 0.0);
        const std::wstring cur = GetStr(b0, L"currency", L"CNY");

        json::JsonObject out;
        out.SetNamedValue(L"ok", json::JsonValue::CreateBooleanValue(true));
        out.SetNamedValue(L"fetchedAt", json::JsonValue::CreateNumberValue(static_cast<double>(NowEpochSec())));
        out.SetNamedValue(L"balance", json::JsonValue::CreateNumberValue(bal));
        out.SetNamedValue(L"currency", json::JsonValue::CreateStringValue(cur));
        out.SetNamedValue(L"rawText", json::JsonValue::CreateStringValue(FormatNumberClean(bal) + L" " + cur));
        return std::wstring(out.Stringify());
    }

    if (templateName == L"newapi") {
        const std::wstring origin = OriginFromUrl(!customUrl.empty() ? customUrl : baseUrl);
        if (origin.empty())
            return ErrorReply(L"BAD_URL", L"Base URL is missing or invalid");

        const HttpResult subHttp = HttpRequest(origin + L"/v1/dashboard/billing/subscription", L"GET", headers, "", L"Atrium/1.0");
        if (!subHttp.transportOk)
            return ErrorReply(L"NETWORK_ERROR", L"Balance subscription request failed (error " + std::to_wstring(subHttp.win32Err) + L")");
        if (subHttp.statusCode < 200 || subHttp.statusCode >= 300)
            return ErrorReply(L"HTTP_ERROR", L"Subscription endpoint returned HTTP " + std::to_wstring(subHttp.statusCode));

        json::JsonObject subObj{nullptr};
        if (!TryParseJsonObj(WidenUtf8(subHttp.body), subObj))
            return ErrorReply(L"PARSE_ERROR", L"Invalid subscription JSON");
        const double hardLimit = GetNum(subObj, L"hard_limit_usd", 0.0);

        double usedUsd = 0.0;
        const HttpResult useHttp = HttpRequest(
            origin + L"/v1/dashboard/billing/usage?start_date=2020-01-01&end_date=2099-12-31", L"GET", headers, "", L"Atrium/1.0");
        if (useHttp.transportOk && useHttp.statusCode >= 200 && useHttp.statusCode < 300) {
            json::JsonObject useObj{nullptr};
            if (TryParseJsonObj(WidenUtf8(useHttp.body), useObj))
                usedUsd = GetNum(useObj, L"total_usage", 0.0) / 100.0;
        }
        const double rem = std::max(0.0, hardLimit - usedUsd);
        const std::wstring cur = currency.empty() ? L"USD" : currency;

        json::JsonObject out;
        out.SetNamedValue(L"ok", json::JsonValue::CreateBooleanValue(true));
        out.SetNamedValue(L"fetchedAt", json::JsonValue::CreateNumberValue(static_cast<double>(NowEpochSec())));
        out.SetNamedValue(L"balance", json::JsonValue::CreateNumberValue(rem));
        out.SetNamedValue(L"currency", json::JsonValue::CreateStringValue(cur));
        out.SetNamedValue(L"rawText", json::JsonValue::CreateStringValue(FormatNumberClean(rem) + L" " + cur));
        return std::wstring(out.Stringify());
    }

    if (templateName == L"custom") {
        if (customUrl.empty() || customJsonPath.empty())
            return ErrorReply(L"BAD_CONFIG", L"Custom balance URL and JSON path are required");
        const HttpResult http = HttpRequest(customUrl, L"GET", headers, "", L"Atrium/1.0");
        if (!http.transportOk)
            return ErrorReply(L"NETWORK_ERROR", L"Custom balance request failed (error " + std::to_wstring(http.win32Err) + L")");
        if (http.statusCode < 200 || http.statusCode >= 300)
            return ErrorReply(L"HTTP_ERROR", L"Custom balance endpoint returned HTTP " + std::to_wstring(http.statusCode));

        json::JsonValue rootVal{nullptr};
        if (!json::JsonValue::TryParse(WidenUtf8(http.body), rootVal) || !rootVal)
            return ErrorReply(L"PARSE_ERROR", L"Invalid custom JSON response");

        double rawNum = 0.0;
        std::wstring rawStr;
        if (!ResolveJsonPathValue(rootVal, customJsonPath, rawNum, rawStr))
            return ErrorReply(L"PATH_NOT_FOUND", L"JSON path not found: " + customJsonPath);

        const double scale = divisor > 0.0 ? divisor : 1.0;
        const double bal = rawNum / scale;
        const std::wstring cur = currency.empty() ? L"USD" : currency;

        json::JsonObject out;
        out.SetNamedValue(L"ok", json::JsonValue::CreateBooleanValue(true));
        out.SetNamedValue(L"fetchedAt", json::JsonValue::CreateNumberValue(static_cast<double>(NowEpochSec())));
        out.SetNamedValue(L"balance", json::JsonValue::CreateNumberValue(bal));
        out.SetNamedValue(L"currency", json::JsonValue::CreateStringValue(cur));
        out.SetNamedValue(L"rawText", json::JsonValue::CreateStringValue(FormatNumberClean(bal) + L" " + cur));
        return std::wstring(out.Stringify());
    }

    return ErrorReply(L"UNKNOWN_TEMPLATE", L"Unsupported balance template");
}

} // namespace atrium
