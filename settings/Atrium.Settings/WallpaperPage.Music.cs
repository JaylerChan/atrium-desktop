using System.Collections.ObjectModel;
using System.Collections.Specialized;
using System.ComponentModel;
using System.Diagnostics;
using System.Globalization;
using System.Text.Json.Nodes;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace Atrium.Settings;

public sealed partial class MusicTrackRowVm : INotifyPropertyChanged
{
    private bool _auditioning;

    public MusicTrackRowVm(MusicTrackInfo track, string scope, int index, bool auditioning)
    {
        Track = track;
        Scope = scope;
        Index = index;
        _auditioning = auditioning;
    }

    public MusicTrackInfo Track { get; }
    public string Scope { get; }
    public int Index { get; set; }
    public string RowTag => Scope + ":" + Index.ToString(CultureInfo.InvariantCulture);

    public string DisplayTitle =>
        string.IsNullOrWhiteSpace(Track.Artist) ? Track.Title : $"{Track.Title} — {Track.Artist}";

    public string MetaLine => WallpaperMusicStore.FormatMetaLine(Track);
    public string Format => string.IsNullOrWhiteSpace(Track.Format) ? "AUDIO" : Track.Format;
    public string AuditionGlyph => _auditioning ? "\uE71A" : "\uE768";
    public string AuditionTip => _auditioning ? Loc.T("Stop preview") : Loc.T("Preview track");

    public bool Auditioning
    {
        get => _auditioning;
        set
        {
            if (_auditioning == value) return;
            _auditioning = value;
            PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(nameof(AuditionGlyph)));
            PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(nameof(AuditionTip)));
        }
    }

    public event PropertyChangedEventHandler? PropertyChanged;
}

public sealed partial class WallpaperPage : IDisposable
{

    private readonly AuditionPlayer _auditionPlayer = new();
    private readonly ObservableCollection<MusicTrackRowVm> _globalTrackVms = [];
    private readonly ObservableCollection<MusicTrackRowVm> _wallpaperTrackVms = [];
    private List<GlobalPlaylistGroup> _globalGroups = [];
    private string _selectedGlobalGroupId = "default";
    private WallpaperMusicPreset _musicPreset = new();
    private readonly List<string> _globalGroupComboIds = [];
    private readonly List<string> _wallpaperGlobalGroupIds = [];
    private DispatcherTimer? _volumeSendTimer;
    private double _pendingQuickVolume = -1.0;
    private bool _musicUiInitialized;
    private bool _syncingMusicUi;
    private bool _syncingTrackLists;
    private bool _reorderSyncQueued;
    private bool _dialogOpen;

    private void EnsureMusicUiInitialized()
    {
        if (_musicUiInitialized) return;
        _musicUiInitialized = true;

        _auditionPlayer.StateChanged += () => _ = DispatcherQueue.TryEnqueue(RefreshAuditionIndicators);

        _globalTrackVms.CollectionChanged += OnTrackCollectionChanged;
        _wallpaperTrackVms.CollectionChanged += OnTrackCollectionChanged;
        GlobalTrackList.ItemsSource = _globalTrackVms;
        WallpaperTrackList.ItemsSource = _wallpaperTrackVms;

        _syncingMusicUi = true;
        try
        {
            MusicSourceCombo.Items.Clear();
            MusicSourceCombo.Items.Add(new ComboBoxItem { Tag = "builtin", Content = Loc.T("Follow wallpaper built-in sound") });
            MusicSourceCombo.Items.Add(new ComboBoxItem { Tag = "wallpaper", Content = Loc.T("Dedicated playlist for this wallpaper") });
            MusicSourceCombo.Items.Add(new ComboBoxItem { Tag = "global", Content = Loc.T("Use global music library") });
            MusicSourceCombo.Items.Add(new ComboBoxItem { Tag = "none", Content = Loc.T("Mute / System audio only") });
            MusicSourceCombo.SelectedIndex = 0;

            WallpaperLoopCombo.Items.Clear();
            WallpaperLoopCombo.Items.Add(new ComboBoxItem { Tag = "list", Content = Loc.T("List loop") });
            WallpaperLoopCombo.Items.Add(new ComboBoxItem { Tag = "one", Content = Loc.T("Single repeat") });
            WallpaperLoopCombo.Items.Add(new ComboBoxItem { Tag = "shuffle", Content = Loc.T("Shuffle") });
            WallpaperLoopCombo.SelectedIndex = 0;
        }
        finally
        {
            _syncingMusicUi = false;
        }

        LoadGlobalLibraryUi();
        SyncWallpaperMusicUi();
    }

