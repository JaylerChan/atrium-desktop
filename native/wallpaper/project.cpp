#include "project.h"
#include <algorithm>
#include <fstream>
#include <stdexcept>
#include <map>
#include <cmath>
#include <winrt/Windows.Security.Cryptography.h>
#include <winrt/Windows.Security.Cryptography.Core.h>
#include <winrt/Windows.Storage.Streams.h>

namespace atrium::wallpaper {
using namespace std::string_literals;

static std::wstring Lower(std::wstring text)
{
    std::ranges::transform(text, text.begin(), [](wchar_t c) { return static_cast<wchar_t>(towlower(c)); });
    return text;
}

std::wstring ReadText(const fs::path& path)
{
    const auto size = fs::file_size(path);
    if (!size || size > 1024 * 1024)
        throw std::runtime_error("Invalid configuration size");
    std::string bytes(static_cast<size_t>(size), '\0');
    std::ifstream in(path, std::ios::binary);
    if (!in.read(bytes.data(), static_cast<std::streamsize>(size)))
        throw std::runtime_error("Cannot read configuration");
    if (bytes.starts_with("\xef\xbb\xbf"))
        bytes.erase(0, 3);
    return std::wstring(winrt::to_hstring(bytes));
}

void SaveText(const fs::path& path, std::wstring_view data, bool durable)
{
    auto temp = path;
    temp += L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
    std::ofstream out(temp, std::ios::binary | std::ios::trunc);
    out << winrt::to_string(data);
    out.close();
    if (!out || !MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | (durable ? MOVEFILE_WRITE_THROUGH : 0))) {
        DeleteFileW(temp.c_str());
        throw std::runtime_error("Cannot save configuration");
    }
}

std::wstring ContentType(const fs::path& file)
{
    static const std::map<std::wstring, std::wstring> types{{L".html", L"text/html; charset=utf-8"},
                                                            {L".htm", L"text/html; charset=utf-8"},
                                                            {L".css", L"text/css"},
                                                            {L".js", L"text/javascript"},
                                                            {L".mjs", L"text/javascript"},
                                                            {L".jpg", L"image/jpeg"},
                                                            {L".jpeg", L"image/jpeg"},
                                                            {L".png", L"image/png"},
                                                            {L".webp", L"image/webp"},
                                                            {L".avif", L"image/avif"},
                                                            {L".gif", L"image/gif"},
                                                            {L".svg", L"image/svg+xml"},
                                                            {L".woff2", L"font/woff2"},
                                                            {L".woff", L"font/woff"},
                                                            {L".ttf", L"font/ttf"},
                                                            {L".mp3", L"audio/mpeg"},
                                                            {L".ogg", L"audio/ogg"},
                                                            {L".flac", L"audio/flac"},
                                                            {L".wav", L"audio/wav"},
                                                            {L".m4a", L"audio/mp4"},
                                                            {L".aac", L"audio/aac"},
                                                            {L".opus", L"audio/opus"},
                                                            {L".mp4", L"video/mp4"},
                                                            {L".webm", L"video/webm"},
                                                            {L".json", L"application/json"},
                                                            {L".glsl", L"text/plain"},
                                                            {L".frag", L"text/plain"},
                                                            {L".vert", L"text/plain"}};
    const auto found = types.find(Lower(file.extension().wstring()));
    return found == types.end() ? L"" : found->second;
}

std::optional<fs::path> ResourcePath(const Project& project, std::wstring relative)
{
    if (relative.empty() || relative.size() > 2048 || relative.find_first_of(L":?#*\"|<>%") != std::wstring::npos || relative.find(L'\0') != std::wstring::npos)
        return {};
    std::ranges::replace(relative, L'\\', L'/');
    const fs::path path(relative);
    if (path.has_root_path() || ContentType(path).empty())
        return {};
    auto full = project.source.parent_path();
    if (project.standalone && path != project.source.filename())
        return {}; // A loose HTML file grants no access to its siblings.
    for (const auto& part : path) {
        auto name = part.wstring();
        if (name.empty() || name.front() == L'.' || name.back() == L'.' || name.back() == L' ')
            return {};
        full /= part;
        auto flags = GetFileAttributesW(full.c_str());
        if (flags == INVALID_FILE_ATTRIBUTES || (flags & FILE_ATTRIBUTE_REPARSE_POINT))
            return {};
    }
    std::error_code ec;
    if (!fs::is_regular_file(full, ec) || fs::hard_link_count(full, ec) != 1 || ec)
        return {};
    return full;
}

