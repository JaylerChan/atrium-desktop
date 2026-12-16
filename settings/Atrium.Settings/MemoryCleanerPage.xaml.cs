using System.Text.Json.Nodes;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Controls.Primitives;

namespace Atrium.Settings;

/// <summary>Native Memory Cleaner (MemCleanLite port) settings and live status page.</summary>
public sealed partial class MemoryCleanerPage : UserControl
{
    private Func<BarSettings>? _settings;
    private Func<bool>? _isLoading;
    private Action? _onChanged;
    private CoreClient? _core;
    private bool _suppressUiEvents;

    public MemoryCleanerPage()
    {
        InitializeComponent();
        _suppressUiEvents = true;
        try
        {
            ThresholdSlider.Minimum = 50;
            ThresholdSlider.Maximum = 95;
            ThresholdSlider.StepFrequency = 5;

            IntervalSlider.Minimum = 0;
            IntervalSlider.Maximum = 120;
            IntervalSlider.StepFrequency = 5;

            CooldownSlider.Minimum = 30;
            CooldownSlider.Maximum = 600;
            CooldownSlider.StepFrequency = 30;
        }
        finally
        {
            _suppressUiEvents = false;
        }
    }

    internal void Bind(Func<BarSettings> settings, Func<bool> isLoading, Action onChanged, CoreClient core)
    {
        _settings = settings;
        _isLoading = isLoading;
        _onChanged = onChanged;
        _core = core;
    }

    internal void Load(BarSettings s)
    {
        _suppressUiEvents = true;
        try
        {
            MemCleanEnabledSwitch.IsOn = s.MemCleanEnabled;
            AutoCleanSwitch.IsOn = s.MemCleanAutoEnabled;
            PauseInGameSwitch.IsOn = s.MemCleanPauseInGame;
            CleanOnGameExitSwitch.IsOn = s.MemCleanOnGameExit;
            ShowNoticeSwitch.IsOn = s.MemCleanShowNotification;

            ThresholdSlider.Value = s.MemCleanThresholdPercent;
            IntervalSlider.Value = s.MemCleanIntervalMinutes;
            CooldownSlider.Value = s.MemCleanCooldownSeconds;
            UpdateSliderValueLabels(s);

            SelectHotkeyTag(s.MemCleanHotkey);
            ProtectedProcessesBox.Text = s.MemCleanProtectedProcesses;
            ExtraGamesBox.Text = s.MemCleanExtraGameProcesses;

            UpdateEnabledVisualState(s.MemCleanEnabled);
        }
        finally
        {
            _suppressUiEvents = false;
        }
    }

    internal async void RefreshStatusFromCore()
    {
        if (_core == null)
        {
            return;
        }

        try
        {
            var node = await _core.GetMemCleanStatusAsync();
            if (node is not JsonObject obj || obj["op"]?.GetValue<string>() != "ok")
            {
                UsageHeadlineText.Text = "--%";
                UsageDetailText.Text = Loc.T("Atrium core is offline or memory cleaner unavailable");
                AdminStatusText.Text = "";
                return;
            }

            int load = (int)Math.Round(obj["loadPercent"]?.GetValue<double>() ?? 0);
            string used = obj["usedText"]?.GetValue<string>() ?? "";
            string total = obj["totalText"]?.GetValue<string>() ?? "";
            string avail = obj["availText"]?.GetValue<string>() ?? "";
            string cache = obj["cacheText"]?.GetValue<string>() ?? "";
            bool isAdmin = obj["isAdmin"]?.GetValue<bool>() ?? false;
            bool gameActive = obj["gameActive"]?.GetValue<bool>() ?? false;
            string summary = obj["lastSummary"]?.GetValue<string>() ?? "";

            UsageHeadlineText.Text = $"{load}% · {used} / {total}";
            UsageDetailText.Text = Loc.F("Available {0} · Standby / Cache {1}", avail, cache);

            string adminLabel = isAdmin
                ? Loc.T("Administrator privilege active (NT kernel standby flush enabled)")
                : Loc.T("Standard mode (process trim active; run as admin for full NT standby flush)");
            AdminStatusText.Text = gameActive ? $"{adminLabel} · {Loc.T("Game / fullscreen detected")}" : adminLabel;

            if (!string.IsNullOrWhiteSpace(summary))
            {
                LastResultText.Text = Loc.F("Last cleanup: {0}", summary);
                LastResultText.Visibility = Visibility.Visible;
            }
            else
            {
                LastResultText.Visibility = Visibility.Collapsed;
            }
        }
        catch
        {
            UsageHeadlineText.Text = "--%";
            UsageDetailText.Text = Loc.T("Failed to read memory status from Atrium core");
        }
    }

