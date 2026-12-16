#include "music.h"

#include <algorithm>
#include <cwctype>
#include <fstream>
#include <map>
#include <unordered_set>

namespace atrium::wallpaper {
namespace {

constexpr uint64_t kMaxAudioFileBytes = 512ULL * 1024 * 1024;
constexpr size_t kMaxLibraryFileBytes = 8 * 1024 * 1024;

std::wstring LowerStr(std::wstring s)
{
    std::ranges::transform(s, s.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return s;
}

std::wstring UpperStr(std::wstring s)
{
    std::ranges::transform(s, s.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towupper(c)); });
    return s;
}

bool HasControlChars(std::wstring_view text)
{
    for (wchar_t ch : text) {
        if (ch < 0x20 || ch == 0x7F)
            return true;
    }
    return false;
}

bool HasReparsePointAlongPath(const fs::path& normalized)
{
    fs::path cur = normalized.root_path();
    if (cur.empty())
        return true;
    for (const auto& part : normalized.relative_path()) {
        cur /= part;
        const DWORD attrs = GetFileAttributesW(cur.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
            return true;
    }
    return false;
}

std::optional<fs::path> ValidateLocalDirectory(const fs::path& raw)
{
    const std::wstring rawStr = raw.native();
    if (rawStr.empty() || rawStr.size() > 2048 || HasControlChars(rawStr))
        return {};
    std::error_code ec;
    fs::path p = fs::absolute(raw, ec).lexically_normal();
    if (ec || !p.is_absolute() || p.native().starts_with(L"\\\\"))
        return {};
    const fs::path root = p.root_path();
    if (root.empty() || GetDriveTypeW(root.c_str()) == DRIVE_REMOTE)
        return {};
    if (HasReparsePointAlongPath(p))
        return {};
    if (!fs::is_directory(p, ec) || ec)
        return {};
    return p;
}

MusicTrack ParseTrackNode(const json::JsonObject& obj)
{
    MusicTrack t;
    t.path = fs::path(std::wstring(obj.GetNamedString(L"path", L"")));
    t.title = std::wstring(obj.GetNamedString(L"title", L""));
    t.artist = std::wstring(obj.GetNamedString(L"artist", L""));
    t.format = std::wstring(obj.GetNamedString(L"format", L""));
    t.sizeBytes = static_cast<uint64_t>(std::max(0.0, obj.GetNamedNumber(L"sizeBytes", 0.0)));
    t.durationSec = std::max(0.0, obj.GetNamedNumber(L"durationSec", 0.0));
    t.bitrateKbps = std::max(0, static_cast<int>(obj.GetNamedNumber(L"bitrateKbps", 0.0)));
    return t;
}

void AppendValidatedTracks(const std::vector<MusicTrack>& sourceTracks, std::unordered_set<std::wstring>& seen, std::vector<MusicTrack>& out)
{
    for (const MusicTrack& raw : sourceTracks) {
        auto valid = ValidateAudioPath(raw.path);
        if (!valid)
            continue;
        const std::wstring key = LowerStr(valid->native());
        if (!seen.insert(key).second)
            continue;
        MusicTrack resolved = raw;
        resolved.path = *valid;
        if (resolved.title.empty())
            resolved.title = valid->stem().wstring();
        if (resolved.format.empty()) {
            std::wstring ext = valid->extension().wstring();
            if (!ext.empty() && ext.front() == L'.')
                ext.erase(ext.begin());
            resolved.format = UpperStr(std::move(ext));
        }
        if (resolved.sizeBytes == 0) {
            std::error_code ec;
            const auto sz = fs::file_size(*valid, ec);
            if (!ec)
                resolved.sizeBytes = static_cast<uint64_t>(sz);
        }
        out.push_back(std::move(resolved));
    }
}

void AppendFolderTracks(const std::vector<fs::path>& folders, std::unordered_set<std::wstring>& seen, std::vector<MusicTrack>& out)
{
    for (const fs::path& folder : folders) {
        for (MusicTrack& scanned : ScanAudioFolder(folder)) {
            const std::wstring key = LowerStr(scanned.path.native());
            if (seen.insert(key).second)
                out.push_back(std::move(scanned));
        }
    }
}

std::wstring ReadLibraryText(const fs::path& path)
{
    std::error_code ec;
    const auto sz = fs::file_size(path, ec);
    if (ec || sz == 0 || sz > kMaxLibraryFileBytes)
        return {};
    std::string bytes(static_cast<size_t>(sz), '\0');
    std::ifstream in(path, std::ios::binary);
    if (!in.read(bytes.data(), static_cast<std::streamsize>(sz)))
        return {};
    if (bytes.starts_with("\xef\xbb\xbf"))
        bytes.erase(0, 3);
    return std::wstring(winrt::to_hstring(bytes));
}

} // namespace

std::wstring AudioContentType(const fs::path& file)
{
    static const std::map<std::wstring, std::wstring> types{
        {L".mp3", L"audio/mpeg"},
        {L".ogg", L"audio/ogg"},
        {L".flac", L"audio/flac"},
        {L".wav", L"audio/wav"},
        {L".m4a", L"audio/mp4"},
        {L".aac", L"audio/aac"},
        {L".opus", L"audio/opus"},
    };
    const auto found = types.find(LowerStr(file.extension().wstring()));
    return found == types.end() ? L"" : found->second;
}

std::optional<fs::path> ValidateAudioPath(const fs::path& raw)
{
    const std::wstring rawStr = raw.native();
    if (rawStr.empty() || rawStr.size() > 2048 || HasControlChars(rawStr))
        return {};
    std::error_code ec;
    fs::path p = fs::absolute(raw, ec).lexically_normal();
    if (ec || !p.is_absolute() || p.native().starts_with(L"\\\\"))
        return {};
    const fs::path root = p.root_path();
    if (root.empty() || GetDriveTypeW(root.c_str()) == DRIVE_REMOTE)
        return {};
    if (AudioContentType(p).empty())
        return {};
    if (HasReparsePointAlongPath(p))
        return {};
    if (!fs::is_regular_file(p, ec) || ec)
        return {};
    if (fs::hard_link_count(p, ec) != 1 || ec)
        return {};
    const auto sz = fs::file_size(p, ec);
    if (ec || sz == 0 || sz > kMaxAudioFileBytes)
        return {};
    return p;
}

std::vector<MusicTrack> ScanAudioFolder(const fs::path& folder, size_t maxTracks)
{
    std::vector<MusicTrack> result;
    const auto dir = ValidateLocalDirectory(folder);
    if (!dir || maxTracks == 0)
        return result;

    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(*dir, fs::directory_options::skip_permission_denied, ec)) {
        if (ec)
            break;
        const DWORD attrs = GetFileAttributesW(entry.path().c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) != 0)
            continue;
        const auto valid = ValidateAudioPath(entry.path());
        if (!valid)
            continue;
        MusicTrack track;
        track.path = *valid;
        track.title = valid->stem().wstring();
        std::wstring ext = valid->extension().wstring();
        if (!ext.empty() && ext.front() == L'.')
            ext.erase(ext.begin());
        track.format = UpperStr(std::move(ext));
        const auto sz = fs::file_size(*valid, ec);
        if (!ec)
            track.sizeBytes = static_cast<uint64_t>(sz);
        result.push_back(std::move(track));
        if (result.size() >= maxTracks)
            break;
    }

    std::ranges::sort(result, [](const MusicTrack& a, const MusicTrack& b) {
        return LowerStr(a.path.filename().wstring()) < LowerStr(b.path.filename().wstring());
    });
    return result;
}

