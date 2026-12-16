using System.Collections.ObjectModel;
using System.Runtime.InteropServices.WindowsRuntime;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Media.Imaging;
using Windows.UI;

namespace Atrium.Settings;

// The pages of the bar's newer entries: the now-playing entry (page 15), the folder stack (page 16)
// and Launchpad (page 17). Each page is built here when the window first asks
// for it (ExtrasPage, ExtrasSide), its navigation item with it; its controls read the settings each
// time the page shows. The previews are module scenes: the card, and the stack as it opens.
public sealed partial class MainWindow
{
    private static readonly string[] MotionTags = ["off", "subtle", "normal", "vivid"];
    private static readonly int[] StackMaxima = [8, 12, 16, 24];

    private StackPanel? _npMain, _npSide, _stMain, _stSide, _lpMain, _lpSide;
    private Border? _npStage, _stStage, _lpStage;
    private Canvas? _npCanvas, _stCanvas, _lpCanvas;
    private ModuleScene? _npScene, _stScene, _lpScene;
    private ToggleTile? _launchpadSwitch, _lpHideLabelsSwitch, _npSwitch, _npPausedSwitch, _stSwitch;
    private SegmentTrack? _lpLayout, _lpMaterial, _npMotion, _npRhythm, _stLayout, _stMax;
    private StackItemsGroup? _stFoldersGroup, _stFilesGroup;
    private readonly ObservableCollection<StackItemVm> _stFolderVms = [];
    private readonly ObservableCollection<StackItemVm> _stFileVms = [];
    private readonly Dictionary<string, ImageSource?> _stackIconCache = new(StringComparer.OrdinalIgnoreCase);

    private StackPanel ExtrasPage(SettingsPageId page)
    {
        BuildExtras();
        return page switch { SettingsPageId.NowPlaying => _npMain!, SettingsPageId.FileStacks => _stMain!, _ => _lpMain! };
    }

    private StackPanel ExtrasSide(SettingsPageId page)
    {
        BuildExtras();
        return page switch { SettingsPageId.NowPlaying => _npSide!, SettingsPageId.FileStacks => _stSide!, _ => _lpSide! };
    }

    private ModuleScene? ExtrasScene(SettingsPageId page) => page switch
    {
        SettingsPageId.NowPlaying => _npScene ??= new NowPlayingScene(this, _npStage!, _npCanvas!),
        SettingsPageId.FileStacks => _stScene ??= new StacksScene(this, _stStage!, _stCanvas!),
        SettingsPageId.Launchpad => _lpScene ??= new LaunchpadScene(this, _lpStage!, _lpCanvas!),
        _ => null,
    };

    // The bar pages' scenes and these pages' (Scenes in MainWindow.Modules.cs).
    private IEnumerable<ModuleScene> WithExtras(ModuleScene?[] scenes) => scenes.Append(_npScene).Append(_stScene).Append(_lpScene).OfType<ModuleScene>();

    // ---- Building ----

