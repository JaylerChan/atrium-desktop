using System.Text.Json.Nodes;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Controls.Primitives;

namespace Atrium.Settings;

/// <summary>Full InputTip integration settings page (detection, cursor skins, caret/cursor badges, overlay, border, rules, tools).</summary>
public sealed partial class ImeAssistantPage : UserControl
{
    private static readonly string[] StateKeys = ["CN", "EN", "Caps", "US", "JP", "KR"];

    private Func<BarSettings>? _settings;
    private Func<bool>? _isLoading;
    private Action? _onChanged;
    private Action? _onRefreshPreview;
    private CoreClient? _core;

    private JsonObject? _config;
    private readonly List<string> _cursorPacks = [];
    private readonly List<string> _symbolImages = [];
    private string _userCursorsDir = "";
    private string _userSymbolsDir = "";
    private string _symTarget = "caret";
    private bool _suppressUiEvents;

    private static readonly (string Tag, string Label)[] StateOptionDefs =
    [
        ("CN", "Chinese (CN)"),
        ("EN", "English IME (EN)"),
        ("Caps", "CapsLock"),
        ("US", "English keyboard (US)"),
        ("JP", "Japanese (JP)"),
        ("KR", "Korean (KR)"),
    ];

    private static readonly (string Tag, string Label)[] FilterConditionDefs =
    [
        ("", "Process only"),
        ("title", "Window title"),
        ("class", "Window / control class"),
        ("classAndTitle", "Class and title"),
    ];

    private static readonly (string Tag, string Label)[] WindowConditionDefs =
    [
        ("", "Process only"),
        ("title", "Window title"),
        ("class", "Window / control class"),
        ("classAndTitle", "Class and title"),
        ("idleTimer", "Idle timer (ms)"),
        ("textMonitor", "Text stream regex"),
        ("hotkeyMonitor", "Key sequence monitor"),
    ];

    private static readonly (string Tag, string Label)[] OverlayPositionDefs =
    [
        ("center", "Screen center"),
        ("top", "Screen top"),
        ("bottom", "Screen bottom"),
        ("left", "Screen left"),
        ("right", "Screen right"),
        ("topLeft", "Screen top-left"),
        ("topRight", "Screen top-right"),
        ("bottomLeft", "Screen bottom-left"),
        ("bottomRight", "Screen bottom-right"),
        ("centerWindow", "Window center"),
        ("topWindow", "Window top"),
        ("bottomWindow", "Window bottom"),
        ("leftWindow", "Window left"),
        ("rightWindow", "Window right"),
        ("topLeftWindow", "Window top-left"),
        ("topRightWindow", "Window top-right"),
        ("bottomLeftWindow", "Window bottom-left"),
        ("bottomRightWindow", "Window bottom-right"),
        ("bottomWorkArea", "Work area bottom"),
        ("bottomLeftWorkArea", "Work area bottom-left"),
        ("bottomRightWorkArea", "Work area bottom-right"),
    ];