MusicSource ParseMusicSource(std::wstring_view text)
{
    const std::wstring lower = LowerStr(std::wstring(text));
    if (lower == L"wallpaper")
        return MusicSource::Wallpaper;
    if (lower == L"global")
        return MusicSource::Global;
    if (lower == L"none")
        return MusicSource::None;
    return MusicSource::Builtin;
}

std::wstring FormatMusicSource(MusicSource source)
{
    switch (source) {
    case MusicSource::Wallpaper: return L"wallpaper";
    case MusicSource::Global: return L"global";
    case MusicSource::None: return L"none";
    default: return L"builtin";
    }
}

LoopMode ParseLoopMode(std::wstring_view text)
{
    const std::wstring lower = LowerStr(std::wstring(text));
    if (lower == L"one")
        return LoopMode::One;
    if (lower == L"shuffle")
        return LoopMode::Shuffle;
    return LoopMode::List;
}

std::wstring FormatLoopMode(LoopMode mode)
{
    switch (mode) {
    case LoopMode::One: return L"one";
    case LoopMode::Shuffle: return L"shuffle";
    default: return L"list";
    }
}

MusicConfig ParseMusicConfig(const json::JsonObject& obj)
{
    MusicConfig cfg;
    cfg.source = ParseMusicSource(obj.GetNamedString(L"source", L"builtin"));
    cfg.globalPlaylistId = std::wstring(obj.GetNamedString(L"globalPlaylistId", L""));
    cfg.volume = std::clamp(obj.GetNamedNumber(L"volume", 0.65), 0.0, 1.0);
    cfg.loopMode = ParseLoopMode(obj.GetNamedString(L"loopMode", L"list"));
    cfg.playWhenCovered = obj.GetNamedBoolean(L"playWhenCovered", false);
    cfg.showInIsland = obj.GetNamedBoolean(L"showInIsland", true);

    if (obj.HasKey(L"tracks") && obj.GetNamedValue(L"tracks").ValueType() == json::JsonValueType::Array) {
        for (const auto& item : obj.GetNamedArray(L"tracks")) {
            if (item.ValueType() == json::JsonValueType::Object) {
                MusicTrack t = ParseTrackNode(item.GetObject());
                if (!t.path.empty())
                    cfg.tracks.push_back(std::move(t));
            } else if (item.ValueType() == json::JsonValueType::String) {
                const std::wstring p(item.GetString());
                if (!p.empty()) {
                    MusicTrack t;
                    t.path = fs::path(p);
                    t.title = t.path.stem().wstring();
                    cfg.tracks.push_back(std::move(t));
                }
            }
        }
    }
    if (obj.HasKey(L"folders") && obj.GetNamedValue(L"folders").ValueType() == json::JsonValueType::Array) {
        for (const auto& item : obj.GetNamedArray(L"folders")) {
            if (item.ValueType() == json::JsonValueType::String) {
                const std::wstring p(item.GetString());
                if (!p.empty())
                    cfg.folders.emplace_back(p);
            }
        }
    }
    return cfg;
}

