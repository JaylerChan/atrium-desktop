using System.Runtime.InteropServices;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Input;
using Windows.System;

namespace Atrium.Settings;

/// <summary>Stage Manager &amp; Process Freeze inspector options and gesture reference.</summary>
public sealed partial class StageInspector : UserControl
{
    private Func<BarSettings>? _settings;
    private Func<bool>? _isLoading;
    private Action<bool>? _onChanged;
    private bool _recordingHotkey;

    public StageInspector()
    {
        InitializeComponent();
    }

    internal void Bind(Func<BarSettings> settings, Func<bool> isLoading, Action<bool> onChanged)
    {
        _settings = settings;
        _isLoading = isLoading;
        _onChanged = onChanged;
    }

    internal void Load(BarSettings s)
    {
        StageSwitch.IsOn = s.StageManager;
        (s.StageManualShelve ? StageManualMode : StageClassicMode).IsChecked = true;
        UpdateShelveModeUi(s.StageManualShelve);
        StageEdgeShelveSwitch.IsOn = s.StageEdgeShelve;
        StageGenieEffectSwitch.IsOn = s.StageGenieEffect;
        (s.StageOnRight ? StageRight : StageLeft).IsChecked = true;
        StageOuterEdgeSwitch.IsOn = s.StageOuterEdge;
        (s.StageAutoHide ? StageAutoHide : StageAlways).IsChecked = true;
        StageMinimizeSwitch.IsOn = s.StageMinimize;
        StageDragMergeSwitch.IsOn = s.StageDragMerge;
        StageCloseButtonSwitch.IsOn = s.StageCloseButton;
        StageScrollWrapSwitch.IsOn = s.StageScrollWrap;
        StageNotFullscreenSwitch.IsOn = s.StageNotFullscreen;
        StageAvoidSwitch.IsOn = s.StageAvoid;

        FreezeIntervalSlider.Value = Math.Clamp(s.StageFreezeBreathIntervalSec, 5, 300);
        FreezeWakeSlider.Value = Math.Clamp(s.StageFreezeBreathWakeMs, 50, 2000);
        FreezeIntervalValue.Text = Loc.F("{0} s", s.StageFreezeBreathIntervalSec);
        FreezeWakeValue.Text = Loc.F("{0} ms", s.StageFreezeBreathWakeMs);
        StageFreezeTrimSwitch.IsOn = s.StageFreezeTrimMemory;
        UpdateFreezeHotkeyUi(s);
    }

    private void UpdateShelveModeUi(bool manual)
    {
        if (StageShelveModeNote == null) return;
        StageShelveModeNote.Text = Loc.T(manual
            ? "Open windows stay on the desktop until you drag them to the side strip or click the desktop."
            : "Switching foreground apps automatically shelves other open apps back to the side strip.");
    }

    private void UpdateFreezeHotkeyUi(BarSettings s)
    {
        FreezeHotkeyBtn.Content = _recordingHotkey
            ? Loc.T("Press shortcut...")
            : (string.IsNullOrWhiteSpace(s.StageFreezeHotkey) ? Loc.T("None") : s.StageFreezeHotkey);
        FreezeHotkeyHint.Text = _recordingHotkey
            ? Loc.T("Press any modifier + key, or Esc to cancel")
            : Loc.T("Directly freeze or thaw the foreground application window.");
    }

    private void Apply(Action<BarSettings> update, bool refreshPreview = false)
    {
        if (_isLoading?.Invoke() != false || _settings == null) return;
        update(_settings());
        _onChanged?.Invoke(refreshPreview);
    }

    private void OnStageToggled(object sender, RoutedEventArgs e) =>
        Apply(s => s.StageManager = StageSwitch.IsOn, refreshPreview: true);

    private void OnStageShelveModeChecked(object sender, RoutedEventArgs e)
    {
        if (sender is not RadioButton { Tag: string tag }) return;
        bool manual = tag == "manual";
        UpdateShelveModeUi(manual);
        Apply(s => s.StageManualShelve = manual, refreshPreview: true);
    }

    private void OnStageEdgeShelveToggled(object sender, RoutedEventArgs e) =>
        Apply(s => s.StageEdgeShelve = StageEdgeShelveSwitch.IsOn);

    private void OnStageGenieEffectToggled(object sender, RoutedEventArgs e) =>
        Apply(s => s.StageGenieEffect = StageGenieEffectSwitch.IsOn);

    private void OnStageSideChecked(object sender, RoutedEventArgs e)
    {
        if (sender is not RadioButton { Tag: string tag }) return;
        Apply(s => s.StageOnRight = tag == "right", refreshPreview: true);
    }

    private void OnStageOuterEdgeToggled(object sender, RoutedEventArgs e) =>
        Apply(s => s.StageOuterEdge = StageOuterEdgeSwitch.IsOn);

    private void OnStageModeChecked(object sender, RoutedEventArgs e)
    {
        if (sender is not RadioButton { Tag: string tag }) return;
        Apply(s => s.StageAutoHide = tag == "hover", refreshPreview: true);
    }

    private void OnStageMinimizeToggled(object sender, RoutedEventArgs e) =>
        Apply(s => s.StageMinimize = StageMinimizeSwitch.IsOn);

    private void OnStageDragMergeToggled(object sender, RoutedEventArgs e) =>
        Apply(s => s.StageDragMerge = StageDragMergeSwitch.IsOn);

    private void OnStageAvoidToggled(object sender, RoutedEventArgs e) =>
        Apply(s => s.StageAvoid = StageAvoidSwitch.IsOn);

