using System.ComponentModel;
using System.Diagnostics;
using System.Globalization;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Media.Imaging;

namespace Atrium.Settings;

public sealed partial class WallpaperPage : UserControl
{
    private sealed record WallpaperEntry(string SourcePath, string NormalizedKey, string Title, string Subtitle, string? PreviewPath);

    private sealed class LibraryCard(
        string normalizedKey,
        Border container,
        Border badge)
    {
        public string NormalizedKey { get; } = normalizedKey;
        public Border Container { get; } = container;
        public Border Badge { get; } = badge;
    }

    private readonly Window _owner;
    private readonly CoreClient? _client;
    private readonly JsonObject _values = [];
    private readonly DispatcherTimer _timer = new() { Interval = TimeSpan.FromSeconds(3) };
    private readonly List<LibraryCard> _cards = [];
    private string? _source;
    private string? _activeKey;
    private string _libraryFolder = "";
    private bool _manual;
    private bool _libraryLoaded;
    private bool _loadingSelection;

    private static string Profile => Path.Combine(CoreClient.DataDirectory, "Wallpaper");
    private static string Host => Path.GetFullPath(Path.Combine(AppContext.BaseDirectory, "..", "Atrium.Wallpaper.exe"));
    private static string DefaultLibraryFolder => Path.GetFullPath(Path.Combine(AppContext.BaseDirectory, "..", "Wallpapers"));
    private static string LibraryConfigPath => Path.Combine(Profile, "library.json");

    internal WallpaperPage(Window owner, CoreClient? client = null)
    {
        _owner = owner;
        _client = client;
        InitializeComponent();
        if (owner is not MainWindow) Heading.Visibility = Visibility.Visible;
        Loc.Localize(this);
        _timer.Tick += (_, _) => RefreshState();
        ActualThemeChanged += (_, _) => UpdateCardVisuals();
        Loaded += OnPanelLoaded;
        Unloaded += (_, _) =>
        {
            _timer.Stop();
            SaveCurrentPreset();
            CleanupMusicUi();
        };
    }

    private void OnPanelLoaded(object sender, RoutedEventArgs args)
    {
        _timer.Start();
        if (!_libraryLoaded) LoadLibrary();
        EnsureMusicUiInitialized();
        if (_source != null)
        {
            RefreshState();
            return;
        }
        try
        {
            if (LoadObject(Path.Combine(Profile, "selection.json")) is JsonObject selected &&
                selected["path"]?.GetValue<string>() is string path && File.Exists(path))
            {
                SelectWallpaper(path, selected, isFullPreset: true, savePrevious: false);
            }
        }
        catch (Exception error) when (FileIssue(error)) { ShowError(error.Message); }
        RefreshState();
    }

    private static bool FileIssue(Exception error) =>
        error is IOException or InvalidDataException or UnauthorizedAccessException or JsonException or InvalidOperationException
            or System.Runtime.InteropServices.COMException or FormatException or ArgumentException or Win32Exception or NotSupportedException or OverflowException;

