using System.Globalization;
using System.Runtime.InteropServices;
using System.Text.Json;
using System.Text.Json.Nodes;
using Windows.Media.Core;
using Windows.Media.Playback;
using Windows.Storage;

namespace Atrium.Settings;

public sealed class MusicTrackInfo
{
    public string Path { get; set; } = "";
    public string Title { get; set; } = "";
    public string Artist { get; set; } = "";
    public string Format { get; set; } = "";
    public long SizeBytes { get; set; }
    public double DurationSec { get; set; }
    public int BitrateKbps { get; set; }

    public MusicTrackInfo Clone() => new()
    {
        Path = Path,
        Title = Title,
        Artist = Artist,
        Format = Format,
        SizeBytes = SizeBytes,
        DurationSec = DurationSec,
        BitrateKbps = BitrateKbps,
    };

    public JsonObject ToJson()
    {
        var obj = new JsonObject
        {
            ["path"] = Path,
            ["title"] = Title,
        };
        if (!string.IsNullOrEmpty(Artist)) obj["artist"] = Artist;
        if (!string.IsNullOrEmpty(Format)) obj["format"] = Format;
        if (SizeBytes > 0) obj["sizeBytes"] = SizeBytes;
        if (DurationSec > 0.0) obj["durationSec"] = Math.Round(DurationSec, 2);
        if (BitrateKbps > 0) obj["bitrateKbps"] = BitrateKbps;
        return obj;
    }

    public static MusicTrackInfo? FromJson(JsonNode? node)
    {
        if (node is JsonValue val && val.TryGetValue(out string? str) && !string.IsNullOrWhiteSpace(str))
        {
            string ext = System.IO.Path.GetExtension(str).TrimStart('.').ToUpperInvariant();
            return new MusicTrackInfo
            {
                Path = str,
                Title = System.IO.Path.GetFileNameWithoutExtension(str),
                Format = ext,
            };
        }
        if (node is not JsonObject obj) return null;
        string? path = obj["path"]?.GetValue<string>();
        if (string.IsNullOrWhiteSpace(path)) return null;
        string? fmt = obj["format"]?.GetValue<string>();
        return new MusicTrackInfo
        {
            Path = path,
            Title = obj["title"]?.GetValue<string>() is { Length: > 0 } t ? t : System.IO.Path.GetFileNameWithoutExtension(path),
            Artist = obj["artist"]?.GetValue<string>() ?? "",
            Format = !string.IsNullOrWhiteSpace(fmt) ? fmt : System.IO.Path.GetExtension(path).TrimStart('.').ToUpperInvariant(),
            SizeBytes = obj["sizeBytes"]?.GetValue<long>() ?? 0L,
            DurationSec = obj["durationSec"]?.GetValue<double>() ?? 0.0,
            BitrateKbps = obj["bitrateKbps"]?.GetValue<int>() ?? 0,
        };
    }
}

internal sealed class GlobalPlaylistGroup
{
    public string Id { get; set; } = "";
    public string Name { get; set; } = "";
    public List<string> Folders { get; } = [];
    public List<MusicTrackInfo> Tracks { get; } = [];

    public JsonObject ToJson()
    {
        var tracks = new JsonArray();
        foreach (var t in Tracks) tracks.Add(t.ToJson());
        var folders = new JsonArray();
        foreach (string f in Folders) folders.Add(f);
        return new JsonObject
        {
            ["id"] = Id,
            ["name"] = Name,
            ["folders"] = folders,
            ["tracks"] = tracks,
        };
    }

    public static GlobalPlaylistGroup? FromJson(JsonObject obj)
    {
        string? id = obj["id"]?.GetValue<string>();
        if (string.IsNullOrWhiteSpace(id)) return null;
        var g = new GlobalPlaylistGroup
        {
            Id = id,
            Name = obj["name"]?.GetValue<string>() is { Length: > 0 } n ? n : id,
        };
        if (obj["folders"] is JsonArray folders)
        {
            foreach (var item in folders)
            {
                if (item?.GetValue<string>() is { Length: > 0 } f) g.Folders.Add(f);
            }
        }
        if (obj["tracks"] is JsonArray tracks)
        {
            foreach (var item in tracks)
            {
                if (MusicTrackInfo.FromJson(item) is { } t) g.Tracks.Add(t);
            }
        }
        return g;
    }
}

internal sealed class WallpaperMusicPreset
{
    public string Source { get; set; } = "builtin";
    public string GlobalPlaylistId { get; set; } = "";
    public List<MusicTrackInfo> Tracks { get; } = [];
    public List<string> Folders { get; } = [];
    public double Volume { get; set; } = 0.65;
    public string LoopMode { get; set; } = "list";
    public bool PlayWhenCovered { get; set; }
    public bool ShowInIsland { get; set; } = true;

