#include "shell/ai_usage_monitor.h"

#include "localization.h"
#include "log.h"
#include "settings.h"
#include "shell/ai_quota_client.h"

#include <shlobj.h>
#include <winhttp.h>
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winsqlite/winsqlite3.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <set>
#include <sstream>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace json = winrt::Windows::Data::Json;
namespace fs = std::filesystem;

namespace atrium {

namespace {

std::wstring Widen(const std::string& s)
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

std::string Narrow(const std::wstring& w)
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

std::string ToLowerAscii(std::string s)
{
    for (char& ch : s)
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return s;
}

bool EndsWith(const std::string& s, const char* suffix)
{
    const size_t sl = std::strlen(suffix);
    return s.size() >= sl && s.compare(s.size() - sl, sl, suffix) == 0;
}

bool EndsWithW(const std::wstring& s, const wchar_t* suffix)
{
    const size_t sl = std::wcslen(suffix);
    return s.size() >= sl && s.compare(s.size() - sl, sl, suffix) == 0;
}

int64_t NowEpochSec()
{
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

std::wstring KnownProfileDir()
{
    PWSTR raw = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_Profile, 0, nullptr, &raw)) || !raw)
        return {};
    std::wstring out(raw);
    CoTaskMemFree(raw);
    return out;
}

std::wstring KnownRoamingAppDataDir()
{
    PWSTR raw = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &raw)) || !raw)
        return {};
    std::wstring out(raw);
    CoTaskMemFree(raw);
    return out;
}

std::wstring CursorStateDbPath()
{
    const std::wstring appData = KnownRoamingAppDataDir();
    if (appData.empty())
        return {};
    return appData + L"\\Cursor\\User\\globalStorage\\state.vscdb";
}

std::string Fnv1a64Hex(const std::string& input)
{
    uint64_t h = 14695981039346656037ULL;
    for (unsigned char c : input) {
        h ^= static_cast<uint64_t>(c);
        h *= 1099511628211ULL;
    }
    char buf[32] = {};
    snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(h));
    return buf;
}

std::string TrimAscii(std::string s)
{
    auto isWs = [](unsigned char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
    size_t start = 0;
    while (start < s.size() && isWs(static_cast<unsigned char>(s[start])))
        ++start;
    size_t end = s.size();
    while (end > start && isWs(static_cast<unsigned char>(s[end - 1])))
        --end;
    return s.substr(start, end - start);
}

int64_t ParseCursorTimestamp(const std::string& raw)
{
    std::string s = TrimAscii(raw);
    if (s.size() >= 2 && s.front() == '"' && s.back() == '"')
        s = TrimAscii(s.substr(1, s.size() - 2));
    if (s.empty())
        return 0;

    bool allNum = true;
    int dots = 0;
    for (char c : s) {
        if (c == '.') {
            ++dots;
            if (dots > 1) {
                allNum = false;
                break;
            }
        } else if (!std::isdigit(static_cast<unsigned char>(c))) {
            allNum = false;
            break;
        }
    }
    if (allNum) {
        char* end = nullptr;
        const double num = std::strtod(s.c_str(), &end);
        if (end != s.c_str() && std::isfinite(num) && num > 1'000'000'000.0) {
            return (num > 10'000'000'000.0) ? static_cast<int64_t>(num / 1000.0) : static_cast<int64_t>(num);
        }
    }

    int y = 0, mo = 0, d = 0, h = 0, mi = 0, sec = 0;
    char sep = 0;
    if (sscanf_s(s.c_str(), "%d-%d-%d%c%d:%d:%d", &y, &mo, &d, &sep, 1U, &h, &mi, &sec) >= 7 ||
        sscanf_s(s.c_str(), "%d/%d/%d%c%d:%d:%d", &mo, &d, &y, &sep, 1U, &h, &mi, &sec) >= 7) {
        if (mo >= 1 && mo <= 12 && d >= 1 && d <= 31 && y >= 1970) {
            std::tm tm{};
            tm.tm_year = y - 1900;
            tm.tm_mon = mo - 1;
            tm.tm_mday = d;
            tm.tm_hour = std::clamp(h, 0, 23);
            tm.tm_min = std::clamp(mi, 0, 59);
            tm.tm_sec = std::clamp(sec, 0, 59);
            const __time64_t t = _mkgmtime64(&tm);
            if (t < 0)
                return 0;
            int64_t epoch = static_cast<int64_t>(t);
            const size_t tPos = s.find_first_of("T ");
            if (tPos != std::string::npos) {
                const size_t tzPos = s.find_last_of("+-Z");
                if (tzPos != std::string::npos && tzPos > tPos + 5 && (s[tzPos] == '+' || s[tzPos] == '-')) {
                    int oh = 0, om = 0;
                    if (sscanf_s(s.c_str() + tzPos + 1, "%2d:%2d", &oh, &om) >= 1 ||
                        sscanf_s(s.c_str() + tzPos + 1, "%2d%2d", &oh, &om) >= 1) {
                        const int64_t offSec = static_cast<int64_t>(oh) * 3600LL + static_cast<int64_t>(om) * 60LL;
                        epoch += (s[tzPos] == '+') ? -offSec : offSec;
                    }
                }
            }
            return epoch;
        }
    }

    int y2 = 0, m2 = 0, d2 = 0;
    if (sscanf_s(s.c_str(), "%d-%d-%d", &y2, &m2, &d2) == 3 ||
        sscanf_s(s.c_str(), "%d/%d/%d", &y2, &m2, &d2) == 3) {
        if (y2 >= 1970 && m2 >= 1 && m2 <= 12 && d2 >= 1 && d2 <= 31) {
            std::tm tm{};
            tm.tm_year = y2 - 1900;
            tm.tm_mon = m2 - 1;
            tm.tm_mday = d2;
            tm.tm_hour = 0;
            tm.tm_min = 0;
            tm.tm_sec = 1;
            tm.tm_isdst = -1;
            __time64_t t = _mktime64(&tm);
            if (t < 0)
                t = _mkgmtime64(&tm);
            if (t >= 0)
                return static_cast<int64_t>(t);
        }
    }
    return 0;
}

int64_t ParseCsvInt64(const std::string& raw)
{
    std::string cleaned;
    cleaned.reserve(raw.size());
    for (unsigned char c : raw) {
        if (std::isdigit(c) || (c == '-' && cleaned.empty()))
            cleaned.push_back(static_cast<char>(c));
    }
    if (cleaned.empty() || cleaned == "-")
        return 0;
    const long long val = std::strtoll(cleaned.c_str(), nullptr, 10);
    return val > 0 ? static_cast<int64_t>(val) : 0;
}

bool ParseCsvCostUsd(const std::string& raw, double& outUsd)
{
    outUsd = 0.0;
    const std::string t = ToLowerAscii(TrimAscii(raw));
    if (t.empty() || t == "-" || t == "included" || t == "free" || t == "n/a" || t == "na")
        return false;
    std::string cleaned;
    cleaned.reserve(t.size());
    for (unsigned char c : t) {
        if (c == '$' || c == ',' || c == ' ' || c == '\t')
            continue;
        cleaned.push_back(static_cast<char>(c));
    }
    if (cleaned.empty())
        return false;
    char* end = nullptr;
    const double v = std::strtod(cleaned.c_str(), &end);
    if (end != cleaned.c_str() && *end == '\0' && std::isfinite(v) && v >= 0.0) {
        outUsd = v;
        return true;
    }
    return false;
}

std::vector<std::vector<std::string>> SplitCsvRecords(const std::string& rawText)
{
    size_t start = 0;
    if (rawText.size() >= 3 &&
        static_cast<unsigned char>(rawText[0]) == 0xEF &&
        static_cast<unsigned char>(rawText[1]) == 0xBB &&
        static_cast<unsigned char>(rawText[2]) == 0xBF) {
        start = 3;
    }
    std::vector<std::vector<std::string>> rows;
    std::vector<std::string> row;
    std::string field;
    bool inQuotes = false;

    auto flushRow = [&]() {
        row.push_back(std::move(field));
        field.clear();
        const bool allEmpty = row.size() == 1 && TrimAscii(row[0]).empty();
        if (!allEmpty)
            rows.push_back(std::move(row));
        row.clear();
    };

    for (size_t i = start; i < rawText.size(); ++i) {
        const char ch = rawText[i];
        if (inQuotes) {
            if (ch == '"') {
                if (i + 1 < rawText.size() && rawText[i + 1] == '"') {
                    field.push_back('"');
                    ++i;
                } else {
                    inQuotes = false;
                }
            } else {
                field.push_back(ch);
            }
        } else {
            if (ch == '"' && field.empty()) {
                inQuotes = true;
            } else if (ch == ',') {
                row.push_back(std::move(field));
                field.clear();
            } else if (ch == '\r') {
                if (i + 1 < rawText.size() && rawText[i + 1] == '\n')
                    ++i;
                flushRow();
            } else if (ch == '\n') {
                flushRow();
            } else {
                field.push_back(ch);
            }
        }
    }
    if (!field.empty() || !row.empty())
        flushRow();
    return rows;
}

std::string MakeSqliteReadUri(const std::wstring& path, bool immutable)
{
    std::string utf8 = Narrow(path);
    for (char& ch : utf8) {
        if (ch == '\\')
            ch = '/';
    }
    std::string encoded;
    encoded.reserve(utf8.size() + 32);
    encoded += "file:";
    for (unsigned char c : utf8) {
        if (c == '%' || c == '?' || c == '#') {
            char esc[4] = {};
            snprintf(esc, sizeof(esc), "%%%02X", static_cast<unsigned int>(c));
            encoded += esc;
        } else {
            encoded.push_back(static_cast<char>(c));
        }
    }
    encoded += immutable ? "?mode=ro&immutable=1" : "?mode=ro";
    return encoded;
}

std::string LocalDateFromEpoch(int64_t epoch)
{
    if (epoch <= 0)
        epoch = NowEpochSec();
    const __time64_t tt = static_cast<__time64_t>(epoch);
    std::tm tm{};
    if (_localtime64_s(&tm, &tt) != 0)
        return "1970-01-01";
    char buf[32] = {};
    snprintf(buf, sizeof(buf), "%04d-%02d-%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
    return buf;
}

struct TrendBucket {
    int64_t requests = 0;
    double costUsd = 0.0;
    double estExtraUsd = 0.0;
    int64_t tokens = 0;
};

std::string FormatLocalDateFromTm(const std::tm& srcTm)
{
    std::tm tm = srcTm;
    const __time64_t t = _mktime64(&tm);
    if (t < 0)
        return "1970-01-01";
    std::tm localTm{};
    if (_localtime64_s(&localTm, &t) != 0)
        return "1970-01-01";
    char buf[32] = {};
    snprintf(buf, sizeof(buf), "%04d-%02d-%02d", localTm.tm_year + 1900, localTm.tm_mon + 1, localTm.tm_mday);
    return buf;
}

std::string FormatLocalDateOffsetDays(int daysBackFromToday)
{
    const __time64_t now = static_cast<__time64_t>(NowEpochSec());
    std::tm tm{};
    if (_localtime64_s(&tm, &now) != 0)
        return "1970-01-01";
    tm.tm_hour = 12;
    tm.tm_min = 0;
    tm.tm_sec = 0;
    tm.tm_mday -= daysBackFromToday;
    return FormatLocalDateFromTm(tm);
}

int64_t LocalUtcOffsetSec()
{
    const __time64_t now = static_cast<__time64_t>(NowEpochSec());
    std::tm localTm{};
    if (_localtime64_s(&localTm, &now) != 0)
        return 0;
    const __time64_t localAsUtc = _mkgmtime64(&localTm);
    if (localAsUtc < 0)
        return 0;
    return static_cast<int64_t>(localAsUtc - now);
}

bool ParseYmdLocal(const std::string& ymd, std::tm& outTm)
{
    int y = 0, m = 0, d = 0;
    if (sscanf_s(ymd.c_str(), "%d-%d-%d", &y, &m, &d) != 3)
        return false;
    std::tm tm{};
    tm.tm_year = y - 1900;
    tm.tm_mon = m - 1;
    tm.tm_mday = d;
    tm.tm_hour = 12;
    tm.tm_min = 0;
    tm.tm_sec = 0;
    tm.tm_isdst = -1;
    const __time64_t t = _mktime64(&tm);
    if (t < 0 || _localtime64_s(&outTm, &t) != 0)
        return false;
    return true;
}

int64_t CutoffEpochForPeriod(const std::wstring& period)
{
    if (period == L"all")
        return 0;
    const __time64_t now = static_cast<__time64_t>(NowEpochSec());
    std::tm tm{};
    if (_localtime64_s(&tm, &now) != 0)
        return 0;
    tm.tm_hour = 0;
    tm.tm_min = 0;
    tm.tm_sec = 0;
    const __time64_t midnight = _mktime64(&tm);
    if (midnight < 0)
        return 0;
    if (period == L"7d")
        return static_cast<int64_t>(midnight) - 6LL * 86400LL;
    if (period == L"30d")
        return static_cast<int64_t>(midnight) - 29LL * 86400LL;
    return static_cast<int64_t>(midnight); // "today" default
}

int64_t ParseIsoUtcToEpoch(const std::string& text)
{
    if (text.empty())
        return 0;
    int y = 0, mo = 0, d = 0, h = 0, mi = 0, sec = 0;
    if (sscanf_s(text.c_str(), "%d-%d-%dT%d:%d:%d", &y, &mo, &d, &h, &mi, &sec) < 6)
        return 0;
    std::tm tm{};
    tm.tm_year = y - 1900;
    tm.tm_mon = mo - 1;
    tm.tm_mday = d;
    tm.tm_hour = h;
    tm.tm_min = mi;
    tm.tm_sec = sec;
    const __time64_t t = _mkgmtime64(&tm);
    return t >= 0 ? static_cast<int64_t>(t) : 0;
}

int64_t FileTimeToEpochSec(const FILETIME& ft)
{
    ULARGE_INTEGER ui{};
    ui.LowPart = ft.dwLowDateTime;
    ui.HighPart = ft.dwHighDateTime;
    constexpr uint64_t kEpochDiff = 116444736000000000ULL;
    if (ui.QuadPart <= kEpochDiff)
        return 0;
    return static_cast<int64_t>((ui.QuadPart - kEpochDiff) / 10000000ULL);
}

bool TryParseObjUtf8(const std::string& s, json::JsonObject& out)
{
    if (s.empty())
        return false;
    const std::wstring w = Widen(s);
    return !w.empty() && json::JsonObject::TryParse(w, out) && out;
}

std::string JStr(const json::JsonObject& o, const wchar_t* k, const std::string& fallback = "")
{
    if (!o.HasKey(k))
        return fallback;
    const auto v = o.GetNamedValue(k);
    return v.ValueType() == json::JsonValueType::String ? Narrow(std::wstring(v.GetString())) : fallback;
}

bool JObj(const json::JsonObject& o, const wchar_t* k, json::JsonObject& out)
{
    if (!o.HasKey(k))
        return false;
    const auto v = o.GetNamedValue(k);
    if (v.ValueType() != json::JsonValueType::Object)
        return false;
    out = v.GetObject();
    return true;
}

int64_t JInt64(const json::JsonObject& o, const wchar_t* k, int64_t fallback = 0)
{
    if (!o.HasKey(k))
        return fallback;
    const auto v = o.GetNamedValue(k);
    if (v.ValueType() == json::JsonValueType::Number)
        return static_cast<int64_t>(v.GetNumber());
    return fallback;
}

double ParseDoubleSafe(const std::string& s, double fallback = 0.0)
{
    if (s.empty())
        return fallback;
    char* end = nullptr;
    const double v = std::strtod(s.c_str(), &end);
    return (end && end != s.c_str() && std::isfinite(v)) ? v : fallback;
}

std::string FormatUsdDecimal(double val)
{
    if (!std::isfinite(val) || val < 0.0)
        val = 0.0;
    char buf[64] = {};
    snprintf(buf, sizeof(buf), "%.8g", val);
    return buf;
}

struct Stmt {
    sqlite3_stmt* ptr = nullptr;
    Stmt() = default;
    Stmt(sqlite3* db, const char* sql)
    {
        if (db && sqlite3_prepare_v2(db, sql, -1, &ptr, nullptr) != SQLITE_OK)
            ptr = nullptr;
    }
    ~Stmt()
    {
        if (ptr)
            sqlite3_finalize(ptr);
    }
    Stmt(const Stmt&) = delete;
    Stmt& operator=(const Stmt&) = delete;
    explicit operator bool() const { return ptr != nullptr; }

    void BindText(int idx, const std::string& s) { sqlite3_bind_text(ptr, idx, s.c_str(), static_cast<int>(s.size()), SQLITE_TRANSIENT); }
    void BindInt64(int idx, int64_t v) { sqlite3_bind_int64(ptr, idx, static_cast<sqlite3_int64>(v)); }
    void BindInt(int idx, int v) { sqlite3_bind_int(ptr, idx, v); }
    void BindDouble(int idx, double v) { sqlite3_bind_double(ptr, idx, v); }

    std::string ColText(int col) const
    {
        const unsigned char* p = sqlite3_column_text(ptr, col);
        const int len = sqlite3_column_bytes(ptr, col);
        return (p && len > 0) ? std::string(reinterpret_cast<const char*>(p), static_cast<size_t>(len)) : std::string{};
    }
    int64_t ColInt64(int col) const { return static_cast<int64_t>(sqlite3_column_int64(ptr, col)); }
    int ColInt(int col) const { return sqlite3_column_int(ptr, col); }
    double ColDouble(int col) const { return sqlite3_column_double(ptr, col); }
};

bool ExecSql(sqlite3* db, const char* sql)
{
    char* err = nullptr;
    const int rc = sqlite3_exec(db, sql, nullptr, nullptr, &err);
    if (err) {
        if (rc != SQLITE_OK)
            Log(L"ai-usage: sqlite err: %S", err);
        sqlite3_free(err);
    }
    return rc == SQLITE_OK;
}

class SqliteTransaction {
public:
    explicit SqliteTransaction(sqlite3* db) : db_(db) {}
    ~SqliteTransaction()
    {
        if (active_ && db_)
            ExecSql(db_, "ROLLBACK;");
    }
    SqliteTransaction(const SqliteTransaction&) = delete;
    SqliteTransaction& operator=(const SqliteTransaction&) = delete;

    bool Begin()
    {
        if (!db_ || active_)
            return false;
        active_ = ExecSql(db_, "BEGIN IMMEDIATE;");
        return active_;
    }

    bool Commit()
    {
        if (!db_ || !active_)
            return false;
        const bool ok = ExecSql(db_, "COMMIT;");
        if (ok)
            active_ = false;
        return ok;
    }

private:
    sqlite3* db_ = nullptr;
    bool active_ = false;
};

constexpr const char* kUsageSchemaSql =
    "CREATE TABLE IF NOT EXISTS request_logs ("
    "request_id TEXT PRIMARY KEY,"
    "provider_id TEXT NOT NULL DEFAULT '',"
    "app_type TEXT NOT NULL,"
    "model TEXT NOT NULL,"
    "request_model TEXT,"
    "input_tokens INTEGER NOT NULL DEFAULT 0,"
    "output_tokens INTEGER NOT NULL DEFAULT 0,"
    "cache_read_tokens INTEGER NOT NULL DEFAULT 0,"
    "cache_creation_tokens INTEGER NOT NULL DEFAULT 0,"
    "input_cost_usd TEXT NOT NULL DEFAULT '0',"
    "output_cost_usd TEXT NOT NULL DEFAULT '0',"
    "cache_read_cost_usd TEXT NOT NULL DEFAULT '0',"
    "cache_creation_cost_usd TEXT NOT NULL DEFAULT '0',"
    "total_cost_usd TEXT NOT NULL DEFAULT '0',"
    "latency_ms INTEGER NOT NULL DEFAULT 0,"
    "status_code INTEGER NOT NULL DEFAULT 200,"
    "session_id TEXT,"
    "data_source TEXT NOT NULL DEFAULT 'session',"
    "created_at INTEGER NOT NULL,"
    "pricing_model TEXT,"
    "input_token_semantics INTEGER NOT NULL DEFAULT 0);"
    "CREATE INDEX IF NOT EXISTS idx_req_created ON request_logs(created_at DESC);"
    "CREATE INDEX IF NOT EXISTS idx_req_app_created ON request_logs(app_type, created_at DESC);"

    "CREATE TABLE IF NOT EXISTS usage_daily_rollups ("
    "date TEXT NOT NULL,"
    "app_type TEXT NOT NULL,"
    "provider_id TEXT NOT NULL,"
    "model TEXT NOT NULL,"
    "request_model TEXT NOT NULL DEFAULT '',"
    "pricing_model TEXT NOT NULL DEFAULT '',"
    "request_count INTEGER NOT NULL DEFAULT 0,"
    "success_count INTEGER NOT NULL DEFAULT 0,"
    "input_tokens INTEGER NOT NULL DEFAULT 0,"
    "output_tokens INTEGER NOT NULL DEFAULT 0,"
    "cache_read_tokens INTEGER NOT NULL DEFAULT 0,"
    "cache_creation_tokens INTEGER NOT NULL DEFAULT 0,"
    "total_cost_usd TEXT NOT NULL DEFAULT '0',"
    "avg_latency_ms INTEGER NOT NULL DEFAULT 0,"
    "input_token_semantics INTEGER NOT NULL DEFAULT 0,"
    "PRIMARY KEY (date, app_type, provider_id, model, request_model, pricing_model));"

    "CREATE TABLE IF NOT EXISTS model_pricing ("
    "model_id TEXT PRIMARY KEY,"
    "display_name TEXT NOT NULL,"
    "input_cost_per_million TEXT NOT NULL,"
    "output_cost_per_million TEXT NOT NULL,"
    "cache_read_cost_per_million TEXT NOT NULL DEFAULT '0',"
    "cache_creation_cost_per_million TEXT NOT NULL DEFAULT '0');"

    "CREATE TABLE IF NOT EXISTS session_log_sync ("
    "file_path TEXT PRIMARY KEY,"
    "last_modified INTEGER NOT NULL DEFAULT 0,"
    "last_line_offset INTEGER NOT NULL DEFAULT 0,"
    "last_synced_at INTEGER NOT NULL DEFAULT 0,"
    "last_byte_offset INTEGER,"
    "parser_state TEXT);"

    "CREATE TABLE IF NOT EXISTS session_usage_dedup ("
    "data_source TEXT NOT NULL,"
    "request_id TEXT NOT NULL,"
    "semantic_id TEXT NOT NULL,"
    "PRIMARY KEY (data_source, request_id));"

    "CREATE TABLE IF NOT EXISTS providers ("
    "id TEXT NOT NULL,"
    "app_type TEXT NOT NULL,"
    "name TEXT NOT NULL,"
    "settings_config TEXT NOT NULL DEFAULT '{}',"
    "website_url TEXT,"
    "category TEXT,"
    "is_current INTEGER NOT NULL DEFAULT 0,"
    "cost_multiplier TEXT NOT NULL DEFAULT '1.0',"
    "balance_template TEXT NOT NULL DEFAULT 'none',"
    "balance_url TEXT NOT NULL DEFAULT '',"
    "balance_json_path TEXT NOT NULL DEFAULT '',"
    "balance_currency TEXT NOT NULL DEFAULT 'USD',"
    "balance_divisor REAL NOT NULL DEFAULT 1.0,"
    "PRIMARY KEY (id, app_type));"

    "CREATE TABLE IF NOT EXISTS meta ("
    "key TEXT PRIMARY KEY,"
    "value TEXT NOT NULL);";

std::string InferBalanceTemplate(const std::string& settingsJson, const std::string& websiteUrl)
{
    const std::string lower = ToLowerAscii(settingsJson + " " + websiteUrl);
    if (lower.find("deepseek.com") != std::string::npos)
        return "deepseek";
    json::JsonObject cfg{nullptr};
    if (TryParseObjUtf8(settingsJson, cfg)) {
        json::JsonObject env{nullptr};
        if (JObj(cfg, L"env", env)) {
            const std::string base = ToLowerAscii(JStr(env, L"ANTHROPIC_BASE_URL") + JStr(env, L"OPENAI_BASE_URL"));
            if (!base.empty() && base.find("anthropic.com") == std::string::npos &&
                base.find("openai.com") == std::string::npos && base.find("deepseek.com") == std::string::npos) {
                return "newapi";
            }
        }
    }
    return "none";
}

bool ProviderHasApiKey(const std::string& settingsJson)
{
    json::JsonObject cfg{nullptr};
    if (!TryParseObjUtf8(settingsJson, cfg))
        return false;
    if (json::JsonObject env{nullptr}; JObj(cfg, L"env", env)) {
        if (!JStr(env, L"ANTHROPIC_AUTH_TOKEN").empty() || !JStr(env, L"ANTHROPIC_API_KEY").empty() ||
            !JStr(env, L"OPENAI_API_KEY").empty())
            return true;
    }
    if (json::JsonObject auth{nullptr}; JObj(cfg, L"auth", auth)) {
        if (!JStr(auth, L"OPENAI_API_KEY").empty())
            return true;
    }
    return false;
}

std::string ExtractSessionUuidFromPath(const std::wstring& path)
{
    const std::string name = Narrow(fs::path(path).stem().wstring());
    if (name.size() >= 36)
        return name.substr(name.size() - 36);
    return name;
}

std::string MakeAgyFwdPath(const std::string& path)
{
    std::string out = path;
    const size_t pos = out.find("\\.system_generated\\logs\\transcript_full.jsonl");
    if (pos != std::string::npos)
        out.replace(pos, 44, "\\.system_generated/logs/transcript_full.jsonl");
    return out;
}

std::string ReplaceChar(std::string s, char from, char to)
{
    for (char& c : s) {
        if (c == from)
            c = to;
    }
    return s;
}

bool TableExistsInDb(sqlite3* db, const char* name)
{
    Stmt st(db, "SELECT 1 FROM sqlite_master WHERE type='table' AND name=?1 LIMIT 1");
    if (!st)
        return false;
    st.BindText(1, name);
    return sqlite3_step(st.ptr) == SQLITE_ROW;
}

// CodeBuddy traces live in ~/.codebuddy/traces/<pid>/; a process that is still running keeps
// creating files in its own directory, so an untouched directory older than this is skipped
// once the initial backfill is done. Traces without trace_end are abandoned after this idle time.
constexpr int64_t kTraceDirWindowSec = 3 * 24 * 60 * 60;
constexpr int64_t kTracePendingMaxIdleSec = 60 * 60;

std::vector<ai_usage_detail::RootWatchSpec> GetWatchRoots()
{
    const std::wstring profile = KnownProfileDir();
    if (profile.empty())
        return {};
    return {
        {L"agy", profile + L"\\.gemini\\antigravity\\brain"},
        {L"codex", profile + L"\\.codex\\sessions"},
        {L"claude", profile + L"\\.claude\\projects"},
        {L"workbuddy", profile + L"\\.workbuddy\\projects"},
        {L"codebuddy", profile + L"\\.codebuddy\\projects"},
        // CodeBuddy 2.189+ records every model call here, including the ones Atrium starts with
        // --no-session-persistence, which never produce a projects/*.jsonl conversation file.
        {L"codebuddy_trace", profile + L"\\.codebuddy\\traces"},
        {L"grok", profile + L"\\.grok\\sessions"},
    };
}

constexpr int64_t kModelsDevSyncIntervalSec = 24LL * 60LL * 60LL;
constexpr int64_t kModelsDevRetryBackoffSec = 15LL * 60LL;
constexpr size_t kModelsDevMaxResponseBytes = 24ULL * 1024ULL * 1024ULL;

struct PricingHttpHandle {
    HINTERNET h = nullptr;
    PricingHttpHandle() = default;
    explicit PricingHttpHandle(HINTERNET handle) : h(handle) {}
    ~PricingHttpHandle()
    {
        if (h)
            WinHttpCloseHandle(h);
    }
    PricingHttpHandle(const PricingHttpHandle&) = delete;
    PricingHttpHandle& operator=(const PricingHttpHandle&) = delete;
    operator HINTERNET() const { return h; }
};

struct ScopedAtomicFlagReset {
    std::atomic_bool& flag;
    ~ScopedAtomicFlagReset() { flag.store(false, std::memory_order_release); }
};

bool FetchModelsDevCatalogHttp(std::string& outBody, DWORD& outStatus, DWORD& outWin32Err)
{
    outBody.clear();
    outStatus = 0;
    outWin32Err = 0;

    PricingHttpHandle session(WinHttpOpen(L"Atrium/3.1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                          WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session) {
        outWin32Err = GetLastError();
        return false;
    }
    WinHttpSetTimeouts(session, 10000, 10000, 20000, 30000);

    PricingHttpHandle conn(WinHttpConnect(session, L"models.dev", INTERNET_DEFAULT_HTTPS_PORT, 0));
    if (!conn) {
        outWin32Err = GetLastError();
        return false;
    }

    PricingHttpHandle req(WinHttpOpenRequest(conn, L"GET", L"/api.json", nullptr,
                                             WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE));
    if (!req) {
        outWin32Err = GetLastError();
        return false;
    }

    DWORD decomp = WINHTTP_DECOMPRESSION_FLAG_ALL;
    WinHttpSetOption(req, WINHTTP_OPTION_DECOMPRESSION, &decomp, sizeof(decomp));

    const wchar_t* hdr = L"Accept: application/json\r\n";
    WinHttpAddRequestHeaders(req, hdr, static_cast<DWORD>(std::wcslen(hdr)), WINHTTP_ADDREQ_FLAG_ADD);

    if (!WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(req, nullptr)) {
        outWin32Err = GetLastError();
        return false;
    }

    DWORD status = 0;
    DWORD statusSize = sizeof(status);
    WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                        &status, &statusSize, WINHTTP_NO_HEADER_INDEX);
    outStatus = status;
    if (status != 200)
        return false;

    for (;;) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(req, &avail) || avail == 0)
            break;
        std::vector<char> chunk(avail);
        DWORD read = 0;
        if (!WinHttpReadData(req, chunk.data(), avail, &read) || read == 0)
            break;
        if (outBody.size() + read > kModelsDevMaxResponseBytes)
            break;
        outBody.append(chunk.data(), read);
    }
    return !outBody.empty();
}

int ProviderTierScore(const std::string& lowerProv)
{
    static const char* const kFirstParty[] = {
        "openai", "anthropic", "google", "deepseek", "xai", "mistral", "cohere",
        "zhipuai", "zai", "moonshotai", "minimax", "alibaba", "stepfun", "longcat", "volcengine"
    };
    for (const char* p : kFirstParty) {
        if (lowerProv == p)
            return 3;
    }
    static const char* const kCanonicalCatalog[] = {
        "google-vertex", "google-vertex-anthropic", "azure", "opencode",
        "github-copilot", "openrouter", "concentrate"
    };
    for (const char* p : kCanonicalCatalog) {
        if (lowerProv == p)
            return 2;
    }
    return 1;
}

struct ParsedCatalogRow {
    std::string modelId;
    std::string displayName;
    double inputPerMillion = 0.0;
    double outputPerMillion = 0.0;
    double cacheReadPerMillion = 0.0;
    double cacheCreatePerMillion = 0.0;
    int tier = 1;
};

void AppendUtf8Codepoint(std::string& out, unsigned cp)
{
    if (cp <= 0x7F) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

class ModelsDevStreamParser {
public:
    explicit ModelsDevStreamParser(const std::string& src) : s_(src) {}

    bool ParseCatalog(std::unordered_map<std::string, ParsedCatalogRow>& outMap)
    {
        outMap.clear();
        grokCandidates_.clear();
        SkipWs();
        if (!Consume('{'))
            return false;
        SkipWs();
        if (Consume('}'))
            return true;

        for (;;) {
            std::string provId;
            SkipWs();
            if (!ReadString(provId) || !Consume(':'))
                return false;
            if (!ReadProviderObject(ToLowerAscii(provId), outMap))
                return false;
            SkipWs();
            if (Consume(','))
                continue;
            return Consume('}');
        }
    }

    const std::vector<ai_usage_detail::CatalogModelCandidate>& GrokCandidates() const { return grokCandidates_; }

private:
    const std::string& s_;
    size_t pos_ = 0;
    std::vector<ai_usage_detail::CatalogModelCandidate> grokCandidates_;

    char Peek() const { return pos_ < s_.size() ? s_[pos_] : '\0'; }

    void SkipWs()
    {
        while (pos_ < s_.size()) {
            const char c = s_[pos_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
                ++pos_;
            else
                break;
        }
    }

    bool Consume(char expected)
    {
        SkipWs();
        if (Peek() != expected)
            return false;
        ++pos_;
        return true;
    }

    bool ReadHex4(unsigned& out)
    {
        if (pos_ + 4 > s_.size())
            return false;
        unsigned v = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = s_[pos_++];
            v <<= 4;
            if (c >= '0' && c <= '9')
                v |= static_cast<unsigned>(c - '0');
            else if (c >= 'a' && c <= 'f')
                v |= static_cast<unsigned>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F')
                v |= static_cast<unsigned>(c - 'A' + 10);
            else
                return false;
        }
        out = v;
        return true;
    }

    bool ReadString(std::string& out)
    {
        if (Peek() != '"')
            return false;
        ++pos_;
        out.clear();
        while (pos_ < s_.size()) {
            const char c = s_[pos_++];
            if (c == '"')
                return true;
            if (c != '\\') {
                out.push_back(c);
                continue;
            }
            if (pos_ >= s_.size())
                return false;
            const char esc = s_[pos_++];
            switch (esc) {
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
                if (cp >= 0xD800 && cp <= 0xDBFF && pos_ + 2 <= s_.size() && s_.compare(pos_, 2, "\\u") == 0) {
                    const size_t save = pos_;
                    pos_ += 2;
                    unsigned low = 0;
                    if (ReadHex4(low) && low >= 0xDC00 && low <= 0xDFFF)
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                    else
                        pos_ = save;
                }
                AppendUtf8Codepoint(out, cp);
                break;
            }
            default:
                return false;
            }
        }
        return false;
    }

    bool SkipString()
    {
        if (Peek() != '"')
            return false;
        ++pos_;
        while (pos_ < s_.size()) {
            const char c = s_[pos_++];
            if (c == '"')
                return true;
            if (c == '\\') {
                if (pos_ >= s_.size())
                    return false;
                if (s_[pos_++] == 'u') {
                    if (pos_ + 4 > s_.size())
                        return false;
                    pos_ += 4;
                }
            }
        }
        return false;
    }

    bool ReadNumber(double& out)
    {
        SkipWs();
        if (pos_ >= s_.size())
            return false;
        const char* start = s_.c_str() + pos_;
        char* end = nullptr;
        const double val = std::strtod(start, &end);
        if (!end || end == start || !std::isfinite(val))
            return false;
        pos_ += static_cast<size_t>(end - start);
        out = val;
        return true;
    }

    bool SkipLiteral(const char* lit)
    {
        const size_t len = std::strlen(lit);
        if (pos_ + len > s_.size() || s_.compare(pos_, len, lit) != 0)
            return false;
        pos_ += len;
        return true;
    }

    bool SkipValue(int depth)
    {
        if (depth > 48)
            return false;
        SkipWs();
        const char c = Peek();
        if (c == '"')
            return SkipString();
        if (c == '{') {
            ++pos_;
            SkipWs();
            if (Consume('}'))
                return true;
            for (;;) {
                SkipWs();
                if (!SkipString() || !Consume(':') || !SkipValue(depth + 1))
                    return false;
                SkipWs();
                if (Consume(','))
                    continue;
                return Consume('}');
            }
        }
        if (c == '[') {
            ++pos_;
            SkipWs();
            if (Consume(']'))
                return true;
            for (;;) {
                if (!SkipValue(depth + 1))
                    return false;
                SkipWs();
                if (Consume(','))
                    continue;
                return Consume(']');
            }
        }
        if (c == 't')
            return SkipLiteral("true");
        if (c == 'f')
            return SkipLiteral("false");
        if (c == 'n')
            return SkipLiteral("null");
        double dummy = 0.0;
        return ReadNumber(dummy);
    }

    bool ReadCostObject(double& inCost, double& outCost, double& crCost, double& ccCost, bool& hasCost)
    {
        hasCost = false;
        SkipWs();
        if (Peek() != '{')
            return SkipValue(3);
        ++pos_;
        SkipWs();
        if (Consume('}'))
            return true;

        bool sawInOrOut = false;
        for (;;) {
            std::string key;
            SkipWs();
            if (!ReadString(key) || !Consume(':'))
                return false;
            SkipWs();
            if (key == "input" && (Peek() == '-' || std::isdigit(static_cast<unsigned char>(Peek())))) {
                double v = 0.0;
                if (!ReadNumber(v))
                    return false;
                if (v >= 0.0) {
                    inCost = v;
                    sawInOrOut = true;
                }
            } else if (key == "output" && (Peek() == '-' || std::isdigit(static_cast<unsigned char>(Peek())))) {
                double v = 0.0;
                if (!ReadNumber(v))
                    return false;
                if (v >= 0.0) {
                    outCost = v;
                    sawInOrOut = true;
                }
            } else if (key == "cache_read" && (Peek() == '-' || std::isdigit(static_cast<unsigned char>(Peek())))) {
                double v = 0.0;
                if (!ReadNumber(v))
                    return false;
                if (v >= 0.0)
                    crCost = v;
            } else if (key == "cache_write" && (Peek() == '-' || std::isdigit(static_cast<unsigned char>(Peek())))) {
                double v = 0.0;
                if (!ReadNumber(v))
                    return false;
                if (v >= 0.0)
                    ccCost = v;
            } else {
                if (!SkipValue(4))
                    return false;
            }
            SkipWs();
            if (Consume(','))
                continue;
            if (!Consume('}'))
                return false;
            hasCost = sawInOrOut && (inCost > 0.0 || outCost > 0.0 || crCost > 0.0 || ccCost > 0.0);
            return true;
        }
    }

    bool ReadModelObject(const std::string& lowerProv, const std::string& modelId, int tier,
                         std::unordered_map<std::string, ParsedCatalogRow>& outMap)
    {
        SkipWs();
        if (Peek() != '{')
            return SkipValue(2);
        ++pos_;
        SkipWs();
        if (Consume('}'))
            return true;

        std::string displayName;
        std::string releaseDate;
        bool reasoning = false;
        double inCost = 0.0, outCost = 0.0, crCost = 0.0, ccCost = 0.0;
        bool hasCost = false;

        for (;;) {
            std::string key;
            SkipWs();
            if (!ReadString(key) || !Consume(':'))
                return false;
            SkipWs();
            if (key == "name" && Peek() == '"') {
                if (!ReadString(displayName))
                    return false;
            } else if (key == "release_date" && Peek() == '"') {
                if (!ReadString(releaseDate))
                    return false;
            } else if (key == "reasoning" && (Peek() == 't' || Peek() == 'f')) {
                if (Peek() == 't') {
                    if (!SkipLiteral("true"))
                        return false;
                    reasoning = true;
                } else {
                    if (!SkipLiteral("false"))
                        return false;
                    reasoning = false;
                }
            } else if (key == "cost") {
                if (!ReadCostObject(inCost, outCost, crCost, ccCost, hasCost))
                    return false;
            } else {
                if (!SkipValue(3))
                    return false;
            }
            SkipWs();
            if (Consume(','))
                continue;
            if (!Consume('}'))
                return false;

            if (hasCost && !modelId.empty() && modelId.find('/') == std::string::npos) {
                const std::string lowerId = ToLowerAscii(modelId);
                if (lowerId.rfind("grok-", 0) == 0) {
                    grokCandidates_.push_back(ai_usage_detail::CatalogModelCandidate{
                        lowerId, lowerProv, releaseDate, reasoning, true});
                }
                auto it = outMap.find(lowerId);
                const bool take = (it == outMap.end()) || (tier > it->second.tier) ||
                                  (tier == it->second.tier && it->second.cacheReadPerMillion == 0.0 && crCost > 0.0);
                if (take) {
                    ParsedCatalogRow row;
                    row.modelId = lowerId;
                    row.displayName = displayName.empty() ? modelId : displayName;
                    row.inputPerMillion = inCost;
                    row.outputPerMillion = outCost;
                    row.cacheReadPerMillion = crCost;
                    row.cacheCreatePerMillion = ccCost;
                    row.tier = tier;
                    outMap[lowerId] = std::move(row);
                }
            }
            return true;
        }
    }

    bool ReadModelsMap(const std::string& lowerProv, int tier, std::unordered_map<std::string, ParsedCatalogRow>& outMap)
    {
        SkipWs();
        if (Peek() != '{')
            return SkipValue(2);
        ++pos_;
        SkipWs();
        if (Consume('}'))
            return true;

        for (;;) {
            std::string modelId;
            SkipWs();
            if (!ReadString(modelId) || !Consume(':'))
                return false;
            if (!ReadModelObject(lowerProv, modelId, tier, outMap))
                return false;
            SkipWs();
            if (Consume(','))
                continue;
            return Consume('}');
        }
    }

    bool ReadProviderObject(const std::string& lowerProv, std::unordered_map<std::string, ParsedCatalogRow>& outMap)
    {
        SkipWs();
        if (Peek() != '{')
            return SkipValue(1);
        ++pos_;
        SkipWs();
        if (Consume('}'))
            return true;

        const int tier = ProviderTierScore(lowerProv);
        for (;;) {
            std::string key;
            SkipWs();
            if (!ReadString(key) || !Consume(':'))
                return false;
            if (key == "models") {
                if (!ReadModelsMap(lowerProv, tier, outMap))
                    return false;
            } else {
                if (!SkipValue(2))
                    return false;
            }
            SkipWs();
            if (Consume(','))
                continue;
            return Consume('}');
        }
    }
};

} // namespace