    private static readonly (string Tag, string Label)[] TriggerOptionDefs =
    [
        ("switchStateCN-IME", "Switch to Chinese (IME)"),
        ("switchStateEN-IME", "Switch to English (IME)"),
        ("switchStateCN/EN-IME", "Toggle CN / EN (IME)"),
        ("switchStateCN-LShift", "Switch to Chinese (LShift)"),
        ("switchStateEN-LShift", "Switch to English (LShift)"),
        ("switchStateCN/EN-LShift", "Toggle CN / EN (LShift)"),
        ("switchStateCN-RShift", "Switch to Chinese (RShift)"),
        ("switchStateEN-RShift", "Switch to English (RShift)"),
        ("switchStateCN/EN-RShift", "Toggle CN / EN (RShift)"),
        ("switchStateCN-CtrlSpace", "Switch to Chinese (Ctrl+Space)"),
        ("switchStateEN-CtrlSpace", "Switch to English (Ctrl+Space)"),
        ("switchStateCN/EN-CtrlSpace", "Toggle CN / EN (Ctrl+Space)"),
        ("switchStateCaps-CapsLock", "Enable CapsLock"),
        ("switchKeyboardCN", "Keyboard layout: Chinese"),
        ("switchKeyboardUS", "Keyboard layout: English US"),
        ("switchKeyboardJP", "Keyboard layout: Japanese"),
        ("switchKeyboardJPHiragana", "Japanese: Hiragana"),
        ("switchKeyboardJPKatakana", "Japanese: Katakana"),
        ("switchKeyboardJPHalfKana", "Japanese: Half Katakana"),
        ("switchKeyboardJPFullAlpha", "Japanese: Full Alphanumeric"),
        ("switchKeyboardJPHalfAlpha", "Japanese: Half Alphanumeric"),
        ("switchKeyboardKR", "Keyboard layout: Korean"),
        ("switchKeyboardKRHangul", "Korean: Hangul"),
        ("switchKeyboardKRAlpha", "Korean: Alphanumeric"),
        ("ignoreStateSwitch", "Ignore state auto-switch"),
        ("ignoreKeyboardSwitch", "Ignore keyboard auto-switch"),
        ("toggleWindowTop", "Toggle window topmost"),
        ("setWindowTop", "Set window topmost"),
        ("cancelWindowTop", "Unpin window topmost"),
        ("toggle", "Pause / Resume assistant"),
        ("pause", "Pause assistant"),
        ("resume", "Resume assistant"),
        ("showStateCode", "Toggle state code badge"),
        ("showCaptureMode", "Toggle caret capture badge"),
    ];

    public ImeAssistantPage()
    {
        InitializeComponent();
        _suppressUiEvents = true;
        try
        {
            TimeoutSlider.Minimum = 30;
            TimeoutSlider.Maximum = 2000;
            TimeoutSlider.StepFrequency = 10;

            SymHideDelaySlider.Minimum = 0;
            SymHideDelaySlider.Maximum = 10000;
            SymHideDelaySlider.StepFrequency = 100;

            OverlayHideDelaySlider.Minimum = 0;
            OverlayHideDelaySlider.Maximum = 10000;
            OverlayHideDelaySlider.StepFrequency = 100;

            PopulateFixedCombos();
        }
        finally
        {
            _suppressUiEvents = false;
        }
    }

    internal void Bind(Func<BarSettings> settings, Func<bool> isLoading, Action onChanged, CoreClient core, Action onRefreshPreview)
    {
        _settings = settings;
        _isLoading = isLoading;
        _onChanged = onChanged;
        _core = core;
        _onRefreshPreview = onRefreshPreview;
    }

    internal void Load(BarSettings s)
    {
        _suppressUiEvents = true;
        try
        {
            TaskbarImeSwitch.IsOn = s.ImeStatus;
            ImeBubbleSwitch.IsOn = s.ImeBubble;
            ImeBubbleSwitch.IsEnabled = s.ImeStatus;
            ImeAssistantMasterSwitch.IsOn = s.ImeAssistantEnabled;
            UpdateAssistantBodyState(s.ImeAssistantEnabled);
        }
        finally
        {
            _suppressUiEvents = false;
        }
    }

    internal async void RefreshFromCore()
    {
        if (_core == null)
            return;

        try
        {
            var node = await _core.GetImeAssistantConfigAsync();
            if (node is JsonObject root && root["op"]?.GetValue<string>() == "ok")
            {
                ApplyCorePayload(root);
                return;
            }
        }
        catch (Exception) { }

        LiveStateHeadline.Text = "--";
        LiveStateDetail.Text = Loc.T("Atrium core is offline or IME assistant unavailable");
        await LoadLocalOfflineConfigAsync();
    }

