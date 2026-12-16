using System.Collections.ObjectModel;
using Microsoft.UI;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using Windows.UI;

namespace Atrium.Settings;

// An app kept on the menu bar (menuBarApps): its icon and name, and buttons to reorder or remove it.
public sealed partial class MenuBarAppVm : AppRowVm
{
    private readonly MainWindow _owner;

    internal MenuBarAppVm(MainWindow owner, PinnedApp app)
    {
        _owner = owner;
        App = app;
        Title = app.Name.Length > 0 ? app.Name : app.Path.Length > 0 ? System.IO.Path.GetFileNameWithoutExtension(app.Path) : app.Aumid;
        if (Title.Length == 0) Title = app.Aumid;
        IconSource = app.Path.Length > 0 ? app.Path : @"shell:AppsFolder\" + app.Aumid;
        UpName = Loc.F("Move up {0}", Title);
        DownName = Loc.F("Move down {0}", Title);
        RemoveName = Loc.F("Remove {0}", Title);
    }

    internal PinnedApp App { get; }
    public string UpName { get; }
    public string DownName { get; }
    public string RemoveName { get; }
    public bool CanUp { get; private set { if (field != value) { field = value; Raise(nameof(CanUp)); } } }
    public bool CanDown { get; private set { if (field != value) { field = value; Raise(nameof(CanDown)); } } }

    internal void SetPosition(int index, int count)
    {
        CanUp = index > 0;
        CanDown = index < count - 1;
    }

    public void MoveUp() => _owner.MoveMenuBarApp(this, -1);
    public void MoveDown() => _owner.MoveMenuBarApp(this, 1);
    public void Remove() => _owner.RemoveMenuBarApp(this);
}

// The menu bar's page (native/core/ui/menu_bar.h): on, its look (menuBarStyle) and its right-hand
// entries (menuBarItems), with a strip over a wallpaper that shows them as they will look.
public sealed partial class MainWindow
{
    private readonly ObservableCollection<MenuBarAppVm> _menuBarApps = [];
    private static readonly string[] MenuBarLeftButtons = ["settings", "files"]; // after Atrium, at the left
    private bool _syncingMenuBarFont;

    // The page's and the inspector's controls are the user controls'; their events come here.
    private void InitMenuBarPage()
    {
        MainMenuBar.AddAppsButton.Click += OnAddMenuBarApps;
        MainMenuBar.MenuBarAppList.ItemsSource = _menuBarApps;
        MainMenuBar.MenuBarAppsDragCompleted += OnMenuBarAppsDragCompleted;
        SideMenuBar.MenuBarSwitch.Toggled += OnMenuBarToggled;
        foreach (var style in new[] { SideMenuBar.MenuBarLight, SideMenuBar.MenuBarDark, SideMenuBar.MenuBarTransparent, SideMenuBar.MenuBarSystem })
            style.Checked += OnMenuBarStyleChecked;
        foreach (var preset in new[] { SideMenuBar.MenuBarFont13, SideMenuBar.MenuBarFont15, SideMenuBar.MenuBarFont17, SideMenuBar.MenuBarFont20 })
            preset.Checked += OnMenuBarFontPresetChecked;
        SideMenuBar.MenuBarFontSizeBox.ValueChanged += OnMenuBarFontSizeBoxChanged;
        SideMenuBar.MenuBarFontSizeBox.LostFocus += OnMenuBarFontSizeBoxLostFocus;
        foreach (var tile in SideMenuBar.MenuBarItemTiles.Children.OfType<ToggleTile>())
            tile.Toggled += OnMenuBarItemToggled;
    }

    private void LoadMenuBarPage()
    {
        if (!_menuBarApps.Select(vm => vm.App).SequenceEqual(CurrentSettings.MenuBarApps))
        {
            _menuBarApps.Clear();
            foreach (var app in CurrentSettings.MenuBarApps)
            {
                var vm = new MenuBarAppVm(this, app);
                _menuBarApps.Add(vm);
                _ = LoadMenuBarIconAsync(vm);
            }
        }
        RefreshMenuBarApps();
        SideMenuBar.MenuBarSwitch.IsOn = CurrentSettings.MenuBar;
        (CurrentSettings.MenuBarStyle switch
        {
            "dark" => SideMenuBar.MenuBarDark,
            "transparent" => SideMenuBar.MenuBarTransparent,
            "system" => SideMenuBar.MenuBarSystem,
            _ => SideMenuBar.MenuBarLight,
        }).IsChecked = true;
        SyncMenuBarFontControls(CurrentSettings.MenuBarFontSize);
        foreach (var child in SideMenuBar.MenuBarItemTiles.Children)
            if (child is ToggleTile { Tag: string id } tile) tile.IsOn = CurrentSettings.MenuBarItems.Contains(id);
        RefreshMenuBarPreview();
    }