    public JsonObject ToJson()
    {
        var tracks = new JsonArray();
        foreach (var t in Tracks) tracks.Add(t.ToJson());
        var folders = new JsonArray();
        foreach (string f in Folders) folders.Add(f);
        return new JsonObject
        {
            ["source"] = Source,
            ["globalPlaylistId"] = GlobalPlaylistId,
            ["volume"] = Math.Round(Math.Clamp(Volume, 0.0, 1.0), 3),
            ["loopMode"] = LoopMode,
            ["playWhenCovered"] = PlayWhenCovered,
            ["showInIsland"] = ShowInIsland,
            ["folders"] = folders,
            ["tracks"] = tracks,
        };
    }

    public static WallpaperMusicPreset FromJson(JsonObject? obj)
    {
        var preset = new WallpaperMusicPreset();
        if (obj == null) return preset;
        string? src = obj["source"]?.GetValue<string>();
        preset.Source = src is "builtin" or "wallpaper" or "global" or "none" ? src : "builtin";
        preset.GlobalPlaylistId = obj["globalPlaylistId"]?.GetValue<string>() ?? "";
        preset.Volume = Math.Clamp(obj["volume"]?.GetValue<double>() ?? 0.65, 0.0, 1.0);
        string? loop = obj["loopMode"]?.GetValue<string>();
        preset.LoopMode = loop is "list" or "one" or "shuffle" ? loop : "list";
        preset.PlayWhenCovered = obj["playWhenCovered"]?.GetValue<bool>() == true;
        preset.ShowInIsland = obj["showInIsland"]?.GetValue<bool>() ?? true;
        if (obj["folders"] is JsonArray folders)
        {
            foreach (var item in folders)
            {
                if (item?.GetValue<string>() is { Length: > 0 } f) preset.Folders.Add(f);
            }
        }
        if (obj["tracks"] is JsonArray tracks)
        {
            foreach (var item in tracks)
            {
                if (MusicTrackInfo.FromJson(item) is { } t) preset.Tracks.Add(t);
            }
        }
        return preset;
    }
}

internal static class WallpaperMusicStore
{
    private static readonly HashSet<string> SupportedExtensions = new(StringComparer.OrdinalIgnoreCase)
    {
        ".mp3", ".ogg", ".flac", ".wav", ".m4a", ".aac", ".opus",
    };

    public static bool IsSupportedAudioFile(string path) =>
        !string.IsNullOrWhiteSpace(path) && SupportedExtensions.Contains(Path.GetExtension(path));

    public static string LibraryPath(string wallpaperProfileDir) =>
        Path.Combine(wallpaperProfileDir, "music_library.json");