    public void Dispose() => CleanupMusicUi();

    private void CleanupMusicUi()
    {
        _volumeSendTimer?.Stop();
        _auditionPlayer.Dispose();
    }

    private void OnTrackCollectionChanged(object? sender, NotifyCollectionChangedEventArgs e)
    {
        if (_syncingTrackLists || _reorderSyncQueued) return;
        if (e.Action is not (NotifyCollectionChangedAction.Add or NotifyCollectionChangedAction.Remove or NotifyCollectionChangedAction.Move))
            return;

        _reorderSyncQueued = true;
        bool isGlobal = ReferenceEquals(sender, _globalTrackVms);
        _ = DispatcherQueue.TryEnqueue(async () =>
        {
            _reorderSyncQueued = false;
            if (isGlobal)
            {
                if (SelectedGlobalGroup() is { } group)
                {
                    group.Tracks.Clear();
                    for (int i = 0; i < _globalTrackVms.Count; i++)
                    {
                        _globalTrackVms[i].Index = i;
                        group.Tracks.Add(_globalTrackVms[i].Track);
                    }
                    WallpaperMusicStore.SaveGlobalLibrary(Profile, _globalGroups);
                    RefreshGlobalLibrarySummary();
                    await NotifyHostReloadLibraryAsync();
                }
            }
            else
            {
                _musicPreset.Tracks.Clear();
                for (int i = 0; i < _wallpaperTrackVms.Count; i++)
                {
                    _wallpaperTrackVms[i].Index = i;
                    _musicPreset.Tracks.Add(_wallpaperTrackVms[i].Track);
                }
                SaveCurrentPreset();
            }
        });
    }

    private GlobalPlaylistGroup? SelectedGlobalGroup() =>
        _globalGroups.FirstOrDefault(g => string.Equals(g.Id, _selectedGlobalGroupId, StringComparison.Ordinal))
        ?? _globalGroups.FirstOrDefault();

    private void LoadGlobalLibraryUi()
    {
        _globalGroups = WallpaperMusicStore.LoadGlobalLibrary(Profile);
        if (_globalGroups.All(g => g.Id != _selectedGlobalGroupId))
            _selectedGlobalGroupId = _globalGroups[0].Id;

        _syncingMusicUi = true;
        try
        {
            _globalGroupComboIds.Clear();
            GlobalGroupCombo.Items.Clear();
            int selIdx = 0;
            for (int i = 0; i < _globalGroups.Count; i++)
            {
                var g = _globalGroups[i];
                _globalGroupComboIds.Add(g.Id);
                GlobalGroupCombo.Items.Add($"{g.Name} ({g.Tracks.Count})");
                if (g.Id == _selectedGlobalGroupId) selIdx = i;
            }
            GlobalGroupCombo.SelectedIndex = selIdx;
            DeleteGlobalGroupBtn.IsEnabled = _globalGroups.Count > 1;
        }
        finally
        {
            _syncingMusicUi = false;
        }

        RefreshGlobalGroupContents();
        RefreshGlobalLibrarySummary();
        RefreshWallpaperGlobalGroupOptions();
    }

    private void RefreshGlobalLibrarySummary()
    {
        int totalTracks = _globalGroups.Sum(g => g.Tracks.Count);
        int totalFolders = _globalGroups.Sum(g => g.Folders.Count);
        GlobalLibrarySummary.Text = Loc.F("{0} playlists · {1} tracks · {2} linked folders", _globalGroups.Count, totalTracks, totalFolders);
    }

    private void RefreshGlobalGroupContents()
    {
        var g = SelectedGlobalGroup();
        PopulateFolderStrip(GlobalFoldersHost, g?.Folders ?? [], "g");
        PopulateTrackCollection(_globalTrackVms, g?.Tracks ?? [], "g");
        bool empty = g == null || (g.Tracks.Count == 0 && g.Folders.Count == 0);
        GlobalTrackEmpty.Visibility = empty ? Visibility.Visible : Visibility.Collapsed;
        GlobalTrackList.Visibility = (g != null && g.Tracks.Count > 0) ? Visibility.Visible : Visibility.Collapsed;
    }