    private async Task LoadMenuBarIconAsync(MenuBarAppVm vm)
    {
        await LoadRowIconAsync(vm);
        if (_updatesClosed || _session.Closed) return;
        RefreshMenuBarPreview(); // the strip shows it too
    }

    private void RefreshMenuBarApps()
    {
        for (int i = 0; i < _menuBarApps.Count; i++)
            _menuBarApps[i].SetPosition(i, _menuBarApps.Count);
        bool empty = _menuBarApps.Count == 0;
        MainMenuBar.MenuBarAppsEmpty.Visibility = empty ? Visibility.Visible : Visibility.Collapsed;
        MainMenuBar.MenuBarAppList.Visibility = empty ? Visibility.Collapsed : Visibility.Visible;
        MainMenuBar.MenuBarAppCount.Text = $"{_menuBarApps.Count} / {BarSettings.MaxMenuBarApps}";
    }

    private void SyncMenuBarApps()
    {
        CurrentSettings.MenuBarApps = [.. _menuBarApps.Select(vm => vm.App)];
        RefreshMenuBarApps();
        RefreshMenuBarPreview();
        Changed();
    }

    internal void MoveMenuBarApp(MenuBarAppVm vm, int delta)
    {
        int index = _menuBarApps.IndexOf(vm), to = index + delta;
        if (index < 0 || to < 0 || to >= _menuBarApps.Count) return;
        _menuBarApps.Move(index, to);
        SyncMenuBarApps();
        FocusRowButton(MainMenuBar.MenuBarAppList, vm, delta < 0 ? "up" : "down");
    }

    internal void RemoveMenuBarApp(MenuBarAppVm vm)
    {
        int index = _menuBarApps.IndexOf(vm);
        if (index < 0) return;
        _menuBarApps.RemoveAt(index);
        SyncMenuBarApps();
        if (_menuBarApps.Count > 0)
            FocusRowButton(MainMenuBar.MenuBarAppList, _menuBarApps[Math.Min(index, _menuBarApps.Count - 1)], "remove");
    }

    private void OnMenuBarAppsDragCompleted(ListViewBase sender, DragItemsCompletedEventArgs args)
    {
        var order = _menuBarApps.Select(v => v.App).ToList();
        if (order.SequenceEqual(CurrentSettings.MenuBarApps)) return;
        SyncMenuBarApps();
    }

    private static bool SameMenuBarAppIdentity(PinnedApp a, PinnedApp b) =>
        string.Equals(a.Path, b.Path, StringComparison.OrdinalIgnoreCase) &&
        string.Equals(a.Aumid, b.Aumid, StringComparison.OrdinalIgnoreCase) &&
        string.Equals(a.Args, b.Args, StringComparison.OrdinalIgnoreCase);

    // Chosen in Launchpad, as apps are chosen for its categories; each once, at most MaxMenuBarApps.
    private async void OnAddMenuBarApps(object sender, RoutedEventArgs e)
    {
        var button = (Button)sender;
        button.IsEnabled = false;
        List<PickedApp>? picked;
        try { picked = await _client.PickAppsAsync("menubar"); }
        finally { if (!_updatesClosed && !_session.Closed) button.IsEnabled = true; }
        if (_updatesClosed || _session.Closed) return;
        bool added = false;
        foreach (var app in picked ?? [])
        {
            if (_menuBarApps.Count >= BarSettings.MaxMenuBarApps) break;
            var pin = app.Pin;
            if (_menuBarApps.Any(vm => SameMenuBarAppIdentity(vm.App, pin))) continue;
            var vm = new MenuBarAppVm(this, pin);
            _menuBarApps.Add(vm);
            _ = LoadMenuBarIconAsync(vm);
            added = true;
        }
        if (added) SyncMenuBarApps();
    }

    private void OnMenuBarToggled(object s, RoutedEventArgs e) => Set(x => x.MenuBar = SideMenuBar.MenuBarSwitch.IsOn);

    private void OnMenuBarStyleChecked(object s, RoutedEventArgs e)
    {
        if (s is RadioButton { Tag: string t }) Set(x => x.MenuBarStyle = t);
        RefreshMenuBarPreview();
    }

    private void SyncMenuBarFontControls(int size)
    {
        int normalized = BarSettings.NormalizeMenuBarFontSize(size);
        _syncingMenuBarFont = true;
        try
        {
            SideMenuBar.MenuBarFontSizeBox.Value = normalized;
            if (normalized is 13 or 15 or 17 or 20)
            {
                (normalized switch
                {
                    13 => SideMenuBar.MenuBarFont13,
                    15 => SideMenuBar.MenuBarFont15,
                    17 => SideMenuBar.MenuBarFont17,
                    _ => SideMenuBar.MenuBarFont20,
                }).IsChecked = true;
            }
            else
            {
                SideMenuBar.MenuBarFontTrack.ClearSelection();
            }
        }
        finally
        {
            _syncingMenuBarFont = false;
        }
    }