    private void BuildExtras()
    {
        if (_npMain != null) return;
        (_npMain, _npStage, _npCanvas) = StagePage();
        (_stMain, _stStage, _stCanvas) = StagePage();
        (_lpMain, _lpStage, _lpCanvas) = StagePage();
        int at = CenterStack.Children.IndexOf(MainIme) + 1;
        CenterStack.Children.Insert(at, _lpMain);
        CenterStack.Children.Insert(at, _stMain);
        CenterStack.Children.Insert(at, _npMain);
        _npSide = BuildNowPlayingSide();
        _stSide = BuildStacksSide();
        _stMain.Children.Add(BuildStacksGroup(isFile: false));
        _stMain.Children.Add(BuildStacksGroup(isFile: true));
        _npMain.Children.Add(BuildPlayers());
        _launchpadSwitch = Toggle("Show on the taskbar", "Show Launchpad on the taskbar",
            "An entry next to the start logo opens every app, page by page, in one large window of glass, as on macOS.", (s, on) => s.ShowLaunchpad = on);
        _lpHideLabelsSwitch = Toggle("Hide app names", "Hide app names in Launchpad", "", (s, on) => s.LaunchpadHideLabels = on);
        _lpMaterial = Segments("launchpadmaterial", [("Follow the taskbar", "bar"), ("Original color", "tint")],
            tag => CurrentSettings.LaunchpadMaterial = tag);
        _lpLayout = Segments("launchpadlayout", [("Windowed", "window"), ("Full-screen", "fullscreen")],
            tag => CurrentSettings.LaunchpadLayout = tag);
        _lpSide = Side("Launchpad", _launchpadSwitch, _lpHideLabelsSwitch, Row("Display mode", _lpLayout), Row("Material", _lpMaterial));
        InspectorStack.Children.Add(_npSide);
        InspectorStack.Children.Add(_stSide);
        InspectorStack.Children.Add(_lpSide);
        // Each page reads the settings as it shows (they may have changed elsewhere since).
        _npSide.RegisterPropertyChangedCallback(UIElement.VisibilityProperty, (_, _) => { if (_npSide.Visibility == Visibility.Visible) LoadExtras(); });
        _stSide.RegisterPropertyChangedCallback(UIElement.VisibilityProperty, (_, _) => { if (_stSide.Visibility == Visibility.Visible) LoadExtras(); });
        AddNavItem(SettingsPageId.NowPlaying, "", "Now Playing", SettingsPageId.StatusBar);
        AddNavItem(SettingsPageId.FileStacks, "", "File Stacks", SettingsPageId.StartMenu); // the bar's order: the stack sits left of the tray
        _lpSide.RegisterPropertyChangedCallback(UIElement.VisibilityProperty, (_, _) => { if (_lpSide.Visibility == Visibility.Visible) LoadExtras(); });
        // The bar's order, left to right: the start menu, Launchpad, the stack, then the tray's side.
        AddNavItem(SettingsPageId.Launchpad, "\uF0E2", "Launchpad", SettingsPageId.StartMenu);
    }

    // A page's picture: a stage the size of the other bar pages', its scene drawn on the canvas.
    private (StackPanel, Border, Canvas) StagePage()
    {
        var canvas = new Canvas { HorizontalAlignment = HorizontalAlignment.Left, VerticalAlignment = VerticalAlignment.Top };
        var stage = new Border
        {
            Height = 520,
            CornerRadius = new CornerRadius(28),
            Background = new SolidColorBrush(Color.FromArgb(0xFF, 0xCB, 0xD3, 0xDD)),
            Child = new Grid
            {
                Children =
                {
                    canvas,
                    new Border
                    {
                        CornerRadius = new CornerRadius(28), BorderThickness = new Thickness(1),
                        BorderBrush = new SolidColorBrush(Color.FromArgb(0x1F, 0, 0, 0)), IsHitTestVisible = false,
                    },
                },
            },
        };
        stage.SizeChanged += OnModuleStageSizeChanged;
        return (new StackPanel { Visibility = Visibility.Collapsed, Spacing = 10, Children = { stage } }, stage, canvas);
    }

    // Beside the bar's other parts in the navigation, after the item tagged `after`.
    private void AddNavItem(SettingsPageId page, string glyph, string text, SettingsPageId after)
    {
        string localized = Loc.T(text);
        string afterTag = ((int)after).ToString(System.Globalization.CultureInfo.InvariantCulture);
        var item = new ListViewItem
        {
            Tag = ((int)page).ToString(System.Globalization.CultureInfo.InvariantCulture),
            Content = new NavLabel { Glyph = glyph, Text = localized, Sub = true },
        };
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(item, localized);
        int index = Nav.Items.IndexOf(Nav.Items.OfType<ListViewItem>().FirstOrDefault(i => i.Tag as string == afterTag));
        Nav.Items.Insert(index < 0 ? Nav.Items.Count : index + 1, item);
    }