    private void RefreshWallpaperGlobalGroupOptions()
    {
        _syncingMusicUi = true;
        try
        {
            _wallpaperGlobalGroupIds.Clear();
            WallpaperGlobalGroupCombo.Items.Clear();
            _wallpaperGlobalGroupIds.Add("");
            WallpaperGlobalGroupCombo.Items.Add(Loc.T("All global playlists"));
            int sel = 0;
            for (int i = 0; i < _globalGroups.Count; i++)
            {
                var g = _globalGroups[i];
                _wallpaperGlobalGroupIds.Add(g.Id);
                WallpaperGlobalGroupCombo.Items.Add($"{g.Name} ({g.Tracks.Count})");
                if (!string.IsNullOrEmpty(_musicPreset.GlobalPlaylistId) && _musicPreset.GlobalPlaylistId == g.Id)
                    sel = i + 1;
            }
            WallpaperGlobalGroupCombo.SelectedIndex = sel;
        }
        finally
        {
            _syncingMusicUi = false;
        }
    }

    private void LoadWallpaperMusicPreset(JsonObject? musicObj)
    {
        _musicPreset = WallpaperMusicPreset.FromJson(musicObj);
        SyncWallpaperMusicUi();
    }

    private void SyncWallpaperMusicUi()
    {
        if (!_musicUiInitialized) return;
        _syncingMusicUi = true;
        try
        {
            for (int i = 0; i < MusicSourceCombo.Items.Count; i++)
            {
                if (MusicSourceCombo.Items[i] is ComboBoxItem { Tag: string tag } && tag == _musicPreset.Source)
                {
                    MusicSourceCombo.SelectedIndex = i;
                    break;
                }
            }
            PlayWhenCoveredToggle.IsOn = _musicPreset.PlayWhenCovered;
            ShowInIslandToggle.IsOn = _musicPreset.ShowInIsland;

            for (int i = 0; i < WallpaperLoopCombo.Items.Count; i++)
            {
                if (WallpaperLoopCombo.Items[i] is ComboBoxItem { Tag: string tag } && tag == _musicPreset.LoopMode)
                {
                    WallpaperLoopCombo.SelectedIndex = i;
                    break;
                }
            }

            int volPct = (int)Math.Round(Math.Clamp(_musicPreset.Volume, 0.0, 1.0) * 100.0);
            WallpaperVolumeSlider.Value = volPct;
            WallpaperVolumeLabel.Text = string.Create(CultureInfo.InvariantCulture, $"{volPct}%");

            bool usesHost = _musicPreset.Source is "wallpaper" or "global";
            HostMusicOptionsPanel.Visibility = usesHost ? Visibility.Visible : Visibility.Collapsed;
            WallpaperGlobalGroupRow.Visibility = _musicPreset.Source == "global" ? Visibility.Visible : Visibility.Collapsed;
            WallpaperPlaylistEditor.Visibility = _musicPreset.Source == "wallpaper" ? Visibility.Visible : Visibility.Collapsed;
        }
        finally
        {
            _syncingMusicUi = false;
        }

        RefreshWallpaperGlobalGroupOptions();
        PopulateFolderStrip(WallpaperFoldersHost, _musicPreset.Folders, "w");
        PopulateTrackCollection(_wallpaperTrackVms, _musicPreset.Tracks, "w");
        bool wpEmpty = _musicPreset.Tracks.Count == 0 && _musicPreset.Folders.Count == 0;
        WallpaperTrackEmpty.Visibility = wpEmpty ? Visibility.Visible : Visibility.Collapsed;
        WallpaperTrackList.Visibility = _musicPreset.Tracks.Count > 0 ? Visibility.Visible : Visibility.Collapsed;
    }

    private void PopulateTrackCollection(ObservableCollection<MusicTrackRowVm> target, List<MusicTrackInfo> tracks, string scope)
    {
        _syncingTrackLists = true;
        try
        {
            target.Clear();
            string? playing = _auditionPlayer.PlayingPath;
            for (int i = 0; i < tracks.Count; i++)
            {
                var t = tracks[i];
                bool isPlaying = playing != null && string.Equals(playing, t.Path, StringComparison.OrdinalIgnoreCase);
                target.Add(new MusicTrackRowVm(t, scope, i, isPlaying));
            }
        }
        finally
        {
            _syncingTrackLists = false;
        }
    }

    private void PopulateFolderStrip(StackPanel host, List<string> folders, string scope)
    {
        host.Children.Clear();
        host.Visibility = folders.Count > 0 ? Visibility.Visible : Visibility.Collapsed;
        for (int i = 0; i < folders.Count; i++)
        {
            string folder = folders[i];
            var grid = new Grid { ColumnSpacing = 8 };
            grid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
            grid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
            grid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });

