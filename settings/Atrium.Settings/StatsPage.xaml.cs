using System.Globalization;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using Windows.UI;

namespace Atrium.Settings;

/// <summary>Performance monitor (GlassStats) configuration controls.</summary>
public sealed partial class StatsPage : UserControl
{
    private Func<BarSettings>? _settings;
    private Func<bool>? _isLoading;
    private Action? _onChanged;

    public StatsPage()
    {
        InitializeComponent();
    }

    internal event RoutedEventHandler? AdminActionClicked;

    internal void Bind(Func<BarSettings> settings, Func<bool> isLoading, Action onChanged)
    {
        _settings = settings;
        _isLoading = isLoading;
        _onChanged = onChanged;
    }

    internal void Load(BarSettings s)
    {
        StatsOverlaySwitch.IsOn = s.StatsOverlay;
        (s.StatsPlacement == "menubar" ? PlacementMenuBar : PlacementFloating).IsChecked = true;
        StatsClickThroughSwitch.IsOn = s.StatsClickThrough;
        StatsShowVramSwitch.IsOn = s.StatsShowVram;
        StatsHotkeysSwitch.IsOn = s.StatsHotkeys;

        (s.StatsGlassMode switch
        {
            "liquid" => GlassLiquid,
            "frosted" => GlassFrosted,
            _ => GlassCrystal,
        }).IsChecked = true;

        (s.StatsTheme switch
        {
            "dark" => ThemeDark,
            "light" => ThemeLight,
            _ => ThemeAuto,
        }).IsChecked = true;

        (s.StatsScale switch
        {
            100 => Scale100,
            200 => Scale200,
            250 => Scale250,
            _ => Scale150,
        }).IsChecked = true;

        (s.StatsRefreshMs switch
        {
            500 => Refresh500,
            2000 => Refresh2000,
            _ => Refresh1000,
        }).IsChecked = true;

        UpdatePositionState(s);
        UpdatePlacementUi(s);
    }

    internal void UpdateAdminStatus(bool connected, bool elevated, bool canAct)
    {
        if (!connected)
        {
            StatsAdminStatusText.Text = Loc.T("Atrium is not running");
            StatsAdminActionButton.Content = Loc.T("Start as administrator");
            StatsAdminActionButton.Visibility = Visibility.Visible;
            StatsAdminActionButton.IsEnabled = canAct;
            return;
        }
        if (elevated)
        {
            StatsAdminStatusText.Text = Loc.T("FPS monitoring active (running as administrator)");
            StatsAdminActionButton.Visibility = Visibility.Collapsed;
            return;
        }
        StatsAdminStatusText.Text = Loc.T("Administrator privileges required to read foreground FPS");
        StatsAdminActionButton.Content = Loc.T("Restart as administrator");
        StatsAdminActionButton.Visibility = Visibility.Visible;
        StatsAdminActionButton.IsEnabled = canAct;
    }