    public static List<GlobalPlaylistGroup> LoadGlobalLibrary(string wallpaperProfileDir)
    {
        var groups = new List<GlobalPlaylistGroup>();
        string file = LibraryPath(wallpaperProfileDir);
        if (File.Exists(file))
        {
            try
            {
                if (JsonNode.Parse(File.ReadAllText(file)) is JsonObject doc && doc["playlists"] is JsonArray arr)
                {
                    foreach (var node in arr)
                    {
                        if (node is JsonObject obj && GlobalPlaylistGroup.FromJson(obj) is { } g)
                            groups.Add(g);
                    }
                }
            }
            catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or JsonException or InvalidOperationException)
            {
            }
        }
        if (groups.Count == 0)
        {
            groups.Add(new GlobalPlaylistGroup { Id = "default", Name = Loc.T("Default playlist") });
        }
        return groups;
    }

    public static void SaveGlobalLibrary(string wallpaperProfileDir, IReadOnlyList<GlobalPlaylistGroup> groups)
    {
        Directory.CreateDirectory(wallpaperProfileDir);
        var arr = new JsonArray();
        foreach (var g in groups) arr.Add(g.ToJson());
        var doc = new JsonObject { ["playlists"] = arr };
        string path = LibraryPath(wallpaperProfileDir);
        string tmp = path + ".tmp";
        File.WriteAllText(tmp, doc.ToJsonString());
        File.Move(tmp, path, overwrite: true);
    }

    public static async Task<MusicTrackInfo?> ProbeTrackAsync(string rawPath)
    {
        if (string.IsNullOrWhiteSpace(rawPath) || !IsSupportedAudioFile(rawPath))
            return null;
        string full;
        try { full = Path.GetFullPath(rawPath); }
        catch (Exception ex) when (ex is ArgumentException or NotSupportedException or PathTooLongException) { return null; }

        if (!File.Exists(full)) return null;
        var info = new FileInfo(full);
        if (info.Attributes.HasFlag(System.IO.FileAttributes.ReparsePoint) || info.Length <= 0)
            return null;

        string ext = info.Extension.TrimStart('.').ToUpperInvariant();
        var track = new MusicTrackInfo
        {
            Path = full,
            Title = Path.GetFileNameWithoutExtension(full),
            Format = ext,
            SizeBytes = info.Length,
        };

        try
        {
            var storageFile = await StorageFile.GetFileFromPathAsync(full);
            var props = await storageFile.Properties.GetMusicPropertiesAsync();
            if (!string.IsNullOrWhiteSpace(props.Title))
                track.Title = props.Title.Trim();
            if (!string.IsNullOrWhiteSpace(props.Artist))
                track.Artist = props.Artist.Trim();
            if (props.Duration.TotalSeconds > 0.1)
                track.DurationSec = props.Duration.TotalSeconds;
            if (props.Bitrate > 0)
                track.BitrateKbps = (int)(props.Bitrate / 1000);
        }
        catch (Exception ex) when (ex is COMException or UnauthorizedAccessException or FileNotFoundException or ArgumentException)
        {
        }

        if (track.BitrateKbps <= 0 && track.DurationSec > 0.5 && track.SizeBytes > 0)
        {
            track.BitrateKbps = (int)Math.Round(track.SizeBytes * 8.0 / track.DurationSec / 1000.0);
        }
        return track;
    }

    public static async Task<List<MusicTrackInfo>> ProbeFolderAsync(string folderPath, int maxTracks = 500)
    {
        var result = new List<MusicTrackInfo>();
        if (string.IsNullOrWhiteSpace(folderPath) || !Directory.Exists(folderPath))
            return result;
        string fullFolder;
        try { fullFolder = Path.GetFullPath(folderPath); }
        catch (Exception ex) when (ex is ArgumentException or NotSupportedException or PathTooLongException) { return result; }

        var dir = new DirectoryInfo(fullFolder);
        if (dir.Attributes.HasFlag(System.IO.FileAttributes.ReparsePoint))
            return result;

        var candidates = dir.EnumerateFiles()
            .Where(f => !f.Attributes.HasFlag(System.IO.FileAttributes.Hidden) &&
                        !f.Attributes.HasFlag(System.IO.FileAttributes.System) &&
                        !f.Attributes.HasFlag(System.IO.FileAttributes.ReparsePoint) &&
                        IsSupportedAudioFile(f.FullName))
            .OrderBy(f => f.Name, StringComparer.CurrentCultureIgnoreCase)
            .Take(maxTracks);

        foreach (var file in candidates)
        {
            if (await ProbeTrackAsync(file.FullName) is { } track)
                result.Add(track);
        }
        return result;
    }

    public static string FormatSize(long bytes)
    {
        if (bytes <= 0) return "";
        if (bytes < 1024) return string.Create(CultureInfo.InvariantCulture, $"{bytes} B");
        if (bytes < 1024 * 1024) return string.Create(CultureInfo.InvariantCulture, $"{bytes / 1024.0:F0} KB");
        return string.Create(CultureInfo.InvariantCulture, $"{bytes / (1024.0 * 1024.0):F1} MB");
    }

    public static string FormatDuration(double seconds)
    {
        if (!double.IsFinite(seconds) || seconds <= 0) return "--:--";
        var ts = TimeSpan.FromSeconds(seconds);
        return ts.TotalHours >= 1.0
            ? ts.ToString(@"h\:mm\:ss", CultureInfo.InvariantCulture)
            : ts.ToString(@"mm\:ss", CultureInfo.InvariantCulture);
    }

    public static string FormatMetaLine(MusicTrackInfo t)
    {
        var parts = new List<string>();
        if (!string.IsNullOrWhiteSpace(t.Format)) parts.Add(t.Format);
        if (t.SizeBytes > 0) parts.Add(FormatSize(t.SizeBytes));
        if (t.BitrateKbps > 0) parts.Add(string.Create(CultureInfo.InvariantCulture, $"{t.BitrateKbps} kbps"));
        if (t.DurationSec > 0.1) parts.Add(FormatDuration(t.DurationSec));
        return string.Join(" · ", parts);
    }
}

internal sealed partial class AuditionPlayer : IDisposable
{
    private MediaPlayer? _player;

    public string? PlayingPath { get; private set; }
    public event Action? StateChanged;

    public void Toggle(string path)
    {
        if (string.Equals(PlayingPath, path, StringComparison.OrdinalIgnoreCase))
        {
            Stop();
            return;
        }
        StopInternal(notify: false);
        try
        {
            _player ??= CreatePlayer();
            _player.Source = MediaSource.CreateFromUri(new Uri(path));
            PlayingPath = path;
            _player.Play();
            StateChanged?.Invoke();
        }
        catch (Exception ex) when (ex is COMException or UriFormatException or InvalidOperationException)
        {
            StopInternal(notify: true);
        }
    }

    public void Stop() => StopInternal(notify: true);

    private void StopInternal(bool notify)
    {
        bool had = PlayingPath != null;
        PlayingPath = null;
        if (_player != null)
        {
            try
            {
                _player.Pause();
                _player.Source = null;
            }
            catch (COMException)
            {
            }
        }
        if (notify && had) StateChanged?.Invoke();
    }

    private MediaPlayer CreatePlayer()
    {
        var p = new MediaPlayer { Volume = 0.55, AutoPlay = false };
        p.MediaEnded += (_, _) => StopInternal(notify: true);
        p.MediaFailed += (_, _) => StopInternal(notify: true);
        return p;
    }

    public void Dispose()
    {
        StopInternal(notify: false);
        _player?.Dispose();
        _player = null;
    }
}
