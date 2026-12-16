using System.Runtime.InteropServices;
using System.Text.Json.Nodes;
using Microsoft.UI;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Input;
using Microsoft.UI.Xaml.Markup;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Media.Imaging;
using Microsoft.UI.Xaml.Shapes;
using Windows.Foundation;
using Windows.System;

namespace Atrium.Settings;

/// <summary>Window enhancement (convenient_window_free features) settings and workbench page.</summary>
public sealed partial class WindowEnhancePage : UserControl
{
    private static readonly (string Id, string Label)[] ActionCatalog =
    [
        ("none", "None"),
        ("window_close", "Close window"),
        ("window_min", "Minimize window"),
        ("window_max_toggle", "Maximize / Restore"),
        ("window_pin_toggle", "Pin always on top"),
        ("window_edge_hide", "Edge hide window"),
        ("window_restore_all", "Restore all edge windows"),
        ("window_snap_left", "Snap left half"),
        ("window_snap_right", "Snap right half"),
        ("window_center", "Center window"),
        ("window_next_monitor", "Move to next display"),
        ("window_transparency_up", "Increase opacity"),
        ("window_transparency_down", "Decrease opacity"),
        ("desktop_show", "Show desktop"),
        ("task_view", "Task view"),
        ("desktop_prev", "Previous virtual desktop"),
        ("desktop_next", "Next virtual desktop"),
        ("media_play_pause", "Play / Pause media"),
        ("media_next", "Next track"),
        ("media_prev", "Previous track"),
        ("volume_up", "Volume up"),
        ("volume_down", "Volume down"),
        ("volume_mute", "Mute / Unmute"),
        ("screenshot_annotate", "Screenshot capture"),
        ("screenshot_pin", "Quick pin screenshot"),
        ("screenshot_ocr", "Quick OCR capture"),
        ("screenshot_translate", "Quick translate screenshot"),
        ("island_toggle", "Toggle Dynamic Island"),
        ("clipboard_open", "Clipboard history"),
        ("translate_open", "Quick translate"),
        ("layout_save", "Save window layout"),
        ("layout_restore_last", "Restore last layout"),
        ("alt_tab", "Switch previous window"),
        ("browser_back", "Back"),
        ("browser_forward", "Forward"),
        ("run_command", "Run command"),
        ("send_keys", "Send shortcut"),
    ];

    private static readonly string[] ZoneNames =
    [
        "Top left",
        "Top edge",
        "Top right",
        "Right edge",
        "Bottom right",
        "Bottom edge",
        "Bottom left",
        "Left edge",
    ];

    private static readonly (string Key, string Label)[] TriggerKeyPresets =
    [
        ("", "None (hover dwell)"),
        ("Shift", "Shift"),
        ("Ctrl", "Ctrl"),
        ("Alt", "Alt"),
        ("Win", "Win"),
        ("Ctrl+Shift", "Ctrl+Shift"),
        ("Ctrl+Alt", "Ctrl+Alt"),
        ("Shift+Alt", "Shift+Alt"),
    ];

    private static bool IsKeptZone(int idx) => idx is >= 0 and <= 7 and not (0 or 2);

    private static string WindowEnhanceConfigPath => System.IO.Path.Combine(CoreClient.DataDirectory, "window_enhance.json");

    private static bool IsValidConfigObject(JsonNode? node) => node is JsonObject obj && obj["monitors"] is JsonArray;

    private static JsonObject CreateEmptyZone() => new()
    {
        ["hoverAction"] = "none",
        ["clickAction"] = "none",
        ["wheelUpAction"] = "none",
        ["wheelDownAction"] = "none",
        ["rules"] = new JsonArray(),
    };

    private static JsonObject CreateMonitorConfig(string deviceName, JsonArray? templateZones = null)
    {
        var zones = new JsonArray();
        if (templateZones is { Count: 8 })
        {
            foreach (var z in templateZones)
                zones.Add(z is JsonObject zo ? zo.DeepClone() : CreateEmptyZone());
        }
        else
        {
            for (int i = 0; i < 8; i++)
                zones.Add(CreateEmptyZone());
            if (zones[4] is JsonObject br)
            {
                br["rules"] = new JsonArray
                {
                    new JsonObject
                    {
                        ["triggerKey"] = "Shift",
                        ["action"] = "desktop_show",
                        ["arg"] = "",
                    },
                };
            }
            if (zones[6] is JsonObject bl)
                bl["clickAction"] = "clipboard_open";
        }
        return new JsonObject
        {
            ["deviceName"] = string.IsNullOrEmpty(deviceName) ? "default" : deviceName,
            ["zones"] = zones,
        };
    }

    private static void EnsureMonitorsAndZones(JsonObject cfg)
    {
        if (cfg["monitors"] is not JsonArray mons)
        {
            mons = [];
            cfg["monitors"] = mons;
        }
        if (mons.Count == 0)
            mons.Add(CreateMonitorConfig("default"));

        JsonArray? defaultZones = null;
        foreach (var node in mons)
        {
            if (node is not JsonObject mo) continue;
            if (mo["zones"] is not JsonArray zones)
            {
                zones = [];
                mo["zones"] = zones;
            }
            while (zones.Count < 8)
                zones.Add(CreateEmptyZone());
            for (int i = 0; i < zones.Count; i++)
            {
                if (zones[i] is not JsonObject)
                    zones[i] = CreateEmptyZone();
            }
            if (defaultZones == null &&
                string.Equals(mo["deviceName"]?.GetValue<string>(), "default", StringComparison.Ordinal) &&
                zones.Count >= 8)
            {
                defaultZones = zones;
            }
        }

        foreach (var d in DesktopDisplay.Read())
        {
            if (string.IsNullOrEmpty(d.Id)) continue;
            bool exists = false;
            foreach (var node in mons)
            {
                if (node is JsonObject mo &&
                    string.Equals(mo["deviceName"]?.GetValue<string>(), d.Id, StringComparison.Ordinal))
                {
                    exists = true;
                    break;
                }
            }
            if (!exists)
                mons.Add(CreateMonitorConfig(d.Id, defaultZones));
        }

        ClearDisabledHotZones(cfg);
    }

    private static JsonObject LoadLocalConfigFallback()
    {
        JsonObject? cfg = null;
        try
        {
            string path = WindowEnhanceConfigPath;
            if (File.Exists(path) && JsonNode.Parse(File.ReadAllText(path)) is JsonObject parsed)
                cfg = parsed;
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or System.Text.Json.JsonException)
        {
            App.LogCrash(ex);
        }
        cfg ??= new JsonObject
        {
            ["version"] = 1,
            ["monitors"] = new JsonArray(),
            ["gestures"] = new JsonArray(),
            ["layouts"] = new JsonArray(),
        };
        EnsureMonitorsAndZones(cfg);
        return cfg;
    }

    private static void TryWriteLocalConfig(JsonObject cfg)
    {
        try
        {
            File.WriteAllText(WindowEnhanceConfigPath, cfg.ToJsonString());
        }
        catch (Exception ex)
        {
            App.LogCrash(ex);
        }
    }

    private static void ClearDisabledHotZones(JsonObject? config)
    {
        if (config?["monitors"] is not JsonArray mons) return;
        foreach (var monNode in mons)
        {
            if (monNode is not JsonObject mo || mo["zones"] is not JsonArray zones) continue;
            for (int i = 0; i < zones.Count; i++)
            {
                if (IsKeptZone(i) || zones[i] is not JsonObject zo) continue;
                zo["hoverAction"] = "none";
                zo["hoverArg"] = "";
                zo["clickAction"] = "none";
                zo["clickArg"] = "";
                zo["wheelUpAction"] = "none";
                zo["wheelUpArg"] = "";
                zo["wheelDownAction"] = "none";
                zo["wheelDownArg"] = "";
                zo["rules"] = new JsonArray();
            }
        }
    }

    private Func<BarSettings>? _settings;
    private Func<bool>? _isLoading;
    private Action? _onChanged;
    private CoreClient? _core;

    private JsonObject? _config;
    private int _selectedMonitorIndex;
    private bool _monitorSelectionInitialized;
    private int _selectedZoneIndex = 6;
    private int _refreshSeq;
    private bool _suppressUiEvents;

    private string? _recordingTag;
    private string _newLayoutHotkey = "";
    private int _recordingRuleIndex = -1;
    private bool _recPeakCtrl;
    private bool _recPeakAlt;
    private bool _recPeakShift;
    private bool _recPeakWin;

    private readonly List<Point> _drawnPoints = [];
    private Polyline? _drawnPolyline;
    private bool _drawingGesture;
    private string? _editingGestureId;