    private StackPanel BuildNowPlayingSide()
    {
        _npSwitch = Toggle("Show on the taskbar", "Show now playing",
            "Right of the status entry, while a music or video app is playing. Its five bars move with the sound.", (s, on) => s.ShowNowPlaying = on);
        _npPausedSwitch = Toggle("Keep while paused", "Keep now playing while paused", "", (s, on) => s.NowPlayingShowPaused = on);
        _npMotion = Segments("nowplayingmotion", [("Off", "off"), ("Subtle", "subtle"), ("Standard", "normal"), ("Vivid", "vivid")],
            tag => CurrentSettings.NowPlayingMotion = tag);
        _npRhythm = Segments("nowplayingrhythm", [("Follows the music", "live"), ("Steady animation", "loop")],
            tag => CurrentSettings.NowPlayingRhythm = tag);
        return Side("Now Playing", _npSwitch, _npPausedSwitch, Row("Bars' rhythm", _npRhythm), Row("Bars' motion", _npMotion));
    }

    private StackPanel BuildStacksSide()
    {
        _stSwitch = Toggle("Show on the taskbar", "Show file stacks",
            "Left of the tray: a click fans out the folders added here, a click on one opens it.", (s, on) => s.ShowFolderStacks = on);
        _stLayout = Segments("stacklayout", [("Fan", "fan"), ("List", "column")], tag => CurrentSettings.FolderStackLayout = tag);
        var invariant = System.Globalization.CultureInfo.InvariantCulture;
        _stMax = Segments("stackmax", [.. StackMaxima.Select(n => (n.ToString(System.Globalization.CultureInfo.CurrentCulture), n.ToString(invariant)))],
            tag => CurrentSettings.FolderStackMax = int.Parse(tag, System.Globalization.CultureInfo.InvariantCulture));
        return Side("File Stacks", _stSwitch, Row("Opens as", _stLayout), Row("Shows at most", _stMax));
    }

    // The folders and files, under the picture as the taskbar's pinned apps are under theirs: a
    // title with the count and the buttons that add, then the reorderable list in a group.
    private StackItemsGroup BuildStacksGroup(bool isFile)
    {
        var vms = isFile ? _stFileVms : _stFolderVms;
        var group = new StackItemsGroup();
        string title = isFile ? Loc.T("Files") : Loc.T("Folders");
        group.TitleText.Text = title;
        AutomationProperties.SetName(group.ItemsList, title);
        group.AddButton.Content = isFile ? Loc.T("Add files…") : Loc.T("Add folder…");
        group.EmptyTitleText.Text = isFile ? Loc.T("No files yet") : Loc.T("No folders yet");
        group.EmptyNoteText.Text = isFile
            ? Loc.T("Choose documents or other files with Add files….")
            : Loc.T("Choose one with Add folder…, or pick a common folder such as Downloads.");
        if (!isFile)
        {
            var places = new MenuFlyout { Placement = Microsoft.UI.Xaml.Controls.Primitives.FlyoutPlacementMode.BottomEdgeAlignedRight };
            foreach (var (name, path) in KnownStackFolders())
            {
                if (path.Length == 0) continue;
                var item = new MenuFlyoutItem { Text = Loc.T(name) };
                item.Click += (_, _) => AddStackPaths([path], isFile: false);
                places.Items.Add(item);
            }
            group.ExtraButtonHost.Content = new DropDownButton { Content = Loc.T("Common folders"), Flyout = places };
            group.ExtraButtonHost.Visibility = Visibility.Visible;
        }
        group.ItemsList.ItemsSource = vms;
        group.AddClicked += async (_, _) => await PickStackAsync(isFile);
        group.ItemsDragCompleted += (_, _) => OnStackDragCompleted(isFile);
        if (isFile) _stFilesGroup = group;
        else _stFoldersGroup = group;
        return group;
    }