    private void ApplyCorePayload(JsonObject root)
    {
        _suppressUiEvents = true;
        try
        {
            string state = root["state"]?.GetValue<string>() ?? "EN";
            bool paused = root["paused"]?.GetValue<bool>() ?? false;
            int openStatus = root["openStatus"]?.GetValue<int>() ?? 0;
            int convMode = root["conversionMode"]?.GetValue<int>() ?? 0;
            string captureMode = root["captureMode"]?.GetValue<string>() ?? "";
            bool pickerVisible = root["pickerVisible"]?.GetValue<bool>() ?? false;

            LiveStateHeadline.Text = paused ? $"{state} · {Loc.T("Paused")}" : state;
            LiveStateDetail.Text = string.IsNullOrEmpty(captureMode)
                ? Loc.F("openStatus={0} · conversionMode={1}", openStatus, convMode)
                : Loc.F("openStatus={0} · conversionMode={1} · Caret={2}", openStatus, convMode, captureMode);
            PauseResumeBtn.Content = Loc.T(paused ? "Resume" : "Pause");
            OpenPickerBtn.Content = Loc.T(pickerVisible ? "Close picker" : "Window picker");

            _cursorPacks.Clear();
            if (root["cursorPacks"] is JsonArray packs)
            {
                foreach (var p in packs)
                {
                    if (p is JsonValue pv && pv.TryGetValue(out string? pn) && !string.IsNullOrWhiteSpace(pn))
                        _cursorPacks.Add(pn);
                }
            }

            _symbolImages.Clear();
            if (root["symbolImages"] is JsonArray imgs)
            {
                foreach (var img in imgs)
                {
                    if (img is JsonValue iv && iv.TryGetValue(out string? im) && !string.IsNullOrWhiteSpace(im))
                        _symbolImages.Add(im);
                }
            }

            _userCursorsDir = root["userCursorsDir"]?.GetValue<string>() ?? _userCursorsDir;
            _userSymbolsDir = root["userSymbolsDir"]?.GetValue<string>() ?? _userSymbolsDir;

            if (root["config"] is JsonObject cfg)
            {
                _config = cfg.DeepClone().AsObject();
                PopulateAllConfigUi();
            }

            RebuildKeyStatsUi(root);
        }
        finally
        {
            _suppressUiEvents = false;
        }
    }

    private async Task LoadLocalOfflineConfigAsync()
    {
        string path = Path.Combine(CoreClient.DataDirectory, "ime_assistant.json");
        try
        {
            if (!File.Exists(path))
                return;
            string text = await File.ReadAllTextAsync(path);
            if (JsonNode.Parse(text) is JsonObject cfg)
            {
                _suppressUiEvents = true;
                try
                {
                    _config = cfg;
                    PopulateAllConfigUi();
                }
                finally
                {
                    _suppressUiEvents = false;
                }
            }
        }
        catch (IOException) { }
    }

    private void PopulateFixedCombos()
    {
        SetComboItems(DetectionModeCombo, [("general", "General (adaptive)"), ("custom", "Custom rule table")]);
        SetComboItems(BaseStateCombo, [("EN", "English (EN)"), ("CN", "Chinese (CN)")]);
        SetComboItems(SwitchMethodCombo, [("IME", "IME API"), ("LShift", "Left Shift"), ("RShift", "Right Shift"), ("CtrlSpace", "Ctrl+Space")]);
        SetComboItems(CustomStateInput, [("CN", "Chinese (CN)"), ("EN", "English (EN)")]);

        SetComboItems(SymTypeCombo, [("0", "Off"), ("4", "Liquid Glass pill"), ("3", "Text badge"), ("2", "Color shape"), ("1", "Picture")]);
        SetComboItems(SymOriginYCombo, [("below", "Below caret"), ("above", "Above caret")]);
        SetComboItems(SymCornerCombo, [("3", "Small round"), ("2", "Round"), ("1", "Sharp")]);
        SetComboItems(SymShowModeCombo, [("blacklist", "Blacklist (exclude)"), ("whitelist", "Whitelist (only)")]);
        SetComboItems(SymStateSelectCombo, StateOptionDefs);
        SetComboItems(SymFilterCondCombo, FilterConditionDefs);

        SetComboItems(OverlayAnimCombo, [("1", "Fade"), ("2", "Slide"), ("0", "None")]);
        SetComboItems(OverlayCornerCombo, [("2", "Round"), ("3", "Small round"), ("1", "Sharp")]);
        SetComboItems(OverlayShowModeCombo, [("blacklist", "Blacklist (exclude)"), ("whitelist", "Whitelist (only)")]);
        SetComboItems(OverlayStateCombo, StateOptionDefs);
        SetComboItems(OvPosCombo, OverlayPositionDefs);

        SetComboItems(BorderShowModeCombo, [("blacklist", "Blacklist (exclude)"), ("whitelist", "Whitelist (only)")]);
        SetComboItems(BorderStateCombo, StateOptionDefs);

        SetComboItems(WinRuleCondCombo, WindowConditionDefs);
        SetComboItems(WinRuleTriggerCombo, TriggerOptionDefs);
        SetComboItems(HkRuleTriggerCombo, TriggerOptionDefs);
    }