    private void ApplyMenuBarFontSize(int size)
    {
        int clamped = BarSettings.NormalizeMenuBarFontSize(size);
        if (CurrentSettings.MenuBarFontSize != clamped)
            Set(x => x.MenuBarFontSize = clamped);
        SyncMenuBarFontControls(clamped);
        RefreshMenuBarPreview();
    }

    private void OnMenuBarFontPresetChecked(object s, RoutedEventArgs e)
    {
        if (_loading || _syncingMenuBarFont) return;
        if (s is RadioButton { Tag: string tag } && int.TryParse(tag, out int size))
            ApplyMenuBarFontSize(size);
    }

    private void OnMenuBarFontSizeBoxChanged(NumberBox sender, NumberBoxValueChangedEventArgs args)
    {
        if (_loading || _syncingMenuBarFont || double.IsNaN(args.NewValue) || !double.IsFinite(args.NewValue)) return;
        int clamped = BarSettings.NormalizeMenuBarFontSize((int)Math.Round(args.NewValue, MidpointRounding.AwayFromZero));
        ApplyMenuBarFontSize(clamped);
    }

    private void OnMenuBarFontSizeBoxLostFocus(object sender, RoutedEventArgs e)
    {
        if (double.IsNaN(SideMenuBar.MenuBarFontSizeBox.Value) || !double.IsFinite(SideMenuBar.MenuBarFontSizeBox.Value))
            SyncMenuBarFontControls(CurrentSettings.MenuBarFontSize);
    }

    // On: the entry joins at its own place (the order is the menu bar's, not the order of the clicks).
    private void OnMenuBarItemToggled(object s, RoutedEventArgs e)
    {
        if (s is not ToggleTile { Tag: string id } tile) return;
        Set(x =>
        {
            var shown = new HashSet<string>(x.MenuBarItems);
            if (tile.IsOn) shown.Add(id); else shown.Remove(id);
            x.MenuBarItems = [.. BarSettings.MenuBarItemIds.Where(shown.Contains)];
        });
        RefreshMenuBarPreview();
    }

    private static string MenuBarGlyph(string id) => id switch
    {
        "bluetooth" => "\uE702",
        _ => "",
    };

    private void RefreshMenuBarPreview()
    {
        if (ContinuousCorners.Original(MainMenuBar.MenuBarStage) is not ImageBrush) MainMenuBar.MenuBarStage.Background = PhotoBrush();
        string style = CurrentSettings.MenuBarStyle;
        if (style == "system") style = SystemUsesLight() ? "light" : "dark";
        var ink = style == "light" ? Color.FromArgb(220, 0, 0, 0) : Color.FromArgb(240, 255, 255, 255);
        MainMenuBar.MenuBarPreviewStrip.Background = new SolidColorBrush(style switch
        {
            "light" => Color.FromArgb(0xB8, 0xF0, 0xF0, 0xF0),
            "dark" => Color.FromArgb(0x99, 0x20, 0x1E, 0x1E),
            _ => Colors.Transparent,
        });
        var brush = new SolidColorBrush(ink);
        double fontSize = BarSettings.NormalizeMenuBarFontSize(CurrentSettings.MenuBarFontSize);
        double k = fontSize / 13.0;
        MainMenuBar.MenuBarPreviewStrip.Height = Math.Round(34 * k);
        MainMenuBar.MenuBarPreviewStrip.Padding = new Thickness(Math.Round(22 * k), 0, Math.Round(22 * k), 0);
        MainMenuBar.MenuBarPreviewLeft.Spacing = Math.Round(18 * k);
        MainMenuBar.MenuBarPreviewRight.Spacing = Math.Round(16 * k);
        TextBlock Label(string text) => new() { Text = text, FontSize = fontSize, Foreground = brush, VerticalAlignment = VerticalAlignment.Center };
        MainMenuBar.MenuBarPreviewLeft.Children.Clear();
        if (CurrentSettings.MenuBarItems.Contains("atrium"))
        {
            var atrium = Label("Atrium");
            atrium.FontWeight = Microsoft.UI.Text.FontWeights.SemiBold;
            MainMenuBar.MenuBarPreviewLeft.Children.Add(atrium);
        }
        foreach (string id in MenuBarLeftButtons.Where(CurrentSettings.MenuBarItems.Contains))
            MainMenuBar.MenuBarPreviewLeft.Children.Add(Label(Loc.T(id == "settings" ? "Settings" : "Files")));
        MainMenuBar.MenuBarPreviewRight.Children.Clear();
        foreach (var vm in _menuBarApps.Where(v => v.Icon != null)) // the kept apps, left of the entries
            MainMenuBar.MenuBarPreviewRight.Children.Add(new Image { Source = vm.Icon, Width = 14 * k, Height = 14 * k, VerticalAlignment = VerticalAlignment.Center });
        if (CurrentSettings.StatsOverlay && CurrentSettings.StatsPlacement == "menubar")
        {
            var statsLbl = Label(CurrentSettings.StatsShowVram
                ? "FPS 144 · CPU 24% · GPU 68% 61°C 6.0G · MEM 42%"
                : "FPS 144 · CPU 24% · GPU 68% 61°C · MEM 42%");
            statsLbl.FontSize = 12 * k;
            statsLbl.FontWeight = Microsoft.UI.Text.FontWeights.Medium;
            MainMenuBar.MenuBarPreviewRight.Children.Add(statsLbl);
        }
        // The entries drawn as the menu bar draws them (MenuBar::PaintEntry), scaled proportionally.
        foreach (string id in CurrentSettings.MenuBarItems.Where(id => id is not ("atrium" or "settings" or "files")))
            MainMenuBar.MenuBarPreviewRight.Children.Add(MenuBarEntry(id, ink, Label, k));
    }