AiUsageMonitor::AiUsageMonitor() = default;

AiUsageMonitor::~AiUsageMonitor() { Shutdown(); }

void AiUsageMonitor::Start()
{
    std::lock_guard g(dbMutex_);
    if (initialized_)
        return;
    if (!EnsureInitializedLocked())
        return;

    stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    syncNowEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    stopping_.store(false, std::memory_order_release);
    watcherThread_ = std::thread([this] { WatcherLoop(); });
}

void AiUsageMonitor::Shutdown()
{
    stopping_.store(true, std::memory_order_release);
    if (stopEvent_)
        SetEvent(stopEvent_);
    if (watcherThread_.joinable())
        watcherThread_.join();
    if (stopEvent_) {
        CloseHandle(stopEvent_);
        stopEvent_ = nullptr;
    }
    if (syncNowEvent_) {
        CloseHandle(syncNowEvent_);
        syncNowEvent_ = nullptr;
    }
    std::lock_guard g(dbMutex_);
    if (db_) {
        sqlite3_close_v2(db_);
        db_ = nullptr;
    }
    initialized_ = false;
}

bool AiUsageMonitor::EnsureInitializedLocked()
{
    if (initialized_ && db_)
        return true;

    const std::wstring settingsPath = SettingsPath();
    const size_t slash = settingsPath.find_last_of(L'\\');
    const std::wstring dir = (slash == std::wstring::npos) ? L"." : settingsPath.substr(0, slash);
    CreateDirectoryW(dir.c_str(), nullptr);
    const std::wstring dbPath = dir + L"\\ai_usage.db";

    if (sqlite3_open_v2(Narrow(dbPath).c_str(), &db_, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) != SQLITE_OK || !db_) {
        Log(L"ai-usage: failed to open %s", dbPath.c_str());
        if (db_) {
            sqlite3_close_v2(db_);
            db_ = nullptr;
        }
        return false;
    }

    ExecSql(db_, "PRAGMA journal_mode=WAL;");
    ExecSql(db_, "PRAGMA synchronous=NORMAL;");
    ExecSql(db_, "PRAGMA busy_timeout=5000;");
    ExecSql(db_, "PRAGMA cache_size=-2000;");

    if (!ExecSql(db_, kUsageSchemaSql))
        return false;

    initialized_ = true;

    std::string migMsg;
    if (GetMetaLocked("migrated_from_cc_switch") != "1")
        ImportFromCcSwitchLocked(false, migMsg);
    else {
        int addedPricing = 0;
        if (SyncPricingFromCcSwitchLocked(addedPricing) && addedPricing > 0) {
            LoadPricingCacheLocked();
            BackfillMissingCostsLocked();
        }
    }

    LoadPricingCacheLocked();
    if (BackfillMissingCostsLocked() > 0)
        Log(L"ai-usage: backfilled unpriced usage records on startup.");
    lastModelsDevCheck_.store(
        static_cast<int64_t>(std::strtoll(GetMetaLocked("models_dev_last_sync", "0").c_str(), nullptr, 10)),
        std::memory_order_release);
    agyKeepaliveEnabled_.store(GetMetaLocked("agy_keepalive_enabled", "0") == "1", std::memory_order_release);
    return true;
}

std::string AiUsageMonitor::GetMetaLocked(const std::string& key, const std::string& fallback) const
{
    if (!db_)
        return fallback;
    Stmt st(db_, "SELECT value FROM meta WHERE key=?1 LIMIT 1");
    if (!st)
        return fallback;
    st.BindText(1, key);
    if (sqlite3_step(st.ptr) == SQLITE_ROW)
        return st.ColText(0);
    return fallback;
}

void AiUsageMonitor::SetMetaLocked(const std::string& key, const std::string& value)
{
    if (!db_)
        return;
    Stmt st(db_, "INSERT OR REPLACE INTO meta(key, value) VALUES(?1, ?2)");
    if (!st)
        return;
    st.BindText(1, key);
    st.BindText(2, value);
    sqlite3_step(st.ptr);
}

void AiUsageMonitor::LoadPricingCacheLocked()
{
    pricing_.clear();
    if (!db_)
        return;
    Stmt st(db_, "SELECT model_id, display_name, input_cost_per_million, output_cost_per_million, "
                 "cache_read_cost_per_million, cache_creation_cost_per_million FROM model_pricing");
    if (!st)
        return;
    while (sqlite3_step(st.ptr) == SQLITE_ROW) {
        PricingEntry e;
        e.modelId = st.ColText(0);
        e.displayName = st.ColText(1);
        e.inputPerMillion = ParseDoubleSafe(st.ColText(2));
        e.outputPerMillion = ParseDoubleSafe(st.ColText(3));
        e.cacheReadPerMillion = ParseDoubleSafe(st.ColText(4));
        e.cacheCreatePerMillion = ParseDoubleSafe(st.ColText(5));
        if (!e.modelId.empty())
            pricing_[ToLowerAscii(e.modelId)] = std::move(e);
    }
}

namespace {

const ai_usage_detail::PricingEntry* FindPricingInMap(const std::map<std::string, ai_usage_detail::PricingEntry>& pricing,
                                                       const std::string& model, std::string& outPricingModel)
{
    outPricingModel.clear();
    if (model.empty() || pricing.empty())
        return nullptr;

    const std::string key = ToLowerAscii(model);
    if (const auto it = pricing.find(key); it != pricing.end()) {
        outPricingModel = it->second.modelId;
        return &it->second;
    }

    static constexpr const char* kEffortSuffixes[] = {"-xhigh", "-high", "-medium", "-low", "-max", "-fast"};
    std::string stripped = key;
    for (const char* suf : kEffortSuffixes) {
        if (EndsWith(stripped, suf)) {
            stripped.erase(stripped.size() - std::strlen(suf));
            if (const auto it = pricing.find(stripped); it != pricing.end()) {
                outPricingModel = it->second.modelId;
                return &it->second;
            }
            break;
        }
    }

    if (stripped.size() > 9 && stripped[stripped.size() - 9] == '-') {
        bool allDigits = true;
        for (size_t i = stripped.size() - 8; i < stripped.size(); ++i) {
            if (!std::isdigit(static_cast<unsigned char>(stripped[i]))) {
                allDigits = false;
                break;
            }
        }
        if (allDigits) {
            const std::string noDate = stripped.substr(0, stripped.size() - 9);
            if (const auto it = pricing.find(noDate); it != pricing.end()) {
                outPricingModel = it->second.modelId;
                return &it->second;
            }
        }
    }

    const ai_usage_detail::PricingEntry* best = nullptr;
    size_t bestLen = 0;
    for (const auto& kv : pricing) {
        if (kv.first.size() > bestLen && stripped.rfind(kv.first, 0) == 0) {
            best = &kv.second;
            bestLen = kv.first.size();
        }
    }
    if (best)
        outPricingModel = best->modelId;
    return best;
}

} // namespace

const AiUsageMonitor::PricingEntry* AiUsageMonitor::FindPricingLocked(const std::string& model, std::string& outPricingModel) const
{
    return FindPricingInMap(pricing_, model, outPricingModel);
}