json::JsonObject SerializeMusicConfig(const MusicConfig& cfg)
{
    json::JsonObject obj;
    obj.SetNamedValue(L"source", json::JsonValue::CreateStringValue(FormatMusicSource(cfg.source)));
    obj.SetNamedValue(L"globalPlaylistId", json::JsonValue::CreateStringValue(cfg.globalPlaylistId));
    obj.SetNamedValue(L"volume", json::JsonValue::CreateNumberValue(std::clamp(cfg.volume, 0.0, 1.0)));
    obj.SetNamedValue(L"loopMode", json::JsonValue::CreateStringValue(FormatLoopMode(cfg.loopMode)));
    obj.SetNamedValue(L"playWhenCovered", json::JsonValue::CreateBooleanValue(cfg.playWhenCovered));
    obj.SetNamedValue(L"showInIsland", json::JsonValue::CreateBooleanValue(cfg.showInIsland));

    json::JsonArray tracks;
    for (const MusicTrack& t : cfg.tracks) {
        json::JsonObject node;
        node.SetNamedValue(L"path", json::JsonValue::CreateStringValue(t.path.native()));
        node.SetNamedValue(L"title", json::JsonValue::CreateStringValue(t.title));
        if (!t.artist.empty())
            node.SetNamedValue(L"artist", json::JsonValue::CreateStringValue(t.artist));
        if (!t.format.empty())
            node.SetNamedValue(L"format", json::JsonValue::CreateStringValue(t.format));
        if (t.sizeBytes > 0)
            node.SetNamedValue(L"sizeBytes", json::JsonValue::CreateNumberValue(static_cast<double>(t.sizeBytes)));
        if (t.durationSec > 0.0)
            node.SetNamedValue(L"durationSec", json::JsonValue::CreateNumberValue(t.durationSec));
        if (t.bitrateKbps > 0)
            node.SetNamedValue(L"bitrateKbps", json::JsonValue::CreateNumberValue(static_cast<double>(t.bitrateKbps)));
        tracks.Append(node);
    }
    obj.SetNamedValue(L"tracks", tracks);

    json::JsonArray folders;
    for (const fs::path& f : cfg.folders)
        folders.Append(json::JsonValue::CreateStringValue(f.native()));
    obj.SetNamedValue(L"folders", folders);
    return obj;
}