    private static string NormalizeKeyPath(string path) =>
        Path.GetFullPath(path).TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar).ToLowerInvariant();

    private static string PresetPathFor(string sourcePath)
    {
        byte[] bytes = Encoding.UTF8.GetBytes(NormalizeKeyPath(sourcePath));
        string hex = Convert.ToHexString(SHA256.HashData(bytes)).ToLowerInvariant();
        return Path.Combine(Profile, "presets", hex[..16] + ".json");
    }

    private static string? ValidatePreviewPath(string folder, string? preview)
    {
        if (string.IsNullOrWhiteSpace(preview) || preview != Path.GetFileName(preview))
            return null;
        if (Path.GetExtension(preview).ToLowerInvariant() is not ".png" and not ".jpg" and not ".jpeg" and not ".gif")
            return null;
        string image = Path.Combine(folder, preview);
        if (!File.Exists(image) || new FileInfo(image).Length > 10 * 1024 * 1024 || File.GetAttributes(image).HasFlag(FileAttributes.ReparsePoint))
            return null;
        return image;
    }

    private static string ResolveLibraryFolder()
    {
        try
        {
            if (LoadObject(LibraryConfigPath)?["folder"]?.GetValue<string>() is string configured &&
                !string.IsNullOrWhiteSpace(configured) && Path.IsPathRooted(configured))
            {
                return Path.GetFullPath(configured).TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar);
            }
        }
        catch (Exception error) when (FileIssue(error)) { }
        return DefaultLibraryFolder.TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar);
    }

    private static bool IsDefaultFolder(string folder) =>
        string.Equals(NormalizeKeyPath(folder), NormalizeKeyPath(DefaultLibraryFolder), StringComparison.OrdinalIgnoreCase);

    private static void SaveLibraryFolder(string? folder)
    {
        Directory.CreateDirectory(Profile);
        var doc = new JsonObject();
        if (!string.IsNullOrWhiteSpace(folder) && !IsDefaultFolder(folder))
            doc["folder"] = Path.GetFullPath(folder).TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar);
        File.WriteAllText(LibraryConfigPath, doc.ToJsonString());
    }

    private static List<WallpaperEntry> ScanLibraryFolder(string folder)
    {
        var entries = new List<WallpaperEntry>();
        if (!Directory.Exists(folder)) return entries;

        var root = new DirectoryInfo(folder);
        foreach (var dir in root.EnumerateDirectories())
        {
            if (dir.Attributes.HasFlag(FileAttributes.ReparsePoint) || dir.Attributes.HasFlag(FileAttributes.Hidden) || dir.Name.StartsWith('.'))
                continue;
            string manifest = Path.Combine(dir.FullName, "project.json");
            if (!File.Exists(manifest) || File.GetAttributes(manifest).HasFlag(FileAttributes.ReparsePoint))
                continue;
            try
            {
                var doc = LoadObject(manifest);
                if (doc == null) continue;
                string type = doc["type"]?.GetValue<string>() ?? "web";
                if (!string.Equals(type, "web", StringComparison.OrdinalIgnoreCase)) continue;
                string entryFile = doc["file"]?.GetValue<string>() ?? "index.html";
                if (string.IsNullOrWhiteSpace(entryFile) || Path.IsPathRooted(entryFile)) continue;
                string title = doc["title"]?.GetValue<string>() ?? dir.Name;
                if (string.IsNullOrWhiteSpace(title)) title = dir.Name;
                if (title.Length > 90) title = title[..90];
                string? preview = ValidatePreviewPath(dir.FullName, doc["preview"]?.GetValue<string>());
                entries.Add(new WallpaperEntry(manifest, NormalizeKeyPath(manifest), title, dir.Name, preview));
            }
            catch (Exception error) when (FileIssue(error)) { }
        }

        foreach (var file in root.EnumerateFiles("*.htm*"))
        {
            if (file.Attributes.HasFlag(FileAttributes.ReparsePoint) || file.Attributes.HasFlag(FileAttributes.Hidden))
                continue;
            string ext = file.Extension.ToLowerInvariant();
            if (ext is not ".html" and not ".htm" || file.Length > 64 * 1024 * 1024)
                continue;
            string title = Path.GetFileNameWithoutExtension(file.Name);
            if (title.Length > 90) title = title[..90];
            entries.Add(new WallpaperEntry(file.FullName, NormalizeKeyPath(file.FullName), title, "HTML", null));
        }

        entries.Sort(static (a, b) =>
        {
            int byTitle = StringComparer.CurrentCultureIgnoreCase.Compare(a.Title, b.Title);
            return byTitle != 0 ? byTitle : StringComparer.OrdinalIgnoreCase.Compare(a.SourcePath, b.SourcePath);
        });
        return entries;
    }

    private void LoadLibrary()
    {
        _libraryFolder = ResolveLibraryFolder();
        bool isDefault = IsDefaultFolder(_libraryFolder);
        if (isDefault)
        {
            try { Directory.CreateDirectory(_libraryFolder); }
            catch (Exception error) when (FileIssue(error)) { ShowError(error.Message); }
        }
        LibraryFolderText.Text = _libraryFolder;
        ResetLibraryButton.Visibility = isDefault ? Visibility.Collapsed : Visibility.Visible;

        _cards.Clear();
        LibraryGrid.Children.Clear();
        List<WallpaperEntry> entries = [];
        try
        {
            entries = ScanLibraryFolder(_libraryFolder);
        }
        catch (Exception error) when (FileIssue(error)) { ShowError(error.Message); }

        foreach (var entry in entries)
        {
            var card = BuildLibraryCard(entry);
            _cards.Add(card);
            LibraryGrid.Children.Add(card.Container);
        }
        LibraryGrid.Visibility = entries.Count > 0 ? Visibility.Visible : Visibility.Collapsed;
        LibraryEmpty.Visibility = entries.Count == 0 ? Visibility.Visible : Visibility.Collapsed;
        _libraryLoaded = true;
        UpdateCardVisuals();
    }

    private LibraryCard BuildLibraryCard(WallpaperEntry entry)
    {
        var fallback = new FontIcon
        {
            Glyph = "\uE91B",
            FontSize = 26,
            Opacity = 0.55,
            HorizontalAlignment = HorizontalAlignment.Center,
            VerticalAlignment = VerticalAlignment.Center
        };
        var previewHost = new Grid();
        previewHost.Children.Add(fallback);

        if (entry.PreviewPath != null)
        {
            var image = new Image { Stretch = Stretch.UniformToFill };
            var bitmap = new BitmapImage { AutoPlay = false };
            if (!entry.PreviewPath.EndsWith(".gif", StringComparison.OrdinalIgnoreCase))
                bitmap.DecodePixelWidth = 360;
            bitmap.ImageOpened += (_, _) => fallback.Visibility = Visibility.Collapsed;
            bitmap.ImageFailed += (_, _) => image.Visibility = Visibility.Collapsed;
            bitmap.UriSource = new Uri(entry.PreviewPath);
            image.Source = bitmap;
            previewHost.Children.Add(image);
        }

        var badge = new Border
        {
            CornerRadius = new CornerRadius(999),
            Padding = new Thickness(8, 2, 8, 2),
            Margin = new Thickness(8),
            HorizontalAlignment = HorizontalAlignment.Right,
            VerticalAlignment = VerticalAlignment.Top,
            Background = Tokens.Brush("AccentBrush"),
            Visibility = Visibility.Collapsed,
            Child = new TextBlock
            {
                Text = Loc.T("In use"),
                FontSize = 11,
                FontFamily = (FontFamily)Application.Current.Resources["EmphasisFont"],
                Foreground = Tokens.Brush("OnAccentBrush")
            }
        };
        previewHost.Children.Add(badge);

        var previewFrame = new Border
        {
            CornerRadius = new CornerRadius(10),
            Height = 118,
            Background = Tokens.Brush("FillBrush"),
            Child = previewHost
        };
        var info = new StackPanel
        {
            Padding = new Thickness(4, 8, 4, 2),
            Spacing = 2
        };
        info.Children.Add(new TextBlock
        {
            Text = entry.Title,
            FontSize = 14,
            FontFamily = (FontFamily)Application.Current.Resources["EmphasisFont"],
            TextWrapping = TextWrapping.Wrap,
        });
        info.Children.Add(new TextBlock
        {
            Text = entry.Subtitle,
            FontSize = 12,
            Opacity = 0.65,
            TextWrapping = TextWrapping.Wrap,
        });

        var body = new StackPanel();
        body.Children.Add(previewFrame);
        body.Children.Add(info);

        var container = new Border
        {
            CornerRadius = new CornerRadius(12),
            BorderThickness = new Thickness(2),
            Padding = new Thickness(8),
            Background = Tokens.Brush("CardBrush"),
            BorderBrush = Tokens.Brush("CardStrokeBrush"),
            IsDoubleTapEnabled = true,
            Child = body
        };
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(container, entry.Title);

        container.PointerEntered += (_, _) =>
        {
            if (_source == null || !string.Equals(NormalizeKeyPath(_source), entry.NormalizedKey, StringComparison.OrdinalIgnoreCase))
                container.Background = Tokens.Brush("TileActiveBrush");
        };
        container.PointerExited += (_, _) => UpdateCardVisuals();
        container.Tapped += (_, _) => OnCardTapped(entry);
        container.DoubleTapped += async (_, _) => await OnCardDoubleTappedAsync(entry);

        return new LibraryCard(entry.NormalizedKey, container, badge);
    }

    private void UpdateCardVisuals()
    {
        string? selectedKey = _source != null ? NormalizeKeyPath(_source) : null;
        foreach (var card in _cards)
        {
            bool isSelected = selectedKey != null && string.Equals(selectedKey, card.NormalizedKey, StringComparison.OrdinalIgnoreCase);
            bool isActive = _activeKey != null && string.Equals(_activeKey, card.NormalizedKey, StringComparison.OrdinalIgnoreCase);
            card.Container.BorderBrush = Tokens.Brush(isSelected ? "AccentBrush" : "CardStrokeBrush");
            card.Container.Background = Tokens.Brush(isSelected ? "TileActiveBrush" : "CardBrush");
            card.Badge.Visibility = isActive ? Visibility.Visible : Visibility.Collapsed;
        }
    }

    private void OnCardTapped(WallpaperEntry entry)
    {
        try
        {
            if (_source != null && string.Equals(NormalizeKeyPath(_source), entry.NormalizedKey, StringComparison.OrdinalIgnoreCase))
                return;
            var preset = LoadSavedPresetOrSelection(entry.SourcePath);
            SelectWallpaper(entry.SourcePath, preset, isFullPreset: preset != null, savePrevious: true);
            RefreshState();
        }
        catch (Exception error) when (FileIssue(error)) { ShowError(error.Message); }
    }

    private async Task OnCardDoubleTappedAsync(WallpaperEntry entry)
    {
        try
        {
            if (_source == null || !string.Equals(NormalizeKeyPath(_source), entry.NormalizedKey, StringComparison.OrdinalIgnoreCase))
            {
                var preset = LoadSavedPresetOrSelection(entry.SourcePath);
                SelectWallpaper(entry.SourcePath, preset, isFullPreset: preset != null, savePrevious: true);
            }
            await RunAsync("--apply");
        }
        catch (Exception error) when (FileIssue(error)) { ShowError(error.Message); }
    }

    private static JsonObject? LoadSavedPresetOrSelection(string path)
    {
        string targetKey = NormalizeKeyPath(path);
        if (LoadObject(PresetPathFor(path)) is JsonObject preset)
            return preset;
        if (LoadObject(Path.Combine(Profile, "selection.json")) is JsonObject selected &&
            selected["path"]?.GetValue<string>() is string selectedPath &&
            string.Equals(NormalizeKeyPath(selectedPath), targetKey, StringComparison.OrdinalIgnoreCase))
        {
            return selected;
        }
        return null;
    }

    private void SaveCurrentPreset()
    {
        if (_loadingSelection || string.IsNullOrWhiteSpace(_source)) return;
        try
        {
            string presetPath = PresetPathFor(_source);
            Directory.CreateDirectory(Path.GetDirectoryName(presetPath)!);
            var preset = new JsonObject
            {
                ["path"] = Path.GetFullPath(_source),
                ["values"] = _values.DeepClone(),
                ["muted"] = !SoundToggle.IsOn,
                ["spectrum"] = SpectrumCard.Visibility == Visibility.Visible && SpectrumToggle.IsOn,
                ["music"] = _musicPreset.ToJson()
            };
            File.WriteAllText(presetPath, preset.ToJsonString());
        }
        catch (Exception error) when (FileIssue(error)) { }
    }

    private static JsonObject? LoadObject(string path)
    {
        if (!File.Exists(path)) return null;
        if (new FileInfo(path).Length > 1024 * 1024) throw new InvalidDataException(Loc.T("The wallpaper configuration is too large."));
        return JsonNode.Parse(File.ReadAllText(path))?.AsObject();
    }

    private void ShowError(string message)
    {
        Notice.Message = message;
        Notice.IsOpen = true;
    }

    private void OpenLibraryFolder(object sender, RoutedEventArgs e)
    {
        try
        {
            if (IsDefaultFolder(_libraryFolder)) Directory.CreateDirectory(_libraryFolder);
            if (!Directory.Exists(_libraryFolder))
            {
                ShowError(Loc.T("Could not open folder."));
                return;
            }
            Process.Start(new ProcessStartInfo("explorer.exe", _libraryFolder) { UseShellExecute = true });
        }
        catch (Exception error) when (FileIssue(error)) { ShowError(Loc.T("Could not open folder.")); }
    }

    private void RefreshLibrary(object sender, RoutedEventArgs e)
    {
        Notice.IsOpen = false;
        LoadLibrary();
        RefreshState();
    }

    private void ChangeLibraryFolder(object sender, RoutedEventArgs e)
    {
        try
        {
            string? folder = NativeFileDialog.PickFolder(WinRT.Interop.WindowNative.GetWindowHandle(_owner), ex => ShowError(ex.Message), _libraryFolder);
            if (string.IsNullOrWhiteSpace(folder)) return;
            SaveLibraryFolder(folder);
            LoadLibrary();
            RefreshState();
        }
        catch (Exception error) when (FileIssue(error)) { ShowError(error.Message); }
    }

    private void ResetLibraryFolder(object sender, RoutedEventArgs e)
    {
        try
        {
            SaveLibraryFolder(null);
            LoadLibrary();
            RefreshState();
        }
        catch (Exception error) when (FileIssue(error)) { ShowError(error.Message); }
    }

    private void Choose(object sender, RoutedEventArgs e)
    {
        try
        {
            string? path = NativeFileDialog.PickWallpaperFile(
                WinRT.Interop.WindowNative.GetWindowHandle(_owner),
                Loc.T("Web wallpaper"),
                _libraryFolder,
                ex => ShowError(ex.Message));
            if (path != null)
            {
                var preset = LoadSavedPresetOrSelection(path);
                SelectWallpaper(path, preset, isFullPreset: preset != null, savePrevious: true);
            }
            RefreshState();
        }
        catch (Exception error) when (FileIssue(error)) { ShowError(error.Message); }
    }

    private void SelectWallpaper(string path, JsonObject? presetOrValues, bool isFullPreset, bool savePrevious)
    {
        if (savePrevious && _source != null && !string.Equals(NormalizeKeyPath(_source), NormalizeKeyPath(path), StringComparison.OrdinalIgnoreCase))
            SaveCurrentPreset();

        _loadingSelection = true;
        try
        {
            string fullPath = Path.GetFullPath(path);
            string ext = Path.GetExtension(fullPath).ToLowerInvariant();
            bool package = string.Equals(Path.GetFileName(fullPath), "project.json", StringComparison.OrdinalIgnoreCase);
            if (!package && ext is not ".htm" and not ".html")
                throw new InvalidDataException(Loc.T("Choose a web project.json or HTML file."));
            var doc = package ? LoadObject(fullPath) : null;
            if (package && (doc == null || !string.Equals(doc["type"]?.GetValue<string>() ?? "web", "web", StringComparison.OrdinalIgnoreCase)))
                throw new InvalidDataException(Loc.T("Only web projects are supported."));
            string title = doc?["title"]?.GetValue<string>() ?? Path.GetFileNameWithoutExtension(fullPath);
            if (title.Length > 90) title = title[..90];
            string? folder = Path.GetDirectoryName(fullPath);
            string? preview = ValidatePreviewPath(folder ?? "", doc?["preview"]?.GetValue<string>());
            _source = null;
            SoundToggle.IsOn = false;
            Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(SoundToggle, Loc.T("Wallpaper sound"));
            SpectrumToggle.IsOn = false;
            SpectrumCard.Visibility = doc?["general"]?["supportsaudioprocessing"]?.GetValue<bool>() == true
                ? Visibility.Visible : Visibility.Collapsed;
            Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(SpectrumToggle, Loc.T("React to system audio"));
            _values.Clear();
            Options.Children.Clear();
            PosterFrame.Visibility = Visibility.Collapsed;
            Poster.Source = null;
            if (preview != null)
            {
                var bitmap = new BitmapImage { AutoPlay = false };
                if (!preview.EndsWith(".gif", StringComparison.OrdinalIgnoreCase)) bitmap.DecodePixelWidth = 1200;
                bitmap.ImageFailed += (_, _) =>
                {
                    if (Poster.Source == bitmap) PosterFrame.Visibility = Visibility.Collapsed;
                };
                bitmap.UriSource = new Uri(preview);
                Poster.Source = bitmap;
                PosterFrame.Visibility = Visibility.Visible;
            }
            var savedValues = isFullPreset ? presetOrValues?["values"] as JsonObject : presetOrValues;
            if (doc?["general"]?["properties"] is JsonObject props && props.Count <= 128)
            {
                foreach (var (key, node) in props.OrderBy(item => (item.Value as JsonObject)?["order"]?.GetValue<double>() ?? double.MaxValue))
                {
                    if (node is JsonObject spec) AddControl(key, spec, savedValues?[key] ?? spec["value"]);
                }
            }
            if (isFullPreset && presetOrValues != null)
            {
                SoundToggle.IsOn = presetOrValues["muted"]?.GetValue<bool>() != true;
                SpectrumToggle.IsOn = SpectrumCard.Visibility == Visibility.Visible && presetOrValues["spectrum"]?.GetValue<bool>() == true;
            }
            LoadWallpaperMusicPreset(isFullPreset ? presetOrValues?["music"] as JsonObject : null);
            _source = fullPath;
            SelectedTitle.Text = title;
            FilePath.Text = fullPath;
            Notice.IsOpen = false;
            UpdateCardVisuals();
        }
        finally
        {
            _loadingSelection = false;
        }
    }

    private void AddControl(string key, JsonObject spec, JsonNode? current)
    {
        if (current == null) return;
        string label = spec["text"]?.GetValue<string>() ?? key;
        FrameworkElement control;
        switch (spec["type"]?.GetValue<string>())
        {
            case "textinput":
                string text = current.GetValue<string>();
                var input = new TextBox { MaxLength = 256, Text = text.Length <= 256 ? text : text[..256], MaxWidth = 360 };
                input.TextChanged += (_, _) => _values[key] = input.Text;
                control = input;
                break;
            case "bool":
                var toggle = new ToggleSwitch { IsOn = current.GetValue<bool>(), OnContent = "", OffContent = "" };
                toggle.Toggled += (_, _) => _values[key] = toggle.IsOn;
                control = toggle;
                break;
            case "slider":
                double min = spec["min"]?.GetValue<double>() ?? 0;
                double max = spec["max"]?.GetValue<double>() ?? 100;
                if (!double.IsFinite(min) || !double.IsFinite(max) || min >= max) return;
                double step = spec["step"]?.GetValue<double>() ?? 1;
                var slider = new Slider
                {
                    Minimum = min,
                    Maximum = max,
                    StepFrequency = Math.Max(0.001, step),
                    Value = Math.Clamp(current.GetValue<double>(), min, max),
                    MinWidth = 152,
                    MaxWidth = 360
                };
                slider.ValueChanged += (_, e) => _values[key] = e.NewValue;
                control = slider;
                break;
            case "combo" when spec["options"] is JsonArray choices:
                var combo = new ComboBox { MaxWidth = 360, HorizontalAlignment = HorizontalAlignment.Right };
                var options = new List<JsonNode>();
                foreach (var item in choices.OfType<JsonObject>().Take(64))
                {
                    if (item["value"] is not JsonNode v) continue;
                    options.Add(v);
                    combo.Items.Add(item["label"]?.ToString() ?? v.ToString());
                    if (JsonNode.DeepEquals(current, v)) combo.SelectedIndex = options.Count - 1;
                }
                combo.SelectionChanged += (_, _) =>
                {
                    int index = combo.SelectedIndex;
                    if (index >= 0 && index < options.Count) _values[key] = options[index].DeepClone();
                };
                control = combo;
                break;
            default:
                return;
        }
        _values[key] = current.DeepClone();
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(control, label);
        var row = new Grid { ColumnSpacing = 20 };
        row.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        row.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        row.Children.Add(new TextBlock { Text = label, TextWrapping = TextWrapping.Wrap, VerticalAlignment = VerticalAlignment.Center });
        Grid.SetColumn(control, 1);
        row.Children.Add(control);
        Options.Children.Add(row);
    }

    internal void SetActive(bool active)
    {
        if (active) { RefreshState(); _timer.Start(); }
        else { _timer.Stop(); _auditionPlayer.Stop(); }
    }

    internal void RefreshState()
    {
        try
        {
            var info = LoadObject(Path.Combine(Profile, "status.json"));
            int id = info?["pid"]?.GetValue<int>() ?? 0;
            bool running = false;
            if (id > 0 && File.Exists(Path.Combine(Profile, "enabled")))
            {
                try
                {
                    using var process = Process.GetProcessById(id);
                    running = !process.HasExited && process.ProcessName.Equals("Atrium.Wallpaper", StringComparison.OrdinalIgnoreCase);
                }
                catch (ArgumentException) { }
            }
            string? activeKey = null;
            if (running && LoadObject(Path.Combine(Profile, "selection.json"))?["path"]?.GetValue<string>() is string activePath)
                activeKey = NormalizeKeyPath(activePath);
            if (!string.Equals(_activeKey, activeKey, StringComparison.OrdinalIgnoreCase))
            {
                _activeKey = activeKey;
                UpdateCardVisuals();
            }

            _manual = running && info?["manual"]?.GetValue<bool>() == true;
            PauseButton.IsEnabled = running;
            PauseButton.Content = _manual ? Loc.T("Resume") : Loc.T("Pause");
            StopButton.IsEnabled = running || File.Exists(Path.Combine(Profile, "enabled"));
            ApplyButton.IsEnabled = _source != null;
            if (_source == null) SelectedTitle.Text = Loc.T("No wallpaper selected");
            if (info?["state"]?.ToString() is "error" or "invalid")
            {
                RunState.Text = Loc.T("The wallpaper could not be loaded.") + " " + info["error"];
            }
            else if (running && info?["screens"] is JsonArray monitors && monitors.Count > 0)
            {
                string status = string.Join("   ·   ", monitors.OfType<JsonObject>().Select(ScreenLabel));
                if (_manual) status += "   ·   " + Loc.T("Paused manually");
                if (info["audioActive"]?.GetValue<bool>() == true) status += "   ·   " + Loc.T("Audio visualization active");
                RunState.Text = status;
            }
            else
            {
                RunState.Text = running ? Loc.T("Loading wallpaper…") : Loc.T("Wallpaper is off");
            }
            UpdateQuickMusicBar(running, info?["music"] as JsonObject);
        }
        catch (Exception ex) when (FileIssue(ex)) { ShowError(ex.Message); }
    }

    private static string ScreenLabel(JsonObject screen)
    {
        string mode = screen["ac"]?.GetValue<bool>() == true ? Loc.T("Immersive") : Loc.T("Power saving");
        string status = screen["released"]?.GetValue<bool>() == true ? Loc.T("Renderer unloaded")
            : screen["suspended"]?.GetValue<bool>() == true ? Loc.T("Suspended")
            : screen["paused"]?.GetValue<bool>() == true ? Loc.T("Paused")
            : string.Create(CultureInfo.InvariantCulture, $"{screen["fps"]} FPS") + " " + Loc.T("target");
        if (screen["paused"]?.GetValue<bool>() == true && screen["coverage"]?.GetValue<int>() >= 60)
        {
            status += "   ·   " + Loc.T("Desktop covered");
        }
        return $"{screen["width"]} × {screen["height"]}   ·   {mode}   ·   {status}";
    }

    private async Task RunAsync(string action)
    {
        try
        {
            Actions.IsHitTestVisible = false;
            Notice.IsOpen = false;
            if (action == "--apply") SaveCurrentPreset();

            if (_client is { Connected: true })
            {
                string? musicFile = action == "--apply" && _source != null ? PresetPathFor(_source) : null;
                var (ok, error) = await _client.ExecuteWallpaperAsync(
                    action,
                    _source,
                    _values,
                    !SoundToggle.IsOn,
                    SpectrumCard.Visibility == Visibility.Visible && SpectrumToggle.IsOn,
                    musicFile);
                if (!ok && !string.IsNullOrWhiteSpace(error))
                    ShowError(Loc.T(error));
                await Task.Delay(250);
                RefreshState();
                if (ok && action == "--apply") _ = RefreshAfterApplyAsync();
                return;
            }

            var start = new ProcessStartInfo(Host) { UseShellExecute = false, CreateNoWindow = true, WindowStyle = ProcessWindowStyle.Hidden };
            start.ArgumentList.Add(action);
            if (action == "--apply" && _source != null)
            {
                start.ArgumentList.Add(_source);
                start.ArgumentList.Add("--values");
                start.ArgumentList.Add(_values.ToJsonString());
                if (!SoundToggle.IsOn) start.ArgumentList.Add("--mute");
                if (SpectrumCard.Visibility == Visibility.Visible && SpectrumToggle.IsOn)
                {
                    start.ArgumentList.Add("--spectrum");
                }
                start.ArgumentList.Add("--music-file");
                start.ArgumentList.Add(PresetPathFor(_source));
            }
            start.ArgumentList.Add("--data-dir");
            start.ArgumentList.Add(CoreClient.DataDirectory);
            using var task = Process.Start(start) ?? throw new InvalidOperationException(Loc.T("Could not start wallpaper host."));
            await Task.Delay(650);
            if (task.HasExited && task.ExitCode != 0)
            {
                if (task.ExitCode == 5)
                    ShowError(Loc.T("Please check the file and run Settings without administrator privileges."));
                else
                    ShowError(Loc.T("Please check the file and run Settings without administrator privileges.") + " (" + task.ExitCode.ToString(CultureInfo.InvariantCulture) + ")");
            }
            RefreshState();
        }
        catch (Exception error) when (FileIssue(error)) { ShowError(error.Message); }
        finally { Actions.IsHitTestVisible = true; }
    }

    private async Task RefreshAfterApplyAsync()
    {
        await Task.Delay(1200);
        if (IsLoaded) RefreshState();
    }

    private async void Apply(object sender, RoutedEventArgs e) => await RunAsync("--apply");
    private async void Stop(object sender, RoutedEventArgs e) => await RunAsync("--stop");
    private async void TogglePause(object sender, RoutedEventArgs e) => await RunAsync(_manual ? "--resume" : "--pause");
}