    // Windows' taskbar and Start in light mode, as the menu bar's system style follows.
    private static bool SystemUsesLight() =>
        Microsoft.Win32.Registry.GetValue(@"HKEY_CURRENT_USER\Software\Microsoft\Windows\CurrentVersion\Themes\Personalize", "SystemUsesLightTheme", 1)
            is not int v || v != 0;

    private static FrameworkElement MenuBarEntry(string id, Color ink, Func<string, TextBlock> label, double k)
    {
        var row = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 5 * k, VerticalAlignment = VerticalAlignment.Center };
        switch (id)
        {
            case "ime": return label("中");
            case "clock": return label(DateTime.Now.ToString(Loc.English ? "ddd MMM d  h:mm tt" : "M月d日 ddd  HH:mm", Loc.DateCulture));
            case "weather":
                row.Children.Add(SunGlyph(16 * k, ink));
                row.Children.Add(label("23°"));
                return row;
            case "battery":
                var (fill, charging, _) = BarFace.Battery();
                var percent = label($"{(int)Math.Round(fill * 100)}%");
                percent.FontSize = 12 * k;
                percent.FontWeight = Microsoft.UI.Text.FontWeights.Medium;
                var battery = new BatteryGlyph { VerticalAlignment = VerticalAlignment.Center };
                battery.Update(24 * k, ink, (int)Math.Round(fill * 100), charging);
                row.Children.Add(percent);
                row.Children.Add(battery);
                return row;
            case "network":
                var fan = new WifiFan { Width = 16 * k, Height = 12 * k, VerticalAlignment = VerticalAlignment.Center };
                fan.Update(8 * k, 6 * k, 10 * k, 3, ink, StatusGlyph.Fade(ink, 0.28));
                return fan;
            case "control": return new ControlGlyph(14 * k, ink) { VerticalAlignment = VerticalAlignment.Center };
            default:
                return new FontIcon
                {
                    Glyph = MenuBarGlyph(id),
                    FontSize = 14 * k,
                    Foreground = new SolidColorBrush(ink),
                    VerticalAlignment = VerticalAlignment.Center,
                };
        }
    }

    // The weather's sun in the ink (PaintWeatherSymbol over the menu bar): a disc and eight rays, `s` wide.
    private static Canvas SunGlyph(double s, Color ink)
    {
        var sun = new Canvas { Width = s, Height = s, VerticalAlignment = VerticalAlignment.Center, IsHitTestVisible = false };
        var brush = new SolidColorBrush(StatusGlyph.Fade(ink, 0.72));
        double c = s / 2, r = 0.2 * s;
        var disc = new Microsoft.UI.Xaml.Shapes.Ellipse { Width = 2 * r, Height = 2 * r, Fill = brush };
        Canvas.SetLeft(disc, c - r);
        Canvas.SetTop(disc, c - r);
        sun.Children.Add(disc);
        for (int i = 0; i < 8; i++)
        {
            double a = i * Math.PI / 4;
            sun.Children.Add(new Microsoft.UI.Xaml.Shapes.Line
            {
                X1 = c + Math.Cos(a) * 0.31 * s,
                Y1 = c + Math.Sin(a) * 0.31 * s,
                X2 = c + Math.Cos(a) * 0.43 * s,
                Y2 = c + Math.Sin(a) * 0.43 * s,
                Stroke = brush,
                StrokeThickness = Math.Max(1, 0.075 * s),
                StrokeStartLineCap = PenLineCap.Round,
                StrokeEndLineCap = PenLineCap.Round,
            });
        }
        return sun;
    }
}