bool AiUsageMonitor::ImportFromCcSwitchLocked(bool force, std::string& summaryMsg)
{
    summaryMsg.clear();
    if (!db_)
        return false;
    if (!force && GetMetaLocked("migrated_from_cc_switch") == "1") {
        summaryMsg = "Already migrated";
        return true;
    }

    const std::wstring profile = KnownProfileDir();
    if (profile.empty()) {
        summaryMsg = "User profile unavailable";
        return false;
    }

    const std::wstring srcDbPath = profile + L"\\.cc-switch\\cc-switch.db";
    if (!fs::exists(fs::path(srcDbPath))) {
        SetMetaLocked("migrated_from_cc_switch", "1");
        if (GetMetaLocked("currency").empty()) SetMetaLocked("currency", "CNY");
        if (GetMetaLocked("exchange_rate").empty()) SetMetaLocked("exchange_rate", "7.0");
        if (GetMetaLocked("quota_display").empty()) SetMetaLocked("quota_display", "left");
        summaryMsg = "No cc-switch.db found; initialized clean database";
        return true;
    }

    sqlite3* src = nullptr;
    if (sqlite3_open_v2(Narrow(srcDbPath).c_str(), &src, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK || !src) {
        if (src) sqlite3_close_v2(src);
        summaryMsg = "Could not open cc-switch.db";
        return false;
    }

    int64_t copiedLogs = 0, copiedRollups = 0, copiedPricing = 0, copiedSync = 0, copiedProviders = 0;
    ExecSql(db_, "BEGIN IMMEDIATE;");

    if (TableExistsInDb(src, "model_pricing")) {
        Stmt q(src, "SELECT model_id, display_name, input_cost_per_million, output_cost_per_million, "
                    "cache_read_cost_per_million, cache_creation_cost_per_million FROM model_pricing");
        Stmt ins(db_, "INSERT OR IGNORE INTO model_pricing(model_id, display_name, input_cost_per_million, "
                      "output_cost_per_million, cache_read_cost_per_million, cache_creation_cost_per_million) "
                      "VALUES(?1, ?2, ?3, ?4, ?5, ?6)");
        if (q && ins) {
            while (sqlite3_step(q.ptr) == SQLITE_ROW) {
                sqlite3_reset(ins.ptr);
                ins.BindText(1, q.ColText(0));
                ins.BindText(2, q.ColText(1));
                ins.BindText(3, q.ColText(2));
                ins.BindText(4, q.ColText(3));
                ins.BindText(5, q.ColText(4));
                ins.BindText(6, q.ColText(5));
                if (sqlite3_step(ins.ptr) == SQLITE_DONE)
                    copiedPricing += sqlite3_changes(db_);
            }
        }
    }

    if (TableExistsInDb(src, "proxy_request_logs")) {
        Stmt q(src, "SELECT request_id, provider_id, app_type, model, COALESCE(request_model,''), "
                    "input_tokens, output_tokens, cache_read_tokens, cache_creation_tokens, "
                    "input_cost_usd, output_cost_usd, cache_read_cost_usd, cache_creation_cost_usd, total_cost_usd, "
                    "latency_ms, status_code, COALESCE(session_id,''), data_source, created_at, "
                    "COALESCE(pricing_model,''), input_token_semantics FROM proxy_request_logs");
        Stmt ins(db_, "INSERT OR IGNORE INTO request_logs(request_id, provider_id, app_type, model, request_model, "
                      "input_tokens, output_tokens, cache_read_tokens, cache_creation_tokens, "
                      "input_cost_usd, output_cost_usd, cache_read_cost_usd, cache_creation_cost_usd, total_cost_usd, "
                      "latency_ms, status_code, session_id, data_source, created_at, pricing_model, input_token_semantics) "
                      "VALUES(?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11,?12,?13,?14,?15,?16,?17,?18,?19,?20,?21)");
        if (q && ins) {
            while (sqlite3_step(q.ptr) == SQLITE_ROW) {
                sqlite3_reset(ins.ptr);
                ins.BindText(1, q.ColText(0));
                ins.BindText(2, q.ColText(1));
                ins.BindText(3, q.ColText(2));
                ins.BindText(4, q.ColText(3));
                ins.BindText(5, q.ColText(4));
                ins.BindInt64(6, q.ColInt64(5));
                ins.BindInt64(7, q.ColInt64(6));
                ins.BindInt64(8, q.ColInt64(7));
                ins.BindInt64(9, q.ColInt64(8));
                ins.BindText(10, q.ColText(9));
                ins.BindText(11, q.ColText(10));
                ins.BindText(12, q.ColText(11));
                ins.BindText(13, q.ColText(12));
                ins.BindText(14, q.ColText(13));
                ins.BindInt64(15, q.ColInt64(14));
                ins.BindInt(16, q.ColInt(15));
                ins.BindText(17, q.ColText(16));
                ins.BindText(18, q.ColText(17));
                ins.BindInt64(19, q.ColInt64(18));
                ins.BindText(20, q.ColText(19));
                ins.BindInt(21, q.ColInt(20));
                if (sqlite3_step(ins.ptr) == SQLITE_DONE)
                    copiedLogs += sqlite3_changes(db_);
            }
        }
    }

    if (TableExistsInDb(src, "usage_daily_rollups")) {
        Stmt q(src, "SELECT date, app_type, provider_id, model, request_model, pricing_model, request_count, "
                    "success_count, input_tokens, output_tokens, cache_read_tokens, cache_creation_tokens, "
                    "total_cost_usd, avg_latency_ms, input_token_semantics FROM usage_daily_rollups");
        Stmt ins(db_, "INSERT OR IGNORE INTO usage_daily_rollups(date, app_type, provider_id, model, request_model, "
                      "pricing_model, request_count, success_count, input_tokens, output_tokens, cache_read_tokens, "
                      "cache_creation_tokens, total_cost_usd, avg_latency_ms, input_token_semantics) "
                      "VALUES(?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11,?12,?13,?14,?15)");
        if (q && ins) {
            while (sqlite3_step(q.ptr) == SQLITE_ROW) {
                sqlite3_reset(ins.ptr);
                ins.BindText(1, q.ColText(0));
                ins.BindText(2, q.ColText(1));
                ins.BindText(3, q.ColText(2));
                ins.BindText(4, q.ColText(3));
                ins.BindText(5, q.ColText(4));
                ins.BindText(6, q.ColText(5));
                ins.BindInt64(7, q.ColInt64(6));
                ins.BindInt64(8, q.ColInt64(7));
                ins.BindInt64(9, q.ColInt64(8));
                ins.BindInt64(10, q.ColInt64(9));
                ins.BindInt64(11, q.ColInt64(10));
                ins.BindInt64(12, q.ColInt64(11));
                ins.BindText(13, q.ColText(12));
                ins.BindInt64(14, q.ColInt64(13));
                ins.BindInt(15, q.ColInt(14));
                if (sqlite3_step(ins.ptr) == SQLITE_DONE)
                    copiedRollups += sqlite3_changes(db_);
            }
        }
    }

    if (TableExistsInDb(src, "session_log_sync")) {
        Stmt q(src, "SELECT file_path, last_modified, last_line_offset, last_synced_at, "
                    "COALESCE(last_byte_offset, 0), COALESCE(parser_state, '') FROM session_log_sync");
        Stmt ins(db_, "INSERT OR IGNORE INTO session_log_sync(file_path, last_modified, last_line_offset, "
                      "last_synced_at, last_byte_offset, parser_state) VALUES(?1,?2,?3,?4,?5,?6)");
        if (q && ins) {
            while (sqlite3_step(q.ptr) == SQLITE_ROW) {
                sqlite3_reset(ins.ptr);
                ins.BindText(1, q.ColText(0));
                ins.BindInt64(2, q.ColInt64(1));
                ins.BindInt64(3, q.ColInt64(2));
                ins.BindInt64(4, q.ColInt64(3));
                ins.BindInt64(5, q.ColInt64(4));
                ins.BindText(6, q.ColText(5));
                if (sqlite3_step(ins.ptr) == SQLITE_DONE)
                    copiedSync += sqlite3_changes(db_);
            }
        }
    }

    if (TableExistsInDb(src, "session_usage_dedup")) {
        Stmt q(src, "SELECT data_source, request_id, semantic_id FROM session_usage_dedup");
        Stmt ins(db_, "INSERT OR IGNORE INTO session_usage_dedup(data_source, request_id, semantic_id) VALUES(?1,?2,?3)");
        if (q && ins) {
            while (sqlite3_step(q.ptr) == SQLITE_ROW) {
                sqlite3_reset(ins.ptr);
                ins.BindText(1, q.ColText(0));
                ins.BindText(2, q.ColText(1));
                ins.BindText(3, q.ColText(2));
                sqlite3_step(ins.ptr);
            }
        }
    }

    if (TableExistsInDb(src, "providers")) {
        Stmt q(src, "SELECT id, app_type, name, settings_config, COALESCE(website_url,''), "
                    "COALESCE(category,''), is_current, COALESCE(cost_multiplier,'1.0') FROM providers");
        Stmt ins(db_, "INSERT OR IGNORE INTO providers(id, app_type, name, settings_config, website_url, "
                      "category, is_current, cost_multiplier, balance_template) VALUES(?1,?2,?3,?4,?5,?6,?7,?8,?9)");
        if (q && ins) {
            while (sqlite3_step(q.ptr) == SQLITE_ROW) {
                const std::string sc = q.ColText(3);
                const std::string wu = q.ColText(4);
                const std::string tmpl = InferBalanceTemplate(sc, wu);
                sqlite3_reset(ins.ptr);
                ins.BindText(1, q.ColText(0));
                ins.BindText(2, q.ColText(1));
                ins.BindText(3, q.ColText(2));
                ins.BindText(4, sc);
                ins.BindText(5, wu);
                ins.BindText(6, q.ColText(5));
                ins.BindInt(7, q.ColInt(6));
                ins.BindText(8, q.ColText(7));
                ins.BindText(9, tmpl);
                if (sqlite3_step(ins.ptr) == SQLITE_DONE)
                    copiedProviders += sqlite3_changes(db_);
            }
        }
    }

    ExecSql(db_, "COMMIT;");
    sqlite3_close_v2(src);

    std::string currency = "CNY", exchangeRate = "7.0", quotaDisplay = "left";
    {
        std::ifstream sf(fs::path(profile + L"\\.cc-switch\\settings.json"), std::ios::binary);
        if (sf) {
            std::ostringstream ss;
            ss << sf.rdbuf();
            json::JsonObject so{nullptr};
            if (TryParseObjUtf8(ss.str(), so)) {
                const std::string qd = JStr(so, L"quotaDisplay");
                if (!qd.empty()) quotaDisplay = qd;
                if (json::JsonObject ud{nullptr}; JObj(so, L"usageDisplay", ud)) {
                    const std::string cur = JStr(ud, L"currency");
                    if (!cur.empty()) currency = cur;
                    if (json::JsonObject rates{nullptr}; JObj(ud, L"exchangeRates", rates) && rates.HasKey(L"CNY")) {
                        const double r = rates.GetNamedNumber(L"CNY", 7.0);
                        if (r > 0.0)
                            exchangeRate = FormatUsdDecimal(r);
                    }
                }
            }
        }
    }
    if (GetMetaLocked("currency").empty() || force) SetMetaLocked("currency", currency);
    if (GetMetaLocked("exchange_rate").empty() || force) SetMetaLocked("exchange_rate", exchangeRate);
    if (GetMetaLocked("quota_display").empty() || force) SetMetaLocked("quota_display", quotaDisplay);
    SetMetaLocked("migrated_from_cc_switch", "1");

    LoadPricingCacheLocked();
    const int backfilled = BackfillMissingCostsLocked();
    summaryMsg = "Migrated logs=" + std::to_string(copiedLogs) + ", rollups=" + std::to_string(copiedRollups) +
                 ", pricing=" + std::to_string(copiedPricing) + ", cursors=" + std::to_string(copiedSync) +
                 ", providers=" + std::to_string(copiedProviders) + ", backfilled=" + std::to_string(backfilled);
    Log(L"ai-usage: %S", summaryMsg.c_str());
    return true;
}

bool AiUsageMonitor::SyncPricingFromCcSwitchLocked(int& outAdded)
{
    outAdded = 0;
    if (!db_)
        return false;
    const std::wstring profile = KnownProfileDir();
    if (profile.empty())
        return false;
    const std::wstring srcDbPath = profile + L"\\.cc-switch\\cc-switch.db";
    if (!fs::exists(fs::path(srcDbPath)))
        return false;

    sqlite3* src = nullptr;
    if (sqlite3_open_v2(Narrow(srcDbPath).c_str(), &src, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK || !src) {
        if (src)
            sqlite3_close_v2(src);
        return false;
    }

    if (TableExistsInDb(src, "model_pricing")) {
        ExecSql(db_, "BEGIN IMMEDIATE;");
        Stmt q(src, "SELECT model_id, display_name, input_cost_per_million, output_cost_per_million, "
                    "cache_read_cost_per_million, cache_creation_cost_per_million FROM model_pricing");
        Stmt ins(db_, "INSERT OR IGNORE INTO model_pricing(model_id, display_name, input_cost_per_million, "
                      "output_cost_per_million, cache_read_cost_per_million, cache_creation_cost_per_million) "
                      "VALUES(?1, ?2, ?3, ?4, ?5, ?6)");
        if (q && ins) {
            while (sqlite3_step(q.ptr) == SQLITE_ROW) {
                sqlite3_reset(ins.ptr);
                ins.BindText(1, q.ColText(0));
                ins.BindText(2, q.ColText(1));
                ins.BindText(3, q.ColText(2));
                ins.BindText(4, q.ColText(3));
                ins.BindText(5, q.ColText(4));
                ins.BindText(6, q.ColText(5));
                if (sqlite3_step(ins.ptr) == SQLITE_DONE)
                    outAdded += sqlite3_changes(db_);
            }
        }
        ExecSql(db_, "COMMIT;");
    }

    sqlite3_close_v2(src);
    return true;
}

int AiUsageMonitor::BackfillMissingCostsLocked()
{
    if (!db_ || pricing_.empty())
        return 0;

    struct PendingRow {
        std::string requestId;
        double inCost = 0.0;
        double outCost = 0.0;
        double crCost = 0.0;
        double ccCost = 0.0;
        double totalCost = 0.0;
        std::string pricingModel;
    };
    std::vector<PendingRow> updates;

    {
        Stmt q(db_, "SELECT request_id, model, input_tokens, output_tokens, cache_read_tokens, "
                    "cache_creation_tokens, COALESCE(input_token_semantics, 0) "
                    "FROM request_logs "
                    "WHERE (pricing_model IS NULL OR pricing_model='') AND CAST(total_cost_usd AS REAL)=0.0");
        if (!q)
            return 0;
        while (sqlite3_step(q.ptr) == SQLITE_ROW) {
            const std::string reqId = q.ColText(0);
            const std::string model = q.ColText(1);
            std::string matchedModel;
            const PricingEntry* p = FindPricingLocked(model, matchedModel);
            if (!p)
                continue;
            const int64_t inTok = q.ColInt64(2);
            const int64_t outTok = q.ColInt64(3);
            const int64_t crTok = q.ColInt64(4);
            const int64_t ccTok = q.ColInt64(5);
            const int sem = q.ColInt(6);
            const auto cost = ai_usage_detail::CalculateUsageCost(inTok, outTok, crTok, ccTok, sem, *p);

            PendingRow r;
            r.requestId = reqId;
            r.inCost = cost.inputCost;
            r.outCost = cost.outputCost;
            r.crCost = cost.cacheReadCost;
            r.ccCost = cost.cacheCreateCost;
            r.totalCost = cost.totalCost;
            r.pricingModel = std::move(matchedModel);
            updates.push_back(std::move(r));
        }
    }

    if (updates.empty())
        return 0;

    SqliteTransaction tx(db_);
    if (!tx.Begin())
        return 0;
    int updated = 0;
    Stmt up(db_, "UPDATE request_logs SET input_cost_usd=?1, output_cost_usd=?2, cache_read_cost_usd=?3, "
                 "cache_creation_cost_usd=?4, total_cost_usd=?5, pricing_model=?6 WHERE request_id=?7");
    if (!up)
        return 0;
    for (const auto& r : updates) {
        sqlite3_reset(up.ptr);
        sqlite3_clear_bindings(up.ptr);
        up.BindText(1, FormatUsdDecimal(r.inCost));
        up.BindText(2, FormatUsdDecimal(r.outCost));
        up.BindText(3, FormatUsdDecimal(r.crCost));
        up.BindText(4, FormatUsdDecimal(r.ccCost));
        up.BindText(5, FormatUsdDecimal(r.totalCost));
        up.BindText(6, r.pricingModel);
        up.BindText(7, r.requestId);
        if (sqlite3_step(up.ptr) != SQLITE_DONE)
            return 0;
        updated += sqlite3_changes(db_);
    }
    return tx.Commit() ? updated : 0;
}

bool AiUsageMonitor::SyncPricingFromModelsDev(bool force, std::string& summaryMsg, int& outSynced, int& outBackfilled,
                                             int* outCatalogCount)
{
    summaryMsg.clear();
    outSynced = 0;
    outBackfilled = 0;
    if (outCatalogCount)
        *outCatalogCount = 0;

    if (pricingSyncInFlight_.exchange(true, std::memory_order_acq_rel)) {
        summaryMsg = "Pricing sync already running";
        return false;
    }
    ScopedAtomicFlagReset guard{pricingSyncInFlight_};

    const int64_t now = NowEpochSec();
    {
        std::lock_guard g(dbMutex_);
        if (!EnsureInitializedLocked()) {
            summaryMsg = "ai usage database unavailable";
            return false;
        }
        int ccAdded = 0;
        if (SyncPricingFromCcSwitchLocked(ccAdded) && ccAdded > 0) {
            LoadPricingCacheLocked();
            outBackfilled += BackfillMissingCostsLocked();
            outSynced += ccAdded;
        }
        const int64_t lastSync = lastModelsDevCheck_.load(std::memory_order_acquire);
        const int64_t lastTry = static_cast<int64_t>(
            std::strtoll(GetMetaLocked("models_dev_last_attempt", "0").c_str(), nullptr, 10));
        if (!force && (now - lastSync < kModelsDevSyncIntervalSec || now - lastTry < kModelsDevRetryBackoffSec))
            return true;
        SetMetaLocked("models_dev_last_attempt", std::to_string(now));
    }

    std::string body;
    DWORD httpStatus = 0;
    DWORD win32Err = 0;
    if (!FetchModelsDevCatalogHttp(body, httpStatus, win32Err)) {
        if (win32Err != 0)
            summaryMsg = "Network error while fetching models.dev (error " + std::to_string(win32Err) + ")";
        else
            summaryMsg = "models.dev returned HTTP " + std::to_string(httpStatus);
        Log(L"ai-usage: %S", summaryMsg.c_str());
        return false;
    }

    std::unordered_map<std::string, ParsedCatalogRow> catalog;
    ModelsDevStreamParser parser(body);
    if (!parser.ParseCatalog(catalog) || catalog.empty()) {
        summaryMsg = "Could not parse models.dev/api.json";
        Log(L"ai-usage: %S", summaryMsg.c_str());
        return false;
    }

    int remoteApplied = 0;
    int remoteBackfilled = 0;
    {
        std::lock_guard g(dbMutex_);
        if (!EnsureInitializedLocked()) {
            summaryMsg = "ai usage database unavailable";
            return false;
        }
        ExecSql(db_, "BEGIN IMMEDIATE;");
        Stmt upsert(db_, "INSERT OR REPLACE INTO model_pricing(model_id, display_name, input_cost_per_million, "
                         "output_cost_per_million, cache_read_cost_per_million, cache_creation_cost_per_million) "
                         "VALUES(?1, ?2, ?3, ?4, ?5, ?6)");
        Stmt insertMissing(db_, "INSERT OR IGNORE INTO model_pricing(model_id, display_name, input_cost_per_million, "
                                "output_cost_per_million, cache_read_cost_per_million, cache_creation_cost_per_million) "
                                "VALUES(?1, ?2, ?3, ?4, ?5, ?6)");
        for (const auto& kv : catalog) {
            const ParsedCatalogRow& r = kv.second;
            Stmt& st = (r.tier >= 3 && upsert) ? upsert : insertMissing;
            if (!st)
                continue;
            sqlite3_reset(st.ptr);
            st.BindText(1, r.modelId);
            st.BindText(2, r.displayName);
            st.BindText(3, FormatUsdDecimal(r.inputPerMillion));
            st.BindText(4, FormatUsdDecimal(r.outputPerMillion));
            st.BindText(5, FormatUsdDecimal(r.cacheReadPerMillion));
            st.BindText(6, FormatUsdDecimal(r.cacheCreatePerMillion));
            if (sqlite3_step(st.ptr) == SQLITE_DONE)
                remoteApplied += sqlite3_changes(db_);
        }
        const std::string latestGrok = ai_usage_detail::SelectLatestGrokModelFromCatalog(parser.GrokCandidates());
        if (!latestGrok.empty())
            SetMetaLocked("latest_grok_model", latestGrok);
        SetMetaLocked("models_dev_last_sync", std::to_string(now));
        ExecSql(db_, "COMMIT;");

        lastModelsDevCheck_.store(now, std::memory_order_release);
        LoadPricingCacheLocked();
        remoteBackfilled = BackfillMissingCostsLocked();
    }

    outSynced += remoteApplied;
    outBackfilled += remoteBackfilled;
    if (outCatalogCount)
        *outCatalogCount = static_cast<int>(catalog.size());
    summaryMsg = "Synced " + std::to_string(catalog.size()) + " models.dev entries (" +
                 std::to_string(outSynced) + " updated, " + std::to_string(outBackfilled) + " usage logs recalculated)";
    Log(L"ai-usage: %S", summaryMsg.c_str());
    return true;
}

namespace {

struct CodexParserState {
    std::string sid;
    std::string model = "gpt-6.1-sol";
    int64_t turn = 0;
    int64_t prevTotalIn = -1;
    int64_t prevTotalOut = -1;
};

struct TraceParserState {
    std::string sid;
    bool done = false;
};

struct ParsedFileBatch {
    std::vector<ai_usage_detail::ParsedUsageEvent> events;
    int64_t newByteOffset = 0;
    int64_t newLinesRead = 0;
    std::string parserState;
    bool traceDone = false;
    bool hasCommitWork = false;
};

void BuildUsageSyncKeys(const std::wstring& toolKind, const std::wstring& fullPath, std::string& outSyncKey, std::string& outAltSyncKey)
{
    const std::string utf8Path = Narrow(fullPath);
    outSyncKey = utf8Path;
    outAltSyncKey.clear();
    if (toolKind == L"agy") {
        outSyncKey = "agy:" + utf8Path;
        outAltSyncKey = "agy:" + MakeAgyFwdPath(utf8Path);
    } else if (toolKind == L"workbuddy") {
        outSyncKey = "workbuddy:v2:" + utf8Path;
        outAltSyncKey = "workbuddy:v2:" + ReplaceChar(utf8Path, '\\', '/');
    } else if (toolKind == L"codebuddy") {
        outSyncKey = "codebuddy:" + utf8Path;
        outAltSyncKey = "codebuddy:" + ReplaceChar(utf8Path, '\\', '/');
    } else if (toolKind == L"codebuddy_trace") {
        outSyncKey = "codebuddy_trace:" + utf8Path;
    }
}

void ParseAgyLine(const std::string& line, const std::string& convId, std::vector<ai_usage_detail::ParsedUsageEvent>& batch)
{
    if (line.find("\"MODEL\"") == std::string::npos || line.find("\"input_tokens\"") == std::string::npos)
        return;
    json::JsonObject o{nullptr};
    if (!TryParseObjUtf8(line, o) || JStr(o, L"source") != "MODEL")
        return;
    const std::string model = JStr(o, L"model");
    const int64_t stepIdx = JInt64(o, L"step_index", -1);
    if (model.empty() || stepIdx < 0)
        return;
    ai_usage_detail::ParsedUsageEvent ev;
    ev.requestId = "agy:" + convId + ":" + std::to_string(stepIdx);
    ev.appType = "agy";
    ev.dataSource = "agy_session";
    ev.providerId = "_agy_session";
    ev.sessionId = convId;
    ev.model = model;
    ev.inputTokens = JInt64(o, L"input_tokens", 0);
    ev.outputTokens = JInt64(o, L"output_tokens", 0);
    ev.cacheReadTokens = JInt64(o, L"cache_read_tokens", 0);
    ev.createdAt = ParseIsoUtcToEpoch(JStr(o, L"created_at"));
    ev.inputTokenSemantics = 2;
    batch.push_back(std::move(ev));
}

void ParseCodexLine(const std::string& line, CodexParserState& state, std::vector<ai_usage_detail::ParsedUsageEvent>& batch)
{
    if (line.find("\"session_meta\"") == std::string::npos &&
        line.find("\"turn_context\"") == std::string::npos &&
        line.find("\"token_count\"") == std::string::npos) {
        return;
    }
    json::JsonObject o{nullptr}, payload{nullptr};
    if (!TryParseObjUtf8(line, o) || !JObj(o, L"payload", payload))
        return;
    const std::string typ = JStr(o, L"type");
    if (typ == "session_meta") {
        const std::string id = JStr(payload, L"id", JStr(payload, L"session_id"));
        if (!id.empty())
            state.sid = id;
    } else if (typ == "turn_context") {
        const std::string m = JStr(payload, L"model");
        if (!m.empty())
            state.model = m;
    } else if (typ == "event_msg" && JStr(payload, L"type") == "token_count") {
        json::JsonObject info{nullptr}, lastU{nullptr}, totU{nullptr};
        if (!JObj(payload, L"info", info) || !JObj(info, L"last_token_usage", lastU))
            return;
        if (JObj(info, L"total_token_usage", totU)) {
            const int64_t ti = JInt64(totU, L"input_tokens", 0);
            const int64_t to = JInt64(totU, L"output_tokens", 0);
            if (ti == state.prevTotalIn && to == state.prevTotalOut)
                return;
            state.prevTotalIn = ti;
            state.prevTotalOut = to;
        }
        ++state.turn;
        ai_usage_detail::ParsedUsageEvent ev;
        ev.requestId = "codex_session:thread-v1:" + state.sid + ":" + std::to_string(state.turn);
        ev.appType = "codex";
        ev.dataSource = "codex_session";
        ev.providerId = "_codex_session";
        ev.sessionId = state.sid;
        ev.model = state.model;
        ev.inputTokens = JInt64(lastU, L"input_tokens", 0);
        ev.outputTokens = JInt64(lastU, L"output_tokens", 0);
        ev.cacheReadTokens = JInt64(lastU, L"cached_input_tokens", 0);
        ev.cacheCreateTokens = JInt64(lastU, L"cache_write_input_tokens", 0);
        ev.createdAt = ParseIsoUtcToEpoch(JStr(o, L"timestamp"));
        ev.inputTokenSemantics = 1;
        batch.push_back(std::move(ev));
    }
}

void ParseClaudeLine(const std::string& line, const std::string& fileStem, std::vector<ai_usage_detail::ParsedUsageEvent>& batch)
{
    if (line.find("\"usage\"") == std::string::npos || line.find("\"assistant\"") == std::string::npos)
        return;
    json::JsonObject o{nullptr}, msg{nullptr}, usage{nullptr};
    if (!TryParseObjUtf8(line, o) || !JObj(o, L"message", msg) || !JObj(msg, L"usage", usage))
        return;
    const std::string mid = JStr(msg, L"id");
    const std::string model = JStr(msg, L"model");
    if (mid.empty() || model.empty())
        return;
    ai_usage_detail::ParsedUsageEvent ev;
    ev.requestId = "session:" + mid;
    ev.appType = "claude";
    ev.dataSource = "session_log";
    ev.sessionId = JStr(o, L"sessionId", fileStem);
    ev.model = model;
    ev.inputTokens = JInt64(usage, L"input_tokens", 0);
    ev.outputTokens = JInt64(usage, L"output_tokens", 0);
    ev.cacheReadTokens = JInt64(usage, L"cache_read_input_tokens", 0);
    ev.cacheCreateTokens = JInt64(usage, L"cache_creation_input_tokens", 0);
    ev.createdAt = ParseIsoUtcToEpoch(JStr(o, L"timestamp"));
    ev.inputTokenSemantics = 0;
    batch.push_back(std::move(ev));
}

void ParseBuddySessionLine(const std::string& line, bool isWorkbuddy, const std::string& fileStem,
                           std::vector<ai_usage_detail::ParsedUsageEvent>& batch)
{
    if (line.find("\"rawUsage\"") == std::string::npos)
        return;
    json::JsonObject o{nullptr}, pd{nullptr}, ru{nullptr};
    if (!TryParseObjUtf8(line, o) || !JObj(o, L"providerData", pd) || !JObj(pd, L"rawUsage", ru))
        return;
    const std::string model = JStr(pd, L"requestModelId", JStr(pd, L"model"));
    if (model.empty())
        return;
    const int64_t promptTok = JInt64(ru, L"prompt_tokens", 0);
    const int64_t cached = std::max(JInt64(ru, L"prompt_cache_hit_tokens", 0), JInt64(ru, L"cached_tokens", 0));
    int64_t miss = JInt64(ru, L"prompt_cache_miss_tokens", -1);
    if (miss < 0)
        miss = std::max<int64_t>(0, promptTok - cached);
    const int64_t comp = JInt64(ru, L"completion_tokens", 0);
    const int64_t tsMs = JInt64(o, L"timestamp", 0);
    const int64_t tsSec = tsMs > 100'000'000'000LL ? (tsMs / 1000) : tsMs;

    ai_usage_detail::ParsedUsageEvent ev;
    if (isWorkbuddy) {
        const std::string entryId = JStr(o, L"id", JStr(pd, L"messageId"));
        if (entryId.empty())
            return;
        ev.requestId = "workbuddy:" + fileStem + ":" + entryId;
        ev.appType = "workbuddy";
        ev.dataSource = "workbuddy_session";
        ev.providerId = "_workbuddy_session";
    } else {
        const std::string msgId = JStr(pd, L"messageId", JStr(o, L"id"));
        const int64_t stepSeq = JInt64(pd, L"stepSeq", 1);
        if (msgId.empty())
            return;
        ev.requestId = "codebuddy:" + fileStem + ":" + msgId + ":" + std::to_string(stepSeq);
        ev.appType = "codebuddy";
        ev.dataSource = "codebuddy_session";
        ev.providerId = "_codebuddy_session";
    }
    ev.sessionId = fileStem;
    ev.model = model;
    ev.inputTokens = miss;
    ev.outputTokens = comp;
    ev.cacheReadTokens = cached;
    ev.cacheCreateTokens = JInt64(ru, L"cache_creation_input_tokens", 0);
    ev.createdAt = tsSec;
    ev.inputTokenSemantics = 2;
    batch.push_back(std::move(ev));
}

void ParseCodeBuddyTraceLine(const std::string& line, const std::string& fileStem, TraceParserState& state,
                             std::vector<ai_usage_detail::ParsedUsageEvent>& batch)
{
    if (line.find("\"trace_start\"") != std::string::npos) {
        json::JsonObject o{nullptr}, tr{nullptr}, ag{nullptr};
        if (TryParseObjUtf8(line, o) && JObj(o, L"trace", tr) && JObj(tr, L"agent", ag)) {
            const std::string sid = JStr(ag, L"sessionId");
            if (!sid.empty())
                state.sid = sid;
        }
        return;
    }
    if (line.find("\"trace_end\"") != std::string::npos) {
        json::JsonObject o{nullptr};
        if (TryParseObjUtf8(line, o) && JStr(o, L"type") == "trace_end")
            state.done = true;
        return;
    }
    if (line.find("\"span_end\"") == std::string::npos || line.find("\"generation\"") == std::string::npos)
        return;
    json::JsonObject o{nullptr}, sp{nullptr};
    if (!TryParseObjUtf8(line, o) || !JObj(o, L"span", sp) || JStr(sp, L"type") != "generation")
        return;
    const std::string spanId = JStr(sp, L"spanId");
    const std::string model = JStr(sp, L"model");
    if (spanId.empty() || model.empty())
        return;
    ai_usage_detail::ParsedUsageEvent ev;
    ev.requestId = "codebuddy-trace:" + spanId;
    ev.appType = "codebuddy";
    ev.dataSource = "codebuddy_trace";
    ev.providerId = "_codebuddy_session";
    ev.sessionId = !state.sid.empty() ? state.sid : JStr(sp, L"traceId", fileStem);
    ev.model = model;
    ev.inputTokens = JInt64(sp, L"inputTokens", 0);
    ev.outputTokens = JInt64(sp, L"outputTokens", 0);
    if (ev.inputTokens <= 0 && ev.outputTokens <= 0)
        return;
    ev.latencyMs = JInt64(sp, L"duration", 0);
    ev.statusCode = (JStr(sp, L"status") == "ok") ? 200 : 500;
    ev.createdAt = ParseIsoUtcToEpoch(JStr(sp, L"startedAt"));
    ev.inputTokenSemantics = 2;
    batch.push_back(std::move(ev));
}

void ParseGrokLine(const std::string& line, const std::string& fileStem, std::vector<ai_usage_detail::ParsedUsageEvent>& batch)
{
    if (line.find("\"turn_completed\"") == std::string::npos)
        return;
    json::JsonObject o{nullptr}, params{nullptr}, upd{nullptr}, usage{nullptr};
    if (!TryParseObjUtf8(line, o) || !JObj(o, L"params", params) || !JObj(params, L"update", upd) ||
        JStr(upd, L"sessionUpdate") != "turn_completed" || !JObj(upd, L"usage", usage)) {
        return;
    }
    const std::string sid = JStr(params, L"sessionId", fileStem);
    const std::string promptId = JStr(upd, L"prompt_id");
    const int64_t ts = JInt64(o, L"timestamp", 0);
    const int64_t lat = JInt64(usage, L"apiDurationMs", 0);
    json::JsonObject mu{nullptr};
    if (!JObj(usage, L"modelUsage", mu))
        return;
    for (const auto& kv : mu) {
        if (kv.Value().ValueType() != json::JsonValueType::Object)
            continue;
        const auto mObj = kv.Value().GetObject();
        const std::string model = Narrow(std::wstring(kv.Key()));
        ai_usage_detail::ParsedUsageEvent ev;
        ev.requestId = "grok_session:" + sid + ":" + promptId + ":" + model;
        ev.appType = "grokbuild";
        ev.dataSource = "grok_session";
        ev.providerId = "_grok_session";
        ev.sessionId = sid;
        ev.model = model;
        ev.inputTokens = JInt64(mObj, L"inputTokens", 0);
        ev.outputTokens = JInt64(mObj, L"outputTokens", 0);
        ev.cacheReadTokens = JInt64(mObj, L"cachedReadTokens", 0);
        ev.cacheCreateTokens = JInt64(mObj, L"cacheCreationTokens", 0);
        ev.latencyMs = JInt64(mObj, L"apiDurationMs", lat);
        ev.createdAt = ts;
        ev.inputTokenSemantics = 1;
        batch.push_back(std::move(ev));
    }
}

void DispatchParsedLine(const std::wstring& toolKind, const std::string& line, const std::string& convId,
                        const std::string& fileStem, CodexParserState& codex, TraceParserState& trace,
                        std::vector<ai_usage_detail::ParsedUsageEvent>& batch)
{
    if (line.empty() || line.front() != '{')
        return;
    if (toolKind == L"agy")
        ParseAgyLine(line, convId, batch);
    else if (toolKind == L"codex")
        ParseCodexLine(line, codex, batch);
    else if (toolKind == L"claude")
        ParseClaudeLine(line, fileStem, batch);
    else if (toolKind == L"workbuddy" || toolKind == L"codebuddy")
        ParseBuddySessionLine(line, toolKind == L"workbuddy", fileStem, batch);
    else if (toolKind == L"codebuddy_trace")
        ParseCodeBuddyTraceLine(line, fileStem, trace, batch);
    else if (toolKind == L"grok")
        ParseGrokLine(line, fileStem, batch);
}

ParsedFileBatch ParseUsageFileUnlocked(const std::wstring& toolKind, const std::wstring& fullPath, int64_t fileSize,
                                       bool foundExisting, int64_t lastByte, int64_t lastLine, const std::string& prevParserState,
                                       const std::atomic_bool* stopping)
{
    ParsedFileBatch out;
    out.parserState = prevParserState;

    TraceParserState traceState;
    if (toolKind == L"codebuddy_trace" && !prevParserState.empty() && prevParserState.front() == '{') {
        json::JsonObject ps{nullptr};
        if (TryParseObjUtf8(prevParserState, ps)) {
            traceState.sid = JStr(ps, L"sid");
            traceState.done = (JInt64(ps, L"done", 0) != 0);
        }
    }
    out.traceDone = traceState.done;

    if (lastByte > fileSize) {
        lastByte = 0;
        lastLine = 0;
    }

    std::ifstream in(fs::path(fullPath), std::ios::binary);
    if (!in)
        return out;

    int64_t curOffset = lastByte;
    int64_t linesRead = lastLine;
    bool migratedCursor = false;

    if (curOffset > 0) {
        in.seekg(static_cast<std::streamoff>(curOffset), std::ios::beg);
    } else if (foundExisting && lastLine > 0) {
        std::string skipped;
        int64_t count = 0;
        while (count < lastLine && std::getline(in, skipped))
            ++count;
        curOffset = static_cast<int64_t>(in.tellg());
        linesRead = count;
        if (curOffset < 0 || curOffset >= fileSize) {
            out.newByteOffset = fileSize;
            out.newLinesRead = count;
            out.hasCommitWork = true;
            return out;
        }
        migratedCursor = true;
    }

    CodexParserState codexState;
    codexState.sid = ExtractSessionUuidFromPath(fullPath);
    if (toolKind == L"codex" && !prevParserState.empty() && prevParserState.front() == '{') {
        json::JsonObject ps{nullptr};
        if (TryParseObjUtf8(prevParserState, ps)) {
            const std::string s = JStr(ps, L"sid");
            if (!s.empty())
                codexState.sid = s;
            const std::string m = JStr(ps, L"model");
            if (!m.empty())
                codexState.model = m;
            codexState.turn = JInt64(ps, L"turn", 0);
            codexState.prevTotalIn = JInt64(ps, L"prevIn", -1);
            codexState.prevTotalOut = JInt64(ps, L"prevOut", -1);
        }
    }

    std::string convId;
    if (toolKind == L"agy") {
        const fs::path p(fullPath);
        convId = Narrow(p.parent_path().parent_path().parent_path().filename().wstring());
    }
    const std::string fileStem = Narrow(fs::path(fullPath).stem().wstring());

    constexpr int64_t kReadChunkBytes = 16 * 1024 * 1024;
    constexpr int64_t kSkipStepBytes = 1024 * 1024;
    constexpr int64_t kMaxPassBytes = 64 * 1024 * 1024;
    const int64_t initialOffset = curOffset;
    int64_t processedBytes = 0;
    std::vector<char> buf;

    while (curOffset < fileSize && processedBytes < kMaxPassBytes && (!stopping || !stopping->load(std::memory_order_acquire))) {
        const int64_t toRead = std::min<int64_t>(fileSize - curOffset, kReadChunkBytes);
        buf.resize(static_cast<size_t>(toRead));
        in.clear();
        in.seekg(static_cast<std::streamoff>(curOffset), std::ios::beg);
        in.read(buf.data(), static_cast<std::streamsize>(toRead));
        const size_t bytesRead = static_cast<size_t>(in.gcount());
        if (bytesRead == 0)
            break;

        size_t lastNl = std::string::npos;
        for (size_t i = bytesRead; i > 0; --i) {
            if (buf[i - 1] == '\n') {
                lastNl = i - 1;
                break;
            }
        }

        if (lastNl == std::string::npos) {
            // Partial line < 16 MiB at EOF: wait for trailing newline on next wake.
            if (bytesRead < static_cast<size_t>(kReadChunkBytes))
                break;

            // Single line >= 16 MiB: scan forward in 1 MiB steps without buffering the oversized blob.
            int64_t scanPos = curOffset + static_cast<int64_t>(bytesRead);
            int64_t foundNlOffset = -1;
            std::vector<char> skipBuf(static_cast<size_t>(kSkipStepBytes));
            while (scanPos < fileSize && (!stopping || !stopping->load(std::memory_order_acquire))) {
                const int64_t stepRead = std::min<int64_t>(fileSize - scanPos, kSkipStepBytes);
                in.clear();
                in.seekg(static_cast<std::streamoff>(scanPos), std::ios::beg);
                in.read(skipBuf.data(), static_cast<std::streamsize>(stepRead));
                const size_t got = static_cast<size_t>(in.gcount());
                if (got == 0)
                    break;
                if (const void* nlPtr = std::memchr(skipBuf.data(), '\n', got)) {
                    foundNlOffset = scanPos + static_cast<int64_t>(static_cast<const char*>(nlPtr) - skipBuf.data());
                    break;
                }
                scanPos += static_cast<int64_t>(got);
            }
            if (foundNlOffset < 0)
                break;

            const int64_t skippedBytes = (foundNlOffset + 1) - curOffset;
            Log(L"ai-usage: skipped oversized line (%lld bytes) in %s", skippedBytes, fullPath.c_str());
            ++linesRead;
            curOffset = foundNlOffset + 1;
            processedBytes += skippedBytes;
            continue;
        }

        size_t pos = 0;
        while (pos <= lastNl) {
            size_t nl = pos;
            while (nl <= lastNl && buf[nl] != '\n')
                ++nl;
            size_t len = nl - pos;
            if (len > 0 && buf[pos + len - 1] == '\r')
                --len;
            const std::string line(buf.data() + pos, len);
            pos = nl + 1;
            ++linesRead;
            DispatchParsedLine(toolKind, line, convId, fileStem, codexState, traceState, out.events);
        }

        const int64_t advance = static_cast<int64_t>(lastNl + 1);
        curOffset += advance;
        processedBytes += advance;
    }

    if (curOffset == initialOffset && !migratedCursor)
        return out;

    if (toolKind == L"codex") {
        json::JsonObject ps;
        ps.SetNamedValue(L"sid", json::JsonValue::CreateStringValue(Widen(codexState.sid)));
        ps.SetNamedValue(L"model", json::JsonValue::CreateStringValue(Widen(codexState.model)));
        ps.SetNamedValue(L"turn", json::JsonValue::CreateNumberValue(static_cast<double>(codexState.turn)));
        ps.SetNamedValue(L"prevIn", json::JsonValue::CreateNumberValue(static_cast<double>(codexState.prevTotalIn)));
        ps.SetNamedValue(L"prevOut", json::JsonValue::CreateNumberValue(static_cast<double>(codexState.prevTotalOut)));
        out.parserState = Narrow(std::wstring(ps.Stringify()));
    } else if (toolKind == L"codebuddy_trace") {
        json::JsonObject ps;
        ps.SetNamedValue(L"sid", json::JsonValue::CreateStringValue(Widen(traceState.sid)));
        ps.SetNamedValue(L"done", json::JsonValue::CreateNumberValue(traceState.done ? 1.0 : 0.0));
        out.parserState = Narrow(std::wstring(ps.Stringify()));
    }

    out.newByteOffset = curOffset;
    out.newLinesRead = linesRead;
    out.traceDone = traceState.done;
    out.hasCommitWork = true;
    return out;
}

bool InsertUsageEventWithStmtLocked(sqlite3* db, const std::map<std::string, ai_usage_detail::PricingEntry>& pricing,
                                    const ai_usage_detail::ParsedUsageEvent& ev, Stmt& insLog, Stmt& insDedup,
                                    bool& outInsertedRow)
{
    outInsertedRow = false;
    if (ev.requestId.empty() || ev.model.empty())
        return true;

    std::string pricingModel;
    const auto* p = FindPricingInMap(pricing, ev.model, pricingModel);
    const auto cost = p
        ? ai_usage_detail::CalculateUsageCost(ev.inputTokens, ev.outputTokens, ev.cacheReadTokens,
                                                ev.cacheCreateTokens, ev.inputTokenSemantics, *p)
        : ai_usage_detail::ComputedUsageCost{};

    sqlite3_reset(insLog.ptr);
    sqlite3_clear_bindings(insLog.ptr);
    insLog.BindText(1, ev.requestId);
    insLog.BindText(2, ev.providerId);
    insLog.BindText(3, ev.appType);
    insLog.BindText(4, ev.model);
    insLog.BindText(5, ev.model);
    insLog.BindInt64(6, ev.inputTokens);
    insLog.BindInt64(7, ev.outputTokens);
    insLog.BindInt64(8, ev.cacheReadTokens);
    insLog.BindInt64(9, ev.cacheCreateTokens);
    insLog.BindText(10, FormatUsdDecimal(cost.inputCost));
    insLog.BindText(11, FormatUsdDecimal(cost.outputCost));
    insLog.BindText(12, FormatUsdDecimal(cost.cacheReadCost));
    insLog.BindText(13, FormatUsdDecimal(cost.cacheCreateCost));
    insLog.BindText(14, FormatUsdDecimal(cost.totalCost));
    insLog.BindInt64(15, ev.latencyMs);
    insLog.BindInt(16, ev.statusCode);
    insLog.BindText(17, ev.sessionId);
    insLog.BindText(18, ev.dataSource);
    insLog.BindInt64(19, ev.createdAt > 0 ? ev.createdAt : NowEpochSec());
    insLog.BindText(20, pricingModel);
    insLog.BindInt(21, ev.inputTokenSemantics);

    if (sqlite3_step(insLog.ptr) != SQLITE_DONE)
        return false;

    if (sqlite3_changes(db) > 0) {
        outInsertedRow = true;
        if (!ev.sessionId.empty()) {
            sqlite3_reset(insDedup.ptr);
            sqlite3_clear_bindings(insDedup.ptr);
            insDedup.BindText(1, ev.dataSource);
            insDedup.BindText(2, ev.requestId);
            insDedup.BindText(3, ev.requestId);
            if (sqlite3_step(insDedup.ptr) != SQLITE_DONE)
                return false;
        }
    }
    return true;
}

} // namespace

bool AiUsageMonitor::ScanFileThreeStage(sqlite3* db, std::mutex* dbMutex, bool* initializedFlag,
                                          const std::map<std::string, PricingEntry>& pricing,
                                          const std::atomic_bool* stopping, const std::wstring& toolKind,
                                          const std::wstring& fullPath, int64_t fileSize, int64_t mtimeSec,
                                          bool& outTraceDone, int* outInsertedCount)
{
    if (outInsertedCount)
        *outInsertedCount = 0;
    outTraceDone = false;
    if (fileSize <= 0)
        return true;

    std::string syncKey;
    std::string altSyncKey;
    BuildUsageSyncKeys(toolKind, fullPath, syncKey, altSyncKey);

    // Stage A: brief db read to inspect sync cursor without holding lock across file I/O.
    int64_t lastMod = 0, lastLine = 0, lastByte = 0;
    std::string parserState;
    bool foundExisting = false;
    {
        std::unique_lock<std::mutex> lk;
        if (dbMutex)
            lk = std::unique_lock<std::mutex>(*dbMutex);
        if (!db || (initializedFlag && !*initializedFlag))
            return false;

        Stmt st(db, "SELECT file_path, last_modified, last_line_offset, COALESCE(last_byte_offset, 0), COALESCE(parser_state, '') "
                    "FROM session_log_sync WHERE file_path=?1 OR file_path=?2 LIMIT 1");
        if (!st)
            return false;
        st.BindText(1, syncKey);
        st.BindText(2, altSyncKey.empty() ? syncKey : altSyncKey);
        if (sqlite3_step(st.ptr) == SQLITE_ROW) {
            foundExisting = true;
            syncKey = st.ColText(0);
            lastMod = st.ColInt64(1);
            lastLine = st.ColInt64(2);
            lastByte = st.ColInt64(3);
            parserState = st.ColText(4);
        }
    }

    if (toolKind == L"codebuddy_trace" && !parserState.empty() && parserState.front() == '{') {
        json::JsonObject ps{nullptr};
        if (TryParseObjUtf8(parserState, ps))
            outTraceDone = (JInt64(ps, L"done", 0) != 0);
    }

    if (foundExisting && lastByte >= fileSize && lastMod >= mtimeSec)
        return true;
    if (foundExisting && lastByte > 0 && lastByte == fileSize)
        return true;

    // Stage B: unlocked chunked file read and JSON line parsing.
    ParsedFileBatch parsed = ParseUsageFileUnlocked(toolKind, fullPath, fileSize, foundExisting,
                                                    lastByte, lastLine, parserState, stopping);
    outTraceDone = parsed.traceDone;
    if (!parsed.hasCommitWork)
        return true;

    // Stage C: atomic DB commit with prepared Stmt reuse and RAII rollback on error.
    std::unique_lock<std::mutex> lk;
    if (dbMutex)
        lk = std::unique_lock<std::mutex>(*dbMutex);
    if (!db || (initializedFlag && !*initializedFlag))
        return false;

    std::string activeClaudeProv;
    if (toolKind == L"claude" && !parsed.events.empty()) {
        Stmt pq(db, "SELECT id FROM providers WHERE app_type='claude' AND is_current=1 LIMIT 1");
        if (pq && sqlite3_step(pq.ptr) == SQLITE_ROW)
            activeClaudeProv = pq.ColText(0);
        if (activeClaudeProv.empty())
            activeClaudeProv = "local";
    }

    SqliteTransaction tx(db);
    if (!tx.Begin())
        return false;

    int insertedCount = 0;
    if (!parsed.events.empty()) {
        Stmt insLog(db, "INSERT OR IGNORE INTO request_logs(request_id, provider_id, app_type, model, request_model, "
                        "input_tokens, output_tokens, cache_read_tokens, cache_creation_tokens, "
                        "input_cost_usd, output_cost_usd, cache_read_cost_usd, cache_creation_cost_usd, total_cost_usd, "
                        "latency_ms, status_code, session_id, data_source, created_at, pricing_model, input_token_semantics) "
                        "VALUES(?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11,?12,?13,?14,?15,?16,?17,?18,?19,?20,?21)");
        Stmt insDedup(db, "INSERT OR IGNORE INTO session_usage_dedup(data_source, request_id, semantic_id) VALUES(?1,?2,?3)");
        if (!insLog || !insDedup)
            return false;

        for (auto& ev : parsed.events) {
            if (ev.providerId.empty())
                ev.providerId = activeClaudeProv;
            bool rowInserted = false;
            if (!InsertUsageEventWithStmtLocked(db, pricing, ev, insLog, insDedup, rowInserted))
                return false;
            if (rowInserted)
                ++insertedCount;
        }
    }

    Stmt up(db, "INSERT OR REPLACE INTO session_log_sync(file_path, last_modified, last_line_offset, "
                "last_synced_at, last_byte_offset, parser_state) VALUES(?1,?2,?3,?4,?5,?6)");
    if (!up)
        return false;
    up.BindText(1, syncKey);
    up.BindInt64(2, mtimeSec);
    up.BindInt64(3, parsed.newLinesRead);
    up.BindInt64(4, NowEpochSec());
    up.BindInt64(5, parsed.newByteOffset);
    up.BindText(6, parsed.parserState);
    if (sqlite3_step(up.ptr) != SQLITE_DONE)
        return false;

    if (!tx.Commit())
        return false;

    if (outInsertedCount)
        *outInsertedCount = insertedCount;
    return true;
}

bool AiUsageMonitor::ScanFileUnlocked(const std::wstring& toolKind, const std::wstring& fullPath, int64_t fileSize, int64_t mtimeSec)
{
    bool traceDone = false;
    int insertedCount = 0;
    const bool ok = ScanFileThreeStage(db_, &dbMutex_, &initialized_, pricing_, &stopping_,
                                       toolKind, fullPath, fileSize, mtimeSec, traceDone, &insertedCount);
    if (ok && toolKind == L"codebuddy_trace") {
        // Appending to an existing file does not touch the pid directory's write time, so a trace
        // that is still open is tracked by path and re-checked instead of relying on the window.
        if (traceDone)
            pendingTraceFiles_.erase(fullPath);
        else
            pendingTraceFiles_.insert(fullPath);
    }
    return ok && insertedCount > 0;
}

void AiUsageMonitor::RecheckPendingTracesUnlocked()
{
    if (pendingTraceFiles_.empty())
        return;
    const int64_t nowSec = NowEpochSec();
    const std::vector<std::wstring> recheck(pendingTraceFiles_.begin(), pendingTraceFiles_.end());
    for (const auto& pending : recheck) {
        if (stopping_.load(std::memory_order_acquire))
            break;
        WIN32_FILE_ATTRIBUTE_DATA pfd{};
        if (!GetFileAttributesExW(pending.c_str(), GetFileExInfoStandard, &pfd)) {
            pendingTraceFiles_.erase(pending);
            continue;
        }
        const int64_t pmtime = FileTimeToEpochSec(pfd.ftLastWriteTime);
        if (nowSec - pmtime > kTracePendingMaxIdleSec) {
            pendingTraceFiles_.erase(pending); // abandoned before trace_end
            continue;
        }
        const int64_t psize = (static_cast<int64_t>(pfd.nFileSizeHigh) << 32) | static_cast<int64_t>(pfd.nFileSizeLow);
        ScanFileUnlocked(L"codebuddy_trace", pending, psize, pmtime);
    }
}

bool AiUsageMonitor::ScanSingleRootUnlocked(const RootWatchSpec& r, bool applyLimit, ULONGLONG startTick)
{
    std::error_code ec;
    const bool isTraceRoot = (wcscmp(r.toolKind, L"codebuddy_trace") == 0);
    if (!fs::exists(fs::path(r.dir), ec)) {
        if (isTraceRoot)
            traceBackfillPending_.store(false, std::memory_order_release);
        return true;
    }

    bool traceWindowed = false;
    ULONGLONG traceStartTick = 0;
    if (isTraceRoot) {
        {
            std::lock_guard g(dbMutex_);
            if (!db_ || !initialized_)
                return false;
            traceWindowed = (GetMetaLocked("codebuddy_trace_backfilled") == "1");
        }
        traceStartTick = GetTickCount64();
        RecheckPendingTracesUnlocked();
    }

    const fs::path rootPath(r.dir);
    for (fs::recursive_directory_iterator it(rootPath, fs::directory_options::skip_permission_denied, ec), end;
         it != end && !ec; it.increment(ec)) {
        if (stopping_.load(std::memory_order_acquire))
            return false;
        if (isTraceRoot && it->is_directory(ec)) {
            const std::wstring dirName = it->path().filename().wstring();
            bool skip = (dirName == L"payloads");
            if (!skip && traceWindowed && it.depth() == 0) {
                WIN32_FILE_ATTRIBUTE_DATA dfd{};
                if (GetFileAttributesExW(it->path().c_str(), GetFileExInfoStandard, &dfd) &&
                    NowEpochSec() - FileTimeToEpochSec(dfd.ftLastWriteTime) > kTraceDirWindowSec)
                    skip = true;
            }
            if (skip)
                it.disable_recursion_pending();
            continue;
        }
        if (!it->is_regular_file(ec))
            continue;

        const std::wstring full = it->path().wstring();
        const std::wstring rel = it->path().lexically_relative(rootPath).wstring();
        if (!ai_usage_detail::IsTargetRelativeUsagePath(r.toolKind, rel))
            continue;

        WIN32_FILE_ATTRIBUTE_DATA fad{};
        if (!GetFileAttributesExW(full.c_str(), GetFileExInfoStandard, &fad))
            continue;
        const int64_t fsize = (static_cast<int64_t>(fad.nFileSizeHigh) << 32) | static_cast<int64_t>(fad.nFileSizeLow);
        const int64_t mtime = FileTimeToEpochSec(fad.ftLastWriteTime);
        ScanFileUnlocked(r.toolKind, full, fsize, mtime);

        if (isTraceRoot && !traceWindowed && (GetTickCount64() - traceStartTick) > 2500)
            return false;
        if (applyLimit && (GetTickCount64() - startTick) > 2500)
            return false;
    }

    if (isTraceRoot && !ec && !stopping_.load(std::memory_order_acquire)) {
        traceBackfillPending_.store(false, std::memory_order_release);
        if (!traceWindowed) {
            std::lock_guard g(dbMutex_);
            if (db_ && initialized_)
                SetMetaLocked("codebuddy_trace_backfilled", "1");
        }
    }
    return true;
}

void AiUsageMonitor::SyncCursorLocalDbUnlocked(bool applyLimit)
{
    const std::wstring dbPath = CursorStateDbPath();
    if (dbPath.empty()) {
        cursorBackfillPending_.store(false, std::memory_order_release);
        return;
    }

    auto fileSig = [](const std::wstring& p) -> std::string {
        WIN32_FILE_ATTRIBUTE_DATA fad{};
        if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &fad) ||
            (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            return "0:0";
        }
        const uint64_t sz = (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | static_cast<uint64_t>(fad.nFileSizeLow);
        const uint64_t mt = (static_cast<uint64_t>(fad.ftLastWriteTime.dwHighDateTime) << 32) | static_cast<uint64_t>(fad.ftLastWriteTime.dwLowDateTime);
        return std::to_string(sz) + ":" + std::to_string(mt);
    };

    const std::string dbSig = fileSig(dbPath);
    if (dbSig == "0:0") {
        cursorBackfillPending_.store(false, std::memory_order_release);
        return;
    }
    const std::string fullSig = dbSig + "|" + fileSig(dbPath + L"-wal");

    int64_t watermark = 0;
    std::string savedSig;
    {
        std::lock_guard g(dbMutex_);
        if (!db_ || !initialized_)
            return;
        savedSig = GetMetaLocked("cursor_local_sig");
        if (!savedSig.empty() && savedSig == fullSig) {
            cursorBackfillPending_.store(false, std::memory_order_release);
            return;
        }
        watermark = std::max<int64_t>(0, std::strtoll(GetMetaLocked("cursor_local_watermark_rowid", "0").c_str(), nullptr, 10));
    }

    struct ReadOnlySqlite {
        sqlite3* ptr = nullptr;
        ~ReadOnlySqlite()
        {
            if (ptr)
                sqlite3_close_v2(ptr);
        }
    };

    auto openAndMaxRowid = [&](bool immutable, ReadOnlySqlite& outDb, int64_t& outMaxRowid) -> bool {
        outDb.ptr = nullptr;
        const std::string uri = MakeSqliteReadUri(dbPath, immutable);
        if (sqlite3_open_v2(uri.c_str(), &outDb.ptr, SQLITE_OPEN_READONLY | SQLITE_OPEN_URI, nullptr) != SQLITE_OK || !outDb.ptr) {
            if (outDb.ptr) {
                sqlite3_close_v2(outDb.ptr);
                outDb.ptr = nullptr;
            }
            return false;
        }
        sqlite3_busy_timeout(outDb.ptr, 250);
        Stmt maxSt(outDb.ptr, "SELECT COALESCE(MAX(rowid), 0) FROM cursorDiskKV");
        if (!maxSt || sqlite3_step(maxSt.ptr) != SQLITE_ROW) {
            sqlite3_close_v2(outDb.ptr);
            outDb.ptr = nullptr;
            return false;
        }
        outMaxRowid = maxSt.ColInt64(0);
        return true;
    };

    ReadOnlySqlite cursorDb;
    int64_t maxTableRowid = 0;
    if (!openAndMaxRowid(false, cursorDb, maxTableRowid)) {
        if (!openAndMaxRowid(true, cursorDb, maxTableRowid))
            return;
    }

    if (maxTableRowid <= watermark) {
        std::lock_guard g(dbMutex_);
        if (db_ && initialized_)
            SetMetaLocked("cursor_local_sig", fullSig);
        cursorBackfillPending_.store(false, std::memory_order_release);
        return;
    }

    constexpr int kBatchSize = 500;
    const ULONGLONG startTick = GetTickCount64();
    bool reachedEnd = false;

    Stmt qSt(cursorDb.ptr, "SELECT rowid, key, value FROM cursorDiskKV "
                           "WHERE rowid > ?1 AND key >= 'bubbleId:' AND key < 'bubbleId;' "
                           "ORDER BY rowid ASC LIMIT 500");
    if (!qSt)
        return;

    while (!stopping_.load(std::memory_order_acquire)) {
        sqlite3_reset(qSt.ptr);
        sqlite3_clear_bindings(qSt.ptr);
        qSt.BindInt64(1, watermark);

        std::vector<ai_usage_detail::ParsedUsageEvent> events;
        int rowCount = 0;
        int64_t batchMaxRowid = watermark;

        int rc = SQLITE_OK;
        while ((rc = sqlite3_step(qSt.ptr)) == SQLITE_ROW) {
            ++rowCount;
            const int64_t rid = qSt.ColInt64(0);
            if (rid > batchMaxRowid)
                batchMaxRowid = rid;
            const std::string key = qSt.ColText(1);
            const std::string val = qSt.ColText(2);
            json::JsonObject o{nullptr};
            if (val.empty() || !TryParseObjUtf8(val, o))
                continue;

            const int64_t bType = JInt64(o, L"type", 0);
            int64_t inTok = 0, outTok = 0;
            if (json::JsonObject tc{nullptr}; JObj(o, L"tokenCount", tc)) {
                inTok = std::max<int64_t>(0, JInt64(tc, L"inputTokens", 0));
                outTok = std::max<int64_t>(0, JInt64(tc, L"outputTokens", 0));
            }
            if (bType != 1 && inTok == 0 && outTok == 0)
                continue;

            int64_t createdAt = 0;
            if (o.HasKey(L"createdAt")) {
                const auto cv = o.GetNamedValue(L"createdAt");
                if (cv.ValueType() == json::JsonValueType::String)
                    createdAt = ParseCursorTimestamp(Narrow(std::wstring(cv.GetString())));
                else if (cv.ValueType() == json::JsonValueType::Number) {
                    const double n = cv.GetNumber();
                    if (std::isfinite(n) && n > 1'000'000'000.0)
                        createdAt = (n > 10'000'000'000.0) ? static_cast<int64_t>(n / 1000.0) : static_cast<int64_t>(n);
                }
            }
            if (createdAt <= 0)
                continue;

            std::string model = "cursor-auto";
            if (json::JsonObject mi{nullptr}; JObj(o, L"modelInfo", mi)) {
                const std::string mn = JStr(mi, L"modelName");
                if (!mn.empty())
                    model = mn;
            }

            std::string sid;
            const size_t c1 = key.find(':');
            if (c1 != std::string::npos) {
                const size_t c2 = key.find(':', c1 + 1);
                if (c2 != std::string::npos && c2 > c1 + 1)
                    sid = key.substr(c1 + 1, c2 - c1 - 1);
            }

            ai_usage_detail::ParsedUsageEvent ev;
            ev.requestId = "cursor-local:" + key;
            ev.appType = "cursor";
            ev.dataSource = "cursor_local";
            ev.providerId = "_cursor_local";
            ev.sessionId = std::move(sid);
            ev.model = std::move(model);
            ev.inputTokens = inTok;
            ev.outputTokens = outTok;
            ev.createdAt = createdAt;
            ev.statusCode = 200;
            ev.inputTokenSemantics = 0;
            events.push_back(std::move(ev));
        }

        if (rc != SQLITE_DONE)
            break;

        if (rowCount < kBatchSize) {
            watermark = std::max(batchMaxRowid, maxTableRowid);
            reachedEnd = true;
        } else {
            watermark = batchMaxRowid;
        }

        {
            std::lock_guard g(dbMutex_);
            if (!db_ || !initialized_)
                return;
            SqliteTransaction tx(db_);
            if (!tx.Begin())
                return;
            if (!events.empty()) {
                Stmt insLog(db_, "INSERT OR IGNORE INTO request_logs(request_id, provider_id, app_type, model, request_model, "
                                 "input_tokens, output_tokens, cache_read_tokens, cache_creation_tokens, "
                                 "input_cost_usd, output_cost_usd, cache_read_cost_usd, cache_creation_cost_usd, total_cost_usd, "
                                 "latency_ms, status_code, session_id, data_source, created_at, pricing_model, input_token_semantics) "
                                 "VALUES(?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11,?12,?13,?14,?15,?16,?17,?18,?19,?20,?21)");
                Stmt insDedup(db_, "INSERT OR IGNORE INTO session_usage_dedup(data_source, request_id, semantic_id) VALUES(?1,?2,?3)");
                if (!insLog || !insDedup)
                    return;
                for (const auto& ev : events) {
                    bool inserted = false;
                    if (!InsertUsageEventWithStmtLocked(db_, pricing_, ev, insLog, insDedup, inserted))
                        return;
                }
            }
            SetMetaLocked("cursor_local_watermark_rowid", std::to_string(watermark));
            if (reachedEnd)
                SetMetaLocked("cursor_local_sig", fullSig);
            if (!tx.Commit())
                return;
        }

        if (reachedEnd)
            break;
        if (applyLimit && (GetTickCount64() - startTick) > 1500)
            break;
    }

    cursorBackfillPending_.store(!reachedEnd, std::memory_order_release);
}

void AiUsageMonitor::ScanAllRootsUnlocked(bool applyLimit)
{
    const auto roots = GetWatchRoots();
    const auto startTick = GetTickCount64();
    bool hitLimit = false;
    for (const auto& r : roots) {
        if (stopping_.load(std::memory_order_acquire))
            break;
        if (!ScanSingleRootUnlocked(r, applyLimit, startTick) && applyLimit) {
            hitLimit = true;
            break;
        }
    }
    if (!hitLimit && !stopping_.load(std::memory_order_acquire))
        SyncCursorLocalDbUnlocked(applyLimit);
}

void AiUsageMonitor::WatcherLoop()
{
    // Initial catch-up scan right after startup without holding dbMutex_ during disk scans.
    {
        std::lock_guard scanLock(scanMutex_);
        bool ready = false;
        {
            std::lock_guard g(dbMutex_);
            ready = initialized_;
        }
        if (ready)
            ScanAllRootsUnlocked(true);
    }
    if (NowEpochSec() - lastModelsDevCheck_.load(std::memory_order_acquire) >= kModelsDevSyncIntervalSec) {
        std::string msg;
        int synced = 0, backfilled = 0;
        SyncPricingFromModelsDev(false, msg, synced, backfilled);
    }

    const auto specs = GetWatchRoots();
    struct WatchHandle {
        std::wstring toolKind;
        std::wstring dir;
        HANDLE dirHandle = INVALID_HANDLE_VALUE;
        HANDLE eventHandle = nullptr;
        OVERLAPPED ov{};
        std::vector<BYTE> buf;
        bool armed = false;
        bool subtree = true;
    };
    std::vector<WatchHandle> watches;
    for (const auto& s : specs) {
        std::error_code ec;
        if (!fs::exists(fs::path(s.dir), ec))
            continue;
        HANDLE dh = CreateFileW(s.dir.c_str(), FILE_LIST_DIRECTORY,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
        if (dh == INVALID_HANDLE_VALUE)
            continue;
        WatchHandle wh;
        wh.toolKind = s.toolKind;
        wh.dir = s.dir;
        wh.dirHandle = dh;
        wh.eventHandle = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        wh.buf.resize(65536);
        watches.push_back(std::move(wh));
    }
    if (const std::wstring cursorDb = CursorStateDbPath(); !cursorDb.empty()) {
        const std::wstring cursorDir = fs::path(cursorDb).parent_path().wstring();
        std::error_code ec;
        if (!cursorDir.empty() && fs::exists(fs::path(cursorDir), ec)) {
            HANDLE dh = CreateFileW(cursorDir.c_str(), FILE_LIST_DIRECTORY,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                    nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
            if (dh != INVALID_HANDLE_VALUE) {
                WatchHandle wh;
                wh.toolKind = L"cursor_db_dir";
                wh.dir = cursorDir;
                wh.dirHandle = dh;
                wh.eventHandle = CreateEventW(nullptr, TRUE, FALSE, nullptr);
                wh.buf.resize(16384);
                wh.subtree = false;
                watches.push_back(std::move(wh));
            }
        }
    }

    auto arm = [](WatchHandle& w) {
        if (!w.eventHandle || w.dirHandle == INVALID_HANDLE_VALUE)
            return;
        ResetEvent(w.eventHandle);
        w.ov = {};
        w.ov.hEvent = w.eventHandle;
        DWORD unused = 0;
        w.armed = ReadDirectoryChangesW(w.dirHandle, w.buf.data(), static_cast<DWORD>(w.buf.size()), w.subtree ? TRUE : FALSE,
                                        FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_FILE_NAME,
                                        &unused, &w.ov, nullptr) != FALSE;
    };
    for (auto& w : watches)
        arm(w);

    ULONGLONG dirtySince = 0;
    bool cursorDirty = false;
    std::set<std::pair<std::wstring, std::wstring>> dirtyFiles;
    std::set<std::wstring> overflowRoots;
    constexpr ULONGLONG kDebounceMs = 2500;
    constexpr ULONGLONG kKeepaliveIntervalMs = 30ULL * 60ULL * 1000ULL;
    ULONGLONG nextKeepaliveTick = GetTickCount64() + 30000ULL;

    while (!stopping_.load(std::memory_order_acquire)) {
        if (agyKeepaliveEnabled_.load(std::memory_order_acquire)) {
            const ULONGLONG nowKa = GetTickCount64();
            if (agyKeepaliveImmediate_.exchange(false, std::memory_order_acq_rel) || nowKa >= nextKeepaliveTick) {
                nextKeepaliveTick = nowKa + kKeepaliveIntervalMs;
                RunAntigravityKeepalivePass(stopEvent_, agyKeepaliveBackoff_);
            }
        }
        if (stopping_.load(std::memory_order_acquire))
            break;

        std::vector<HANDLE> waitHandles;
        waitHandles.push_back(stopEvent_);
        waitHandles.push_back(syncNowEvent_);
        for (const auto& w : watches) {
            if (w.armed && w.eventHandle)
                waitHandles.push_back(w.eventHandle);
        }

        DWORD timeout = 60UL * 60UL * 1000UL;
        if (dirtySince > 0) {
            const ULONGLONG elapsed = GetTickCount64() - dirtySince;
            timeout = (elapsed >= kDebounceMs) ? 0 : static_cast<DWORD>(kDebounceMs - elapsed);
        } else if (traceBackfillPending_.load(std::memory_order_acquire) ||
                   cursorBackfillPending_.load(std::memory_order_acquire)) {
            timeout = 3000;
        } else if (agyKeepaliveEnabled_.load(std::memory_order_acquire)) {
            const ULONGLONG nowKa = GetTickCount64();
            timeout = (nowKa >= nextKeepaliveTick)
                          ? 0
                          : static_cast<DWORD>(std::min<ULONGLONG>(nextKeepaliveTick - nowKa, kKeepaliveIntervalMs));
        }

        const DWORD waitRes = WaitForMultipleObjects(static_cast<DWORD>(waitHandles.size()), waitHandles.data(), FALSE, timeout);
        if (waitRes == WAIT_OBJECT_0 || stopping_.load(std::memory_order_acquire))
            break;

        if (waitRes == WAIT_OBJECT_0 + 1) {
            dirtySince = 0;
            cursorDirty = false;
            dirtyFiles.clear();
            overflowRoots.clear();
            std::lock_guard scanLock(scanMutex_);
            bool ready = false;
            {
                std::lock_guard g(dbMutex_);
                ready = initialized_;
            }
            if (ready)
                ScanAllRootsUnlocked(false);
            continue;
        }

        if (waitRes == WAIT_TIMEOUT) {
            if (dirtySince > 0 ||
                traceBackfillPending_.load(std::memory_order_acquire) ||
                cursorBackfillPending_.load(std::memory_order_acquire)) {
                dirtySince = 0;
                const bool syncCursor = cursorDirty || cursorBackfillPending_.load(std::memory_order_acquire);
                cursorDirty = false;
                decltype(dirtyFiles) localDirty;
                decltype(overflowRoots) localOverflow;
                localDirty.swap(dirtyFiles);
                localOverflow.swap(overflowRoots);

                std::lock_guard scanLock(scanMutex_);
                bool ready = false;
                {
                    std::lock_guard g(dbMutex_);
                    ready = initialized_;
                }
                if (ready) {
                    const ULONGLONG passStart = GetTickCount64();
                    for (const auto& item : localDirty) {
                        if (stopping_.load(std::memory_order_acquire))
                            break;
                        WIN32_FILE_ATTRIBUTE_DATA fad{};
                        if (!GetFileAttributesExW(item.second.c_str(), GetFileExInfoStandard, &fad))
                            continue;
                        if ((fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
                            continue;
                        const int64_t fsize = (static_cast<int64_t>(fad.nFileSizeHigh) << 32) | static_cast<int64_t>(fad.nFileSizeLow);
                        const int64_t mtime = FileTimeToEpochSec(fad.ftLastWriteTime);
                        ScanFileUnlocked(item.first, item.second, fsize, mtime);
                    }
                    const auto roots = GetWatchRoots();
                    bool scannedTraceOverflow = false;
                    for (const auto& ovKind : localOverflow) {
                        if (stopping_.load(std::memory_order_acquire))
                            break;
                        if (ovKind == L"codebuddy_trace")
                            scannedTraceOverflow = true;
                        for (const auto& r : roots) {
                            if (ovKind == r.toolKind) {
                                ScanSingleRootUnlocked(r, false, passStart);
                                break;
                            }
                        }
                    }
                    if (!scannedTraceOverflow)
                        RecheckPendingTracesUnlocked();
                    if (!scannedTraceOverflow && traceBackfillPending_.load(std::memory_order_acquire)) {
                        for (const auto& r : roots) {
                            if (wcscmp(r.toolKind, L"codebuddy_trace") == 0) {
                                ScanSingleRootUnlocked(r, false, passStart);
                                break;
                            }
                        }
                    }
                    if (syncCursor && !stopping_.load(std::memory_order_acquire))
                        SyncCursorLocalDbUnlocked(true);
                }
            }
            if (NowEpochSec() - lastModelsDevCheck_.load(std::memory_order_acquire) >= kModelsDevSyncIntervalSec) {
                std::string msg;
                int synced = 0, backfilled = 0;
                SyncPricingFromModelsDev(false, msg, synced, backfilled);
            }
            continue;
        }

        const size_t idx = waitRes - WAIT_OBJECT_0;
        if (idx >= 2 && idx < waitHandles.size()) {
            HANDLE fired = waitHandles[idx];
            for (auto& w : watches) {
                if (w.eventHandle == fired) {
                    DWORD bytes = 0;
                    const BOOL ok = GetOverlappedResult(w.dirHandle, &w.ov, &bytes, FALSE);
                    if (!ok || bytes == 0) {
                        if (w.toolKind == L"cursor_db_dir")
                            cursorDirty = true;
                        else
                            overflowRoots.insert(w.toolKind);
                    } else {
                        size_t off = 0;
                        constexpr size_t kNameOffset = offsetof(FILE_NOTIFY_INFORMATION, FileName);
                        while (off + kNameOffset <= bytes) {
                            const auto* fni = reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(w.buf.data() + off);
                            const size_t nameBytes = fni->FileNameLength;
                            if (nameBytes <= (bytes - off - kNameOffset) && fni->Action != FILE_ACTION_REMOVED) {
                                const std::wstring rel(fni->FileName, nameBytes / sizeof(wchar_t));
                                if (w.toolKind == L"cursor_db_dir") {
                                    if (_wcsicmp(rel.c_str(), L"state.vscdb") == 0 ||
                                        _wcsicmp(rel.c_str(), L"state.vscdb-wal") == 0 ||
                                        _wcsicmp(rel.c_str(), L"state.vscdb-journal") == 0) {
                                        cursorDirty = true;
                                    }
                                } else if (ai_usage_detail::IsTargetRelativeUsagePath(w.toolKind, rel)) {
                                    dirtyFiles.insert({w.toolKind, w.dir + L"\\" + rel});
                                }
                            }
                            if (fni->NextEntryOffset == 0 || fni->NextEntryOffset > (bytes - off))
                                break;
                            off += fni->NextEntryOffset;
                        }
                    }
                    arm(w);
                    if (dirtySince == 0 && (cursorDirty || !dirtyFiles.empty() || !overflowRoots.empty()))
                        dirtySince = GetTickCount64();
                    break;
                }
            }
        }
    }

    for (auto& w : watches) {
        if (w.dirHandle != INVALID_HANDLE_VALUE) {
            CancelIo(w.dirHandle);
            CloseHandle(w.dirHandle);
        }
        if (w.eventHandle)
            CloseHandle(w.eventHandle);
    }
}

std::wstring AiUsageMonitor::SummaryJson(const std::wstring& period, const std::wstring& appFilter)
{
    std::lock_guard g(dbMutex_);
    if (!EnsureInitializedLocked())
        return L"{\"op\":\"error\",\"message\":\"ai usage database unavailable\"}";

    const int64_t cutoff = CutoffEpochForPeriod(period);
    const std::string appUtf8 = Narrow(appFilter);
    const bool hasApp = !appUtf8.empty() && appUtf8 != "all";
    const int64_t tzOffsetSec = LocalUtcOffsetSec();

    std::string minLogDate = "9999-12-31";
    {
        Stmt st(db_, "SELECT COALESCE(MIN(date(created_at + ?1, 'unixepoch')), '9999-12-31') FROM request_logs WHERE created_at>0");
        if (st) {
            st.BindInt64(1, tzOffsetSec);
            if (sqlite3_step(st.ptr) == SQLITE_ROW) {
                const std::string d = st.ColText(0);
                if (!d.empty())
                    minLogDate = d;
            }
        }
    }
    const std::string cutoffDate = (period == L"all") ? std::string("0000-01-01") : LocalDateFromEpoch(cutoff);
    const bool includeRollups = (cutoffDate < minLogDate);

    const bool cursorEstEnabled = (GetMetaLocked("cursor_est_enabled", "1") == "1");
    const std::string rawCursorCachePct = GetMetaLocked("cursor_est_cache_pct", "");
    const double effectiveCursorCachePct = rawCursorCachePct.empty()
        ? 85.0
        : std::clamp(ParseDoubleSafe(rawCursorCachePct, 85.0), 0.0, 100.0);
    const std::string metaLatestGrok = GetMetaLocked("latest_grok_model", "");
    const std::string resolvedBenchmarkGrok = ai_usage_detail::ResolveCursorBenchmarkModel(pricing_, metaLatestGrok);

    json::JsonObject root;
    root.SetNamedValue(L"op", json::JsonValue::CreateStringValue(L"ok"));
    root.SetNamedValue(L"currency", json::JsonValue::CreateStringValue(Widen(GetMetaLocked("currency", "CNY"))));
    root.SetNamedValue(L"exchangeRate", json::JsonValue::CreateNumberValue(ParseDoubleSafe(GetMetaLocked("exchange_rate", "7.0"), 7.0)));
    root.SetNamedValue(L"quotaDisplay", json::JsonValue::CreateStringValue(Widen(GetMetaLocked("quota_display", "left"))));
    root.SetNamedValue(L"agyKeepaliveEnabled", json::JsonValue::CreateBooleanValue(GetMetaLocked("agy_keepalive_enabled", "0") == "1"));
    root.SetNamedValue(L"cursorEstEnabled", json::JsonValue::CreateBooleanValue(cursorEstEnabled));
    root.SetNamedValue(L"cursorEstCachePct", json::JsonValue::CreateStringValue(Widen(rawCursorCachePct)));
    root.SetNamedValue(L"effectiveCursorEstCachePct", json::JsonValue::CreateNumberValue(effectiveCursorCachePct));
    root.SetNamedValue(L"latestGrokModel", json::JsonValue::CreateStringValue(Widen(resolvedBenchmarkGrok)));
    root.SetNamedValue(L"cursorEstThinking", json::JsonValue::CreateStringValue(L"xhigh"));

    // 1. Totals (request_logs + historical non-overlapping usage_daily_rollups)
    int64_t reqCount = 0, inTok = 0, outTok = 0, cacheRead = 0, cacheCreate = 0;
    double realCostUsd = 0.0;
    double estExtraTotalUsd = 0.0;
    {
        const char* sql = hasApp
            ? "SELECT COUNT(*), COALESCE(SUM(input_tokens),0), COALESCE(SUM(output_tokens),0), "
              "COALESCE(SUM(cache_read_tokens),0), COALESCE(SUM(cache_creation_tokens),0), "
              "COALESCE(SUM(CAST(total_cost_usd AS REAL)),0.0) FROM request_logs WHERE created_at>=?1 AND app_type=?2"
            : "SELECT COUNT(*), COALESCE(SUM(input_tokens),0), COALESCE(SUM(output_tokens),0), "
              "COALESCE(SUM(cache_read_tokens),0), COALESCE(SUM(cache_creation_tokens),0), "
              "COALESCE(SUM(CAST(total_cost_usd AS REAL)),0.0) FROM request_logs WHERE created_at>=?1";
        Stmt st(db_, sql);
        if (st) {
            st.BindInt64(1, cutoff);
            if (hasApp) st.BindText(2, appUtf8);
            if (sqlite3_step(st.ptr) == SQLITE_ROW) {
                reqCount += st.ColInt64(0);
                inTok += st.ColInt64(1);
                outTok += st.ColInt64(2);
                cacheRead += st.ColInt64(3);
                cacheCreate += st.ColInt64(4);
                realCostUsd += st.ColDouble(5);
            }
        }
    }
    if (includeRollups) {
        const char* sql = hasApp
            ? "SELECT COALESCE(SUM(request_count),0), COALESCE(SUM(input_tokens),0), COALESCE(SUM(output_tokens),0), "
              "COALESCE(SUM(cache_read_tokens),0), COALESCE(SUM(cache_creation_tokens),0), "
              "COALESCE(SUM(CAST(total_cost_usd AS REAL)),0.0) FROM usage_daily_rollups "
              "WHERE date>=?1 AND date<?2 AND app_type=?3"
            : "SELECT COALESCE(SUM(request_count),0), COALESCE(SUM(input_tokens),0), COALESCE(SUM(output_tokens),0), "
              "COALESCE(SUM(cache_read_tokens),0), COALESCE(SUM(cache_creation_tokens),0), "
              "COALESCE(SUM(CAST(total_cost_usd AS REAL)),0.0) FROM usage_daily_rollups "
              "WHERE date>=?1 AND date<?2";
        Stmt st(db_, sql);
        if (st) {
            st.BindText(1, cutoffDate);
            st.BindText(2, minLogDate);
            if (hasApp) st.BindText(3, appUtf8);
            if (sqlite3_step(st.ptr) == SQLITE_ROW) {
                reqCount += st.ColInt64(0);
                inTok += st.ColInt64(1);
                outTok += st.ColInt64(2);
                cacheRead += st.ColInt64(3);
                cacheCreate += st.ColInt64(4);
                realCostUsd += st.ColDouble(5);
            }
        }
    }

    // Collect aggregate Cursor/Grok CSV rows without token split so real spend stays untouched
    // while optional Cursor plan equivalence estimates propagate consistently across KPI, trend, apps, and models.
    struct CursorEstBucketDelta {
        int hour = 0;
        std::string date;
        std::string app;
        std::string model;
        double extraUsd = 0.0;
        bool matchesFilter = false;
    };
    std::vector<CursorEstBucketDelta> cursorEstDeltas;
    {
        Stmt st(db_,
                "SELECT CAST((created_at - ?1) / 3600 AS INTEGER), date(created_at + ?2, 'unixepoch'), "
                "app_type, model, input_tokens, output_tokens, cache_read_tokens, cache_creation_tokens, "
                "CAST(total_cost_usd AS REAL), data_source "
                "FROM request_logs "
                "WHERE created_at>=?1 AND data_source IN ('cursor_daily_csv','cursor_csv') "
                "AND output_tokens=0 AND cache_read_tokens=0 AND cache_creation_tokens=0 AND input_tokens>0");
        if (st) {
            st.BindInt64(1, cutoff);
            st.BindInt64(2, tzOffsetSec);
            while (sqlite3_step(st.ptr) == SQLITE_ROW) {
                ai_usage_detail::CursorPlanEstimateInput in;
                const int h = std::clamp(st.ColInt(0), 0, 23);
                const std::string d = st.ColText(1);
                in.appType = st.ColText(2);
                in.model = st.ColText(3);
                in.inputTokens = st.ColInt64(4);
                in.outputTokens = st.ColInt64(5);
                in.cacheReadTokens = st.ColInt64(6);
                in.cacheCreateTokens = st.ColInt64(7);
                in.actualCostUsd = st.ColDouble(8);
                in.dataSource = st.ColText(9);
                const auto est = ai_usage_detail::ComputeCursorPlanEstimate(
                    in, pricing_, metaLatestGrok, effectiveCursorCachePct);
                if (!est.isEstimated || est.extraEstimatedUsd <= 0.0)
                    continue;
                const bool match = !hasApp || (in.appType == appUtf8);
                if (match)
                    estExtraTotalUsd += est.extraEstimatedUsd;
                cursorEstDeltas.push_back(CursorEstBucketDelta{h, d, std::move(in.appType), std::move(in.model), est.extraEstimatedUsd, match});
            }
        }
    }
    if (includeRollups) {
        Stmt st(db_,
                "SELECT date, app_type, model, input_tokens, output_tokens, cache_read_tokens, "
                "cache_creation_tokens, CAST(total_cost_usd AS REAL) "
                "FROM usage_daily_rollups "
                "WHERE date>=?1 AND date<?2 AND app_type IN ('cursor','grokbot','grokchat') "
                "AND output_tokens=0 AND cache_read_tokens=0 AND cache_creation_tokens=0 AND input_tokens>0");
        if (st) {
            st.BindText(1, cutoffDate);
            st.BindText(2, minLogDate);
            while (sqlite3_step(st.ptr) == SQLITE_ROW) {
                ai_usage_detail::CursorPlanEstimateInput in;
                const std::string d = st.ColText(0);
                in.appType = st.ColText(1);
                in.model = st.ColText(2);
                in.inputTokens = st.ColInt64(3);
                in.outputTokens = st.ColInt64(4);
                in.cacheReadTokens = st.ColInt64(5);
                in.cacheCreateTokens = st.ColInt64(6);
                in.actualCostUsd = st.ColDouble(7);
                const auto est = ai_usage_detail::ComputeCursorPlanEstimate(
                    in, pricing_, metaLatestGrok, effectiveCursorCachePct);
                if (!est.isEstimated || est.extraEstimatedUsd <= 0.0)
                    continue;
                const bool match = !hasApp || (in.appType == appUtf8);
                if (match)
                    estExtraTotalUsd += est.extraEstimatedUsd;
                cursorEstDeltas.push_back(CursorEstBucketDelta{0, d, std::move(in.appType), std::move(in.model), est.extraEstimatedUsd, match});
            }
        }
    }

    const double kpiDisplayCostUsd = cursorEstEnabled ? (realCostUsd + estExtraTotalUsd) : realCostUsd;
    json::JsonObject kpi;
    kpi.SetNamedValue(L"requests", json::JsonValue::CreateNumberValue(static_cast<double>(reqCount)));
    kpi.SetNamedValue(L"inputTokens", json::JsonValue::CreateNumberValue(static_cast<double>(inTok)));
    kpi.SetNamedValue(L"outputTokens", json::JsonValue::CreateNumberValue(static_cast<double>(outTok)));
    kpi.SetNamedValue(L"cacheReadTokens", json::JsonValue::CreateNumberValue(static_cast<double>(cacheRead)));
    kpi.SetNamedValue(L"cacheCreateTokens", json::JsonValue::CreateNumberValue(static_cast<double>(cacheCreate)));
    kpi.SetNamedValue(L"realCostUsd", json::JsonValue::CreateNumberValue(realCostUsd));
    kpi.SetNamedValue(L"estExtraUsd", json::JsonValue::CreateNumberValue(estExtraTotalUsd));
    kpi.SetNamedValue(L"totalCostUsd", json::JsonValue::CreateNumberValue(kpiDisplayCostUsd));
    root.SetNamedValue(L"kpi", kpi);

    // 2. Trend series: hourly for "today", daily for "7d"/"30d", full active-day series for "all" heatmap
    const bool isHourly = (period != L"7d" && period != L"30d" && period != L"all");
    const bool isHeatmap = (period == L"all");
    root.SetNamedValue(L"trendGranularity",
        json::JsonValue::CreateStringValue(isHourly ? L"hourly" : (isHeatmap ? L"heatmap" : L"daily")));

    json::JsonArray dailyArr;
    if (isHourly) {
        std::array<TrendBucket, 24> hours{};
        int maxSeenHour = -1;
        const char* sql = hasApp
            ? "SELECT CAST((created_at - ?1) / 3600 AS INTEGER) AS h, "
              "COUNT(*), COALESCE(SUM(CAST(total_cost_usd AS REAL)),0.0), "
              "COALESCE(SUM(input_tokens+output_tokens+cache_read_tokens),0) FROM request_logs "
              "WHERE created_at>=?1 AND app_type=?2 GROUP BY h ORDER BY h ASC"
            : "SELECT CAST((created_at - ?1) / 3600 AS INTEGER) AS h, "
              "COUNT(*), COALESCE(SUM(CAST(total_cost_usd AS REAL)),0.0), "
              "COALESCE(SUM(input_tokens+output_tokens+cache_read_tokens),0) FROM request_logs "
              "WHERE created_at>=?1 GROUP BY h ORDER BY h ASC";
        Stmt st(db_, sql);
        if (st) {
            st.BindInt64(1, cutoff);
            if (hasApp) st.BindText(2, appUtf8);
            while (sqlite3_step(st.ptr) == SQLITE_ROW) {
                const int h = std::clamp(st.ColInt(0), 0, 23);
                auto& b = hours[static_cast<size_t>(h)];
                b.requests += st.ColInt64(1);
                b.costUsd += st.ColDouble(2);
                b.tokens += st.ColInt64(3);
                if (h > maxSeenHour)
                    maxSeenHour = h;
            }
        }

        for (const auto& d : cursorEstDeltas) {
            if (!d.matchesFilter)
                continue;
            const int h = std::clamp(d.hour, 0, 23);
            hours[static_cast<size_t>(h)].estExtraUsd += d.extraUsd;
            if (h > maxSeenHour)
                maxSeenHour = h;
        }

        const __time64_t now = static_cast<__time64_t>(NowEpochSec());
        std::tm nowTm{};
        int curHour = 23;
        if (_localtime64_s(&nowTm, &now) == 0)
            curHour = std::clamp(nowTm.tm_hour, 0, 23);
        const int endHour = std::clamp(std::max(curHour, maxSeenHour), 0, 23);
        const std::string todayStr = LocalDateFromEpoch(static_cast<int64_t>(now));

        for (int h = 0; h <= endHour; ++h) {
            char hbuf[16] = {};
            snprintf(hbuf, sizeof(hbuf), "%02d:00", h);
            const std::string label = hbuf;
            const std::string fullDate = todayStr + " " + label;
            const auto& b = hours[static_cast<size_t>(h)];
            const double dispCost = cursorEstEnabled ? (b.costUsd + b.estExtraUsd) : b.costUsd;
            json::JsonObject item;
            item.SetNamedValue(L"date", json::JsonValue::CreateStringValue(Widen(fullDate)));
            item.SetNamedValue(L"label", json::JsonValue::CreateStringValue(Widen(label)));
            item.SetNamedValue(L"requests", json::JsonValue::CreateNumberValue(static_cast<double>(b.requests)));
            item.SetNamedValue(L"realCostUsd", json::JsonValue::CreateNumberValue(b.costUsd));
            item.SetNamedValue(L"estExtraUsd", json::JsonValue::CreateNumberValue(b.estExtraUsd));
            item.SetNamedValue(L"costUsd", json::JsonValue::CreateNumberValue(dispCost));
            item.SetNamedValue(L"tokens", json::JsonValue::CreateNumberValue(static_cast<double>(b.tokens)));
            dailyArr.Append(item);
        }
    } else {
        std::unordered_map<std::string, TrendBucket> byDate;
        std::string minDate;
        {
            const char* sql = hasApp
                ? "SELECT date(created_at + ?2, 'unixepoch') AS d, COUNT(*), COALESCE(SUM(CAST(total_cost_usd AS REAL)),0.0), "
                  "COALESCE(SUM(input_tokens+output_tokens+cache_read_tokens),0) FROM request_logs "
                  "WHERE created_at>=?1 AND app_type=?3 GROUP BY d ORDER BY d ASC"
                : "SELECT date(created_at + ?2, 'unixepoch') AS d, COUNT(*), COALESCE(SUM(CAST(total_cost_usd AS REAL)),0.0), "
                  "COALESCE(SUM(input_tokens+output_tokens+cache_read_tokens),0) FROM request_logs "
                  "WHERE created_at>=?1 GROUP BY d ORDER BY d ASC";
            Stmt st(db_, sql);
            if (st) {
                st.BindInt64(1, cutoff);
                st.BindInt64(2, tzOffsetSec);
                if (hasApp) st.BindText(3, appUtf8);
                while (sqlite3_step(st.ptr) == SQLITE_ROW) {
                    const std::string d = st.ColText(0);
                    if (d.empty())
                        continue;
                    TrendBucket& b = byDate[d];
                    b.requests += st.ColInt64(1);
                    b.costUsd += st.ColDouble(2);
                    b.tokens += st.ColInt64(3);
                    if (minDate.empty() || d < minDate)
                        minDate = d;
                }
            }
        }
        if (includeRollups) {
            const char* rsql = hasApp
                ? "SELECT date, COALESCE(SUM(request_count),0), COALESCE(SUM(CAST(total_cost_usd AS REAL)),0.0), "
                  "COALESCE(SUM(input_tokens+output_tokens+cache_read_tokens),0) FROM usage_daily_rollups "
                  "WHERE date>=?1 AND date<?2 AND app_type=?3 GROUP BY date ORDER BY date ASC"
                : "SELECT date, COALESCE(SUM(request_count),0), COALESCE(SUM(CAST(total_cost_usd AS REAL)),0.0), "
                  "COALESCE(SUM(input_tokens+output_tokens+cache_read_tokens),0) FROM usage_daily_rollups "
                  "WHERE date>=?1 AND date<?2 GROUP BY date ORDER BY date ASC";
            Stmt st(db_, rsql);
            if (st) {
                st.BindText(1, cutoffDate);
                st.BindText(2, minLogDate);
                if (hasApp) st.BindText(3, appUtf8);
                while (sqlite3_step(st.ptr) == SQLITE_ROW) {
                    const std::string d = st.ColText(0);
                    if (d.empty())
                        continue;
                    TrendBucket& b = byDate[d];
                    b.requests += st.ColInt64(1);
                    b.costUsd += st.ColDouble(2);
                    b.tokens += st.ColInt64(3);
                    if (minDate.empty() || d < minDate)
                        minDate = d;
                }
            }
        }

        for (const auto& delta : cursorEstDeltas) {
            if (!delta.matchesFilter || delta.date.empty())
                continue;
            byDate[delta.date].estExtraUsd += delta.extraUsd;
            if (minDate.empty() || delta.date < minDate)
                minDate = delta.date;
        }

        const std::string todayDateStr = LocalDateFromEpoch(NowEpochSec());
        root.SetNamedValue(L"todayDate", json::JsonValue::CreateStringValue(Widen(todayDateStr)));
        if (!minDate.empty())
            root.SetNamedValue(L"firstDate", json::JsonValue::CreateStringValue(Widen(minDate)));

        std::vector<std::string> dates;
        if (period == L"7d" || period == L"30d") {
            const int days = (period == L"7d") ? 7 : 30;
            dates.reserve(static_cast<size_t>(days));
            for (int off = days - 1; off >= 0; --off)
                dates.push_back(FormatLocalDateOffsetDays(off));
        } else if (!byDate.empty()) {
            dates.reserve(byDate.size());
            for (const auto& kv : byDate)
                dates.push_back(kv.first);
            std::sort(dates.begin(), dates.end());
        }

        for (const auto& d : dates) {
            const auto it = byDate.find(d);
            const TrendBucket b = (it != byDate.end()) ? it->second : TrendBucket{};
            const std::string label = d.size() >= 10 ? d.substr(5, 5) : d;
            const double dispCost = cursorEstEnabled ? (b.costUsd + b.estExtraUsd) : b.costUsd;
            json::JsonObject item;
            item.SetNamedValue(L"date", json::JsonValue::CreateStringValue(Widen(d)));
            item.SetNamedValue(L"label", json::JsonValue::CreateStringValue(Widen(label)));
            item.SetNamedValue(L"requests", json::JsonValue::CreateNumberValue(static_cast<double>(b.requests)));
            item.SetNamedValue(L"realCostUsd", json::JsonValue::CreateNumberValue(b.costUsd));
            item.SetNamedValue(L"estExtraUsd", json::JsonValue::CreateNumberValue(b.estExtraUsd));
            item.SetNamedValue(L"costUsd", json::JsonValue::CreateNumberValue(dispCost));
            item.SetNamedValue(L"tokens", json::JsonValue::CreateNumberValue(static_cast<double>(b.tokens)));
            dailyArr.Append(item);
        }
    }
    root.SetNamedValue(L"daily", dailyArr);

    // 3. Per-app breakdown (request_logs + historical non-overlapping rollups)
    json::JsonArray appsArr;
    {
        std::unordered_map<std::string, TrendBucket> appMap;
        {
            Stmt st(db_, "SELECT app_type, COUNT(*), COALESCE(SUM(CAST(total_cost_usd AS REAL)),0.0), "
                         "COALESCE(SUM(input_tokens+output_tokens+cache_read_tokens),0) "
                         "FROM request_logs WHERE created_at>=?1 GROUP BY app_type");
            if (st) {
                st.BindInt64(1, cutoff);
                while (sqlite3_step(st.ptr) == SQLITE_ROW) {
                    const std::string app = st.ColText(0);
                    if (app.empty()) continue;
                    TrendBucket& b = appMap[app];
                    b.requests += st.ColInt64(1);
                    b.costUsd += st.ColDouble(2);
                    b.tokens += st.ColInt64(3);
                }
            }
        }
        if (includeRollups) {
            Stmt st(db_, "SELECT app_type, COALESCE(SUM(request_count),0), COALESCE(SUM(CAST(total_cost_usd AS REAL)),0.0), "
                         "COALESCE(SUM(input_tokens+output_tokens+cache_read_tokens),0) "
                         "FROM usage_daily_rollups WHERE date>=?1 AND date<?2 GROUP BY app_type");
            if (st) {
                st.BindText(1, cutoffDate);
                st.BindText(2, minLogDate);
                while (sqlite3_step(st.ptr) == SQLITE_ROW) {
                    const std::string app = st.ColText(0);
                    if (app.empty()) continue;
                    TrendBucket& b = appMap[app];
                    b.requests += st.ColInt64(1);
                    b.costUsd += st.ColDouble(2);
                    b.tokens += st.ColInt64(3);
                }
            }
        }
        for (const auto& d : cursorEstDeltas) {
            if (!d.app.empty())
                appMap[d.app].estExtraUsd += d.extraUsd;
        }
        std::vector<std::pair<std::string, TrendBucket>> sorted(appMap.begin(), appMap.end());
        std::sort(sorted.begin(), sorted.end(), [cursorEstEnabled](const auto& a, const auto& b) {
            const double ca = cursorEstEnabled ? (a.second.costUsd + a.second.estExtraUsd) : a.second.costUsd;
            const double cb = cursorEstEnabled ? (b.second.costUsd + b.second.estExtraUsd) : b.second.costUsd;
            if (ca != cb) return ca > cb;
            return a.second.requests > b.second.requests;
        });
        for (const auto& kv : sorted) {
            const double dispCost = cursorEstEnabled ? (kv.second.costUsd + kv.second.estExtraUsd) : kv.second.costUsd;
            const bool isEst = cursorEstEnabled && (kv.second.estExtraUsd > 1e-9);
            json::JsonObject item;
            item.SetNamedValue(L"app", json::JsonValue::CreateStringValue(Widen(kv.first)));
            item.SetNamedValue(L"requests", json::JsonValue::CreateNumberValue(static_cast<double>(kv.second.requests)));
            item.SetNamedValue(L"tokens", json::JsonValue::CreateNumberValue(static_cast<double>(kv.second.tokens)));
            item.SetNamedValue(L"realCostUsd", json::JsonValue::CreateNumberValue(kv.second.costUsd));
            item.SetNamedValue(L"estExtraUsd", json::JsonValue::CreateNumberValue(kv.second.estExtraUsd));
            item.SetNamedValue(L"isEstimated", json::JsonValue::CreateBooleanValue(isEst));
            item.SetNamedValue(L"costUsd", json::JsonValue::CreateNumberValue(dispCost));
            appsArr.Append(item);
        }
    }
    root.SetNamedValue(L"byApp", appsArr);

    // 4. Top models (request_logs + historical non-overlapping rollups)
    json::JsonArray modelsArr;
    {
        std::unordered_map<std::string, TrendBucket> modelMap;
        {
            const char* sql = hasApp
                ? "SELECT model, COUNT(*), COALESCE(SUM(CAST(total_cost_usd AS REAL)),0.0), "
                  "COALESCE(SUM(input_tokens+output_tokens+cache_read_tokens),0) FROM request_logs "
                  "WHERE created_at>=?1 AND app_type=?2 GROUP BY model"
                : "SELECT model, COUNT(*), COALESCE(SUM(CAST(total_cost_usd AS REAL)),0.0), "
                  "COALESCE(SUM(input_tokens+output_tokens+cache_read_tokens),0) FROM request_logs "
                  "WHERE created_at>=?1 GROUP BY model";
            Stmt st(db_, sql);
            if (st) {
                st.BindInt64(1, cutoff);
                if (hasApp) st.BindText(2, appUtf8);
                while (sqlite3_step(st.ptr) == SQLITE_ROW) {
                    const std::string m = st.ColText(0);
                    if (m.empty()) continue;
                    TrendBucket& b = modelMap[m];
                    b.requests += st.ColInt64(1);
                    b.costUsd += st.ColDouble(2);
                    b.tokens += st.ColInt64(3);
                }
            }
        }
        if (includeRollups) {
            const char* rsql = hasApp
                ? "SELECT model, COALESCE(SUM(request_count),0), COALESCE(SUM(CAST(total_cost_usd AS REAL)),0.0), "
                  "COALESCE(SUM(input_tokens+output_tokens+cache_read_tokens),0) FROM usage_daily_rollups "
                  "WHERE date>=?1 AND date<?2 AND app_type=?3 GROUP BY model"
                : "SELECT model, COALESCE(SUM(request_count),0), COALESCE(SUM(CAST(total_cost_usd AS REAL)),0.0), "
                  "COALESCE(SUM(input_tokens+output_tokens+cache_read_tokens),0) FROM usage_daily_rollups "
                  "WHERE date>=?1 AND date<?2 GROUP BY model";
            Stmt st(db_, rsql);
            if (st) {
                st.BindText(1, cutoffDate);
                st.BindText(2, minLogDate);
                if (hasApp) st.BindText(3, appUtf8);
                while (sqlite3_step(st.ptr) == SQLITE_ROW) {
                    const std::string m = st.ColText(0);
                    if (m.empty()) continue;
                    TrendBucket& b = modelMap[m];
                    b.requests += st.ColInt64(1);
                    b.costUsd += st.ColDouble(2);
                    b.tokens += st.ColInt64(3);
                }
            }
        }
        for (const auto& d : cursorEstDeltas) {
            if (d.matchesFilter && !d.model.empty())
                modelMap[d.model].estExtraUsd += d.extraUsd;
        }
        std::vector<std::pair<std::string, TrendBucket>> sorted(modelMap.begin(), modelMap.end());
        std::sort(sorted.begin(), sorted.end(), [cursorEstEnabled](const auto& a, const auto& b) {
            const double ca = cursorEstEnabled ? (a.second.costUsd + a.second.estExtraUsd) : a.second.costUsd;
            const double cb = cursorEstEnabled ? (b.second.costUsd + b.second.estExtraUsd) : b.second.costUsd;
            if (ca != cb) return ca > cb;
            return a.second.requests > b.second.requests;
        });
        const size_t limit = std::min<size_t>(10, sorted.size());
        for (size_t i = 0; i < limit; ++i) {
            const auto& kv = sorted[i];
            const double dispCost = cursorEstEnabled ? (kv.second.costUsd + kv.second.estExtraUsd) : kv.second.costUsd;
            const bool isEst = cursorEstEnabled && (kv.second.estExtraUsd > 1e-9);
            json::JsonObject item;
            item.SetNamedValue(L"model", json::JsonValue::CreateStringValue(Widen(kv.first)));
            item.SetNamedValue(L"requests", json::JsonValue::CreateNumberValue(static_cast<double>(kv.second.requests)));
            item.SetNamedValue(L"tokens", json::JsonValue::CreateNumberValue(static_cast<double>(kv.second.tokens)));
            item.SetNamedValue(L"realCostUsd", json::JsonValue::CreateNumberValue(kv.second.costUsd));
            item.SetNamedValue(L"estExtraUsd", json::JsonValue::CreateNumberValue(kv.second.estExtraUsd));
            item.SetNamedValue(L"isEstimated", json::JsonValue::CreateBooleanValue(isEst));
            item.SetNamedValue(L"costUsd", json::JsonValue::CreateNumberValue(dispCost));
            modelsArr.Append(item);
        }
    }
    root.SetNamedValue(L"byModel", modelsArr);

    // 5. Sanitized providers (never expose keys or auth tokens)
    json::JsonArray provArr;
    {
        Stmt st(db_, "SELECT id, app_type, name, settings_config, COALESCE(website_url,''), COALESCE(category,''), "
                     "is_current, balance_template, balance_url, balance_json_path, balance_currency, balance_divisor "
                     "FROM providers ORDER BY app_type, is_current DESC, name");
        if (st) {
            while (sqlite3_step(st.ptr) == SQLITE_ROW) {
                const std::string pid = st.ColText(0);
                const std::string papp = st.ColText(1);
                const std::string sc = st.ColText(3);
                json::JsonObject item;
                item.SetNamedValue(L"id", json::JsonValue::CreateStringValue(Widen(pid)));
                item.SetNamedValue(L"appType", json::JsonValue::CreateStringValue(Widen(papp)));
                item.SetNamedValue(L"name", json::JsonValue::CreateStringValue(Widen(st.ColText(2))));
                item.SetNamedValue(L"websiteUrl", json::JsonValue::CreateStringValue(Widen(st.ColText(4))));
                item.SetNamedValue(L"category", json::JsonValue::CreateStringValue(Widen(st.ColText(5))));
                item.SetNamedValue(L"isCurrent", json::JsonValue::CreateBooleanValue(st.ColInt(6) != 0));
                item.SetNamedValue(L"hasApiKey", json::JsonValue::CreateBooleanValue(ProviderHasApiKey(sc)));
                item.SetNamedValue(L"balanceTemplate", json::JsonValue::CreateStringValue(Widen(st.ColText(7))));
                item.SetNamedValue(L"balanceUrl", json::JsonValue::CreateStringValue(Widen(st.ColText(8))));
                item.SetNamedValue(L"balanceJsonPath", json::JsonValue::CreateStringValue(Widen(st.ColText(9))));
                item.SetNamedValue(L"balanceCurrency", json::JsonValue::CreateStringValue(Widen(st.ColText(10))));
                item.SetNamedValue(L"balanceDivisor", json::JsonValue::CreateNumberValue(st.ColDouble(11)));

                const std::string cachedBal = GetMetaLocked("quota_cache:provider:" + papp + ":" + pid);
                if (json::JsonObject bo{nullptr}; TryParseObjUtf8(cachedBal, bo))
                    item.SetNamedValue(L"balanceResult", bo);
                provArr.Append(item);
            }
        }
    }
    root.SetNamedValue(L"providers", provArr);

    // 6. Cached official quotas
    json::JsonObject quotas;
    if (json::JsonObject ao{nullptr}; TryParseObjUtf8(GetMetaLocked("quota_cache:antigravity"), ao))
        quotas.SetNamedValue(L"antigravity", ao);
    if (json::JsonObject co{nullptr}; TryParseObjUtf8(GetMetaLocked("quota_cache:codex"), co))
        quotas.SetNamedValue(L"codex", co);
    if (json::JsonObject cpo{nullptr}; TryParseObjUtf8(GetMetaLocked("quota_cache:copilot"), cpo))
        quotas.SetNamedValue(L"copilot", cpo);
    root.SetNamedValue(L"quotas", quotas);

    return std::wstring(root.Stringify());
}

std::wstring AiUsageMonitor::LogsJson(int page, int pageSize, const std::wstring& appFilter,
                                      const std::wstring& modelSearch, const std::wstring& period)
{
    std::lock_guard g(dbMutex_);
    if (!EnsureInitializedLocked())
        return L"{\"op\":\"error\",\"message\":\"ai usage database unavailable\"}";

    const int safePage = std::max(1, page);
    const int safeSize = std::clamp(pageSize, 10, 100);
    const int offset = (safePage - 1) * safeSize;
    const int64_t cutoff = CutoffEpochForPeriod(period);
    const std::string appUtf8 = Narrow(appFilter);
    const bool hasApp = !appUtf8.empty() && appUtf8 != "all";
    const std::string searchUtf8 = Narrow(modelSearch);
    const bool hasSearch = !searchUtf8.empty();

    std::string where = " WHERE created_at>=?1";
    int nextParam = 2;
    int appParam = 0, searchParam = 0;
    if (hasApp) {
        appParam = nextParam++;
        where += " AND app_type=?" + std::to_string(appParam);
    }
    if (hasSearch) {
        searchParam = nextParam++;
        where += " AND LOWER(model) LIKE '%' || LOWER(?" + std::to_string(searchParam) + ") || '%'";
    }

    int64_t totalCount = 0;
    {
        const std::string csql = "SELECT COUNT(*) FROM request_logs" + where;
        Stmt st(db_, csql.c_str());
        if (st) {
            st.BindInt64(1, cutoff);
            if (hasApp) st.BindText(appParam, appUtf8);
            if (hasSearch) st.BindText(searchParam, searchUtf8);
            if (sqlite3_step(st.ptr) == SQLITE_ROW)
                totalCount = st.ColInt64(0);
        }
    }

    const bool cursorEstEnabled = (GetMetaLocked("cursor_est_enabled", "1") == "1");
    const std::string rawCursorCachePct = GetMetaLocked("cursor_est_cache_pct", "");
    const double effectiveCursorCachePct = rawCursorCachePct.empty()
        ? 85.0
        : std::clamp(ParseDoubleSafe(rawCursorCachePct, 85.0), 0.0, 100.0);
    const std::string metaLatestGrok = GetMetaLocked("latest_grok_model", "");

    json::JsonArray rows;
    {
        const std::string rsql =
            "SELECT created_at, app_type, model, input_tokens, output_tokens, cache_read_tokens, "
            "cache_creation_tokens, total_cost_usd, latency_ms, status_code, data_source "
            "FROM request_logs" + where +
            " ORDER BY created_at DESC LIMIT ?" + std::to_string(nextParam) + " OFFSET ?" + std::to_string(nextParam + 1);
        Stmt st(db_, rsql.c_str());
        if (st) {
            st.BindInt64(1, cutoff);
            if (hasApp) st.BindText(appParam, appUtf8);
            if (hasSearch) st.BindText(searchParam, searchUtf8);
            st.BindInt(nextParam, safeSize);
            st.BindInt(nextParam + 1, offset);
            while (sqlite3_step(st.ptr) == SQLITE_ROW) {
                ai_usage_detail::CursorPlanEstimateInput ein;
                ein.appType = st.ColText(1);
                ein.model = st.ColText(2);
                ein.inputTokens = st.ColInt64(3);
                ein.outputTokens = st.ColInt64(4);
                ein.cacheReadTokens = st.ColInt64(5);
                ein.cacheCreateTokens = st.ColInt64(6);
                ein.actualCostUsd = ParseDoubleSafe(st.ColText(7));
                ein.dataSource = st.ColText(10);

                const auto est = ai_usage_detail::ComputeCursorPlanEstimate(
                    ein, pricing_, metaLatestGrok, effectiveCursorCachePct);
                const bool isEst = cursorEstEnabled && est.isEstimated && (est.extraEstimatedUsd > 1e-9);
                const double dispCost = isEst ? est.totalEstimatedUsd : ein.actualCostUsd;

                json::JsonObject item;
                item.SetNamedValue(L"createdAt", json::JsonValue::CreateNumberValue(static_cast<double>(st.ColInt64(0))));
                item.SetNamedValue(L"app", json::JsonValue::CreateStringValue(Widen(ein.appType)));
                item.SetNamedValue(L"model", json::JsonValue::CreateStringValue(Widen(ein.model)));
                item.SetNamedValue(L"inputTokens", json::JsonValue::CreateNumberValue(static_cast<double>(ein.inputTokens)));
                item.SetNamedValue(L"outputTokens", json::JsonValue::CreateNumberValue(static_cast<double>(ein.outputTokens)));
                item.SetNamedValue(L"cacheReadTokens", json::JsonValue::CreateNumberValue(static_cast<double>(ein.cacheReadTokens)));
                item.SetNamedValue(L"cacheCreateTokens", json::JsonValue::CreateNumberValue(static_cast<double>(ein.cacheCreateTokens)));
                item.SetNamedValue(L"realCostUsd", json::JsonValue::CreateNumberValue(ein.actualCostUsd));
                item.SetNamedValue(L"estExtraUsd", json::JsonValue::CreateNumberValue(est.extraEstimatedUsd));
                item.SetNamedValue(L"isEstimated", json::JsonValue::CreateBooleanValue(isEst));
                item.SetNamedValue(L"estModel", json::JsonValue::CreateStringValue(Widen(est.pricingModelId)));
                item.SetNamedValue(L"costUsd", json::JsonValue::CreateNumberValue(dispCost));
                item.SetNamedValue(L"latencyMs", json::JsonValue::CreateNumberValue(static_cast<double>(st.ColInt64(8))));
                item.SetNamedValue(L"statusCode", json::JsonValue::CreateNumberValue(static_cast<double>(st.ColInt(9))));
                item.SetNamedValue(L"dataSource", json::JsonValue::CreateStringValue(Widen(ein.dataSource)));
                rows.Append(item);
            }
        }
    }

    json::JsonObject out;
    out.SetNamedValue(L"op", json::JsonValue::CreateStringValue(L"ok"));
    out.SetNamedValue(L"page", json::JsonValue::CreateNumberValue(safePage));
    out.SetNamedValue(L"pageSize", json::JsonValue::CreateNumberValue(safeSize));
    out.SetNamedValue(L"totalCount", json::JsonValue::CreateNumberValue(static_cast<double>(totalCount)));
    out.SetNamedValue(L"rows", rows);
    return std::wstring(out.Stringify());
}

std::wstring AiUsageMonitor::SyncNowJson(const std::wstring& period, const std::wstring& appFilter)
{
    {
        std::lock_guard scanLock(scanMutex_);
        {
            std::lock_guard g(dbMutex_);
            if (!EnsureInitializedLocked())
                return L"{\"op\":\"error\",\"message\":\"ai usage database unavailable\"}";
            int ccAdded = 0;
            if (SyncPricingFromCcSwitchLocked(ccAdded) && ccAdded > 0) {
                LoadPricingCacheLocked();
                BackfillMissingCostsLocked();
            }
        }
        ScanAllRootsUnlocked(false);
    }
    return SummaryJson(period, appFilter);
}

std::wstring AiUsageMonitor::RefreshQuotaJson(const std::wstring& target)
{
    struct PendingProviderQuery {
        std::wstring appType;
        std::wstring id;
        std::wstring tmpl;
        std::wstring settingsConfig;
        std::wstring url;
        std::wstring path;
        std::wstring currency;
        double divisor = 1.0;
    };
    std::vector<PendingProviderQuery> providerQueries;
    bool queryAgy = (target == L"antigravity");
    bool queryCodex = (target == L"codex" || target == L"all_safe");
    bool queryCopilot = (target == L"copilot" || target == L"all_safe");

    {
        std::lock_guard g(dbMutex_);
        if (!EnsureInitializedLocked())
            return L"{\"op\":\"error\",\"message\":\"ai usage database unavailable\"}";
        if (target == L"all_safe") {
            Stmt st(db_, "SELECT app_type, id, balance_template, settings_config, balance_url, "
                         "balance_json_path, balance_currency, balance_divisor FROM providers "
                         "WHERE balance_template != 'none'");
            if (st) {
                while (sqlite3_step(st.ptr) == SQLITE_ROW) {
                    providerQueries.push_back({
                        Widen(st.ColText(0)), Widen(st.ColText(1)), Widen(st.ColText(2)),
                        Widen(st.ColText(3)), Widen(st.ColText(4)), Widen(st.ColText(5)),
                        Widen(st.ColText(6)), st.ColDouble(7)
                    });
                }
            }
        } else if (target.rfind(L"provider:", 0) == 0) {
            const std::wstring pid = target.substr(9);
            Stmt st(db_, "SELECT app_type, id, balance_template, settings_config, balance_url, "
                         "balance_json_path, balance_currency, balance_divisor FROM providers WHERE id=?1 LIMIT 1");
            if (st) {
                st.BindText(1, Narrow(pid));
                if (sqlite3_step(st.ptr) == SQLITE_ROW) {
                    providerQueries.push_back({
                        Widen(st.ColText(0)), Widen(st.ColText(1)), Widen(st.ColText(2)),
                        Widen(st.ColText(3)), Widen(st.ColText(4)), Widen(st.ColText(5)),
                        Widen(st.ColText(6)), st.ColDouble(7)
                    });
                }
            }
        }
    }

    std::wstring agyRes, codexRes, copilotRes;
    if (queryAgy) agyRes = QueryAntigravityQuotaSafe();
    if (queryCodex) codexRes = QueryCodexQuota();
    if (queryCopilot) copilotRes = QueryCopilotQuota();

    std::vector<std::pair<std::string, std::string>> providerResults;
    for (const auto& pq : providerQueries) {
        const std::wstring res = QueryProviderBalance(pq.tmpl, pq.settingsConfig, pq.url, pq.path, pq.currency, pq.divisor);
        const std::string key = "quota_cache:provider:" + Narrow(pq.appType) + ":" + Narrow(pq.id);
        providerResults.emplace_back(key, Narrow(res));
    }

    {
        std::lock_guard g(dbMutex_);
        if (!agyRes.empty()) SetMetaLocked("quota_cache:antigravity", Narrow(agyRes));
        if (!codexRes.empty()) SetMetaLocked("quota_cache:codex", Narrow(codexRes));
        if (!copilotRes.empty()) SetMetaLocked("quota_cache:copilot", Narrow(copilotRes));
        for (const auto& kv : providerResults)
            SetMetaLocked(kv.first, kv.second);
    }

    json::JsonObject out;
    out.SetNamedValue(L"op", json::JsonValue::CreateStringValue(L"ok"));
    if (json::JsonObject ao{nullptr}; !agyRes.empty() && json::JsonObject::TryParse(agyRes, ao))
        out.SetNamedValue(L"antigravity", ao);
    if (json::JsonObject co{nullptr}; !codexRes.empty() && json::JsonObject::TryParse(codexRes, co))
        out.SetNamedValue(L"codex", co);
    if (json::JsonObject cpo{nullptr}; !copilotRes.empty() && json::JsonObject::TryParse(copilotRes, cpo))
        out.SetNamedValue(L"copilot", cpo);
    if (!providerResults.empty()) {
        json::JsonObject po;
        if (json::JsonObject pval{nullptr}; TryParseObjUtf8(providerResults[0].second, pval))
            po = pval;
        out.SetNamedValue(L"providerResult", po);
    }
    return std::wstring(out.Stringify());
}

std::wstring AiUsageMonitor::SwitchClaudeProviderJson(const std::wstring& providerId)
{
    std::lock_guard g(dbMutex_);
    if (!EnsureInitializedLocked())
        return L"{\"op\":\"error\",\"message\":\"ai usage database unavailable\"}";

    std::string settingsCfgJson, provName;
    {
        Stmt st(db_, "SELECT name, settings_config FROM providers WHERE id=?1 AND app_type='claude' LIMIT 1");
        if (!st)
            return L"{\"op\":\"error\",\"message\":\"provider lookup failed\"}";
        st.BindText(1, Narrow(providerId));
        if (sqlite3_step(st.ptr) != SQLITE_ROW)
            return L"{\"op\":\"error\",\"message\":\"Claude provider not found\"}";
        provName = st.ColText(0);
        settingsCfgJson = st.ColText(1);
    }

    json::JsonObject provCfg{nullptr};
    if (!TryParseObjUtf8(settingsCfgJson, provCfg))
        return L"{\"op\":\"error\",\"message\":\"Invalid provider config\"}";

    const std::wstring profile = KnownProfileDir();
    if (profile.empty())
        return L"{\"op\":\"error\",\"message\":\"User profile not found\"}";
    const std::wstring claudeDir = profile + L"\\.claude";
    CreateDirectoryW(claudeDir.c_str(), nullptr);
    const std::wstring claudePath = claudeDir + L"\\settings.json";

    json::JsonObject live{nullptr};
    {
        std::ifstream f(fs::path(claudePath), std::ios::binary);
        if (f) {
            std::ostringstream ss;
            ss << f.rdbuf();
            TryParseObjUtf8(ss.str(), live);
        }
    }
    if (!live)
        live = json::JsonObject();

    json::JsonObject liveEnv{nullptr};
    if (!JObj(live, L"env", liveEnv))
        liveEnv = json::JsonObject();

    std::vector<std::wstring> toRemove;
    for (const auto& kv : liveEnv) {
        const std::wstring key(kv.Key());
        if (key.rfind(L"ANTHROPIC_", 0) == 0)
            toRemove.push_back(key);
    }
    for (const auto& k : toRemove)
        liveEnv.Remove(k.c_str());

    if (json::JsonObject provEnv{nullptr}; JObj(provCfg, L"env", provEnv)) {
        for (const auto& kv : provEnv)
            liveEnv.SetNamedValue(kv.Key(), kv.Value());
    }
    live.SetNamedValue(L"env", liveEnv);

    const std::string outUtf8 = Narrow(std::wstring(live.Stringify()));
    {
        std::ofstream out(fs::path(claudePath), std::ios::binary | std::ios::trunc);
        if (!out)
            return L"{\"op\":\"error\",\"message\":\"Failed to write ~/.claude/settings.json\"}";
        out.write(outUtf8.data(), static_cast<std::streamsize>(outUtf8.size()));
        if (!out)
            return L"{\"op\":\"error\",\"message\":\"Failed to flush ~/.claude/settings.json\"}";
    }

    ExecSql(db_, "BEGIN IMMEDIATE;");
    ExecSql(db_, "UPDATE providers SET is_current=0 WHERE app_type='claude';");
    {
        Stmt up(db_, "UPDATE providers SET is_current=1 WHERE id=?1 AND app_type='claude'");
        if (up) {
            up.BindText(1, Narrow(providerId));
            sqlite3_step(up.ptr);
        }
    }
    ExecSql(db_, "COMMIT;");

    json::JsonObject res;
    res.SetNamedValue(L"op", json::JsonValue::CreateStringValue(L"ok"));
    res.SetNamedValue(L"activeProviderId", json::JsonValue::CreateStringValue(providerId));
    res.SetNamedValue(L"activeProviderName", json::JsonValue::CreateStringValue(Widen(provName)));
    return std::wstring(res.Stringify());
}

std::wstring AiUsageMonitor::SaveSettingsJson(const std::wstring& currency, double exchangeRate,
                                              const std::wstring& quotaDisplay, int agyKeepaliveEnabled,
                                              int cursorEstEnabled, const std::wstring& cursorEstCachePct)
{
    std::lock_guard g(dbMutex_);
    if (!EnsureInitializedLocked())
        return L"{\"op\":\"error\",\"message\":\"ai usage database unavailable\"}";
    if (!currency.empty())
        SetMetaLocked("currency", Narrow(currency));
    if (std::isfinite(exchangeRate) && exchangeRate > 0.0)
        SetMetaLocked("exchange_rate", FormatUsdDecimal(exchangeRate));
    if (!quotaDisplay.empty())
        SetMetaLocked("quota_display", Narrow(quotaDisplay));
    if (agyKeepaliveEnabled == 0 || agyKeepaliveEnabled == 1) {
        const bool enable = (agyKeepaliveEnabled == 1);
        SetMetaLocked("agy_keepalive_enabled", enable ? "1" : "0");
        agyKeepaliveEnabled_.store(enable, std::memory_order_release);
        if (enable) {
            agyKeepaliveImmediate_.store(true, std::memory_order_release);
            if (syncNowEvent_)
                SetEvent(syncNowEvent_);
        }
    }
    if (cursorEstEnabled == 0 || cursorEstEnabled == 1) {
        SetMetaLocked("cursor_est_enabled", (cursorEstEnabled == 1) ? "1" : "0");
    }
    if (cursorEstCachePct != L"__UNCHANGED__") {
        std::string trimmed = TrimAscii(Narrow(cursorEstCachePct));
        while (!trimmed.empty() && trimmed.back() == '%')
            trimmed.pop_back();
        trimmed = TrimAscii(trimmed);
        if (trimmed.empty()) {
            SetMetaLocked("cursor_est_cache_pct", "");
        } else {
            char* endPtr = nullptr;
            const double val = std::strtod(trimmed.c_str(), &endPtr);
            if (endPtr != trimmed.c_str() && std::isfinite(val)) {
                const double clamped = std::clamp(val, 0.0, 100.0);
                char buf[32] = {};
                if (std::abs(clamped - std::round(clamped)) < 1e-6)
                    snprintf(buf, sizeof(buf), "%.0f", std::round(clamped));
                else
                    snprintf(buf, sizeof(buf), "%.1f", clamped);
                SetMetaLocked("cursor_est_cache_pct", buf);
            }
        }
    }
    return L"{\"op\":\"ok\"}";
}

std::wstring AiUsageMonitor::SaveProviderBalanceJson(const std::wstring& providerId, const std::wstring& appType,
                                                     const std::wstring& tmpl, const std::wstring& url,
                                                     const std::wstring& jsonPath, const std::wstring& currency, double divisor)
{
    std::lock_guard g(dbMutex_);
    if (!EnsureInitializedLocked())
        return L"{\"op\":\"error\",\"message\":\"ai usage database unavailable\"}";
    Stmt st(db_, "UPDATE providers SET balance_template=?1, balance_url=?2, balance_json_path=?3, "
                 "balance_currency=?4, balance_divisor=?5 WHERE id=?6 AND app_type=?7");
    if (!st)
        return L"{\"op\":\"error\",\"message\":\"update failed\"}";
    st.BindText(1, Narrow(tmpl));
    st.BindText(2, Narrow(url));
    st.BindText(3, Narrow(jsonPath));
    st.BindText(4, Narrow(currency.empty() ? L"USD" : currency));
    st.BindDouble(5, divisor > 0.0 ? divisor : 1.0);
    st.BindText(6, Narrow(providerId));
    st.BindText(7, Narrow(appType));
    sqlite3_step(st.ptr);
    return L"{\"op\":\"ok\"}";
}

std::wstring AiUsageMonitor::ImportCcSwitchJson()
{
    std::lock_guard g(dbMutex_);
    if (!EnsureInitializedLocked())
        return L"{\"op\":\"error\",\"message\":\"ai usage database unavailable\"}";
    std::string msg;
    const bool ok = ImportFromCcSwitchLocked(true, msg);
    json::JsonObject out;
    out.SetNamedValue(L"op", json::JsonValue::CreateStringValue(ok ? L"ok" : L"error"));
    out.SetNamedValue(L"message", json::JsonValue::CreateStringValue(Widen(msg)));
    return std::wstring(out.Stringify());
}

std::wstring AiUsageMonitor::ImportCursorCsvJson(const std::wstring& filePath, bool deleteAfter)
{
    auto errJson = [](const std::wstring& msg) {
        json::JsonObject out;
        out.SetNamedValue(L"op", json::JsonValue::CreateStringValue(L"error"));
        out.SetNamedValue(L"message", json::JsonValue::CreateStringValue(msg));
        return std::wstring(out.Stringify());
    };

    if (filePath.empty())
        return errJson(Tr(L"No CSV file selected."));

    const fs::path p(filePath);
    if (_wcsicmp(p.extension().c_str(), L".csv") != 0)
        return errJson(Tr(L"Please choose a .csv file exported from Cursor."));

    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(filePath.c_str(), GetFileExInfoStandard, &fad) ||
        (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        return errJson(Tr(L"Selected CSV file could not be opened."));
    }
    const uint64_t fsize = (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | static_cast<uint64_t>(fad.nFileSizeLow);
    if (fsize == 0 || fsize > 64ULL * 1024ULL * 1024ULL)
        return errJson(Tr(L"Selected CSV file is empty or too large."));

    std::ifstream in(p, std::ios::binary);
    if (!in.is_open())
        return errJson(Tr(L"Selected CSV file could not be opened."));
    std::string csvBytes(static_cast<size_t>(fsize), '\0');
    in.read(csvBytes.data(), static_cast<std::streamsize>(fsize));
    csvBytes.resize(static_cast<size_t>(in.gcount()));
    in.close();

    return ImportCursorCsvBytesJson(csvBytes, filePath, deleteAfter);
}

std::wstring AiUsageMonitor::ImportCursorCsvTextJson(const std::wstring& csvText)
{
    const std::string utf8 = Narrow(csvText);
    if (utf8.empty() || utf8.size() > 16ULL * 1024ULL * 1024ULL) {
        json::JsonObject out;
        out.SetNamedValue(L"op", json::JsonValue::CreateStringValue(L"error"));
        out.SetNamedValue(L"message", json::JsonValue::CreateStringValue(Tr(L"Cursor CSV data is empty or too large.")));
        return std::wstring(out.Stringify());
    }
    return ImportCursorCsvBytesJson(utf8, L"", false);
}

std::wstring AiUsageMonitor::ImportCursorCsvBytesJson(const std::string& csvBytes, const std::wstring& filePath, bool deleteAfter)
{
    auto errJson = [](const std::wstring& msg) {
        json::JsonObject out;
        out.SetNamedValue(L"op", json::JsonValue::CreateStringValue(L"error"));
        out.SetNamedValue(L"message", json::JsonValue::CreateStringValue(msg));
        return std::wstring(out.Stringify());
    };

    std::vector<ai_usage_detail::ParsedCursorCsvRow> rows;
    std::string parseErr;
    if (!ai_usage_detail::ParseCursorUsageCsv(csvBytes, rows, parseErr) || rows.empty()) {
        return errJson(Tr(!filePath.empty()
            ? L"Cursor CSV import failed: no valid usage rows found. Original file kept."
            : L"Cursor CSV import failed: no valid usage rows found."));
    }

    int insertedCount = 0;
    int replacedCount = 0;
    int zeroCostCount = 0;
    {
        std::lock_guard g(dbMutex_);
        if (!EnsureInitializedLocked())
            return errJson(Tr(L"ai usage database unavailable"));

        SqliteTransaction tx(db_);
        if (!tx.Begin())
            return errJson(Tr(L"Failed to start database transaction. Original file kept."));

        int64_t minTs = 0, maxTs = 0;
        bool hasCursorApp = false;
        bool hasDailyRows = false;
        bool hasGranularRows = false;
        std::unordered_set<std::string> importedApps;
        for (const auto& r : rows) {
            importedApps.insert(r.event.appType);
            if (r.event.appType == "cursor")
                hasCursorApp = true;
            if (r.event.dataSource == "cursor_daily_csv")
                hasDailyRows = true;
            else
                hasGranularRows = true;
            if (r.event.createdAt <= 0)
                continue;
            if (minTs == 0 || r.event.createdAt < minTs)
                minTs = r.event.createdAt;
            if (r.event.createdAt > maxTs)
                maxTs = r.event.createdAt;
        }
        if (hasCursorApp && minTs > 0 && maxTs >= minTs) {
            Stmt delLocal(db_, "DELETE FROM request_logs WHERE app_type='cursor' AND data_source='cursor_local' "
                               "AND input_tokens=0 AND output_tokens=0 AND created_at BETWEEN ?1 AND ?2");
            if (delLocal) {
                delLocal.BindInt64(1, minTs - 60);
                delLocal.BindInt64(2, maxTs + (hasDailyRows ? 86400 : 60));
                if (sqlite3_step(delLocal.ptr) == SQLITE_DONE)
                    replacedCount = sqlite3_changes(db_);
            }
        }
        if (hasGranularRows && minTs > 0 && maxTs >= minTs) {
            Stmt delDaily(db_, "DELETE FROM request_logs WHERE data_source='cursor_daily_csv' AND app_type=?1 "
                               "AND created_at BETWEEN ?2 AND ?3");
            if (delDaily) {
                for (const auto& app : importedApps) {
                    sqlite3_reset(delDaily.ptr);
                    sqlite3_clear_bindings(delDaily.ptr);
                    delDaily.BindText(1, app);
                    delDaily.BindInt64(2, minTs - 86400);
                    delDaily.BindInt64(3, maxTs + 86400);
                    sqlite3_step(delDaily.ptr);
                }
            }
        }

        Stmt insIgnore(db_, "INSERT OR IGNORE INTO request_logs(request_id, provider_id, app_type, model, request_model, "
                            "input_tokens, output_tokens, cache_read_tokens, cache_creation_tokens, "
                            "input_cost_usd, output_cost_usd, cache_read_cost_usd, cache_creation_cost_usd, total_cost_usd, "
                            "latency_ms, status_code, session_id, data_source, created_at, pricing_model, input_token_semantics) "
                            "VALUES(?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11,?12,?13,?14,?15,?16,?17,?18,?19,?20,?21)");
        Stmt insUpsert(db_, "INSERT INTO request_logs(request_id, provider_id, app_type, model, request_model, "
                            "input_tokens, output_tokens, cache_read_tokens, cache_creation_tokens, "
                            "input_cost_usd, output_cost_usd, cache_read_cost_usd, cache_creation_cost_usd, total_cost_usd, "
                            "latency_ms, status_code, session_id, data_source, created_at, pricing_model, input_token_semantics) "
                            "VALUES(?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11,?12,?13,?14,?15,?16,?17,?18,?19,?20,?21) "
                            "ON CONFLICT(request_id) DO UPDATE SET "
                            "input_tokens=excluded.input_tokens, output_tokens=excluded.output_tokens, "
                            "cache_read_tokens=excluded.cache_read_tokens, cache_creation_tokens=excluded.cache_creation_tokens, "
                            "input_cost_usd=excluded.input_cost_usd, output_cost_usd=excluded.output_cost_usd, "
                            "cache_read_cost_usd=excluded.cache_read_cost_usd, cache_creation_cost_usd=excluded.cache_creation_cost_usd, "
                            "total_cost_usd=excluded.total_cost_usd, pricing_model=excluded.pricing_model "
                            "WHERE input_tokens!=excluded.input_tokens OR output_tokens!=excluded.output_tokens OR total_cost_usd!=excluded.total_cost_usd");
        if (!insIgnore || !insUpsert)
            return errJson(Tr(L"Failed to prepare database insert. Original file kept."));

        for (const auto& r : rows) {
            const auto& ev = r.event;
            std::string pricingModel;
            ai_usage_detail::ComputedUsageCost cost{};
            if (r.hasExplicitCost) {
                cost.totalCost = r.explicitCostUsd;
                pricingModel = "cursor_csv_exact";
            } else {
                const auto* pr = FindPricingInMap(pricing_, ev.model, pricingModel);
                if (pr) {
                    cost = ai_usage_detail::CalculateUsageCost(ev.inputTokens, ev.outputTokens, ev.cacheReadTokens,
                                                               ev.cacheCreateTokens, ev.inputTokenSemantics, *pr);
                }
            }

            Stmt& insLog = (ev.dataSource == "cursor_daily_csv") ? insUpsert : insIgnore;
            sqlite3_reset(insLog.ptr);
            sqlite3_clear_bindings(insLog.ptr);
            insLog.BindText(1, ev.requestId);
            insLog.BindText(2, ev.providerId);
            insLog.BindText(3, ev.appType);
            insLog.BindText(4, ev.model);
            insLog.BindText(5, ev.model);
            insLog.BindInt64(6, ev.inputTokens);
            insLog.BindInt64(7, ev.outputTokens);
            insLog.BindInt64(8, ev.cacheReadTokens);
            insLog.BindInt64(9, ev.cacheCreateTokens);
            insLog.BindText(10, FormatUsdDecimal(cost.inputCost));
            insLog.BindText(11, FormatUsdDecimal(cost.outputCost));
            insLog.BindText(12, FormatUsdDecimal(cost.cacheReadCost));
            insLog.BindText(13, FormatUsdDecimal(cost.cacheCreateCost));
            insLog.BindText(14, FormatUsdDecimal(cost.totalCost));
            insLog.BindInt64(15, ev.latencyMs);
            insLog.BindInt(16, ev.statusCode);
            insLog.BindText(17, ev.sessionId);
            insLog.BindText(18, ev.dataSource);
            insLog.BindInt64(19, ev.createdAt > 0 ? ev.createdAt : NowEpochSec());
            insLog.BindText(20, pricingModel);
            insLog.BindInt(21, ev.inputTokenSemantics);

            if (sqlite3_step(insLog.ptr) != SQLITE_DONE)
                return errJson(Tr(L"Database write failed while importing CSV. Original file kept."));
            if (sqlite3_changes(db_) > 0)
                ++insertedCount;
            if (cost.totalCost <= 0.0)
                ++zeroCostCount;
        }

        if (!tx.Commit())
            return errJson(Tr(L"Database commit failed. Original file kept."));
    }

    bool deleted = false;
    if (deleteAfter && !filePath.empty())
        deleted = (DeleteFileW(filePath.c_str()) != FALSE);

    std::wstring msg = deleted
        ? TrFormat(L"Imported %d Cursor CSV records (%d parsed, replaced %d local placeholders) and deleted the source CSV.",
                   insertedCount, static_cast<int>(rows.size()), replacedCount)
        : (deleteAfter && !filePath.empty()
               ? TrFormat(L"Imported %d Cursor CSV records (%d parsed), but could not delete the source CSV.",
                          insertedCount, static_cast<int>(rows.size()))
               : (replacedCount > 0
                      ? TrFormat(L"Imported %d Cursor CSV records (%d parsed, replaced %d local placeholders).",
                                 insertedCount, static_cast<int>(rows.size()), replacedCount)
                      : TrFormat(L"Imported %d Cursor CSV records (%d parsed).",
                                 insertedCount, static_cast<int>(rows.size()))));
    if (zeroCostCount > 0) {
        msg += L" " + TrFormat(L"(%d included/subscription rows carry $0 extra charge in the CSV.)", zeroCostCount);
    }
    Log(L"ai-usage: %s", msg.c_str());

    json::JsonObject out;
    out.SetNamedValue(L"op", json::JsonValue::CreateStringValue(L"ok"));
    out.SetNamedValue(L"imported", json::JsonValue::CreateNumberValue(static_cast<double>(insertedCount)));
    out.SetNamedValue(L"parsed", json::JsonValue::CreateNumberValue(static_cast<double>(rows.size())));
    out.SetNamedValue(L"replaced", json::JsonValue::CreateNumberValue(static_cast<double>(replacedCount)));
    out.SetNamedValue(L"zeroCostCount", json::JsonValue::CreateNumberValue(static_cast<double>(zeroCostCount)));
    out.SetNamedValue(L"deleted", json::JsonValue::CreateBooleanValue(deleted));
    out.SetNamedValue(L"message", json::JsonValue::CreateStringValue(msg));
    return std::wstring(out.Stringify());
}

std::wstring AiUsageMonitor::SyncPricingJson(bool force)
{
    std::string msg;
    int synced = 0, backfilled = 0, catalogCount = 0;
    const bool ok = SyncPricingFromModelsDev(force, msg, synced, backfilled, &catalogCount);
    json::JsonObject out;
    out.SetNamedValue(L"op", json::JsonValue::CreateStringValue(ok ? L"ok" : L"error"));
    const std::wstring uiMsg = ok
        ? (catalogCount > 0
               ? TrFormat(L"Pricing updated: fetched %d models (%d added or changed, %d usage records recalculated).",
                          catalogCount, synced, backfilled)
               : TrFormat(L"Pricing updated (%d model entries synced, %d usage records recalculated).", synced, backfilled))
        : (msg.empty() ? std::wstring(Tr(L"Could not sync pricing from models.dev.")) : Widen(msg));
    out.SetNamedValue(L"message", json::JsonValue::CreateStringValue(uiMsg));
    out.SetNamedValue(L"catalogCount", json::JsonValue::CreateNumberValue(static_cast<double>(catalogCount)));
    out.SetNamedValue(L"synced", json::JsonValue::CreateNumberValue(static_cast<double>(synced)));
    out.SetNamedValue(L"backfilled", json::JsonValue::CreateNumberValue(static_cast<double>(backfilled)));
    return std::wstring(out.Stringify());
}

namespace ai_usage_detail {

namespace {

struct GrokVersionRank {
    int major = 0;
    int minor = 0;
    int patch = 0;
};

bool IsExcludedGrokVariant(const std::string& lowerId)
{
    return lowerId.find("imagine") != std::string::npos ||
           lowerId.find("image") != std::string::npos ||
           lowerId.find("video") != std::string::npos ||
           lowerId.find("vision") != std::string::npos ||
           lowerId.find("non-reasoning") != std::string::npos ||
           lowerId.find("-mini") != std::string::npos ||
           lowerId.find("-lite") != std::string::npos ||
           lowerId.find("-fast") != std::string::npos;
}

GrokVersionRank ParseGrokVersionRank(const std::string& lowerId)
{
    GrokVersionRank v;
    if (lowerId.rfind("grok-", 0) != 0)
        return v;
    size_t i = 5; // after "grok-"
    auto parseNum = [&](int& out) -> bool {
        if (i >= lowerId.size() || !std::isdigit(static_cast<unsigned char>(lowerId[i])))
            return false;
        long long val = 0;
        while (i < lowerId.size() && std::isdigit(static_cast<unsigned char>(lowerId[i]))) {
            val = std::min(9999LL, val * 10 + (lowerId[i] - '0'));
            ++i;
        }
        out = static_cast<int>(val);
        return true;
    };
    if (!parseNum(v.major))
        return v;
    if (i < lowerId.size() && (lowerId[i] == '.' || lowerId[i] == '-')) {
        const size_t save = i++;
        if (!parseNum(v.minor)) {
            i = save;
            return v;
        }
        if (i < lowerId.size() && (lowerId[i] == '.' || lowerId[i] == '-')) {
            const size_t save2 = i++;
            if (!parseNum(v.patch))
                i = save2;
        }
    }
    return v;
}

bool IsGenericCursorProductLabel(const std::string& lowerModel)
{
    return lowerModel.empty() || lowerModel == "grok build" || lowerModel == "grok-build" ||
           lowerModel == "grok bot" || lowerModel == "grok-bot" || lowerModel == "grokbot" ||
           lowerModel == "chat" || lowerModel == "grok chat" || lowerModel == "grok-chat" ||
           lowerModel == "cursor" || lowerModel == "default";
}

bool IsCursorAggregateSummary(const CursorPlanEstimateInput& item)
{
    const bool isCsvSource = (item.dataSource == "cursor_daily_csv" || item.dataSource == "cursor_csv");
    const bool isCursorRollup = item.dataSource.empty() &&
        (item.appType == "cursor" || item.appType == "grokbot" || item.appType == "grokchat");
    if (!isCsvSource && !isCursorRollup)
        return false;
    return item.inputTokens > 0 && item.outputTokens == 0 && item.cacheReadTokens == 0 && item.cacheCreateTokens == 0;
}

bool IsCleanGrokFlagshipId(const std::string& lowerId)
{
    return lowerId.find("multi-agent") == std::string::npos &&
           lowerId.find("beta") == std::string::npos &&
           lowerId.find("0309") == std::string::npos &&
           lowerId.find("-0") == std::string::npos;
}

} // namespace

std::string SelectLatestGrokModelFromCatalog(const std::vector<CatalogModelCandidate>& candidates)
{
    const CatalogModelCandidate* best = nullptr;
    for (const auto& c : candidates) {
        if (!c.hasCost || c.modelId.empty() || c.modelId.find('/') != std::string::npos)
            continue;
        const std::string id = ToLowerAscii(c.modelId);
        if (id.rfind("grok-", 0) != 0 || IsExcludedGrokVariant(id))
            continue;
        if (!best) {
            best = &c;
            continue;
        }
        const std::string bid = ToLowerAscii(best->modelId);
        const auto better = [&]() -> bool {
            const int xaiA = (ToLowerAscii(c.providerId) == "xai") ? 1 : 0;
            const int xaiB = (ToLowerAscii(best->providerId) == "xai") ? 1 : 0;
            if (xaiA != xaiB) return xaiA > xaiB;

            const int rsnA = c.reasoning ? 1 : 0;
            const int rsnB = best->reasoning ? 1 : 0;
            if (rsnA != rsnB) return rsnA > rsnB;

            if (!c.releaseDate.empty() || !best->releaseDate.empty()) {
                if (c.releaseDate != best->releaseDate)
                    return c.releaseDate > best->releaseDate;
            }

            const int cleanA = IsCleanGrokFlagshipId(id) ? 1 : 0;
            const int cleanB = IsCleanGrokFlagshipId(bid) ? 1 : 0;
            const auto va = ParseGrokVersionRank(id);
            const auto vb = ParseGrokVersionRank(bid);
            if (va.major != vb.major) return va.major > vb.major;
            if (cleanA != cleanB) return cleanA > cleanB;
            if (va.minor != vb.minor) return va.minor > vb.minor;
            if (va.patch != vb.patch) return va.patch > vb.patch;
            return id.size() < bid.size();
        };
        if (better())
            best = &c;
    }
    return best ? ToLowerAscii(best->modelId) : std::string();
}

std::string ResolveCursorBenchmarkModel(const std::map<std::string, PricingRates>& pricing,
                                        const std::string& preferredLatestGrokId,
                                        const PricingRates** outRates)
{
    if (outRates)
        *outRates = nullptr;
    if (pricing.empty())
        return {};

    auto tryPickWithXhigh = [&](const std::string& baseId, std::string& resolvedId) -> const PricingRates* {
        if (baseId.empty())
            return nullptr;
        const std::string lower = ToLowerAscii(baseId);
        std::string matched;
        if (!EndsWith(lower, "-xhigh")) {
            if (const auto* px = FindPricingInMap(pricing, lower + "-xhigh", matched);
                px && EndsWith(matched, "-xhigh")) {
                resolvedId = matched;
                return px;
            }
        }
        if (const auto* p = FindPricingInMap(pricing, lower, matched); p) {
            resolvedId = matched;
            return p;
        }
        return nullptr;
    };

    std::string resolved;
    if (!preferredLatestGrokId.empty()) {
        if (const auto* p = tryPickWithXhigh(preferredLatestGrokId, resolved); p) {
            if (outRates)
                *outRates = p;
            return resolved;
        }
    }

    // Fallback: scan local pricing catalog for the highest flagship Grok model.
    const PricingRates* bestRate = nullptr;
    std::string bestId;
    GrokVersionRank bestVer{};
    int bestClean = -1;
    int bestBuild = -1;
    for (const auto& kv : pricing) {
        const std::string& id = kv.first;
        if (id.rfind("grok-", 0) != 0 || IsExcludedGrokVariant(id))
            continue;
        if (kv.second.inputPerMillion <= 0.0 && kv.second.outputPerMillion <= 0.0)
            continue;
        const auto ver = ParseGrokVersionRank(id);
        if (ver.major <= 0)
            continue;
        const int clean = IsCleanGrokFlagshipId(id) ? 1 : 0;
        // Prefer standard minor versions (< 10 or non-date codes like 4.20) when release_date is unavailable offline.
        const int nonDateMinor = (ver.minor < 10) ? 1 : 0;
        const int bestNonDateMinor = (bestVer.minor < 10) ? 1 : 0;
        const int hasBuild = (id.find("-build") != std::string::npos) ? 1 : 0;
        const bool isBetter = !bestRate ||
            std::make_tuple(ver.major, clean, nonDateMinor, ver.minor, ver.patch, hasBuild) >
            std::make_tuple(bestVer.major, bestClean, bestNonDateMinor, bestVer.minor, bestVer.patch, bestBuild);
        if (isBetter) {
            bestRate = &kv.second;
            bestId = kv.second.modelId;
            bestVer = ver;
            bestClean = clean;
            bestBuild = hasBuild;
        }
    }
    if (bestRate) {
        if (const auto* px = tryPickWithXhigh(bestId, resolved); px) {
            if (outRates)
                *outRates = px;
            return resolved;
        }
        if (outRates)
            *outRates = bestRate;
        return bestId;
    }
    return {};
}

CursorPlanEstimateResult ComputeCursorPlanEstimate(const CursorPlanEstimateInput& item,
                                                   const std::map<std::string, PricingRates>& pricing,
                                                   const std::string& latestGrokModelId,
                                                   double cacheHitPercent)
{
    CursorPlanEstimateResult res;
    res.totalEstimatedUsd = std::max(0.0, item.actualCostUsd);
    if (!IsCursorAggregateSummary(item) || pricing.empty())
        return res;

    const PricingRates* rate = nullptr;
    std::string resolvedModel;
    const std::string lowerModel = ToLowerAscii(TrimAscii(item.model));
    if (!IsGenericCursorProductLabel(lowerModel)) {
        std::string matchedX;
        if (!EndsWith(lowerModel, "-xhigh")) {
            if (const auto* px = FindPricingInMap(pricing, lowerModel + "-xhigh", matchedX);
                px && EndsWith(matchedX, "-xhigh")) {
                rate = px;
                resolvedModel = matchedX;
            }
        }
        if (!rate)
            rate = FindPricingInMap(pricing, lowerModel, resolvedModel);
    }
    if (!rate)
        resolvedModel = ResolveCursorBenchmarkModel(pricing, latestGrokModelId, &rate);
    if (!rate)
        return res;

    const double clampedCache = std::isfinite(cacheHitPercent) ? std::clamp(cacheHitPercent, 0.0, 100.0) : 85.0;
    const double cacheFrac = clampedCache / 100.0;
    const double nonCacheFrac = std::max(0.0, 1.0 - cacheFrac);
    // Extra High (xhigh) thinking profile: internal reasoning + answer output consume ~15% of non-cached tokens.
    constexpr double kXHighOutputShareOfNonCache = 0.15;
    const double outFrac = nonCacheFrac * kXHighOutputShareOfNonCache;
    const double inFrac = nonCacheFrac * (1.0 - kXHighOutputShareOfNonCache);
    const double cacheRate = (rate->cacheReadPerMillion > 0.0) ? rate->cacheReadPerMillion : rate->inputPerMillion;

    const double blendedPerMillion =
        inFrac * rate->inputPerMillion +
        cacheFrac * cacheRate +
        outFrac * rate->outputPerMillion;
    const double rawEstUsd = (static_cast<double>(item.inputTokens) / 1'000'000.0) * blendedPerMillion;

    res.pricingModelId = resolvedModel;
    if (rawEstUsd > res.totalEstimatedUsd + 1e-9) {
        res.extraEstimatedUsd = rawEstUsd - res.totalEstimatedUsd;
        res.totalEstimatedUsd = rawEstUsd;
        res.isEstimated = true;
    }
    return res;
}

ComputedUsageCost CalculateUsageCost(int64_t inputTokens, int64_t outputTokens, int64_t cacheReadTokens,
                                       int64_t cacheCreateTokens, int inputTokenSemantics, const PricingRates& p)
{
    const int64_t billableIn = (inputTokenSemantics == 1)
        ? std::max<int64_t>(0, inputTokens - std::max<int64_t>(0, cacheReadTokens))
        : std::max<int64_t>(0, inputTokens);
    ComputedUsageCost out;
    out.inputCost = static_cast<double>(billableIn) * p.inputPerMillion / 1'000'000.0;
    out.outputCost = static_cast<double>(std::max<int64_t>(0, outputTokens)) * p.outputPerMillion / 1'000'000.0;
    out.cacheReadCost = static_cast<double>(std::max<int64_t>(0, cacheReadTokens)) * p.cacheReadPerMillion / 1'000'000.0;
    out.cacheCreateCost = static_cast<double>(std::max<int64_t>(0, cacheCreateTokens)) * p.cacheCreatePerMillion / 1'000'000.0;
    out.totalCost = out.inputCost + out.outputCost + out.cacheReadCost + out.cacheCreateCost;
    return out;
}

bool IsTargetRelativeUsagePath(std::wstring_view toolKind, std::wstring_view relPath)
{
    if (relPath.empty())
        return false;
    const size_t slashPos = relPath.find_last_of(L"\\/");
    const std::wstring_view name = (slashPos == std::wstring_view::npos) ? relPath : relPath.substr(slashPos + 1);
    if (name.empty())
        return false;

    if (toolKind == L"agy")
        return name == L"transcript_full.jsonl";
    if (toolKind == L"codex")
        return name.rfind(L"rollout-", 0) == 0 && name.size() >= 6 && name.compare(name.size() - 6, 6, L".jsonl") == 0;
    if (toolKind == L"grok")
        return name == L"updates.jsonl";
    if (toolKind == L"codebuddy_trace") {
        if (name.rfind(L"trace_", 0) != 0 || name.size() < 6 || name.compare(name.size() - 6, 6, L".jsonl") != 0)
            return false;
        size_t pos = 0;
        while (pos < relPath.size()) {
            const size_t sep = relPath.find_first_of(L"\\/", pos);
            if (sep == std::wstring_view::npos)
                break;
            const std::wstring_view seg = relPath.substr(pos, sep - pos);
            if (seg.size() == 8 && _wcsnicmp(seg.data(), L"payloads", 8) == 0)
                return false;
            pos = sep + 1;
        }
        return true;
    }
    return name.size() >= 6 && name.compare(name.size() - 6, 6, L".jsonl") == 0;
}

bool ParseCursorUsageCsv(const std::string& csvText, std::vector<ParsedCursorCsvRow>& outRows, std::string& outError)
{
    outRows.clear();
    outError.clear();
    const auto records = SplitCsvRecords(csvText);
    if (records.size() < 2) {
        outError = "CSV has no data rows";
        return false;
    }

    int colDate = -1, colPeriodEnd = -1, colId = -1, colModel = -1, colProduct = -1, colKind = -1;
    int colInWrite = -1, colInNoWrite = -1, colCacheRead = -1, colOutput = -1, colTotal = -1, colCost = -1;

    const auto& hdr = records[0];
    for (int i = 0; i < static_cast<int>(hdr.size()); ++i) {
        std::string h = ToLowerAscii(TrimAscii(hdr[static_cast<size_t>(i)]));
        if (h == "date" || h == "timestamp" || h == "created at" || h == "created_at" || h == "time" ||
            h == "event time" || h == "event_time" || h == "eventtime" ||
            h == "period_start" || h == "period start" || h == "start_time" || h == "start time")
            colDate = i;
        else if (h == "period_end" || h == "period end" || h == "end_time" || h == "end time")
            colPeriodEnd = i;
        else if (h == "billing_item_id" || h == "billing item id" || h == "event_id" || h == "event id" ||
                 h == "request_id" || h == "request id" || h == "id")
            colId = i;
        else if (h == "model" || h == "model name" || h == "model_name" || h == "model_id" || h == "model id")
            colModel = i;
        else if (h == "product" || h == "service" || h == "client" || h == "client_type" || h == "client type" ||
                 h == "app" || h == "category" || h == "usage_type" || h == "usage type")
            colProduct = i;
        else if (h == "kind" || h == "type" || h == "status" || h == "charge_category" || h == "charge category")
            colKind = i;
        else if (h == "input (w/ cache write)" || h == "input_with_cache_write" || h == "input w/ cache write" ||
                 h == "cache write" || h == "cache_write" || h == "cache creation tokens" ||
                 h == "cache_write_tokens" || h == "cache_creation_tokens" || h == "cache_creation_input_tokens")
            colInWrite = i;
        else if (h == "input (w/o cache write)" || h == "input_without_cache_write" || h == "input w/o cache write" ||
                 h == "input tokens" || h == "input_tokens" || h == "input" ||
                 h == "prompt_tokens" || h == "prompt tokens")
            colInNoWrite = i;
        else if (h == "cache read" || h == "cache_read" || h == "cache read tokens" || h == "cache_read_tokens" ||
                 h == "cached_tokens" || h == "cached tokens")
            colCacheRead = i;
        else if (h == "output tokens" || h == "output_tokens" || h == "output" ||
                 h == "completion_tokens" || h == "completion tokens")
            colOutput = i;
        else if (h == "total tokens" || h == "total_tokens" || h == "total" ||
                 h == "tokens" || h == "total_token_count" || h == "totaltokens")
            colTotal = i;
        else if (h == "cost" || h == "cost (usd)" || h == "cost ($)" || h == "total cost" || h == "total_cost" ||
                 h == "usd" || h == "cost_usd" || h == "amount" || h == "amount_usd" || h == "amount (usd)" ||
                 h == "contracted_cost" || h == "contracted cost" || h == "contracted" ||
                 h == "spend" || h == "spend (usd)" || h == "price")
            colCost = i;
    }

    const bool hasMetricCol = (colInWrite >= 0 || colInNoWrite >= 0 || colCacheRead >= 0 || colOutput >= 0 || colTotal >= 0 || colCost >= 0);
    if (colDate < 0 || !hasMetricCol) {
        outError = "Unrecognized Cursor CSV header";
        return false;
    }

    const bool isPeriodSummaryCsv = (colPeriodEnd >= 0);

    auto cell = [](const std::vector<std::string>& row, int col) -> std::string {
        if (col < 0 || col >= static_cast<int>(row.size()))
            return {};
        return TrimAscii(row[static_cast<size_t>(col)]);
    };

    std::unordered_map<std::string, int> dupCount;
    for (size_t r = 1; r < records.size(); ++r) {
        const auto& row = records[r];
        const std::string dateRaw = cell(row, colDate);
        const int64_t ts = ParseCursorTimestamp(dateRaw);
        if (ts <= 0)
            continue;

        const std::string productRaw = cell(row, colProduct);
        const std::string productLower = ToLowerAscii(productRaw);
        std::string appType = "cursor";
        if (productLower.find("grok bot") != std::string::npos || productLower.find("grok-bot") != std::string::npos ||
            productLower.find("grokbot") != std::string::npos) {
            appType = "grokbot";
        } else if (productLower == "chat" || productLower == "grok chat") {
            appType = "grokchat";
        }

        std::string model = cell(row, colModel);
        if (model.empty())
            model = !productRaw.empty() ? productRaw : std::string("cursor");

        const std::string kindLower = ToLowerAscii(cell(row, colKind));
        const int64_t inNoWrite = ParseCsvInt64(cell(row, colInNoWrite));
        const int64_t inWrite = ParseCsvInt64(cell(row, colInWrite));
        const int64_t cacheRead = ParseCsvInt64(cell(row, colCacheRead));
        const int64_t outTok = ParseCsvInt64(cell(row, colOutput));
        const int64_t totalTok = ParseCsvInt64(cell(row, colTotal));

        const std::string costRaw = cell(row, colCost);
        double costUsd = 0.0;
        bool hasCost = ParseCsvCostUsd(costRaw, costUsd);

        if (inNoWrite == 0 && inWrite == 0 && cacheRead == 0 && outTok == 0 && totalTok == 0 &&
            (!hasCost || costUsd <= 0.0)) {
            continue;
        }

        const bool hasCompCols = (colInNoWrite >= 0 || colInWrite >= 0 || colCacheRead >= 0 || colOutput >= 0);
        if (!isPeriodSummaryCsv && hasCompCols && hasCost && costUsd == 0.0 &&
            kindLower.find("included") != std::string::npos) {
            hasCost = false; // Allow model_pricing API-equivalent calculation on detailed per-request included rows
        }
        const int64_t effInNoWrite = (!hasCompCols && colTotal >= 0 && totalTok > 0) ? totalTok : inNoWrite;

        ParsedCursorCsvRow item;
        if (isPeriodSummaryCsv) {
            const std::string periodEndRaw = cell(row, colPeriodEnd);
            const std::string dailyKey = dateRaw + "|" + periodEndRaw + "|" + appType + "|" + model;
            item.event.requestId = "cursor-daily:" + Fnv1a64Hex(dailyKey);
            item.event.dataSource = "cursor_daily_csv";
            item.event.providerId = "_cursor_daily_csv";
        } else {
            const std::string idRaw = cell(row, colId);
            if (!idRaw.empty()) {
                item.event.requestId = "cursor-csv:id:" + idRaw;
            } else {
                const std::string baseDigest = dateRaw + "|" + model + "|" + std::to_string(effInNoWrite) + "|" +
                    std::to_string(inWrite) + "|" + std::to_string(cacheRead) + "|" +
                    std::to_string(outTok) + "|" + costRaw;
                const int occIdx = dupCount[baseDigest]++;
                item.event.requestId = "cursor-csv:" + Fnv1a64Hex(baseDigest + "|#" + std::to_string(occIdx));
            }
            item.event.dataSource = "cursor_csv";
            item.event.providerId = "_cursor_csv";
        }
        item.event.appType = std::move(appType);
        item.event.model = std::move(model);
        item.event.inputTokens = effInNoWrite;
        item.event.cacheCreateTokens = inWrite;
        item.event.cacheReadTokens = cacheRead;
        item.event.outputTokens = outTok;
        item.event.statusCode = 200;
        item.event.createdAt = ts;
        item.event.inputTokenSemantics = 2;
        item.hasExplicitCost = hasCost;
        item.explicitCostUsd = costUsd;
        outRows.push_back(std::move(item));
    }

    if (outRows.empty()) {
        outError = "No valid rows in Cursor CSV";
        return false;
    }
    return true;
}

bool InitUsageSchemaForTest(sqlite3* db)
{
    return db != nullptr && ExecSql(db, kUsageSchemaSql);
}

bool ScanUsageFileForTest(sqlite3* db, const std::wstring& toolKind, const std::wstring& fullPath,
                          const std::map<std::string, PricingRates>& pricing, int* insertedCount)
{
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(fullPath.c_str(), GetFileExInfoStandard, &fad))
        return false;
    const int64_t fsize = (static_cast<int64_t>(fad.nFileSizeHigh) << 32) | static_cast<int64_t>(fad.nFileSizeLow);
    const int64_t mtime = FileTimeToEpochSec(fad.ftLastWriteTime);
    bool traceDone = false;
    return AiUsageMonitor::ScanFileThreeStage(db, nullptr, nullptr, pricing, nullptr,
                                              toolKind, fullPath, fsize, mtime, traceDone, insertedCount);
}

} // namespace ai_usage_detail

} // namespace atrium