    public WindowEnhancePage()
    {
        InitializeComponent();
        _suppressUiEvents = true;
        try
        {
            EdgeSpeedSlider.Maximum = 600;
            EdgeSpeedSlider.Minimum = 60;
            EdgeSpeedSlider.StepFrequency = 20;
            HotDelaySlider.Maximum = 1000;
            HotDelaySlider.Minimum = 0;
            HotDelaySlider.StepFrequency = 50;
            HotSizeSlider.Maximum = 48;
            HotSizeSlider.Minimum = 8;
            HotSizeSlider.StepFrequency = 2;
        }
        finally
        {
            _suppressUiEvents = false;
        }
        PopulateActionCombos();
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
            MasterSwitch.IsOn = s.CwEnabled;
            EdgeHideSwitch.IsOn = s.CwEdgeHideEnabled;
            EdgeLeftSwitch.IsOn = s.CwEdgeHideLeft;
            EdgeRightSwitch.IsOn = s.CwEdgeHideRight;
            EdgeTopSwitch.IsOn = s.CwEdgeHideTop;
            EdgeBottomSwitch.IsOn = s.CwEdgeHideBottom;
            EdgeHintSwitch.IsOn = s.CwEdgeHideShowHint;
            EdgeSpeedSlider.Value = s.CwEdgeHideSpeedMs;
            EdgeSpeedValueText.Text = $"{s.CwEdgeHideSpeedMs} ms";
            EdgeExclusionsBox.Text = s.CwEdgeHideExclusions;

            HotCornersSwitch.IsOn = s.CwHotCornersEnabled;
            HotCornersHintSwitch.IsOn = s.CwHotCornersShowHint;
            HotDelaySlider.Value = s.CwHotCornersDelayMs;
            HotDelayValueText.Text = $"{s.CwHotCornersDelayMs} ms";
            HotSizeSlider.Value = s.CwHotCornersSizePx;
            HotSizeValueText.Text = $"{s.CwHotCornersSizePx} px";

            GesturesSwitch.IsOn = s.CwGesturesEnabled;
            GesturesTrailSwitch.IsOn = s.CwGesturesShowTrail;
            GesturesExclusionsBox.Text = s.CwGesturesExclusions;
            SelectTag(GestureButtonCombo, s.CwGesturesButton);

            LayoutsSwitch.IsOn = s.CwLayoutsEnabled;

            AltDragSwitch.IsOn = s.CwAltDragEnabled;
            SelectTag(AltDragModCombo, s.CwAltDragModifier);
            AltDragExclusionsBox.Text = s.CwAltDragExclusions;

            PinTopSwitch.IsOn = s.CwPinTopEnabled;
            PinBadgeSwitch.IsOn = s.CwPinTopShowBadge;
            PinWheelOpacitySwitch.IsOn = s.CwPinWheelOpacity;
            QuickOcrAutoTransSwitch.IsOn = s.CwQuickOcrAutoTranslate;

            ModulesContainer.Opacity = s.CwEnabled ? 1.0 : 0.48;
            ModulesContainer.IsHitTestVisible = s.CwEnabled;

            RefreshHotkeyTexts(s);
            UpdateHotkeyConflicts(s);
        }
        finally
        {
            _suppressUiEvents = false;
        }
    }

    internal async void RefreshFromCore()
    {
        int seq = ++_refreshSeq;
        if (_config == null)
        {
            _config = LoadLocalConfigFallback();
            RebuildConfigViews();
        }
        if (_core == null || !_core.Connected)
        {
            EnsureMonitorsAndZones(_config);
            RebuildConfigViews();
            return;
        }
        var node = await _core.GetWindowEnhanceConfigAsync();
        if (seq != _refreshSeq) return;
        if (IsValidConfigObject(node) && node is JsonObject obj)
        {
            EnsureMonitorsAndZones(obj);
            _config = obj;
            RebuildConfigViews();
            return;
        }
        _config ??= LoadLocalConfigFallback();
        EnsureMonitorsAndZones(_config);
        RebuildConfigViews();
    }

    private void PopulateActionCombos()
    {
        var combos = new[] { ZoneClickCombo, ZoneWheelUpCombo, ZoneWheelDownCombo, GestureActionCombo };
        foreach (var box in combos)
        {
            box.Items.Clear();
            foreach ((string id, string label) in ActionCatalog)
                box.Items.Add(new ComboBoxItem { Tag = id, Content = Loc.T(label) });
            if (box.Items.Count > 0) box.SelectedIndex = 0;
        }
    }

    private static void SelectTag(ComboBox box, string tag)
    {
        for (int i = 0; i < box.Items.Count; i++)
        {
            if (box.Items[i] is ComboBoxItem item && string.Equals(item.Tag as string, tag, StringComparison.Ordinal))
            {
                box.SelectedIndex = i;
                return;
            }
        }
        if (box.Items.Count > 0) box.SelectedIndex = 0;
    }

    private static string SelectedTag(ComboBox box, string fallback) =>
        box.SelectedItem is ComboBoxItem item && item.Tag is string s ? s : fallback;

    private static string ActionDisplayName(string? id)
    {
        if (string.IsNullOrEmpty(id)) return Loc.T("None");
        foreach ((string itemId, string label) in ActionCatalog)
        {
            if (itemId == id) return Loc.T(label);
        }
        return id;
    }

    private void RefreshHotkeyTexts(BarSettings s)
    {
        EdgeHideHkBtn.Content = FormatHotkeyButtonText("edgeHide", s.CwEdgeHideHotkey);
        EdgeRestoreAllHkBtn.Content = FormatHotkeyButtonText("edgeRestoreAll", s.CwEdgeHideRestoreAllHotkey);
        HotToggleHkBtn.Content = FormatHotkeyButtonText("hotToggle", s.CwHotCornersToggleHotkey);
        GesturesToggleHkBtn.Content = FormatHotkeyButtonText("gesturesToggle", s.CwGesturesToggleHotkey);
        LayoutSaveHkBtn.Content = FormatHotkeyButtonText("layoutSave", s.CwLayoutsSaveHotkey);
        LayoutRestoreHkBtn.Content = FormatHotkeyButtonText("layoutRestore", s.CwLayoutsRestoreLastHotkey);
        PinTopHkBtn.Content = FormatHotkeyButtonText("pinTop", s.CwPinTopHotkey);
        ScreenshotHkBtn.Content = FormatHotkeyButtonText("screenshot", s.CwScreenshotHotkey);
        QuickPinHkBtn.Content = FormatHotkeyButtonText("quickPin", s.CwQuickPinHotkey);
        QuickOcrHkBtn.Content = FormatHotkeyButtonText("quickOcr", s.CwQuickOcrHotkey);
        QuickTransHkBtn.Content = FormatHotkeyButtonText("quickTranslate", s.CwQuickTranslateHotkey);
        NewLayoutHkBtn.Content = _recordingTag == "newLayout"
            ? Loc.T("Press shortcut... (Esc cancels)")
            : string.IsNullOrWhiteSpace(_newLayoutHotkey) ? Loc.T("Bind shortcut") : _newLayoutHotkey;

        EdgeHideSubText.Text = Loc.F("Shortcut: {0} · Restore all: {1}", DisplayHk(s.CwEdgeHideHotkey), DisplayHk(s.CwEdgeHideRestoreAllHotkey));
        HotCornersSubText.Text = Loc.F("Toggle shortcut: {0} · Trigger key + corner/edge", DisplayHk(s.CwHotCornersToggleHotkey));
        GesturesSubText.Text = Loc.F("Button: {0} · Toggle shortcut: {1}", MouseButtonLabel(s.CwGesturesButton), DisplayHk(s.CwGesturesToggleHotkey));
        LayoutsSubText.Text = Loc.F("Capture: {0} · Restore latest: {1}", DisplayHk(s.CwLayoutsSaveHotkey), DisplayHk(s.CwLayoutsRestoreLastHotkey));
        AltDragSubText.Text = Loc.F("{0} + Left drag moves · {0} + Right drag resizes", ModifierLabel(s.CwAltDragModifier));
        PinTopSubText.Text = Loc.F("Toggle shortcut: {0}", DisplayHk(s.CwPinTopHotkey));

        EdgeHideHkHint.Text = Loc.F("Current: {0}", DisplayHk(s.CwEdgeHideHotkey));
        EdgeRestoreAllHkHint.Text = Loc.F("Current: {0}", DisplayHk(s.CwEdgeHideRestoreAllHotkey));
        HotToggleHkHint.Text = Loc.F("Current: {0}", DisplayHk(s.CwHotCornersToggleHotkey));
        GesturesToggleHkHint.Text = Loc.F("Current: {0}", DisplayHk(s.CwGesturesToggleHotkey));
        LayoutSaveHkHint.Text = Loc.F("Current: {0}", DisplayHk(s.CwLayoutsSaveHotkey));
        LayoutRestoreHkHint.Text = Loc.F("Current: {0}", DisplayHk(s.CwLayoutsRestoreLastHotkey));
        PinTopHkHint.Text = Loc.F("Current: {0}", DisplayHk(s.CwPinTopHotkey));
        ScreenshotHkHint.Text = Loc.F("Current: {0}", DisplayHk(s.CwScreenshotHotkey));
        QuickPinHkHint.Text = Loc.F("Current: {0}", DisplayHk(s.CwQuickPinHotkey));
        QuickOcrHkHint.Text = Loc.F("Current: {0}", DisplayHk(s.CwQuickOcrHotkey));
        QuickTransHkHint.Text = Loc.F("Current: {0}", DisplayHk(s.CwQuickTranslateHotkey));
    }

    private string FormatHotkeyButtonText(string tag, string value) =>
        _recordingTag == tag ? Loc.T("Press shortcut... (Esc cancels)") : DisplayHk(value);

    private static string DisplayHk(string value) => string.IsNullOrWhiteSpace(value) ? Loc.T("Unbound") : value;

    private static string MouseButtonLabel(string btn) => btn switch
    {
        "middle" => Loc.T("Middle button"),
        "x1" => Loc.T("Side button (X1)"),
        "x2" => Loc.T("Side button (X2)"),
        _ => Loc.T("Right button"),
    };

    private static string ModifierLabel(string mod) => mod switch
    {
        "ctrl_alt" => "Ctrl + Alt",
        "shift_alt" => "Shift + Alt",
        "ctrl_shift" => "Ctrl + Shift",
        _ => "Alt",
    };

    private void UpdateHotkeyConflicts(BarSettings s)
    {
        List<(string Name, string Hk)> entries =
        [
            (Loc.T("Edge-hide window"), s.CwEdgeHideHotkey),
            (Loc.T("Restore all edge windows"), s.CwEdgeHideRestoreAllHotkey),
            (Loc.T("Toggle hot corners"), s.CwHotCornersToggleHotkey),
            (Loc.T("Toggle gestures"), s.CwGesturesToggleHotkey),
            (Loc.T("Capture layout"), s.CwLayoutsSaveHotkey),
            (Loc.T("Restore latest layout"), s.CwLayoutsRestoreLastHotkey),
            (Loc.T("Always-on-top pin"), s.CwPinTopHotkey),
            (Loc.T("Annotated screenshot"), s.CwScreenshotHotkey),
            (Loc.T("Quick capture & pin"), s.CwQuickPinHotkey),
            (Loc.T("Quick offline OCR"), s.CwQuickOcrHotkey),
            (Loc.T("Quick translate screenshot"), s.CwQuickTranslateHotkey),
        ];

        if (_config?["layouts"] is JsonArray layouts)
        {
            foreach (var n in layouts)
            {
                if (n is not JsonObject lo) continue;
                string hk = lo["hotkey"]?.GetValue<string>() ?? "";
                string lname = lo["name"]?.GetValue<string>() ?? "";
                if (!string.IsNullOrWhiteSpace(hk))
                    entries.Add((lname, hk));
            }
        }

        var map = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        List<string> conflicts = [];
        foreach ((string name, string hk) in entries)
        {
            string norm = hk.Trim();
            if (string.IsNullOrEmpty(norm)) continue;
            if (map.TryGetValue(norm, out string? prev))
                conflicts.Add($"{norm} ({prev} / {name})");
            else
                map[norm] = name;
        }

        if (conflicts.Count > 0)
        {
            HotkeyConflictBar.Message = string.Join("; ", conflicts);
            HotkeyConflictBar.IsOpen = true;
        }
        else
        {
            HotkeyConflictBar.IsOpen = false;
        }
    }

    private bool IsLoading => _isLoading?.Invoke() == true;

    private void CommitSettings(Action<BarSettings> edit)
    {
        if (_suppressUiEvents || IsLoading || _settings == null) return;
        var s = _settings();
        edit(s);
        RefreshHotkeyTexts(s);
        UpdateHotkeyConflicts(s);
        _onChanged?.Invoke();
    }

    private void OnMasterToggled(object sender, RoutedEventArgs e)
    {
        if (_suppressUiEvents || IsLoading || _settings == null) return;
        bool on = MasterSwitch.IsOn;
        ModulesContainer.Opacity = on ? 1.0 : 0.48;
        ModulesContainer.IsHitTestVisible = on;
        CommitSettings(s => s.CwEnabled = on);
    }

    private void OnSettingToggled(object sender, RoutedEventArgs e) => CommitSettings(s =>
    {
        s.CwEdgeHideEnabled = EdgeHideSwitch.IsOn;
        s.CwEdgeHideLeft = EdgeLeftSwitch.IsOn;
        s.CwEdgeHideRight = EdgeRightSwitch.IsOn;
        s.CwEdgeHideTop = EdgeTopSwitch.IsOn;
        s.CwEdgeHideBottom = EdgeBottomSwitch.IsOn;
        s.CwEdgeHideShowHint = EdgeHintSwitch.IsOn;
        s.CwHotCornersEnabled = HotCornersSwitch.IsOn;
        s.CwHotCornersShowHint = HotCornersHintSwitch.IsOn;
        s.CwGesturesEnabled = GesturesSwitch.IsOn;
        s.CwGesturesShowTrail = GesturesTrailSwitch.IsOn;
        s.CwLayoutsEnabled = LayoutsSwitch.IsOn;
        s.CwAltDragEnabled = AltDragSwitch.IsOn;
        s.CwPinTopEnabled = PinTopSwitch.IsOn;
        s.CwPinTopShowBadge = PinBadgeSwitch.IsOn;
        s.CwPinWheelOpacity = PinWheelOpacitySwitch.IsOn;
        s.CwQuickOcrAutoTranslate = QuickOcrAutoTransSwitch.IsOn;
    });

    private void OnSliderChanged(object sender, Microsoft.UI.Xaml.Controls.Primitives.RangeBaseValueChangedEventArgs e)
    {
        int speed = (int)Math.Round(EdgeSpeedSlider.Value, MidpointRounding.AwayFromZero);
        int delay = (int)Math.Round(HotDelaySlider.Value, MidpointRounding.AwayFromZero);
        int size = (int)Math.Round(HotSizeSlider.Value, MidpointRounding.AwayFromZero);
        EdgeSpeedValueText.Text = $"{speed} ms";
        HotDelayValueText.Text = $"{delay} ms";
        HotSizeValueText.Text = $"{size} px";
        CommitSettings(s =>
        {
            s.CwEdgeHideSpeedMs = speed;
            s.CwHotCornersDelayMs = delay;
            s.CwHotCornersSizePx = size;
        });
    }

    private void OnTextCommitted(object sender, RoutedEventArgs e) => CommitSettings(s =>
    {
        s.CwEdgeHideExclusions = EdgeExclusionsBox.Text.Trim();
        s.CwGesturesExclusions = GesturesExclusionsBox.Text.Trim();
        s.CwAltDragExclusions = AltDragExclusionsBox.Text.Trim();
    });

    private void OnGestureButtonChanged(object sender, SelectionChangedEventArgs e) =>
        CommitSettings(s => s.CwGesturesButton = SelectedTag(GestureButtonCombo, "right"));

    private void OnAltModChanged(object sender, SelectionChangedEventArgs e) =>
        CommitSettings(s => s.CwAltDragModifier = SelectedTag(AltDragModCombo, "alt"));

    private async void OnRestoreAllEdgeClicked(object sender, RoutedEventArgs e)
    {
        if (_core != null) await _core.RestoreAllEdgeHiddenAsync();
    }

    private async void OnUnpinAllClicked(object sender, RoutedEventArgs e)
    {
        if (_core != null) await _core.UnpinAllWindowsAsync();
    }

    // ---- Hotkey Recording ----
    [DllImport("user32.dll")]
    private static extern short GetKeyState(int nVirtKey);

    private static bool IsDown(int vk) => (GetKeyState(vk) & 0x8000) != 0;

    private void OnRecordHotkeyClicked(object sender, RoutedEventArgs e)
    {
        if (sender is not Button btn || btn.Tag is not string tag) return;
        _recordingTag = _recordingTag == tag ? null : tag;
        if (_settings != null) RefreshHotkeyTexts(_settings());
        RebuildLayoutsList();
        btn.Focus(FocusState.Programmatic);
    }

    private async void OnHotkeyPreviewKeyDown(object sender, KeyRoutedEventArgs e)
    {
        if (_recordingTag == null) return;
        e.Handled = true;

        var key = e.Key;
        if (key == VirtualKey.Escape)
        {
            _recordingTag = null;
            if (_settings != null) RefreshHotkeyTexts(_settings());
            RebuildLayoutsList();
            return;
        }
        if (key is VirtualKey.Control or VirtualKey.LeftControl or VirtualKey.RightControl
            or VirtualKey.Menu or VirtualKey.LeftMenu or VirtualKey.RightMenu
            or VirtualKey.Shift or VirtualKey.LeftShift or VirtualKey.RightShift
            or VirtualKey.LeftWindows or VirtualKey.RightWindows)
        {
            return;
        }

        bool ctrl = IsDown(0x11);
        bool alt = IsDown(0x12);
        bool shift = IsDown(0x10);
        bool win = IsDown(0x5B) || IsDown(0x5C);

        bool isFn = key is >= VirtualKey.F1 and <= VirtualKey.F24;
        if (!ctrl && !alt && !shift && !win && !isFn)
            return;

        string? keyName = KeyToName(key);
        if (keyName == null) return;

        string formatted = (ctrl ? "Ctrl+" : "") + (alt ? "Alt+" : "") + (shift ? "Shift+" : "") + (win ? "Win+" : "") + keyName;
        string targetTag = _recordingTag;
        _recordingTag = null;

        if (targetTag == "newLayout")
        {
            _newLayoutHotkey = formatted;
            if (_settings != null) RefreshHotkeyTexts(_settings());
            return;
        }
        if (targetTag.StartsWith("layout:", StringComparison.Ordinal) && _config?["layouts"] is JsonArray layouts)
        {
            string lid = targetTag["layout:".Length..];
            foreach (var n in layouts)
            {
                if (n is JsonObject lo && lo["id"]?.GetValue<string>() == lid)
                {
                    lo["hotkey"] = formatted;
                    break;
                }
            }
            if (_core != null && _config != null)
            {
                try
                {
                    var res = await _core.SaveWindowEnhanceConfigAsync(_config);
                    if (IsValidConfigObject(res) && res is JsonObject saved)
                    {
                        EnsureMonitorsAndZones(saved);
                        _config = saved;
                    }
                }
                catch (Exception ex)
                {
                    App.LogCrash(ex);
                }
            }
            if (_settings != null) UpdateHotkeyConflicts(_settings());
            RebuildLayoutsList();
            return;
        }

        CommitSettings(s => SetHotkeyByTag(s, targetTag, formatted));
    }

    private void OnResetHotkeyClicked(object sender, RoutedEventArgs e)
    {
        if (sender is not Button btn || btn.Tag is not string tag) return;
        _recordingTag = null;
        string def = tag switch
        {
            "edgeHide" => "Ctrl+Alt+H",
            "edgeRestoreAll" => "Ctrl+Alt+Shift+H",
            "hotToggle" => "Ctrl+Alt+C",
            "gesturesToggle" => "Ctrl+Alt+G",
            "layoutSave" => "Ctrl+Alt+S",
            "layoutRestore" => "Ctrl+Alt+R",
            "pinTop" => "Ctrl+Alt+P",
            "screenshot" => "Alt+Shift+A",
            "quickPin" => "Alt+Shift+D",
            "quickOcr" => "Alt+Shift+O",
            "quickTranslate" => "Alt+Shift+T",
            _ => "",
        };
        CommitSettings(s => SetHotkeyByTag(s, tag, def));
    }

    private static void SetHotkeyByTag(BarSettings s, string tag, string value)
    {
        switch (tag)
        {
            case "edgeHide": s.CwEdgeHideHotkey = value; break;
            case "edgeRestoreAll": s.CwEdgeHideRestoreAllHotkey = value; break;
            case "hotToggle": s.CwHotCornersToggleHotkey = value; break;
            case "gesturesToggle": s.CwGesturesToggleHotkey = value; break;
            case "layoutSave": s.CwLayoutsSaveHotkey = value; break;
            case "layoutRestore": s.CwLayoutsRestoreLastHotkey = value; break;
            case "pinTop": s.CwPinTopHotkey = value; break;
            case "screenshot": s.CwScreenshotHotkey = value; break;
            case "quickPin": s.CwQuickPinHotkey = value; break;
            case "quickOcr": s.CwQuickOcrHotkey = value; break;
            case "quickTranslate": s.CwQuickTranslateHotkey = value; break;
        }
    }

    private static string? KeyToName(VirtualKey key)
    {
        int vk = (int)key;
        if (vk is >= 'A' and <= 'Z') return ((char)vk).ToString();
        if (vk is >= '0' and <= '9') return ((char)vk).ToString();
        if (key is >= VirtualKey.F1 and <= VirtualKey.F24) return $"F{1 + (key - VirtualKey.F1)}";
        if (key is >= VirtualKey.NumberPad0 and <= VirtualKey.NumberPad9) return $"Num{key - VirtualKey.NumberPad0}";
        return vk switch
        {
            0x20 => "Space",
            0x09 => "Tab",
            0x0D => "Enter",
            0x08 => "Backspace",
            0x2E => "Delete",
            0x2D => "Insert",
            0x24 => "Home",
            0x23 => "End",
            0x21 => "PageUp",
            0x22 => "PageDown",
            0x25 => "Left",
            0x27 => "Right",
            0x26 => "Up",
            0x28 => "Down",
            0x13 => "Pause",
            0x2C => "PrintScreen",
            0xBD => "-",
            0xBB => "=",
            0xDB => "[",
            0xDD => "]",
            0xDC => "\\",
            0xBA => ";",
            0xDE => "'",
            0xBC => ",",
            0xBE => ".",
            0xBF => "/",
            0xC0 => "`",
            _ => null,
        };
    }

    // ---- Config Reconstruction ----
    private static string FormatMonitorLabel(string deviceName, int physicalOrdinal)
    {
        if (string.Equals(deviceName, "default", StringComparison.Ordinal))
            return Loc.T("Fallback template (new displays only)");
        string model = "";
        int idx = deviceName.IndexOf("DISPLAY#", StringComparison.OrdinalIgnoreCase);
        if (idx >= 0)
        {
            int start = idx + "DISPLAY#".Length;
            int end = deviceName.IndexOf('#', start);
            if (end > start) model = deviceName[start..end];
        }
        return string.IsNullOrEmpty(model)
            ? Loc.F("Display {0}", physicalOrdinal)
            : Loc.F("Display {0} ({1})", physicalOrdinal, model);
    }

    private void RebuildConfigViews()
    {
        if (_config == null) return;
        _suppressUiEvents = true;
        try
        {
            MonitorSelector.Items.Clear();
            var physicalItems = new List<(int JsonIndex, string Label)>();
            var fallbackItems = new List<(int JsonIndex, string Label)>();
            if (_config["monitors"] is JsonArray mons)
            {
                int ordinal = 0;
                for (int i = 0; i < mons.Count; i++)
                {
                    if (mons[i] is not JsonObject mo) continue;
                    string dev = mo["deviceName"]?.GetValue<string>() ?? "default";
                    if (string.Equals(dev, "default", StringComparison.Ordinal))
                        fallbackItems.Add((i, FormatMonitorLabel(dev, 0)));
                    else
                        physicalItems.Add((i, FormatMonitorLabel(dev, ++ordinal)));
                }
            }
            foreach ((int jsonIdx, string label) in physicalItems.Concat(fallbackItems))
                MonitorSelector.Items.Add(new ComboBoxItem { Tag = jsonIdx, Content = label });

            if (MonitorSelector.Items.Count > 0)
            {
                int comboIdx = 0;
                if (!_monitorSelectionInitialized)
                {
                    _selectedMonitorIndex = MonitorSelector.Items[0] is ComboBoxItem first && first.Tag is int firstIdx ? firstIdx : 0;
                    _monitorSelectionInitialized = true;
                }
                else
                {
                    int found = -1;
                    for (int i = 0; i < MonitorSelector.Items.Count; i++)
                    {
                        if (MonitorSelector.Items[i] is ComboBoxItem item && item.Tag is int tagIdx && tagIdx == _selectedMonitorIndex)
                        {
                            found = i;
                            break;
                        }
                    }
                    if (found >= 0)
                    {
                        comboIdx = found;
                    }
                    else
                    {
                        comboIdx = 0;
                        _selectedMonitorIndex = MonitorSelector.Items[0] is ComboBoxItem first && first.Tag is int firstIdx ? firstIdx : 0;
                    }
                }
                MonitorSelector.SelectedIndex = comboIdx;
            }
            RefreshHotZoneGrid();
            RebuildGestureList();
            RebuildLayoutsList();
            if (_settings != null) UpdateHotkeyConflicts(_settings());
        }
        finally
        {
            _suppressUiEvents = false;
        }
    }

    private JsonObject? CurrentZoneObject()
    {
        if (!IsKeptZone(_selectedZoneIndex)) _selectedZoneIndex = 6;
        if (_config?["monitors"] is not JsonArray mons || _selectedMonitorIndex < 0 || _selectedMonitorIndex >= mons.Count)
            return null;
        if (mons[_selectedMonitorIndex] is not JsonObject mo || mo["zones"] is not JsonArray zones)
            return null;
        if (_selectedZoneIndex < 0 || _selectedZoneIndex >= zones.Count) return null;
        return zones[_selectedZoneIndex] as JsonObject;
    }

    private static ItemsPanelTemplate CreateStackPanelItemsPanel() =>
        (ItemsPanelTemplate)XamlReader.Load("<ItemsPanelTemplate xmlns=\"http://schemas.microsoft.com/winfx/2006/xaml/presentation\"><StackPanel /></ItemsPanelTemplate>");

    private static JsonArray EnsureZoneRules(JsonObject zo)
    {
        if (zo["rules"] is JsonArray existing) return existing;
        var created = new JsonArray();
        string legacyHover = zo["hoverAction"]?.GetValue<string>() ?? "none";
        string legacyArg = zo["hoverArg"]?.GetValue<string>() ?? "";
        if (!string.IsNullOrEmpty(legacyHover) && legacyHover != "none")
        {
            created.Add(new JsonObject
            {
                ["triggerKey"] = "",
                ["action"] = legacyHover,
                ["arg"] = legacyArg,
            });
        }
        zo["rules"] = created;
        return created;
    }

    private static void SyncLegacyHoverFromRules(JsonObject zo)
    {
        var rules = EnsureZoneRules(zo);
        string hover = "none";
        string arg = "";
        foreach (var node in rules)
        {
            if (node is not JsonObject ro) continue;
            string tk = ro["triggerKey"]?.GetValue<string>() ?? "";
            string act = ro["action"]?.GetValue<string>() ?? "none";
            if (string.IsNullOrEmpty(tk) && !string.IsNullOrEmpty(act) && act != "none")
            {
                hover = act;
                arg = ro["arg"]?.GetValue<string>() ?? "";
                break;
            }
        }
        zo["hoverAction"] = hover;
        zo["hoverArg"] = arg;
    }

    private async Task SaveConfigAsync()
    {
        if (_config == null) return;
        ClearDisabledHotZones(_config);
        if (_core?.Connected == true)
        {
            try
            {
                var res = await _core.SaveWindowEnhanceConfigAsync(_config);
                if (IsValidConfigObject(res) && res is JsonObject saved)
                {
                    EnsureMonitorsAndZones(saved);
                    _config = saved;
                    return;
                }
            }
            catch (Exception ex)
            {
                App.LogCrash(ex);
            }
        }
        TryWriteLocalConfig(_config);
    }

    private void RefreshHotZoneGrid()
    {
        if (!IsKeptZone(_selectedZoneIndex)) _selectedZoneIndex = 6;
        var btns = new (int Index, Button Btn)[]
        {
            (6, ZoneBtn6), (4, ZoneBtn4),
            (1, ZoneBtn1), (3, ZoneBtn3), (5, ZoneBtn5), (7, ZoneBtn7),
        };
        var zones = _config?["monitors"] is JsonArray mons && _selectedMonitorIndex >= 0 && _selectedMonitorIndex < mons.Count &&
            mons[_selectedMonitorIndex] is JsonObject mo && mo["zones"] is JsonArray zArr ? zArr : null;

        foreach (var (i, btn) in btns)
        {
            var zo = zones != null && i < zones.Count ? zones[i] as JsonObject : null;
            List<string> ruleLines = [];
            if (zo != null)
            {
                var rules = EnsureZoneRules(zo);
                foreach (var node in rules)
                {
                    if (node is not JsonObject ro) continue;
                    string act = ro["action"]?.GetValue<string>() ?? "none";
                    if (string.IsNullOrEmpty(act) || act == "none") continue;
                    string tk = ro["triggerKey"]?.GetValue<string>() ?? "";
                    string keyLabel = string.IsNullOrEmpty(tk) ? Loc.T("Hover") : tk;
                    ruleLines.Add($"{keyLabel} → {ActionDisplayName(act)}");
                }
            }

            string click = zo?["clickAction"]?.GetValue<string>() ?? "none";
            string sub = ruleLines.Count > 0
                ? string.Join("\n", ruleLines.Take(2)) + (ruleLines.Count > 2 ? $"\n+{ruleLines.Count - 2}" : "")
                : click != "none" ? ActionDisplayName(click)
                : Loc.T("Unassigned");

            var sp = new StackPanel { Spacing = 2, HorizontalAlignment = HorizontalAlignment.Center };
            sp.Children.Add(new TextBlock { Text = Loc.T(ZoneNames[i]), Style = (Style)Application.Current.Resources["RowTitleStyle"], FontSize = 12, HorizontalAlignment = HorizontalAlignment.Center });
            sp.Children.Add(new TextBlock
            {
                Text = sub,
                Style = (Style)Application.Current.Resources["FootnoteStyle"],
                HorizontalAlignment = HorizontalAlignment.Center,
                TextAlignment = TextAlignment.Center,
                TextWrapping = TextWrapping.Wrap,
            });
            btn.Content = sp;
            btn.BorderBrush = Tokens.Brush(i == _selectedZoneIndex ? "AccentBrush" : "CardStrokeBrush");
            btn.BorderThickness = new Thickness(i == _selectedZoneIndex ? 2 : 1);
        }

        SelectedZoneTitleText.Text = Loc.T(ZoneNames[_selectedZoneIndex]);
        var cur = CurrentZoneObject();
        bool prevSuppress = _suppressUiEvents;
        _suppressUiEvents = true;
        try
        {
            RebuildZoneRules();
            SelectTag(ZoneClickCombo, cur?["clickAction"]?.GetValue<string>() ?? "none");
            SelectTag(ZoneWheelUpCombo, cur?["wheelUpAction"]?.GetValue<string>() ?? "none");
            SelectTag(ZoneWheelDownCombo, cur?["wheelDownAction"]?.GetValue<string>() ?? "none");
            ZoneArgBox.Text = cur?["clickArg"]?.GetValue<string>() ?? cur?["wheelUpArg"]?.GetValue<string>() ?? cur?["wheelDownArg"]?.GetValue<string>() ?? "";
        }
        finally
        {
            _suppressUiEvents = prevSuppress;
        }
    }

    private void RebuildZoneRules()
    {
        ZoneRulesPanel.Children.Clear();
        if (CurrentZoneObject() is not JsonObject zo) return;
        var rules = EnsureZoneRules(zo);
        if (rules.Count == 0)
        {
            ZoneRulesPanel.Children.Add(new TextBlock
            {
                Text = Loc.T("No rules yet. Click Add rule to bind a trigger key and action (e.g. Shift -> Show desktop)."),
                Style = (Style)Application.Current.Resources["FootnoteStyle"],
                TextWrapping = TextWrapping.Wrap,
            });
            return;
        }

        Button? buttonToFocus = null;
        for (int i = 0; i < rules.Count; i++)
        {
            if (rules[i] is not JsonObject ro) continue;
            int idx = i;
            string tk = ro["triggerKey"]?.GetValue<string>() ?? "";
            string act = ro["action"]?.GetValue<string>() ?? "desktop_show";
            string arg = ro["arg"]?.GetValue<string>() ?? "";

            var card = new Border
            {
                Background = Tokens.Brush("CardBrush"),
                BorderBrush = Tokens.Brush("CardStrokeBrush"),
                BorderThickness = new Thickness(1),
                CornerRadius = new CornerRadius(12),
                Padding = new Thickness(10),
            };
            var outer = new StackPanel { Spacing = 8 };
            var row = new Grid { ColumnSpacing = 8 };
            row.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
            row.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
            row.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
            row.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });

            var keyCombo = new ComboBox
            {
                Header = Loc.T("Trigger key"),
                HorizontalAlignment = HorizontalAlignment.Stretch,
                Style = (Style)Application.Current.Resources["DefaultComboBoxStyle"],
                ItemsPanel = CreateStackPanelItemsPanel(),
            };
            bool presetMatched = false;
            foreach ((string pKey, string pLabel) in TriggerKeyPresets)
            {
                string display = string.IsNullOrEmpty(pKey) ? Loc.T(pLabel) : pLabel;
                keyCombo.Items.Add(new ComboBoxItem { Tag = pKey, Content = display });
                if (string.Equals(pKey, tk, StringComparison.Ordinal)) presetMatched = true;
            }
            if (!presetMatched && !string.IsNullOrEmpty(tk))
                keyCombo.Items.Add(new ComboBoxItem { Tag = tk, Content = tk });
            SelectTag(keyCombo, tk);
            keyCombo.SelectionChanged += (_, _) =>
            {
                if (_suppressUiEvents) return;
                ro["triggerKey"] = SelectedTag(keyCombo, "");
                SyncLegacyHoverFromRules(zo);
                RefreshHotZoneGrid();
                _ = SaveConfigAsync();
            };
            Grid.SetColumn(keyCombo, 0);

            bool isRecording = _recordingRuleIndex == idx;
            var recBtn = new Button
            {
                VerticalAlignment = VerticalAlignment.Bottom,
                Content = isRecording ? Loc.T("Press key... (Esc cancels)") : Loc.T("Record"),
            };
            recBtn.Click += (_, _) =>
            {
                _recordingTag = null;
                _recordingRuleIndex = _recordingRuleIndex == idx ? -1 : idx;
                _recPeakCtrl = _recPeakAlt = _recPeakShift = _recPeakWin = false;
                RefreshHotZoneGrid();
            };
            recBtn.PreviewKeyDown += (_, e) => OnZoneRuleRecordPreviewKeyDown(zo, ro, idx, e);
            recBtn.PreviewKeyUp += (_, e) => OnZoneRuleRecordPreviewKeyUp(zo, ro, idx, e);
            if (isRecording) buttonToFocus = recBtn;
            Grid.SetColumn(recBtn, 1);

            var actCombo = new ComboBox
            {
                Header = Loc.T("Action"),
                HorizontalAlignment = HorizontalAlignment.Stretch,
                Style = (Style)Application.Current.Resources["DefaultComboBoxStyle"],
                ItemsPanel = CreateStackPanelItemsPanel(),
            };
            foreach ((string id, string label) in ActionCatalog)
                actCombo.Items.Add(new ComboBoxItem { Tag = id, Content = Loc.T(label) });
            SelectTag(actCombo, act);
            actCombo.SelectionChanged += (_, _) =>
            {
                if (_suppressUiEvents) return;
                ro["action"] = SelectedTag(actCombo, "none");
                SyncLegacyHoverFromRules(zo);
                RefreshHotZoneGrid();
                _ = SaveConfigAsync();
            };
            Grid.SetColumn(actCombo, 2);

            var delBtn = new Button
            {
                VerticalAlignment = VerticalAlignment.Bottom,
                Content = Loc.T("Delete"),
            };
            delBtn.Click += (_, _) =>
            {
                if (idx < 0 || idx >= rules.Count) return;
                rules.RemoveAt(idx);
                _recordingRuleIndex = -1;
                SyncLegacyHoverFromRules(zo);
                RefreshHotZoneGrid();
                _ = SaveConfigAsync();
            };
            Grid.SetColumn(delBtn, 3);

            row.Children.Add(keyCombo);
            row.Children.Add(recBtn);
            row.Children.Add(actCombo);
            row.Children.Add(delBtn);
            outer.Children.Add(row);

            if (act is "run_command" or "send_keys")
            {
                var argBox = new TextBox
                {
                    Header = Loc.T("Command or shortcut argument"),
                    PlaceholderText = Loc.T("e.g. notepad.exe or Ctrl+Shift+T"),
                    Text = arg,
                };
                argBox.LostFocus += (_, _) =>
                {
                    ro["arg"] = argBox.Text.Trim();
                    SyncLegacyHoverFromRules(zo);
                    _ = SaveConfigAsync();
                };
                outer.Children.Add(argBox);
            }

            card.Child = outer;
            ZoneRulesPanel.Children.Add(card);
        }

        buttonToFocus?.Focus(FocusState.Programmatic);
    }

    private void OnZoneRuleRecordPreviewKeyDown(JsonObject zo, JsonObject ro, int idx, KeyRoutedEventArgs e)
    {
        if (_recordingRuleIndex != idx) return;
        e.Handled = true;
        var key = e.Key;
        if (key == VirtualKey.Escape)
        {
            _recordingRuleIndex = -1;
            _recPeakCtrl = _recPeakAlt = _recPeakShift = _recPeakWin = false;
            RefreshHotZoneGrid();
            return;
        }

        bool ctrl = IsDown(0x11) || key is VirtualKey.Control or VirtualKey.LeftControl or VirtualKey.RightControl;
        bool alt = IsDown(0x12) || key is VirtualKey.Menu or VirtualKey.LeftMenu or VirtualKey.RightMenu;
        bool shift = IsDown(0x10) || key is VirtualKey.Shift or VirtualKey.LeftShift or VirtualKey.RightShift;
        bool win = IsDown(0x5B) || IsDown(0x5C) || key is VirtualKey.LeftWindows or VirtualKey.RightWindows;
        _recPeakCtrl |= ctrl;
        _recPeakAlt |= alt;
        _recPeakShift |= shift;
        _recPeakWin |= win;

        if (key is VirtualKey.Control or VirtualKey.LeftControl or VirtualKey.RightControl
            or VirtualKey.Menu or VirtualKey.LeftMenu or VirtualKey.RightMenu
            or VirtualKey.Shift or VirtualKey.LeftShift or VirtualKey.RightShift
            or VirtualKey.LeftWindows or VirtualKey.RightWindows)
        {
            return;
        }

        string? keyName = KeyToName(key);
        if (keyName == null) return;

        string formatted = (ctrl ? "Ctrl+" : "") + (alt ? "Alt+" : "") + (shift ? "Shift+" : "") + (win ? "Win+" : "") + keyName;
        ro["triggerKey"] = formatted;
        _recordingRuleIndex = -1;
        _recPeakCtrl = _recPeakAlt = _recPeakShift = _recPeakWin = false;
        SyncLegacyHoverFromRules(zo);
        RefreshHotZoneGrid();
        _ = SaveConfigAsync();
    }

    private void OnZoneRuleRecordPreviewKeyUp(JsonObject zo, JsonObject ro, int idx, KeyRoutedEventArgs e)
    {
        if (_recordingRuleIndex != idx) return;
        e.Handled = true;
        if (IsDown(0x11) || IsDown(0x12) || IsDown(0x10) || IsDown(0x5B) || IsDown(0x5C))
            return;
        if (!_recPeakCtrl && !_recPeakAlt && !_recPeakShift && !_recPeakWin)
            return;

        string formatted = (_recPeakCtrl ? "Ctrl+" : "") + (_recPeakAlt ? "Alt+" : "") + (_recPeakShift ? "Shift+" : "") + (_recPeakWin ? "Win+" : "");
        if (formatted.EndsWith('+')) formatted = formatted[..^1];
        ro["triggerKey"] = formatted;
        _recordingRuleIndex = -1;
        _recPeakCtrl = _recPeakAlt = _recPeakShift = _recPeakWin = false;
        SyncLegacyHoverFromRules(zo);
        RefreshHotZoneGrid();
        _ = SaveConfigAsync();
    }

    private void OnAddZoneRuleClicked(object sender, RoutedEventArgs e)
    {
        if (CurrentZoneObject() is not JsonObject zo) return;
        var rules = EnsureZoneRules(zo);
        rules.Add(new JsonObject
        {
            ["triggerKey"] = "Shift",
            ["action"] = "desktop_show",
            ["arg"] = "",
        });
        _recordingRuleIndex = -1;
        SyncLegacyHoverFromRules(zo);
        RefreshHotZoneGrid();
        _ = SaveConfigAsync();
    }

    private void OnMonitorSelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_suppressUiEvents) return;
        _selectedMonitorIndex = MonitorSelector.SelectedItem is ComboBoxItem item && item.Tag is int idx ? idx : 0;
        _recordingRuleIndex = -1;
        RefreshHotZoneGrid();
    }

    private void OnZoneClicked(object sender, RoutedEventArgs e)
    {
        if (sender is Button btn && btn.Tag is string tag && int.TryParse(tag, out int idx))
        {
            _selectedZoneIndex = IsKeptZone(idx) ? idx : 6;
            _recordingRuleIndex = -1;
            RefreshHotZoneGrid();
        }
    }

    private void OnZoneActionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_suppressUiEvents || CurrentZoneObject() is not JsonObject zo) return;
        zo["clickAction"] = SelectedTag(ZoneClickCombo, "none");
        zo["wheelUpAction"] = SelectedTag(ZoneWheelUpCombo, "none");
        zo["wheelDownAction"] = SelectedTag(ZoneWheelDownCombo, "none");
        RefreshHotZoneGrid();
        _ = SaveConfigAsync();
    }

    private void OnZoneArgLostFocus(object sender, RoutedEventArgs e)
    {
        if (CurrentZoneObject() is not JsonObject zo) return;
        string arg = ZoneArgBox.Text.Trim();
        zo["clickArg"] = arg;
        zo["wheelUpArg"] = arg;
        zo["wheelDownArg"] = arg;
        _ = SaveConfigAsync();
    }

    private async void OnSyncAllMonitorsClicked(object sender, RoutedEventArgs e)
    {
        if (_config == null) return;
        if (_config["monitors"] is not JsonArray mons ||
            _selectedMonitorIndex < 0 || _selectedMonitorIndex >= mons.Count ||
            mons[_selectedMonitorIndex] is not JsonObject srcMon ||
            srcMon["zones"] is not JsonArray srcZones)
        {
            return;
        }

        for (int i = 0; i < mons.Count; i++)
        {
            if (i == _selectedMonitorIndex || mons[i] is not JsonObject dstMon) continue;
            dstMon["zones"] = srcZones.DeepClone();
        }

        ClearDisabledHotZones(_config);
        if (_core?.Connected == true)
        {
            try
            {
                var res = await _core.SaveWindowEnhanceConfigAsync(_config);
                if (IsValidConfigObject(res) && res is JsonObject obj)
                {
                    EnsureMonitorsAndZones(obj);
                    _config = obj;
                    RebuildConfigViews();
                    return;
                }
            }
            catch (Exception ex)
            {
                App.LogCrash(ex);
            }
        }
        TryWriteLocalConfig(_config);
        RebuildConfigViews();
    }

    private async void OnSaveEnhanceConfigClicked(object sender, RoutedEventArgs e)
    {
        if (_config == null) return;
        ClearDisabledHotZones(_config);
        if (_core?.Connected == true)
        {
            try
            {
                var res = await _core.SaveWindowEnhanceConfigAsync(_config);
                if (IsValidConfigObject(res) && res is JsonObject obj)
                {
                    EnsureMonitorsAndZones(obj);
                    _config = obj;
                    RebuildConfigViews();
                    return;
                }
            }
            catch (Exception ex)
            {
                App.LogCrash(ex);
            }
        }
        TryWriteLocalConfig(_config);
        RebuildConfigViews();
    }

    // ---- Gesture Workbench ----
    private void OnGestureCanvasPressed(object sender, PointerRoutedEventArgs e)
    {
        _drawingGesture = true;
        _drawnPoints.Clear();
        GestureDrawCanvas.Children.Clear();
        GestureDrawCanvas.CapturePointer(e.Pointer);
        var pt = e.GetCurrentPoint(GestureDrawCanvas).Position;
        _drawnPoints.Add(pt);
        _drawnPolyline = new Polyline
        {
            Stroke = new SolidColorBrush(ColorHelper.FromArgb(255, 56, 189, 248)),
            StrokeThickness = 3.5,
            StrokeLineJoin = PenLineJoin.Round,
            StrokeStartLineCap = PenLineCap.Round,
            StrokeEndLineCap = PenLineCap.Round,
        };
        _drawnPolyline.Points.Add(pt);
        GestureDrawCanvas.Children.Add(_drawnPolyline);
        GestureCanvasHintText.Visibility = Visibility.Collapsed;
    }

    private void OnGestureCanvasMoved(object sender, PointerRoutedEventArgs e)
    {
        if (!_drawingGesture || _drawnPolyline == null) return;
        var pt = e.GetCurrentPoint(GestureDrawCanvas).Position;
        pt = new Point(Math.Clamp(pt.X, 2, GestureDrawCanvas.ActualWidth - 2), Math.Clamp(pt.Y, 2, GestureDrawCanvas.ActualHeight - 2));
        var last = _drawnPoints[^1];
        if ((pt.X - last.X) * (pt.X - last.X) + (pt.Y - last.Y) * (pt.Y - last.Y) < 9) return;
        _drawnPoints.Add(pt);
        _drawnPolyline.Points.Add(pt);
    }

    private void OnGestureCanvasReleased(object sender, PointerRoutedEventArgs e)
    {
        if (!_drawingGesture) return;
        _drawingGesture = false;
        GestureDrawCanvas.ReleasePointerCapture(e.Pointer);
        string dirs = ExtractDirectionPattern(_drawnPoints);
        if (!string.IsNullOrEmpty(dirs))
            GesturePatternBox.Text = dirs;
    }

    private void OnClearGestureCanvasClicked(object sender, RoutedEventArgs e)
    {
        _editingGestureId = null;
        _drawnPoints.Clear();
        GestureDrawCanvas.Children.Clear();
        GestureCanvasHintText.Visibility = Visibility.Visible;
        GestureNameBox.Text = "";
        GesturePatternBox.Text = "";
        GestureArgBox.Text = "";
    }

    private static string ExtractDirectionPattern(List<Point> pts)
    {
        if (pts.Count < 2) return "";
        const double StepSq = 12 * 12;
        var anchor = pts[0];
        var dirs = new List<char>();
        for (int i = 1; i < pts.Count; i++)
        {
            double dx = pts[i].X - anchor.X;
            double dy = pts[i].Y - anchor.Y;
            if (dx * dx + dy * dy < StepSq) continue;
            char dir = Math.Abs(dx) >= Math.Abs(dy) ? (dx >= 0 ? 'R' : 'L') : (dy >= 0 ? 'D' : 'U');
            if (dirs.Count == 0 || dirs[^1] != dir) dirs.Add(dir);
            anchor = pts[i];
            if (dirs.Count >= 12) break;
        }
        return new string([.. dirs]);
    }

    private static JsonArray? BuildNormalizedTemplate(List<Point> pts)
    {
        if (pts.Count < 4) return null;
        double[] cum = new double[pts.Count];
        for (int i = 1; i < pts.Count; i++)
        {
            double dx = pts[i].X - pts[i - 1].X;
            double dy = pts[i].Y - pts[i - 1].Y;
            cum[i] = cum[i - 1] + Math.Sqrt(dx * dx + dy * dy);
        }
        double total = cum[^1];
        if (total < 24.0) return null;

        const int SampleCount = 32;
        var res = new Point[SampleCount];
        int seg = 0;
        for (int s = 0; s < SampleCount; s++)
        {
            double target = total * s / (SampleCount - 1);
            while (seg + 1 < cum.Length && cum[seg + 1] < target) seg++;
            if (seg + 1 >= pts.Count) { res[s] = pts[^1]; continue; }
            double len = Math.Max(1e-6, cum[seg + 1] - cum[seg]);
            double t = Math.Clamp((target - cum[seg]) / len, 0.0, 1.0);
            res[s] = new Point(pts[seg].X + t * (pts[seg + 1].X - pts[seg].X), pts[seg].Y + t * (pts[seg + 1].Y - pts[seg].Y));
        }

        double minX = res[0].X, maxX = res[0].X, minY = res[0].Y, maxY = res[0].Y;
        foreach (var p in res)
        {
            minX = Math.Min(minX, p.X); maxX = Math.Max(maxX, p.X);
            minY = Math.Min(minY, p.Y); maxY = Math.Max(maxY, p.Y);
        }
        double cx = 0.5 * (minX + maxX);
        double cy = 0.5 * (minY + maxY);
        double scale = Math.Max(12.0, Math.Max(maxX - minX, maxY - minY) * 0.5);

        var arr = new JsonArray();
        foreach (var p in res)
        {
            arr.Add(new JsonObject
            {
                ["x"] = (p.X - cx) / scale,
                ["y"] = (p.Y - cy) / scale,
            });
        }
        return arr;
    }

    private async void OnSaveGestureClicked(object sender, RoutedEventArgs e)
    {
        if (_core == null || _config == null) return;
        if (_config["gestures"] is not JsonArray arr)
        {
            arr = [];
            _config["gestures"] = arr;
        }
        string pat = GesturePatternBox.Text.Trim().ToUpperInvariant();
        var tpl = BuildNormalizedTemplate(_drawnPoints);
        if (string.IsNullOrEmpty(pat) && tpl == null) return;

        string action = SelectedTag(GestureActionCombo, "none");
        string name = string.IsNullOrWhiteSpace(GestureNameBox.Text) ? ActionDisplayName(action) : GestureNameBox.Text.Trim();

        JsonObject? existing = null;
        if (_editingGestureId != null)
        {
            foreach (var n in arr)
            {
                if (n is JsonObject go && go["id"]?.GetValue<string>() == _editingGestureId)
                {
                    existing = go;
                    break;
                }
            }
        }
        if (existing == null && arr.Count >= 64) return;

        var entry = existing ?? new JsonObject { ["id"] = $"g-{DateTimeOffset.UtcNow.ToUnixTimeMilliseconds()}", ["enabled"] = true };
        entry["name"] = name;
        entry["pattern"] = pat;
        entry["action"] = action;
        entry["actionArg"] = GestureArgBox.Text.Trim();
        if (tpl != null) entry["templatePoints"] = tpl;
        if (existing == null) arr.Add(entry);

        try
        {
            var res = await _core.SaveWindowEnhanceConfigAsync(_config);
            if (IsValidConfigObject(res) && res is JsonObject obj)
            {
                EnsureMonitorsAndZones(obj);
                _config = obj;
                _editingGestureId = null;
                OnClearGestureCanvasClicked(sender, e);
                RebuildGestureList();
            }
        }
        catch (Exception ex)
        {
            App.LogCrash(ex);
        }
    }

    private void RebuildGestureList()
    {
        GestureListPanel.Children.Clear();
        if (_config?["gestures"] is not JsonArray arr)
        {
            GestureCountText.Text = "0 / 64";
            return;
        }
        GestureCountText.Text = $"{arr.Count} / 64";

        for (int i = 0; i < arr.Count; i++)
        {
            if (arr[i] is not JsonObject go) continue;
            string gid = go["id"]?.GetValue<string>() ?? "";
            string name = go["name"]?.GetValue<string>() ?? "";
            string pat = go["pattern"]?.GetValue<string>() ?? "";
            string act = go["action"]?.GetValue<string>() ?? "none";
            bool enabled = go["enabled"]?.GetValue<bool>() ?? true;
            bool hasTpl = go["templatePoints"] is JsonArray ta && ta.Count >= 4;

            var grid = new Grid { ColumnSpacing = 10 };
            grid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
            grid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
            grid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
            grid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
            grid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });

            var badge = new Border
            {
                Background = Tokens.Brush("AccentBrush"),
                CornerRadius = new CornerRadius(10),
                Padding = new Thickness(8, 3, 8, 3),
                VerticalAlignment = VerticalAlignment.Center,
                Child = new TextBlock
                {
                    Text = string.IsNullOrEmpty(pat) ? "★" : (hasTpl ? $"{pat} ★" : pat),
                    Foreground = Tokens.Brush("OnAccentBrush"),
                    FontSize = 12,
                },
            };
            var info = new StackPanel { VerticalAlignment = VerticalAlignment.Center };
            info.Children.Add(new TextBlock { Text = string.IsNullOrWhiteSpace(name) ? ActionDisplayName(act) : name, Style = (Style)Application.Current.Resources["RowTitleStyle"], FontSize = 13 });
            info.Children.Add(new TextBlock { Text = ActionDisplayName(act), Style = (Style)Application.Current.Resources["FootnoteStyle"] });

            var sw = new ToggleSwitch { IsOn = enabled, Style = (Style)Application.Current.Resources["SwitchStyle"] };
            sw.Toggled += async (_, _) =>
            {
                go["enabled"] = sw.IsOn;
                if (_core != null && _config != null)
                {
                    try { await _core.SaveWindowEnhanceConfigAsync(_config); }
                    catch (Exception ex) { App.LogCrash(ex); }
                }
            };
            var editBtn = new Button { Content = Loc.T("Edit"), Padding = new Thickness(10, 4, 10, 4) };
            editBtn.Click += (_, _) =>
            {
                _editingGestureId = gid;
                GestureNameBox.Text = name;
                GesturePatternBox.Text = pat;
                SelectTag(GestureActionCombo, act);
                GestureArgBox.Text = go["actionArg"]?.GetValue<string>() ?? "";
            };
            var delBtn = new Button { Content = Loc.T("Delete"), Padding = new Thickness(10, 4, 10, 4) };
            int idx = i;
            delBtn.Click += async (_, _) =>
            {
                if (idx < 0 || idx >= arr.Count) return;
                arr.RemoveAt(idx);
                if (_core != null && _config != null)
                {
                    try
                    {
                        var res = await _core.SaveWindowEnhanceConfigAsync(_config);
                        if (IsValidConfigObject(res) && res is JsonObject saved)
                        {
                            EnsureMonitorsAndZones(saved);
                            _config = saved;
                        }
                    }
                    catch (Exception ex)
                    {
                        App.LogCrash(ex);
                    }
                }
                RebuildGestureList();
            };

            Grid.SetColumn(badge, 0);
            Grid.SetColumn(info, 1);
            Grid.SetColumn(editBtn, 2);
            Grid.SetColumn(delBtn, 3);
            Grid.SetColumn(sw, 4);
            grid.Children.Add(badge);
            grid.Children.Add(info);
            grid.Children.Add(editBtn);
            grid.Children.Add(delBtn);
            grid.Children.Add(sw);

            GestureListPanel.Children.Add(new Border
            {
                Background = Tokens.Brush("CardBrush"),
                BorderBrush = Tokens.Brush("CardStrokeBrush"),
                BorderThickness = new Thickness(1),
                CornerRadius = new CornerRadius(12),
                Padding = new Thickness(12, 8, 12, 8),
                Child = grid,
            });
        }
    }

    // ---- Layout Snapshots ----
    private async void OnCaptureLayoutClicked(object sender, RoutedEventArgs e)
    {
        if (_core == null) return;
        string name = NewLayoutNameBox.Text.Trim();
        string hk = _newLayoutHotkey;
        NewLayoutNameBox.Text = "";
        _newLayoutHotkey = "";
        if (_settings != null) RefreshHotkeyTexts(_settings());
        try
        {
            var res = await _core.CaptureWindowLayoutAsync(name, hk);
            if (IsValidConfigObject(res) && res is JsonObject obj)
            {
                EnsureMonitorsAndZones(obj);
                _config = obj;
                RebuildLayoutsList();
                if (_settings != null) UpdateHotkeyConflicts(_settings());
            }
        }
        catch (Exception ex)
        {
            App.LogCrash(ex);
        }
    }

    private void RebuildLayoutsList()
    {
        LayoutsListPanel.Children.Clear();
        if (_config?["layouts"] is not JsonArray arr || arr.Count == 0)
        {
            LayoutsListPanel.Children.Add(new TextBlock
            {
                Text = Loc.T("No saved layouts yet. Click Capture current layout to snapshot open windows."),
                Style = (Style)Application.Current.Resources["FootnoteStyle"],
                Margin = new Thickness(4, 4, 4, 4),
            });
            return;
        }

        foreach (var n in arr)
        {
            if (n is not JsonObject lo) continue;
            string lid = lo["id"]?.GetValue<string>() ?? "";
            string name = lo["name"]?.GetValue<string>() ?? "";
            string hk = lo["hotkey"]?.GetValue<string>() ?? "";
            string thumb = lo["thumbnailPath"]?.GetValue<string>() ?? "";
            int winCount = lo["entries"] is JsonArray ea ? ea.Count : 0;

            var grid = new Grid { ColumnSpacing = 12 };
            grid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
            grid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
            grid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
            grid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
            grid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });

            var thumbBorder = new Border
            {
                Width = 96,
                Height = 54,
                CornerRadius = new CornerRadius(8),
                Background = Tokens.Brush("PageBrush"),
                BorderBrush = Tokens.Brush("CardStrokeBrush"),
                BorderThickness = new Thickness(1),
            };
            if (!string.IsNullOrEmpty(thumb) && File.Exists(thumb))
            {
                thumbBorder.Child = new Image
                {
                    Source = new BitmapImage(new Uri(thumb)),
                    Stretch = Stretch.UniformToFill,
                };
            }

            var info = new StackPanel { VerticalAlignment = VerticalAlignment.Center, Spacing = 2 };
            info.Children.Add(new TextBlock { Text = name, Style = (Style)Application.Current.Resources["RowTitleStyle"], FontSize = 14 });
            string hkDisp = string.IsNullOrWhiteSpace(hk) ? Loc.T("No shortcut") : hk;
            info.Children.Add(new TextBlock
            {
                Text = Loc.F("{0} windows · {1}", winCount, hkDisp),
                Style = (Style)Application.Current.Resources["FootnoteStyle"],
            });

            string recTag = $"layout:{lid}";
            var hkBtn = new Button
            {
                Tag = recTag,
                Content = _recordingTag == recTag ? Loc.T("Press shortcut... (Esc cancels)") : (string.IsNullOrWhiteSpace(hk) ? Loc.T("Bind shortcut") : hk),
            };
            hkBtn.Click += OnRecordHotkeyClicked;
            hkBtn.PreviewKeyDown += OnHotkeyPreviewKeyDown;

            var restoreBtn = new Button { Content = Loc.T("Restore") };
            restoreBtn.Click += async (_, _) =>
            {
                if (_core != null) await _core.RestoreWindowLayoutAsync(lid);
            };
            var delBtn = new Button { Content = Loc.T("Delete") };
            delBtn.Click += async (_, _) =>
            {
                if (_core == null) return;
                var res = await _core.DeleteWindowLayoutAsync(lid);
                if (IsValidConfigObject(res) && res is JsonObject obj)
                {
                    EnsureMonitorsAndZones(obj);
                    _config = obj;
                    RebuildLayoutsList();
                    if (_settings != null) UpdateHotkeyConflicts(_settings());
                }
            };

            Grid.SetColumn(thumbBorder, 0);
            Grid.SetColumn(info, 1);
            Grid.SetColumn(hkBtn, 2);
            Grid.SetColumn(restoreBtn, 3);
            Grid.SetColumn(delBtn, 4);
            grid.Children.Add(thumbBorder);
            grid.Children.Add(info);
            grid.Children.Add(hkBtn);
            grid.Children.Add(restoreBtn);
            grid.Children.Add(delBtn);

            LayoutsListPanel.Children.Add(new Border
            {
                Background = Tokens.Brush("PageBrush"),
                CornerRadius = new CornerRadius(12),
                Padding = new Thickness(10),
                Child = grid,
            });
        }
    }
}