std::vector<MusicTrack> ResolvePlaylist(const MusicConfig& cfg, const fs::path& profileDir)
{
    std::vector<MusicTrack> resolved;
    if (!cfg.UsesHostPlayer())
        return resolved;

    std::unordered_set<std::wstring> seen;
    if (cfg.source == MusicSource::Wallpaper) {
        AppendValidatedTracks(cfg.tracks, seen, resolved);
        AppendFolderTracks(cfg.folders, seen, resolved);
        return resolved;
    }

    const fs::path libPath = profileDir / L"music_library.json";
    std::error_code ec;
    if (!fs::is_regular_file(libPath, ec) || ec)
        return resolved;
    const DWORD attrs = GetFileAttributesW(libPath.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
        return resolved;

    try {
        const std::wstring raw = ReadLibraryText(libPath);
        if (raw.empty())
            return resolved;
        json::JsonObject doc{nullptr};
        if (!json::JsonObject::TryParse(raw, doc))
            return resolved;
        if (!doc.HasKey(L"playlists") || doc.GetNamedValue(L"playlists").ValueType() != json::JsonValueType::Array)
            return resolved;

        for (const auto& groupVal : doc.GetNamedArray(L"playlists")) {
            if (groupVal.ValueType() != json::JsonValueType::Object)
                continue;
            const auto group = groupVal.GetObject();
            const std::wstring id(group.GetNamedString(L"id", L""));
            if (!cfg.globalPlaylistId.empty() && id != cfg.globalPlaylistId)
                continue;

            std::vector<MusicTrack> groupTracks;
            if (group.HasKey(L"tracks") && group.GetNamedValue(L"tracks").ValueType() == json::JsonValueType::Array) {
                for (const auto& item : group.GetNamedArray(L"tracks")) {
                    if (item.ValueType() == json::JsonValueType::Object) {
                        MusicTrack t = ParseTrackNode(item.GetObject());
                        if (!t.path.empty())
                            groupTracks.push_back(std::move(t));
                    } else if (item.ValueType() == json::JsonValueType::String) {
                        MusicTrack t;
                        t.path = fs::path(std::wstring(item.GetString()));
                        t.title = t.path.stem().wstring();
                        if (!t.path.empty())
                            groupTracks.push_back(std::move(t));
                    }
                }
            }
            AppendValidatedTracks(groupTracks, seen, resolved);

            std::vector<fs::path> groupFolders;
            if (group.HasKey(L"folders") && group.GetNamedValue(L"folders").ValueType() == json::JsonValueType::Array) {
                for (const auto& item : group.GetNamedArray(L"folders")) {
                    if (item.ValueType() == json::JsonValueType::String)
                        groupFolders.emplace_back(std::wstring(item.GetString()));
                }
            }
            AppendFolderTracks(groupFolders, seen, resolved);
        }
    } catch (...) {
        return {};
    }
    return resolved;
}

} // namespace atrium::wallpaper