    internal void UpdatePreview(BarSettings s, Brush backdrop)
    {
        if (ContinuousCorners.Original(StatsPreviewStage) is not ImageBrush)
            StatsPreviewStage.Background = backdrop;

        UpdatePlacementUi(s);
        bool inBar = s.StatsPlacement == "menubar";
        StatsPreviewPill.Visibility = inBar ? Visibility.Collapsed : Visibility.Visible;
        StatsPreviewMenuBar.Visibility = inBar ? Visibility.Visible : Visibility.Collapsed;

        PreviewGpuValue.Text = s.StatsShowVram ? "68% · 61°C · 142W · 6.0G" : "68% · 61°C · 142W";
        StatsPreviewPill.Opacity = s.StatsOverlay ? 1.0 : 0.45;

        if (inBar)
        {
            bool sysLight = !Tokens.Dark;
            string barStyle = s.MenuBarStyle == "system" ? (sysLight ? "light" : "dark") : s.MenuBarStyle;
            var barInk = barStyle == "light" ? Color.FromArgb(220, 0, 0, 0) : Color.FromArgb(240, 255, 255, 255);
            StatsPreviewMenuBar.Background = new SolidColorBrush(barStyle switch
            {
                "light" => Color.FromArgb(0xB8, 0xF0, 0xF0, 0xF0),
                "dark" => Color.FromArgb(0x99, 0x20, 0x1E, 0x1E),
                _ => Color.FromArgb(0x00, 0x00, 0x00, 0x00),
            });
            var barBrush = new SolidColorBrush(barInk);
            PreviewBarAtrium.Foreground = PreviewBarSettings.Foreground = PreviewBarFiles.Foreground =
                PreviewBarStatsText.Foreground = PreviewBarIme.Foreground = PreviewBarClock.Foreground = barBrush;
            PreviewBarStatsText.Text = s.StatsShowVram
                ? "FPS 144 · CPU 24% · GPU 68% 61°C 6.0G · MEM 42%"
                : "FPS 144 · CPU 24% · GPU 68% 61°C · MEM 42%";
            PreviewBarStatsText.Opacity = (s.StatsOverlay && s.MenuBar) ? 1.0 : 0.38;
            return;
        }

        bool sysLightPill = !Tokens.Dark;
        bool lightInk = s.StatsTheme switch
        {
            "dark" => true,
            "light" => false,
            _ => !sysLightPill,
        };

        var bg = s.StatsGlassMode switch
        {
            "liquid" => s.StatsTheme == "dark" ? Color.FromArgb(0x66, 0x0E, 0x11, 0x19)
                : s.StatsTheme == "light" ? Color.FromArgb(0x52, 0xF7, 0xFA, 0xFF)
                : Color.FromArgb(0x38, 0xFF, 0xFF, 0xFF),
            "frosted" => lightInk ? Color.FromArgb(0xBD, 0x17, 0x1A, 0x24) : Color.FromArgb(0xBD, 0xF5, 0xF7, 0xFC),
            _ => lightInk ? Color.FromArgb(0x75, 0x14, 0x17, 0x21) : Color.FromArgb(0x5C, 0xF5, 0xF8, 0xFF),
        };
        var border = lightInk ? Color.FromArgb(0x6B, 0xC2, 0xDC, 0xFF) : Color.FromArgb(0xAD, 0xFF, 0xFF, 0xFF);
        var primary = lightInk ? Color.FromArgb(0xF5, 0xFF, 0xFF, 0xFF) : Color.FromArgb(0xF0, 0x11, 0x13, 0x17);
        var muted = lightInk ? Color.FromArgb(0xB8, 0xFF, 0xFF, 0xFF) : Color.FromArgb(0xA3, 0x11, 0x13, 0x17);
        var div = lightInk ? Color.FromArgb(0x3D, 0xFF, 0xFF, 0xFF) : Color.FromArgb(0x29, 0x00, 0x00, 0x00);
        var accent = lightInk ? Color.FromArgb(0xFF, 0x38, 0xA8, 0xFF) : Color.FromArgb(0xFF, 0x00, 0x70, 0xF0);

        StatsPreviewPill.Background = new SolidColorBrush(bg);
        StatsPreviewPill.BorderBrush = new SolidColorBrush(border);

        var primaryBrush = new SolidColorBrush(primary);
        var mutedBrush = new SolidColorBrush(muted);
        var divBrush = new SolidColorBrush(div);
        PreviewFpsLabel.Foreground = PreviewCpuLabel.Foreground = PreviewGpuLabel.Foreground = PreviewMemLabel.Foreground = mutedBrush;
        PreviewFpsValue.Foreground = new SolidColorBrush(accent);
        PreviewCpuValue.Foreground = PreviewGpuValue.Foreground = PreviewMemValue.Foreground = primaryBrush;
        PreviewDiv1.Fill = PreviewDiv2.Fill = PreviewDiv3.Fill = divBrush;
    }

    private void UpdatePositionState(BarSettings s)
    {
        StatsPosText.Text = s.StatsCustomPos
            ? Loc.F("Custom ({0}, {1})", s.StatsPosX, s.StatsPosY)
            : Loc.T("Default (top-right)");
        StatsResetPosButton.IsEnabled = s.StatsCustomPos && s.StatsPlacement != "menubar";
    }