    private void PopulateAllConfigUi()
    {
        if (_config == null)
            return;

        if (_config["detection"] is JsonObject det)
        {
            SelectComboTag(DetectionModeCombo, Str(det, "mode", "general"));
            SelectComboTag(BaseStateCombo, Str(det, "baseState", "EN"));
            SelectComboTag(SwitchMethodCombo, Str(det, "defaultSwitchMethod", "IME"));
            int timeout = Int(det, "timeoutMs", 200);
            TimeoutSlider.Value = timeout;
            TimeoutValueText.Text = $"{timeout} ms";
            KeepCapsStateSwitch.IsOn = Bool(det, "keepCapsLockWhenStateSwitch", false);
            KeepCapsKbdSwitch.IsOn = Bool(det, "keepCapsLockWhenKeyboardSwitch", false);
            ExportStateSwitch.IsOn = Bool(det, "exportStateEnabled", false);
            DebugStateSwitch.IsOn = Bool(det, "debugStateCodeEnabled", false);
            DebugCaptureSwitch.IsOn = Bool(det, "debugCaptureModeEnabled", false);
            ExportPathBox.Text = Str(det, "exportStatePath", "");
        }

        LoadCursorThemeUi();
        LoadSymbolUi();
        LoadOverlayUi();
        LoadBorderUi();
        LoadRulesUi();
        KeyStatsSwitch.IsOn = Bool(_config, "keyStatsEnabled", false);
    }

    private void UpdateAssistantBodyState(bool enabled)
    {
        AssistantBody.Opacity = enabled ? 1.0 : 0.45;
        AssistantBody.IsHitTestVisible = enabled;
    }

    private async void CommitAssistantConfigAsync()
    {
        if (_config == null || _suppressUiEvents)
            return;
        if (_core != null)
        {
            try
            {
                var res = await _core.SaveImeAssistantConfigAsync(_config);
                if (res is JsonObject root && root["op"]?.GetValue<string>() == "ok")
                {
                    if (root["config"] is JsonObject savedCfg)
                        _config = savedCfg.DeepClone().AsObject();
                    return;
                }
            }
            catch (Exception) { }
        }

        string path = Path.Combine(CoreClient.DataDirectory, "ime_assistant.json");
        try
        {
            Directory.CreateDirectory(Path.GetDirectoryName(path)!);
            await File.WriteAllTextAsync(path, _config.ToJsonString());
        }
        catch (IOException) { }
    }

    private void OnBarImeToggled(object s, RoutedEventArgs e)
    {
        if (_suppressUiEvents || _isLoading?.Invoke() == true || _settings == null)
            return;
        var st = _settings();
        st.ImeStatus = TaskbarImeSwitch.IsOn;
        ImeBubbleSwitch.IsEnabled = st.ImeStatus;
        _onChanged?.Invoke();
        _onRefreshPreview?.Invoke();
    }

    private void OnImeBubbleToggled(object s, RoutedEventArgs e)
    {
        if (_suppressUiEvents || _isLoading?.Invoke() == true || _settings == null)
            return;
        _settings().ImeBubble = ImeBubbleSwitch.IsOn;
        _onChanged?.Invoke();
        _onRefreshPreview?.Invoke();
    }

    private void OnMasterAssistantToggled(object s, RoutedEventArgs e)
    {
        if (_suppressUiEvents || _isLoading?.Invoke() == true || _settings == null)
            return;
        bool on = ImeAssistantMasterSwitch.IsOn;
        _settings().ImeAssistantEnabled = on;
        UpdateAssistantBodyState(on);
        _onChanged?.Invoke();
    }

    private async void OnPauseResumeClicked(object s, RoutedEventArgs e)
    {
        if (_core == null)
            return;
        await _core.ToggleImePauseAsync();
        await Task.Delay(80);
        RefreshFromCore();
    }