    private void UpdateSliderValueLabels(BarSettings s)
    {
        ThresholdValueText.Text = $"{s.MemCleanThresholdPercent}%";
        IntervalValueText.Text = s.MemCleanIntervalMinutes == 0
            ? Loc.T("Threshold only")
            : Loc.F("{0} min", s.MemCleanIntervalMinutes);
        CooldownValueText.Text = Loc.F("{0} s", s.MemCleanCooldownSeconds);
    }

    private void UpdateEnabledVisualState(bool enabled)
    {
        ModulesContainer.Opacity = enabled ? 1.0 : 0.48;
        ModulesContainer.IsHitTestVisible = enabled;
        OpenGlassPanelBtn.IsEnabled = enabled;
    }

    private void SelectHotkeyTag(string hotkey)
    {
        string target = string.IsNullOrWhiteSpace(hotkey) ? "" : hotkey.Trim();
        for (int i = 0; i < HotkeyCombo.Items.Count; i++)
        {
            if (HotkeyCombo.Items[i] is ComboBoxItem item &&
                string.Equals(item.Tag as string ?? "", target, StringComparison.OrdinalIgnoreCase))
            {
                HotkeyCombo.SelectedIndex = i;
                return;
            }
        }

        // Preserve a custom hotkey written directly into settings.json.
        var customItem = new ComboBoxItem { Tag = target, Content = target };
        HotkeyCombo.Items.Add(customItem);
        HotkeyCombo.SelectedItem = customItem;
    }

    private bool CanCommit() => !_suppressUiEvents && _settings != null && _isLoading != null && !_isLoading();

    private void Commit(Action<BarSettings> mutate)
    {
        if (!CanCommit() || _settings == null)
        {
            return;
        }
        var s = _settings();
        mutate(s);
        UpdateSliderValueLabels(s);
        UpdateEnabledVisualState(s.MemCleanEnabled);
        _onChanged?.Invoke();
    }

    private void OnSwitchToggled(object sender, RoutedEventArgs e)
    {
        Commit(s =>
        {
            s.MemCleanEnabled = MemCleanEnabledSwitch.IsOn;
            s.MemCleanAutoEnabled = AutoCleanSwitch.IsOn;
            s.MemCleanPauseInGame = PauseInGameSwitch.IsOn;
            s.MemCleanOnGameExit = CleanOnGameExitSwitch.IsOn;
            s.MemCleanShowNotification = ShowNoticeSwitch.IsOn;
        });
    }

    private void OnSliderChanged(object sender, RangeBaseValueChangedEventArgs e)
    {
        Commit(s =>
        {
            s.MemCleanThresholdPercent = (int)Math.Round(ThresholdSlider.Value);
            s.MemCleanIntervalMinutes = (int)Math.Round(IntervalSlider.Value);
            s.MemCleanCooldownSeconds = (int)Math.Round(CooldownSlider.Value);
        });
    }

    private void OnHotkeyChanged(object sender, SelectionChangedEventArgs e)
    {
        if (!CanCommit() || HotkeyCombo.SelectedItem is not ComboBoxItem item)
        {
            return;
        }
        string hk = item.Tag as string ?? "";
        Commit(s => s.MemCleanHotkey = hk);
    }

    private void OnTextCommitted(object sender, RoutedEventArgs e)
    {
        Commit(s =>
        {
            s.MemCleanProtectedProcesses = ProtectedProcessesBox.Text.Trim();
            s.MemCleanExtraGameProcesses = ExtraGamesBox.Text.Trim();
        });
    }

    private async void OnOpenGlassPanelClicked(object sender, RoutedEventArgs e)
    {
        if (_core == null)
        {
            return;
        }
        await _core.OpenMemCleanPanelAsync();
    }

    private async void OnSmartCleanClicked(object sender, RoutedEventArgs e)
    {
        await TriggerCleanFromUiAsync(deep: false);
    }

    private async void OnDeepCleanClicked(object sender, RoutedEventArgs e)
    {
        await TriggerCleanFromUiAsync(deep: true);
    }

    private void OnRefreshStatusClicked(object sender, RoutedEventArgs e)
    {
        RefreshStatusFromCore();
    }

    private async Task TriggerCleanFromUiAsync(bool deep)
    {
        if (_core == null)
        {
            return;
        }
        SmartCleanBtn.IsEnabled = false;
        DeepCleanBtn.IsEnabled = false;
        try
        {
            await _core.RunMemCleanAsync(deep);
            await Task.Delay(700);
            RefreshStatusFromCore();
        }
        finally
        {
            SmartCleanBtn.IsEnabled = true;
            DeepCleanBtn.IsEnabled = true;
        }
    }
}