    private static (string Name, string Path)[] KnownStackFolders()
    {
        string home = Environment.GetFolderPath(Environment.SpecialFolder.UserProfile);
        return
        [
            ("Desktop", Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory)),
            ("Downloads", home.Length > 0 ? Path.Combine(home, "Downloads") : ""),
            ("Documents", Environment.GetFolderPath(Environment.SpecialFolder.MyDocuments)),
            ("Pictures", Environment.GetFolderPath(Environment.SpecialFolder.MyPictures)),
            ("Music", Environment.GetFolderPath(Environment.SpecialFolder.MyMusic)),
        ];
    }

    // ---- The controls ----

    private ToggleTile Toggle(string title, string name, string note, Action<BarSettings, bool> set)
    {
        var tile = new ToggleTile { Title = Loc.T(title), SwitchName = Loc.T(name), Flat = true };
        if (note.Length > 0) tile.Note = Loc.T(note);
        tile.Toggled += (_, _) =>
        {
            if (_loading) return;
            set(CurrentSettings, tile.IsOn);
            Changed();
        };
        return tile;
    }

    private SegmentTrack Segments(string group, (string Label, string Tag)[] items, Action<string> set)
    {
        var track = new SegmentTrack();
        foreach (var (label, tag) in items)
        {
            var button = new RadioButton { GroupName = group, Content = Loc.T(label), Tag = tag, Style = (Style)Application.Current.Resources["SegmentStyle"] };
            button.Checked += (_, _) =>
            {
                if (_loading) return;
                set(tag);
                Changed();
            };
            track.Children.Add(button);
        }
        return track;
    }

    private static void Check(SegmentTrack? track, string tag)
    {
        if (track == null) return;
        foreach (var button in track.Children.OfType<RadioButton>()) button.IsChecked = button.Tag as string == tag;
    }

    private static StackPanel Row(string title, FrameworkElement control) => new()
    {
        Style = (Style)Application.Current.Resources["FlatRowStyle"],
        Children = { new TextBlock { Text = Loc.T(title), Style = (Style)Application.Current.Resources["RowTitleStyle"] }, control },
    };

    private static StackPanel Side(string title, params FrameworkElement[] rows)
    {
        var inner = new StackPanel { Children = { new TextBlock { Text = Loc.T(title), Style = (Style)Application.Current.Resources["SectionStyle"] } } };
        foreach (var row in rows) inner.Children.Add(row);
        return new StackPanel { Style = (Style)Application.Current.Resources["InspectorPageStyle"], Visibility = Visibility.Collapsed, Children = { inner } };
    }

    // The controls from the settings, without counting as an edit.
    private void LoadExtras()
    {
        bool was = _loading;
        _loading = true;
        var s = CurrentSettings;
        _launchpadSwitch?.IsOn = s.ShowLaunchpad;
        _lpHideLabelsSwitch?.IsOn = s.LaunchpadHideLabels;
        Check(_lpLayout, s.LaunchpadLayout == "fullscreen" ? "fullscreen" : "window");
        Check(_lpMaterial, s.LaunchpadMaterial == "tint" ? "tint" : "bar");
        _npSwitch?.IsOn = s.ShowNowPlaying;
        _npPausedSwitch?.IsOn = s.NowPlayingShowPaused;
        Check(_npMotion, MotionTags.Contains(s.NowPlayingMotion) ? s.NowPlayingMotion : "normal");
        Check(_npRhythm, s.NowPlayingRhythm == "loop" ? "loop" : "live");
        RefreshPlayers();
        _stSwitch?.IsOn = s.ShowFolderStacks;
        Check(_stLayout, s.FolderStackLayout == "column" ? "column" : "fan");
        int max = StackMaxima.MinBy(n => Math.Abs(n - s.FolderStackMax));
        Check(_stMax, max.ToString(System.Globalization.CultureInfo.InvariantCulture));
        FillStackList(isFile: false);
        FillStackList(isFile: true);
        _loading = was;
    }

    // ---- The stack's folders and files ----

    private List<string> StackItems(bool isFile) => isFile ? CurrentSettings.FolderStackFiles : CurrentSettings.FolderStacks;

    private ObservableCollection<StackItemVm> StackVms(bool isFile) => isFile ? _stFileVms : _stFolderVms;

    private StackItemsGroup? StackGroup(bool isFile) => isFile ? _stFilesGroup : _stFoldersGroup;

    private void FillStackList(bool isFile)
    {
        var group = StackGroup(isFile);
        if (group == null) return;
        var items = StackItems(isFile);
        var vms = StackVms(isFile);
        if (!vms.Select(v => v.FullPath).SequenceEqual(items))
        {
            vms.Clear();
            foreach (string path in items)
            {
                bool showAsFile = IsStackFile(path, isFile);
                string name = StackItemName(path, showAsFile);
                var vm = new StackItemVm(
                    path,
                    name.Length > 0 ? name : path,
                    showAsFile,
                    (item, delta) => MoveStackItem(item, delta, isFile),
                    item => RemoveStackItem(item, isFile));
                vms.Add(vm);
                if (showAsFile)
                    _ = LoadStackVmIconAsync(vm);
            }
        }
        RefreshStackList(isFile);
    }

    private void RefreshStackList(bool isFile)
    {
        var group = StackGroup(isFile);
        if (group == null) return;
        var vms = StackVms(isFile);
        for (int i = 0; i < vms.Count; i++)
            vms[i].SetPosition(i, vms.Count);
        bool empty = vms.Count == 0;
        group.EmptyPanel.Visibility = empty ? Visibility.Visible : Visibility.Collapsed;
        group.ItemsList.Visibility = empty ? Visibility.Collapsed : Visibility.Visible;
        group.CountText.Text = Loc.F("{0} of 32", vms.Count);
    }

    private void SyncStackList(bool isFile)
    {
        var items = StackItems(isFile);
        items.Clear();
        foreach (var vm in StackVms(isFile))
            items.Add(vm.FullPath);
        RefreshStackList(isFile);
        Changed();
    }

    private void MoveStackItem(StackItemVm vm, int delta, bool isFile)
    {
        var vms = StackVms(isFile);
        int index = vms.IndexOf(vm), to = index + delta;
        if (index < 0 || to < 0 || to >= vms.Count) return;
        vms.Move(index, to);
        SyncStackList(isFile);
        var group = StackGroup(isFile);
        if (group != null)
            FocusRowButton(group.ItemsList, vm, delta < 0 ? "up" : "down");
    }

    private void RemoveStackItem(StackItemVm vm, bool isFile)
    {
        var vms = StackVms(isFile);
        int index = vms.IndexOf(vm);
        if (index < 0) return;
        vms.RemoveAt(index);
        SyncStackList(isFile);
        var group = StackGroup(isFile);
        if (group != null && vms.Count > 0)
            FocusRowButton(group.ItemsList, vms[Math.Min(index, vms.Count - 1)], "remove");
    }

    private void OnStackDragCompleted(bool isFile)
    {
        var vms = StackVms(isFile);
        var items = StackItems(isFile);
        if (vms.Select(v => v.FullPath).SequenceEqual(items)) return;
        SyncStackList(isFile);
    }

    private async Task LoadStackVmIconAsync(StackItemVm vm)
    {
        if (vm.FullPath.Length == 0) return;
        if (!_stackIconCache.TryGetValue(vm.FullPath, out var source))
        {
            var img = await ShellIcons.LoadAsync(vm.FullPath, 96);
            if (_updatesClosed || _session.Closed ||
                (!StackVms(isFile: true).Contains(vm) && !StackVms(isFile: false).Contains(vm)))
            {
                return;
            }
            if (img != null)
            {
                var bmp = new WriteableBitmap(img.Width, img.Height);
                using (var stream = bmp.PixelBuffer.AsStream()) stream.Write(img.Bgra, 0, img.Bgra.Length);
                bmp.Invalidate();
                source = bmp;
                _stackIconCache[vm.FullPath] = source;
            }
        }
        if (source != null) vm.Icon = source;
    }

    internal static bool IsStackFile(string path, bool defaultIsFile)
    {
        if (File.Exists(path)) return true;
        if (Directory.Exists(path)) return false;
        return defaultIsFile;
    }

    internal static string StackItemName(string path, bool isFile)
    {
        if (isFile)
        {
            string stem = Path.GetFileNameWithoutExtension(path);
            if (stem.Length > 0) return stem;
            string file = Path.GetFileName(path);
            return file.Length > 0 ? file : path;
        }
        string trimmed = path.TrimEnd('\\', '/');
        string name = Path.GetFileName(trimmed);
        return name.Length > 0 ? name : (trimmed.Length > 0 ? trimmed : path);
    }

    internal void SetStackItemIcon(string path, bool isFile, Image picture, TextBlock glyph)
    {
        glyph.Text = isFile ? "\U0001F4C4" : "\U0001F4C1";
        if (!isFile || path.Length == 0)
        {
            picture.Tag = null;
            picture.Visibility = Visibility.Collapsed;
            glyph.Visibility = Visibility.Visible;
            return;
        }
        picture.Tag = path;
        if (_stackIconCache.TryGetValue(path, out var cached))
        {
            picture.Source = cached;
            picture.Visibility = Visibility.Visible;
            glyph.Visibility = Visibility.Collapsed;
            return;
        }
        picture.Visibility = Visibility.Collapsed;
        glyph.Visibility = Visibility.Visible;
        _ = LoadStackFileIconAsync(path, picture, glyph);
    }

    private async Task LoadStackFileIconAsync(string path, Image picture, TextBlock glyph)
    {
        if (!_stackIconCache.TryGetValue(path, out var source))
        {
            var img = await ShellIcons.LoadAsync(path, 96);
            if (_updatesClosed || _session.Closed) return;
            if (img != null)
            {
                var bmp = new WriteableBitmap(img.Width, img.Height);
                using (var stream = bmp.PixelBuffer.AsStream()) stream.Write(img.Bgra, 0, img.Bgra.Length);
                bmp.Invalidate();
                source = bmp;
                _stackIconCache[path] = source;
            }
        }
        if (source != null && picture.Tag as string == path)
        {
            picture.Source = source;
            picture.Visibility = Visibility.Visible;
            glyph.Visibility = Visibility.Collapsed;
        }
    }

    private static string NormalizeStackPath(string path, bool isFile)
    {
        string trimmed = path.Trim();
        if (trimmed.Length == 0 || isFile) return trimmed;
        string? root = Path.GetPathRoot(trimmed);
        if (root != null)
        {
            while (trimmed.Length > root.Length && (trimmed[^1] == '\\' || trimmed[^1] == '/'))
                trimmed = trimmed[..^1];
        }
        return trimmed;
    }

    private void AddStackPaths(IEnumerable<string> paths, bool isFile)
    {
        var items = StackItems(isFile);
        bool added = false;
        foreach (string raw in paths)
        {
            string normalized = NormalizeStackPath(raw, isFile);
            if (normalized.Length == 0 || !Path.IsPathFullyQualified(normalized)) continue;
            bool known = items.Any(f => string.Equals(NormalizeStackPath(f, isFile), normalized, StringComparison.OrdinalIgnoreCase));
            if (items.Count >= 32 || known) continue;
            items.Add(normalized);
            added = true;
        }
        if (!added) return;
        if (!CurrentSettings.ShowFolderStacks)
        {
            CurrentSettings.ShowFolderStacks = true; // an entry added is a stack wanted
            LoadExtras();
        }
        FillStackList(isFile);
        Changed();
    }

    private Task PickStackAsync(bool isFile)
    {
        if (_updatesClosed) return Task.CompletedTask;
        nint hwnd = WinRT.Interop.WindowNative.GetWindowHandle(this);
        if (isFile)
        {
            string[] picked = NativeFileDialog.PickFiles(hwnd, Loc.T("Files"), App.LogCrash);
            if (picked.Length > 0 && !_updatesClosed)
                AddStackPaths(picked, isFile: true);
        }
        else
        {
            string? folder = NativeFileDialog.PickFolder(hwnd, App.LogCrash);
            if (folder != null && !_updatesClosed)
                AddStackPaths([folder], isFile: false);
        }
        return Task.CompletedTask;
    }
}