    private void UpdatePlacementUi(BarSettings s)
    {
        bool inBar = s.StatsPlacement == "menubar";
        double capOpacity = inBar ? 0.48 : 1.0;
        foreach (var el in (FrameworkElement[])[StatsClickThroughSwitch, StatsGlassCard, StatsThemeCard, StatsScaleCard, StatsPositionCard])
        {
            el.IsHitTestVisible = !inBar;
            el.Opacity = capOpacity;
        }
        StatsClickThroughSwitch.IsEnabled = !inBar;
        foreach (var c in (Control[])[GlassLiquid, GlassCrystal, GlassFrosted, ThemeAuto, ThemeDark, ThemeLight, Scale100, Scale150, Scale200, Scale250])
            c.IsEnabled = !inBar;
        StatsResetPosButton.IsEnabled = s.StatsCustomPos && !inBar;
        StatsPlacementNote.Text = !inBar
            ? Loc.T("Displays a standalone Liquid Glass capsule anywhere on screen.")
            : s.MenuBar
                ? Loc.T("Shown in Atrium's top menu bar. Left-click opens settings; right-click opens quick actions.")
                : Loc.T("Top menu bar is currently off. Turn on Menu bar to show live metrics there.");
    }

    private void Apply(Action<BarSettings> update)
    {
        if (_isLoading?.Invoke() != false || _settings == null) return;
        update(_settings());
        _onChanged?.Invoke();
    }

    private void OnOverlayToggled(object sender, RoutedEventArgs e) => Apply(s => s.StatsOverlay = StatsOverlaySwitch.IsOn);

    private void OnPlacementChecked(object sender, RoutedEventArgs e)
    {
        if (sender is RadioButton { Tag: string tag })
        {
            Apply(s =>
            {
                s.StatsPlacement = BarSettings.NormalizeStatsPlacement(tag);
                if (s.StatsPlacement == "menubar" && !s.MenuBar)
                    s.MenuBar = true;
                UpdatePlacementUi(s);
            });
        }
    }

    private void OnClickThroughToggled(object sender, RoutedEventArgs e) => Apply(s => s.StatsClickThrough = StatsClickThroughSwitch.IsOn);
    private void OnShowVramToggled(object sender, RoutedEventArgs e) => Apply(s => s.StatsShowVram = StatsShowVramSwitch.IsOn);
    private void OnHotkeysToggled(object sender, RoutedEventArgs e) => Apply(s => s.StatsHotkeys = StatsHotkeysSwitch.IsOn);

    private void OnGlassModeChecked(object sender, RoutedEventArgs e)
    {
        if (sender is RadioButton { Tag: string tag })
            Apply(s => s.StatsGlassMode = BarSettings.NormalizeStatsGlassMode(tag));
    }

    private void OnThemeChecked(object sender, RoutedEventArgs e)
    {
        if (sender is RadioButton { Tag: string tag })
            Apply(s => s.StatsTheme = BarSettings.NormalizeStatsTheme(tag));
    }

    private void OnScaleChecked(object sender, RoutedEventArgs e)
    {
        if (sender is RadioButton { Tag: string tag } && int.TryParse(tag, CultureInfo.InvariantCulture, out int pct))
            Apply(s => s.StatsScale = BarSettings.NormalizeStatsScale(pct));
    }

    private void OnRefreshChecked(object sender, RoutedEventArgs e)
    {
        if (sender is RadioButton { Tag: string tag } && int.TryParse(tag, CultureInfo.InvariantCulture, out int ms))
            Apply(s => s.StatsRefreshMs = BarSettings.NormalizeStatsRefreshMs(ms));
    }

    private void OnResetPositionClicked(object sender, RoutedEventArgs e)
    {
        if (_isLoading?.Invoke() != false || _settings == null) return;
        var s = _settings();
        s.StatsCustomPos = false;
        s.StatsPosX = 0;
        s.StatsPosY = 0;
        UpdatePositionState(s);
        _onChanged?.Invoke();
    }

    private void OnAdminActionClicked(object sender, RoutedEventArgs e) => AdminActionClicked?.Invoke(sender, e);
}