    private void OnStageCloseButtonToggled(object sender, RoutedEventArgs e) =>
        Apply(s => s.StageCloseButton = StageCloseButtonSwitch.IsOn);

    private void OnStageScrollWrapToggled(object sender, RoutedEventArgs e) =>
        Apply(s => s.StageScrollWrap = StageScrollWrapSwitch.IsOn);

    private void OnStageNotFullscreenToggled(object sender, RoutedEventArgs e) =>
        Apply(s => s.StageNotFullscreen = StageNotFullscreenSwitch.IsOn);

    private void OnFreezeSliderChanged(object sender, Microsoft.UI.Xaml.Controls.Primitives.RangeBaseValueChangedEventArgs e)
    {
        if (FreezeIntervalSlider == null || FreezeWakeSlider == null || FreezeIntervalValue == null || FreezeWakeValue == null) return;
        int sec = (int)Math.Round(FreezeIntervalSlider.Value, MidpointRounding.AwayFromZero);
        int ms = (int)Math.Round(FreezeWakeSlider.Value, MidpointRounding.AwayFromZero);
        FreezeIntervalValue.Text = Loc.F("{0} s", sec);
        FreezeWakeValue.Text = Loc.F("{0} ms", ms);
        Apply(s =>
        {
            s.StageFreezeBreathIntervalSec = sec;
            s.StageFreezeBreathWakeMs = ms;
        });
    }

    private void OnStageFreezeTrimToggled(object sender, RoutedEventArgs e) =>
        Apply(s => s.StageFreezeTrimMemory = StageFreezeTrimSwitch.IsOn);

    [DllImport("user32.dll")]
    private static extern short GetKeyState(int nVirtKey);

    private static bool IsDown(int vk) => (GetKeyState(vk) & 0x8000) != 0;

    private static string KeyToken(VirtualKey key) => key switch
    {
        >= VirtualKey.A and <= VirtualKey.Z => key.ToString(),
        >= VirtualKey.Number0 and <= VirtualKey.Number9 => (key - VirtualKey.Number0).ToString(),
        >= VirtualKey.F1 and <= VirtualKey.F24 => key.ToString(),
        VirtualKey.Space => "Space",
        VirtualKey.Tab => "Tab",
        VirtualKey.Enter => "Enter",
        VirtualKey.Back => "Backspace",
        VirtualKey.Delete => "Delete",
        VirtualKey.Insert => "Insert",
        VirtualKey.Home => "Home",
        VirtualKey.End => "End",
        VirtualKey.PageUp => "PageUp",
        VirtualKey.PageDown => "PageDown",
        VirtualKey.Left => "Left",
        VirtualKey.Right => "Right",
        VirtualKey.Up => "Up",
        VirtualKey.Down => "Down",
        (VirtualKey)189 => "-",
        (VirtualKey)187 => "=",
        (VirtualKey)219 => "[",
        (VirtualKey)221 => "]",
        (VirtualKey)220 => "\\",
        (VirtualKey)186 => ";",
        (VirtualKey)222 => "'",
        (VirtualKey)188 => ",",
        (VirtualKey)190 => ".",
        (VirtualKey)191 => "/",
        (VirtualKey)192 => "`",
        _ => "",
    };

    private void OnRecordFreezeHotkeyClicked(object sender, RoutedEventArgs e)
    {
        if (_settings == null) return;
        _recordingHotkey = !_recordingHotkey;
        UpdateFreezeHotkeyUi(_settings());
        FreezeHotkeyBtn.Focus(FocusState.Programmatic);
    }

    private void OnResetFreezeHotkeyClicked(object sender, RoutedEventArgs e)
    {
        _recordingHotkey = false;
        Apply(s => s.StageFreezeHotkey = "Ctrl+Alt+F");
        if (_settings != null) UpdateFreezeHotkeyUi(_settings());
    }

    private void OnFreezeHotkeyPreviewKeyDown(object sender, KeyRoutedEventArgs e)
    {
        if (!_recordingHotkey || _settings == null) return;
        if (e.Key == VirtualKey.Escape)
        {
            e.Handled = true;
            _recordingHotkey = false;
            UpdateFreezeHotkeyUi(_settings());
            return;
        }
        if (e.Key is VirtualKey.Control or VirtualKey.LeftControl or VirtualKey.RightControl
            or VirtualKey.Menu or VirtualKey.LeftMenu or VirtualKey.RightMenu
            or VirtualKey.Shift or VirtualKey.LeftShift or VirtualKey.RightShift
            or VirtualKey.LeftWindows or VirtualKey.RightWindows)
        {
            e.Handled = true;
            return;
        }
        string token = KeyToken(e.Key);
        if (string.IsNullOrEmpty(token)) return;
        e.Handled = true;
        bool ctrl = IsDown(0x11);
        bool alt = IsDown(0x12);
        bool shift = IsDown(0x10);
        bool win = IsDown(0x5B) || IsDown(0x5C);
        bool isFn = e.Key is >= VirtualKey.F1 and <= VirtualKey.F24;
        if (!ctrl && !alt && !shift && !win && !isFn) return;
        List<string> parts = [];
        if (ctrl) parts.Add("Ctrl");
        if (alt) parts.Add("Alt");
        if (shift) parts.Add("Shift");
        if (win) parts.Add("Win");
        parts.Add(token);
        string hotkey = string.Join("+", parts);
        _recordingHotkey = false;
        Apply(s => s.StageFreezeHotkey = hotkey);
        UpdateFreezeHotkeyUi(_settings());
    }
}
