#pragma once

#include <windows.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Data.Json.h>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace atrium::wallpaper {
namespace fs = std::filesystem;
namespace json = winrt::Windows::Data::Json;

enum class MusicSource { Builtin, Wallpaper, Global, None };
enum class LoopMode { List, One, Shuffle };

struct MusicTrack {
    fs::path path;
    std::wstring title;
    std::wstring artist;
    std::wstring format;
    uint64_t sizeBytes = 0;
    double durationSec = 0.0;
    int bitrateKbps = 0;

    bool operator==(const MusicTrack&) const = default;
};

struct MusicConfig {
    MusicSource source = MusicSource::Builtin;
    std::wstring globalPlaylistId;
    std::vector<MusicTrack> tracks;
    std::vector<fs::path> folders;
    double volume = 0.65;
    LoopMode loopMode = LoopMode::List;
    bool playWhenCovered = false;
    bool showInIsland = true;

    bool OverridesPageAudio() const { return source != MusicSource::Builtin; }
    bool UsesHostPlayer() const { return source == MusicSource::Wallpaper || source == MusicSource::Global; }

    bool operator==(const MusicConfig&) const = default;
};

std::wstring AudioContentType(const fs::path& file);
std::optional<fs::path> ValidateAudioPath(const fs::path& raw);
std::vector<MusicTrack> ScanAudioFolder(const fs::path& folder, size_t maxTracks = 500);

MusicSource ParseMusicSource(std::wstring_view text);
std::wstring FormatMusicSource(MusicSource source);
LoopMode ParseLoopMode(std::wstring_view text);
std::wstring FormatLoopMode(LoopMode mode);

MusicConfig ParseMusicConfig(const json::JsonObject& obj);
json::JsonObject SerializeMusicConfig(const MusicConfig& cfg);

std::vector<MusicTrack> ResolvePlaylist(const MusicConfig& cfg, const fs::path& profileDir);

} // namespace atrium::wallpaper