    private async void OnTogglePickerClicked(object s, RoutedEventArgs e)
    {
        if (_core == null)
            return;
        await _core.ToggleImePickerAsync();
        await Task.Delay(80);
        RefreshFromCore();
    }

    private void OnRefreshClicked(object s, RoutedEventArgs e) => RefreshFromCore();

    private void OnDetectionOptionChanged(object s, SelectionChangedEventArgs e)
    {
        if (_suppressUiEvents || _config?["detection"] is not JsonObject det)
            return;
        det["mode"] = GetComboTag(DetectionModeCombo, "general");
        det["baseState"] = GetComboTag(BaseStateCombo, "EN");
        det["defaultSwitchMethod"] = GetComboTag(SwitchMethodCombo, "IME");
        CommitAssistantConfigAsync();
    }

    private void OnTimeoutChanged(object s, RangeBaseValueChangedEventArgs e)
    {
        int val = (int)Math.Round(TimeoutSlider.Value);
        TimeoutValueText.Text = $"{val} ms";
        if (_suppressUiEvents || _config?["detection"] is not JsonObject det)
            return;
        det["timeoutMs"] = val;
        CommitAssistantConfigAsync();
    }

    private void OnDetectionSwitchToggled(object s, RoutedEventArgs e)
    {
        if (_suppressUiEvents || _config?["detection"] is not JsonObject det)
            return;
        det["keepCapsLockWhenStateSwitch"] = KeepCapsStateSwitch.IsOn;
        det["keepCapsLockWhenKeyboardSwitch"] = KeepCapsKbdSwitch.IsOn;
        det["exportStateEnabled"] = ExportStateSwitch.IsOn;
        det["debugStateCodeEnabled"] = DebugStateSwitch.IsOn;
        det["debugCaptureModeEnabled"] = DebugCaptureSwitch.IsOn;
        CommitAssistantConfigAsync();
    }

    private void OnExportPathLostFocus(object s, RoutedEventArgs e)
    {
        if (_suppressUiEvents || _config?["detection"] is not JsonObject det)
            return;
        det["exportStatePath"] = ExportPathBox.Text.Trim();
        CommitAssistantConfigAsync();
    }

    private static JsonObject EnsureObj(JsonObject parent, string key)
    {
        if (parent[key] is JsonObject o)
            return o;
        o = [];
        parent[key] = o;
        return o;
    }

    private static JsonArray EnsureArr(JsonObject parent, string key)
    {
        if (parent[key] is JsonArray a)
            return a;
        a = [];
        parent[key] = a;
        return a;
    }

    private static string Str(JsonObject o, string k, string def = "") =>
        o[k] is JsonValue v && v.TryGetValue(out string? s) ? s : def;

    private static bool Bool(JsonObject o, string k, bool def = false) =>
        o[k] is JsonValue v && v.TryGetValue(out bool b) ? b : def;

    private static int Int(JsonObject o, string k, int def = 0) =>
        o[k] is JsonValue v && v.TryGetValue(out int n) ? n : (o[k] is JsonValue vd && vd.TryGetValue(out double d) ? (int)Math.Round(d) : def);

    private static void SetComboItems(ComboBox box, IEnumerable<(string Tag, string Label)> items, bool localizeLabels = true)
    {
        box.Items.Clear();
        foreach (var (tag, label) in items)
            box.Items.Add(new ComboBoxItem { Tag = tag, Content = localizeLabels ? Loc.T(label) : label });
    }

    private static void SelectComboTag(ComboBox box, string tag)
    {
        for (int i = 0; i < box.Items.Count; i++)
        {
            if (box.Items[i] is ComboBoxItem item &&
                string.Equals(item.Tag as string ?? "", tag, StringComparison.OrdinalIgnoreCase))
            {
                box.SelectedIndex = i;
                return;
            }
        }
        if (box.Items.Count > 0)
            box.SelectedIndex = 0;
    }

    private static string GetComboTag(ComboBox box, string fallback = "") =>
        box.SelectedItem is ComboBoxItem item ? (item.Tag as string ?? fallback) : fallback;
}