            var icon = new FontIcon { Glyph = "\uE8B7", FontSize = 13, Opacity = 0.78, VerticalAlignment = VerticalAlignment.Center };
            var label = new TextBlock
            {
                Text = folder,
                FontSize = 12,
                Opacity = 0.85,
                TextWrapping = TextWrapping.Wrap,
                VerticalAlignment = VerticalAlignment.Center,
            };
            Grid.SetColumn(label, 1);
            var remove = new Button
            {
                Width = 26,
                Height = 26,
                Padding = new Thickness(0),
                Tag = scope + ":" + i.ToString(CultureInfo.InvariantCulture),
                Content = new FontIcon { Glyph = "\uE711", FontSize = 10 },
            };
            remove.Click += OnRemoveLinkedFolderClicked;
            Grid.SetColumn(remove, 2);

            grid.Children.Add(icon);
            grid.Children.Add(label);
            grid.Children.Add(remove);

            var pill = new Border
            {
                CornerRadius = new CornerRadius(8),
                Padding = new Thickness(10, 5, 6, 5),
                Background = Tokens.Brush("FillBrush"),
                BorderBrush = Tokens.Brush("CardStrokeBrush"),
                BorderThickness = new Thickness(1),
                Child = grid,
            };
            host.Children.Add(pill);
        }
    }

    private void RefreshAuditionIndicators()
    {
        string? playing = _auditionPlayer.PlayingPath;
        foreach (var row in _globalTrackVms)
            row.Auditioning = playing != null && string.Equals(playing, row.Track.Path, StringComparison.OrdinalIgnoreCase);
        foreach (var row in _wallpaperTrackVms)
            row.Auditioning = playing != null && string.Equals(playing, row.Track.Path, StringComparison.OrdinalIgnoreCase);
    }

    private void UpdateQuickMusicBar(bool running, JsonObject? music)
    {
        if (!running || music == null || music["active"]?.GetValue<bool>() != true)
        {
            QuickMusicBar.Visibility = Visibility.Collapsed;
            return;
        }
        QuickMusicBar.Visibility = Visibility.Visible;

        string title = music["title"]?.GetValue<string>() ?? "";
        string artist = music["artist"]?.GetValue<string>() ?? "";
        string fmt = music["format"]?.GetValue<string>() ?? "";
        int idx = music["trackIndex"]?.GetValue<int>() ?? -1;
        int count = music["trackCount"]?.GetValue<int>() ?? 0;
        bool playing = music["playing"]?.GetValue<bool>() == true;
        bool pausedByUser = music["pausedByUser"]?.GetValue<bool>() == true;
        bool pausedByPolicy = music["pausedByPolicy"]?.GetValue<bool>() == true;
        double cur = music["currentTime"]?.GetValue<double>() ?? 0.0;
        double dur = music["duration"]?.GetValue<double>() ?? 0.0;
        string loopMode = music["loopMode"]?.GetValue<string>() ?? "list";
        int volPct = (int)Math.Round(Math.Clamp(music["volume"]?.GetValue<double>() ?? 0.65, 0.0, 1.0) * 100.0);

        string display = string.IsNullOrWhiteSpace(title) ? Loc.T("Wallpaper music") : title;
        if (!string.IsNullOrWhiteSpace(artist)) display += $" — {artist}";
        if (!string.IsNullOrWhiteSpace(fmt)) display += $" [{fmt}]";
        if (count > 0 && idx >= 0) display += $" ({idx + 1}/{count})";
        QuickTrackTitle.Text = display;

        QuickTrackTime.Text = dur > 0.1
            ? $"{WallpaperMusicStore.FormatDuration(cur)} / {WallpaperMusicStore.FormatDuration(dur)}"
            : WallpaperMusicStore.FormatDuration(cur);

        QuickTrackPolicy.Text = pausedByPolicy
            ? Loc.T("Paused automatically (desktop covered, muted, or on battery)")
            : pausedByUser
                ? Loc.T("Music paused")
                : Loc.T("Playing");

        QuickPlayIcon.Glyph = playing ? "\uE769" : "\uE768";
        QuickLoopIcon.Glyph = loopMode == "one" ? "\uE8ED" : loopMode == "shuffle" ? "\uE8B1" : "\uE8EE";
        QuickLoopText.Text = loopMode == "one" ? Loc.T("Single") : loopMode == "shuffle" ? Loc.T("Shuffle") : Loc.T("List");

        _syncingMusicUi = true;
        try
        {
            if (Math.Abs(QuickVolumeSlider.Value - volPct) >= 1.0)
                QuickVolumeSlider.Value = volPct;
            QuickVolumeLabel.Text = string.Create(CultureInfo.InvariantCulture, $"{volPct}%");
        }
        finally
        {
            _syncingMusicUi = false;
        }
    }

    private async Task SendMusicCommandAsync(JsonObject cmd)
    {
        try
        {
            if (_client is { Connected: true })
            {
                await _client.ExecuteWallpaperMusicAsync(cmd);
            }
            else if (File.Exists(Host))
            {
                var start = new ProcessStartInfo(Host) { UseShellExecute = false, CreateNoWindow = true, WindowStyle = ProcessWindowStyle.Hidden };
                start.ArgumentList.Add("--music-cmd");
                start.ArgumentList.Add(cmd.ToJsonString());
                start.ArgumentList.Add("--data-dir");
                start.ArgumentList.Add(CoreClient.DataDirectory);
                using var p = Process.Start(start);
                if (p != null) await Task.Delay(120);
            }
            RefreshState();
        }
        catch (Exception ex) when (FileIssue(ex))
        {
            ShowError(ex.Message);
        }
    }

    private Task NotifyHostReloadLibraryAsync() =>
        SendMusicCommandAsync(new JsonObject { ["op"] = "reload-library" });

    private void OnGlobalGroupSelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_syncingMusicUi) return;
        int idx = GlobalGroupCombo.SelectedIndex;
        if (idx >= 0 && idx < _globalGroupComboIds.Count)
        {
            _selectedGlobalGroupId = _globalGroupComboIds[idx];
            RefreshGlobalGroupContents();
        }
    }

    private async Task<string?> PromptPlaylistNameAsync(string title, string initial)
    {
        if (_dialogOpen || XamlRoot == null) return null;
        _dialogOpen = true;
        try
        {
            var box = new TextBox { Text = initial, MaxLength = 48 };
            var dialog = new ContentDialog
            {
                Title = title,
                Content = box,
                PrimaryButtonText = Loc.T("Save"),
                CloseButtonText = Loc.T("Cancel"),
                DefaultButton = ContentDialogButton.Primary,
                XamlRoot = XamlRoot,
            };
            var result = await dialog.ShowAsync();
            if (result != ContentDialogResult.Primary) return null;
            string trimmed = box.Text.Trim();
            return string.IsNullOrEmpty(trimmed) ? null : trimmed;
        }
        finally
        {
            _dialogOpen = false;
        }
    }

    private async void OnNewGlobalGroup(object sender, RoutedEventArgs e)
    {
        string? name = await PromptPlaylistNameAsync(Loc.T("New global playlist"), "");
        if (name == null) return;
        string id = "pl-" + Guid.NewGuid().ToString("N")[..8];
        _globalGroups.Add(new GlobalPlaylistGroup { Id = id, Name = name });
        _selectedGlobalGroupId = id;
        WallpaperMusicStore.SaveGlobalLibrary(Profile, _globalGroups);
        LoadGlobalLibraryUi();
        await NotifyHostReloadLibraryAsync();
    }

    private async void OnRenameGlobalGroup(object sender, RoutedEventArgs e)
    {
        if (SelectedGlobalGroup() is not { } group) return;
        string? name = await PromptPlaylistNameAsync(Loc.T("Rename playlist"), group.Name);
        if (name == null) return;
        group.Name = name;
        WallpaperMusicStore.SaveGlobalLibrary(Profile, _globalGroups);
        LoadGlobalLibraryUi();
    }

    private async void OnDeleteGlobalGroup(object sender, RoutedEventArgs e)
    {
        if (_globalGroups.Count <= 1 || SelectedGlobalGroup() is not { } group) return;
        _globalGroups.Remove(group);
        _selectedGlobalGroupId = _globalGroups[0].Id;
        WallpaperMusicStore.SaveGlobalLibrary(Profile, _globalGroups);
        LoadGlobalLibraryUi();
        await NotifyHostReloadLibraryAsync();
    }

    private void OnRefreshGlobalLibrary(object sender, RoutedEventArgs e)
    {
        LoadGlobalLibraryUi();
        _ = NotifyHostReloadLibraryAsync();
    }

    private async void OnGlobalAddFiles(object sender, RoutedEventArgs e)
    {
        if (SelectedGlobalGroup() is not { } group) return;
        string[] files = NativeFileDialog.PickAudioFiles(
            WinRT.Interop.WindowNative.GetWindowHandle(_owner),
            Loc.T("Audio files"),
            null,
            ex => ShowError(ex.Message));
        if (files.Length == 0) return;

        var existing = new HashSet<string>(group.Tracks.Select(t => t.Path), StringComparer.OrdinalIgnoreCase);
        bool changed = false;
        foreach (string f in files)
        {
            if (await WallpaperMusicStore.ProbeTrackAsync(f) is { } track && existing.Add(track.Path))
            {
                group.Tracks.Add(track);
                changed = true;
            }
        }
        if (changed)
        {
            WallpaperMusicStore.SaveGlobalLibrary(Profile, _globalGroups);
            LoadGlobalLibraryUi();
            await NotifyHostReloadLibraryAsync();
        }
    }

    private async void OnGlobalAddFolder(object sender, RoutedEventArgs e)
    {
        if (SelectedGlobalGroup() is not { } group) return;
        string? folder = NativeFileDialog.PickFolder(WinRT.Interop.WindowNative.GetWindowHandle(_owner), ex => ShowError(ex.Message));
        if (string.IsNullOrWhiteSpace(folder)) return;
        string full = Path.GetFullPath(folder);
        if (!group.Folders.Contains(full, StringComparer.OrdinalIgnoreCase))
        {
            group.Folders.Add(full);
            WallpaperMusicStore.SaveGlobalLibrary(Profile, _globalGroups);
            LoadGlobalLibraryUi();
            await NotifyHostReloadLibraryAsync();
        }
    }

    private async void OnWallpaperAddFiles(object sender, RoutedEventArgs e)
    {
        string[] files = NativeFileDialog.PickAudioFiles(
            WinRT.Interop.WindowNative.GetWindowHandle(_owner),
            Loc.T("Audio files"),
            null,
            ex => ShowError(ex.Message));
        if (files.Length == 0) return;

        var existing = new HashSet<string>(_musicPreset.Tracks.Select(t => t.Path), StringComparer.OrdinalIgnoreCase);
        bool changed = false;
        foreach (string f in files)
        {
            if (await WallpaperMusicStore.ProbeTrackAsync(f) is { } track && existing.Add(track.Path))
            {
                _musicPreset.Tracks.Add(track);
                changed = true;
            }
        }
        if (changed)
        {
            SaveCurrentPreset();
            SyncWallpaperMusicUi();
        }
    }

    private void OnWallpaperAddFolder(object sender, RoutedEventArgs e)
    {
        string? folder = NativeFileDialog.PickFolder(WinRT.Interop.WindowNative.GetWindowHandle(_owner), ex => ShowError(ex.Message));
        if (string.IsNullOrWhiteSpace(folder)) return;
        string full = Path.GetFullPath(folder);
        if (!_musicPreset.Folders.Contains(full, StringComparer.OrdinalIgnoreCase))
        {
            _musicPreset.Folders.Add(full);
            SaveCurrentPreset();
            SyncWallpaperMusicUi();
        }
    }

    private void OnCopyFromGlobalClicked(object sender, RoutedEventArgs e)
    {
        if (sender is not FrameworkElement anchor) return;
        var flyout = new MenuFlyout();
        foreach (var group in _globalGroups)
        {
            var captured = group;
            var item = new MenuFlyoutItem { Text = $"{captured.Name} ({captured.Tracks.Count})" };
            item.Click += async (_, _) => await CopyGlobalGroupIntoWallpaperAsync(captured);
            flyout.Items.Add(item);
        }
        flyout.ShowAt(anchor);
    }

    private async Task CopyGlobalGroupIntoWallpaperAsync(GlobalPlaylistGroup group)
    {
        var existing = new HashSet<string>(_musicPreset.Tracks.Select(t => t.Path), StringComparer.OrdinalIgnoreCase);
        bool changed = false;
        foreach (var t in group.Tracks)
        {
            if (existing.Add(t.Path))
            {
                _musicPreset.Tracks.Add(t.Clone());
                changed = true;
            }
        }
        foreach (string folder in group.Folders)
        {
            foreach (var t in await WallpaperMusicStore.ProbeFolderAsync(folder))
            {
                if (existing.Add(t.Path))
                {
                    _musicPreset.Tracks.Add(t);
                    changed = true;
                }
            }
        }
        if (changed)
        {
            SaveCurrentPreset();
            SyncWallpaperMusicUi();
        }
    }

    private async void OnRemoveLinkedFolderClicked(object sender, RoutedEventArgs e)
    {
        if (sender is not FrameworkElement { Tag: string tag } || !TryParseRowTag(tag, out string scope, out int idx))
            return;
        if (scope == "g" && SelectedGlobalGroup() is { } group && idx >= 0 && idx < group.Folders.Count)
        {
            group.Folders.RemoveAt(idx);
            WallpaperMusicStore.SaveGlobalLibrary(Profile, _globalGroups);
            LoadGlobalLibraryUi();
            await NotifyHostReloadLibraryAsync();
        }
        else if (scope == "w" && idx >= 0 && idx < _musicPreset.Folders.Count)
        {
            _musicPreset.Folders.RemoveAt(idx);
            SaveCurrentPreset();
            SyncWallpaperMusicUi();
        }
    }

    private void OnTrackAuditionClicked(object sender, RoutedEventArgs e)
    {
        if (sender is not FrameworkElement { Tag: string tag } || !TryParseRowTag(tag, out string scope, out int idx))
            return;
        var track = scope == "g"
            ? (SelectedGlobalGroup() is { } g && idx >= 0 && idx < g.Tracks.Count ? g.Tracks[idx] : null)
            : (idx >= 0 && idx < _musicPreset.Tracks.Count ? _musicPreset.Tracks[idx] : null);
        if (track != null)
        {
            _auditionPlayer.Toggle(track.Path);
            RefreshAuditionIndicators();
        }
    }

    private async void OnTrackMoveUpClicked(object sender, RoutedEventArgs e)
    {
        if (sender is FrameworkElement { Tag: string tag } && TryParseRowTag(tag, out string scope, out int idx))
            await MoveTrackAsync(scope, idx, -1);
    }

    private async void OnTrackMoveDownClicked(object sender, RoutedEventArgs e)
    {
        if (sender is FrameworkElement { Tag: string tag } && TryParseRowTag(tag, out string scope, out int idx))
            await MoveTrackAsync(scope, idx, 1);
    }

    private async Task MoveTrackAsync(string scope, int idx, int delta)
    {
        int next = idx + delta;
        if (scope == "g" && SelectedGlobalGroup() is { } group && idx >= 0 && idx < group.Tracks.Count && next >= 0 && next < group.Tracks.Count)
        {
            (group.Tracks[idx], group.Tracks[next]) = (group.Tracks[next], group.Tracks[idx]);
            WallpaperMusicStore.SaveGlobalLibrary(Profile, _globalGroups);
            LoadGlobalLibraryUi();
            await NotifyHostReloadLibraryAsync();
        }
        else if (scope == "w" && idx >= 0 && idx < _musicPreset.Tracks.Count && next >= 0 && next < _musicPreset.Tracks.Count)
        {
            (_musicPreset.Tracks[idx], _musicPreset.Tracks[next]) = (_musicPreset.Tracks[next], _musicPreset.Tracks[idx]);
            SaveCurrentPreset();
            SyncWallpaperMusicUi();
        }
    }

    private async void OnTrackRemoveClicked(object sender, RoutedEventArgs e)
    {
        if (sender is not FrameworkElement { Tag: string tag } || !TryParseRowTag(tag, out string scope, out int idx))
            return;
        if (scope == "g" && SelectedGlobalGroup() is { } group && idx >= 0 && idx < group.Tracks.Count)
        {
            if (string.Equals(_auditionPlayer.PlayingPath, group.Tracks[idx].Path, StringComparison.OrdinalIgnoreCase))
                _auditionPlayer.Stop();
            group.Tracks.RemoveAt(idx);
            WallpaperMusicStore.SaveGlobalLibrary(Profile, _globalGroups);
            LoadGlobalLibraryUi();
            await NotifyHostReloadLibraryAsync();
        }
        else if (scope == "w" && idx >= 0 && idx < _musicPreset.Tracks.Count)
        {
            if (string.Equals(_auditionPlayer.PlayingPath, _musicPreset.Tracks[idx].Path, StringComparison.OrdinalIgnoreCase))
                _auditionPlayer.Stop();
            _musicPreset.Tracks.RemoveAt(idx);
            SaveCurrentPreset();
            SyncWallpaperMusicUi();
        }
    }

    private static bool TryParseRowTag(string tag, out string scope, out int idx)
    {
        scope = "";
        idx = -1;
        int colon = tag.IndexOf(':');
        if (colon <= 0) return false;
        scope = tag[..colon];
        return int.TryParse(tag[(colon + 1)..], NumberStyles.Integer, CultureInfo.InvariantCulture, out idx);
    }

    private void OnMusicSourceChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_syncingMusicUi) return;
        if (MusicSourceCombo.SelectedItem is ComboBoxItem { Tag: string tag })
        {
            _musicPreset.Source = tag;
            SaveCurrentPreset();
            SyncWallpaperMusicUi();
        }
    }

    private void OnWallpaperGlobalGroupChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_syncingMusicUi) return;
        int idx = WallpaperGlobalGroupCombo.SelectedIndex;
        if (idx >= 0 && idx < _wallpaperGlobalGroupIds.Count)
        {
            _musicPreset.GlobalPlaylistId = _wallpaperGlobalGroupIds[idx];
            SaveCurrentPreset();
        }
    }

    private async void OnMusicOptionToggled(object sender, RoutedEventArgs e)
    {
        if (_syncingMusicUi) return;
        _musicPreset.PlayWhenCovered = PlayWhenCoveredToggle.IsOn;
        _musicPreset.ShowInIsland = ShowInIslandToggle.IsOn;
        SaveCurrentPreset();
        if (ReferenceEquals(sender, PlayWhenCoveredToggle))
            await SendMusicCommandAsync(new JsonObject { ["op"] = "playWhenCovered", ["value"] = _musicPreset.PlayWhenCovered });
        else if (ReferenceEquals(sender, ShowInIslandToggle))
            await SendMusicCommandAsync(new JsonObject { ["op"] = "showInIsland", ["value"] = _musicPreset.ShowInIsland });
    }

    private async void OnWallpaperLoopChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_syncingMusicUi) return;
        if (WallpaperLoopCombo.SelectedItem is ComboBoxItem { Tag: string tag })
        {
            _musicPreset.LoopMode = tag;
            SaveCurrentPreset();
            await SendMusicCommandAsync(new JsonObject { ["op"] = "loop", ["value"] = tag });
        }
    }

    private void OnWallpaperVolumeChanged(object sender, Microsoft.UI.Xaml.Controls.Primitives.RangeBaseValueChangedEventArgs e)
    {
        int pct = (int)Math.Round(e.NewValue);
        WallpaperVolumeLabel.Text = string.Create(CultureInfo.InvariantCulture, $"{pct}%");
        if (_syncingMusicUi) return;
        _musicPreset.Volume = pct / 100.0;
        SaveCurrentPreset();
        QueueVolumeCommand(_musicPreset.Volume);
    }

    private void OnQuickVolumeChanged(object sender, Microsoft.UI.Xaml.Controls.Primitives.RangeBaseValueChangedEventArgs e)
    {
        int pct = (int)Math.Round(e.NewValue);
        QuickVolumeLabel.Text = string.Create(CultureInfo.InvariantCulture, $"{pct}%");
        if (_syncingMusicUi) return;
        _musicPreset.Volume = pct / 100.0;
        _syncingMusicUi = true;
        try
        {
            WallpaperVolumeSlider.Value = pct;
            WallpaperVolumeLabel.Text = string.Create(CultureInfo.InvariantCulture, $"{pct}%");
        }
        finally
        {
            _syncingMusicUi = false;
        }
        SaveCurrentPreset();
        QueueVolumeCommand(_musicPreset.Volume);
    }

    private void QueueVolumeCommand(double vol01)
    {
        _pendingQuickVolume = Math.Clamp(vol01, 0.0, 1.0);
        if (_volumeSendTimer == null)
        {
            _volumeSendTimer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(120) };
            _volumeSendTimer.Tick += async (_, _) =>
            {
                _volumeSendTimer.Stop();
                if (_pendingQuickVolume >= 0.0)
                {
                    double v = _pendingQuickVolume;
                    _pendingQuickVolume = -1.0;
                    await SendMusicCommandAsync(new JsonObject { ["op"] = "volume", ["value"] = v });
                }
            };
        }
        _volumeSendTimer.Stop();
        _volumeSendTimer.Start();
    }

    private async void OnQuickPrevClicked(object sender, RoutedEventArgs e) =>
        await SendMusicCommandAsync(new JsonObject { ["op"] = "prev" });

    private async void OnQuickPlayPauseClicked(object sender, RoutedEventArgs e) =>
        await SendMusicCommandAsync(new JsonObject { ["op"] = "toggle" });

    private async void OnQuickNextClicked(object sender, RoutedEventArgs e) =>
        await SendMusicCommandAsync(new JsonObject { ["op"] = "next" });

    private async void OnQuickLoopClicked(object sender, RoutedEventArgs e) =>
        await SendMusicCommandAsync(new JsonObject { ["op"] = "loop" });
}