static json::JsonObject Properties(const json::JsonObject& definitions, const json::JsonObject& values)
{
    json::JsonObject out;
    if (definitions.Size() > 128)
        throw std::runtime_error("Too many wallpaper properties");
    for (const auto& item : definitions) {
        const auto key = item.Key();
        if (key == L"__proto__" || key == L"prototype" || key == L"constructor" || key.size() > 96 || item.Value().ValueType() != json::JsonValueType::Object)
            continue;
        auto spec = item.Value().GetObject();
        if (!spec.HasKey(L"value"))
            continue;
        auto value = values.HasKey(key) ? values.Lookup(key) : spec.Lookup(L"value");
        const auto type = spec.GetNamedString(L"type", L"");
        if (type == L"slider") {
            const double lo = spec.GetNamedNumber(L"min", 0), hi = spec.GetNamedNumber(L"max", 100);
            if (lo > hi || value.ValueType() != json::JsonValueType::Number)
                continue;
            value = json::JsonValue::CreateNumberValue(std::clamp(value.GetNumber(), lo, hi));
        } else if (type == L"textinput") {
            if (value.ValueType() != json::JsonValueType::String || value.GetString().size() > 256)
                continue;
        } else if (type == L"combo") {
            bool allowed = false;
            for (const auto& opt : spec.GetNamedArray(L"options", json::JsonArray{})) {
                if (opt.ValueType() == json::JsonValueType::Object && opt.GetObject().HasKey(L"value") &&
                    opt.GetObject().Lookup(L"value").Stringify() == value.Stringify())
                    allowed = true;
            }
            if (!allowed)
                value = spec.Lookup(L"value");
        } else if (type != L"bool" || value.ValueType() != json::JsonValueType::Boolean) {
            continue;
        }
        json::JsonObject property;
        property.SetNamedValue(L"value", value);
        out.SetNamedValue(key, property);
    }
    return out;
}

Project LoadProject(const fs::path& source, const std::wstring& values)
{
    Project p;
    p.source = fs::absolute(source).lexically_normal();
    if (p.source.native().starts_with(L"\\\\") || GetDriveTypeW(p.source.root_path().c_str()) == DRIVE_REMOTE || !fs::is_regular_file(p.source) ||
        (GetFileAttributesW(p.source.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT))
        throw std::runtime_error("Choose a local web wallpaper");
    p.standalone = Lower(p.source.filename().wstring()) != L"project.json";
    std::wstring file = p.source.filename().wstring();
    if (!p.standalone) {
        const auto doc = json::JsonObject::Parse(ReadText(p.source));
        if (Lower(std::wstring(doc.GetNamedString(L"type", L"web"))) != L"web")
            throw std::runtime_error("Unsupported wallpaper type");
        file = doc.GetNamedString(L"file", L"index.html");
        const auto general = doc.GetNamedObject(L"general", json::JsonObject{});
        p.audio = general.GetNamedBoolean(L"supportsaudioprocessing", false);
        auto props = Properties(general.GetNamedObject(L"properties", json::JsonObject{}), json::JsonObject::Parse(values));
        p.properties = props.Stringify();
    }
    const auto entry = ResourcePath(p, file);
    if (!entry || !ContentType(*entry).starts_with(L"text/html"))
        throw std::runtime_error("Invalid local HTML entry");
    p.entry = *entry;

    // Distinct origins keep each wallpaper's browser storage and cookies separate.
    using namespace winrt::Windows::Security::Cryptography;
    const auto digest = Core::HashAlgorithmProvider::OpenAlgorithm(Core::HashAlgorithmNames::Sha256());
    const auto input = CryptographicBuffer::ConvertStringToBinary(Lower(p.source.native()), BinaryStringEncoding::Utf8);
    const auto key = CryptographicBuffer::EncodeToHexString(digest.HashData(input));
    p.origin = L"https://w" + std::wstring(key).substr(0, 40) + L".atrium.invalid/";
    return p;
}

std::wstring MakeSelection(const fs::path& path, const std::wstring& values, bool spectrum, bool muted, const std::wstring& musicJson)
{
    json::JsonObject config;
    config.SetNamedValue(L"path", json::JsonValue::CreateStringValue(fs::absolute(path).lexically_normal().native()));
    config.SetNamedValue(L"values", json::JsonObject::Parse(values));
    config.SetNamedValue(L"spectrum", json::JsonValue::CreateBooleanValue(spectrum));
    config.SetNamedValue(L"muted", json::JsonValue::CreateBooleanValue(muted));
    if (!musicJson.empty()) {
        json::JsonObject musicObj{nullptr};
        if (json::JsonObject::TryParse(musicJson, musicObj))
            config.SetNamedValue(L"music", musicObj);
    }
    return std::wstring(config.Stringify());
}

Project LoadSelection(const std::wstring& selection)
{
    const auto config = json::JsonObject::Parse(selection);
    Project project = LoadProject(std::wstring(config.GetNamedString(L"path")), std::wstring(config.GetNamedObject(L"values", json::JsonObject{}).Stringify()));
    project.muted = config.GetNamedBoolean(L"muted", false);
    project.audio = project.audio && config.GetNamedBoolean(L"spectrum", false);
    if (config.HasKey(L"music") && config.GetNamedValue(L"music").ValueType() == json::JsonValueType::Object)
        project.music = ParseMusicConfig(config.GetNamedObject(L"music"));
    return project;
}
} // namespace atrium::wallpaper
