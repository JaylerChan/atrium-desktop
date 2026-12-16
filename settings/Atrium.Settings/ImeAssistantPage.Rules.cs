using System.Text.Json.Nodes;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace Atrium.Settings;

public sealed partial class ImeAssistantPage
{
    private void LoadRulesUi()
    {
        if (_config == null)
            return;
        WindowRulesSwitch.IsOn = Bool(_config, "windowRulesEnabled", false);
        HotkeyRulesSwitch.IsOn = Bool(_config, "hotkeyRulesEnabled", false);
        RebuildCustomRulesList();
        RebuildWindowRulesList();
        RebuildHotkeyRulesList();
    }

    private void RebuildCustomRulesList()
    {
        CustomRulesList.Children.Clear();
        if (_config == null)
            return;
        var arr = EnsureArr(EnsureObj(_config, "detection"), "customRules");
        for (int i = 0; i < arr.Count; i++)
        {
            if (arr[i] is not JsonObject item)
                continue;
            int idx = i;
            string summary = $"open={Str(item, "openRule", "*")} | conv={Str(item, "convRule", "*")} -> {Str(item, "state", "CN")}";
            CustomRulesList.Children.Add(BuildRemovableRow(summary, () =>
            {
                arr.RemoveAt(idx);
                CommitAssistantConfigAsync();
                RebuildCustomRulesList();
            }));
        }
    }

    private void OnAddCustomRuleClicked(object s, RoutedEventArgs e)
    {
        if (_config == null)
            return;
        var arr = EnsureArr(EnsureObj(_config, "detection"), "customRules");
        arr.Add(new JsonObject
        {
            ["openRule"] = CustomOpenInput.Text.Trim(),
            ["convRule"] = CustomConvInput.Text.Trim(),
            ["state"] = GetComboTag(CustomStateInput, "CN"),
        });
        CustomOpenInput.Text = "";
        CustomConvInput.Text = "";
        CommitAssistantConfigAsync();
        RebuildCustomRulesList();
    }

    private void RebuildSymFilterList()
    {
        SymFilterList.Children.Clear();
        if (_config == null)
            return;
        var sym = CurrentSymbolConfig();
        bool isWhitelist = Str(sym, "showMode", "blacklist") == "whitelist";
        var arr = EnsureArr(sym, isWhitelist ? "whitelistRules" : "blacklistRules");
        for (int i = 0; i < arr.Count; i++)
        {
            if (arr[i] is not JsonObject item)
                continue;
            int idx = i;
            string cond = Str(item, "condition", "");
            string label = $"{(isWhitelist ? "Allow" : "Hide")}: {Str(item, "process", "*")} [{(string.IsNullOrEmpty(cond) ? "process" : cond)}]";
            SymFilterList.Children.Add(BuildRemovableRow(label, () =>
            {
                arr.RemoveAt(idx);
                CommitAssistantConfigAsync();
                RebuildSymFilterList();
            }));
        }
    }

    private void OnAddSymFilterClicked(object s, RoutedEventArgs e)
    {
        if (_config == null)
            return;
        string proc = SymFilterProcInput.Text.Trim();
        string wc = SymFilterClassInput.Text.Trim();
        string title = SymFilterTitleInput.Text.Trim();
        if (string.IsNullOrEmpty(proc) && string.IsNullOrEmpty(wc) && string.IsNullOrEmpty(title))
            return;
        var sym = CurrentSymbolConfig();
        bool isWhitelist = Str(sym, "showMode", "blacklist") == "whitelist";
        var arr = EnsureArr(sym, isWhitelist ? "whitelistRules" : "blacklistRules");
        arr.Add(new JsonObject
        {
            ["process"] = proc,
            ["condition"] = GetComboTag(SymFilterCondCombo, ""),
            ["windowClass"] = wc,
            ["controlClass"] = "",
            ["title"] = title,
        });
        SymFilterProcInput.Text = "";
        SymFilterClassInput.Text = "";
        SymFilterTitleInput.Text = "";
        CommitAssistantConfigAsync();
        RebuildSymFilterList();
    }

    private void RebuildSymAdvancedList()
    {
        SymAdvancedRulesList.Children.Clear();
        if (_config == null)
            return;
        var sym = CurrentSymbolConfig();
        var winOffs = EnsureArr(sym, "windowOffsets");
        for (int i = 0; i < winOffs.Count; i++)
        {
            if (winOffs[i] is not JsonObject item)
                continue;
            int idx = i;
            string label = $"Offset: {Str(item, "process")} ({Int(item, "offsetX")}, {Int(item, "offsetY")})";
            SymAdvancedRulesList.Children.Add(BuildRemovableRow(label, () =>
            {
                winOffs.RemoveAt(idx);
                CommitAssistantConfigAsync();
                RebuildSymAdvancedList();
            }));
        }
        var caps = EnsureArr(sym, "captureRules");
        for (int i = 0; i < caps.Count; i++)
        {
            if (caps[i] is not JsonObject item)
                continue;
            int idx = i;
            string label = $"Capture: {Str(item, "process")} -> {Str(item, "chain")}";
            SymAdvancedRulesList.Children.Add(BuildRemovableRow(label, () =>
            {
                caps.RemoveAt(idx);
                CommitAssistantConfigAsync();
                RebuildSymAdvancedList();
            }));
        }
    }

    private void OnAddWindowOffsetClicked(object s, RoutedEventArgs e)
    {
        if (_config == null || string.IsNullOrWhiteSpace(WinOffProcInput.Text))
            return;
        var arr = EnsureArr(CurrentSymbolConfig(), "windowOffsets");
        _ = int.TryParse(WinOffXInput.Text, out int ox);
        _ = int.TryParse(WinOffYInput.Text, out int oy);
        arr.Add(new JsonObject
        {
            ["process"] = WinOffProcInput.Text.Trim(),
            ["condition"] = "",
            ["windowClass"] = "",
            ["controlClass"] = "",
            ["title"] = "",
            ["monitorIndex"] = 0,
            ["offsetX"] = ox,
            ["offsetY"] = oy,
        });
        WinOffProcInput.Text = "";
        CommitAssistantConfigAsync();
        RebuildSymAdvancedList();
    }

    private void OnAddCaptureRuleClicked(object s, RoutedEventArgs e)
    {
        if (_config == null || string.IsNullOrWhiteSpace(CaptureProcInput.Text) || string.IsNullOrWhiteSpace(CaptureChainInput.Text))
            return;
        var arr = EnsureArr(CurrentSymbolConfig(), "captureRules");
        arr.Add(new JsonObject
        {
            ["process"] = CaptureProcInput.Text.Trim(),
            ["chain"] = CaptureChainInput.Text.Trim(),
            ["chainOffsets"] = "",
        });
        CaptureProcInput.Text = "";
        CaptureChainInput.Text = "";
        CommitAssistantConfigAsync();
        RebuildSymAdvancedList();
    }

    private void OnRulesSwitchToggled(object s, RoutedEventArgs e)
    {
        if (_suppressUiEvents || _config == null)
            return;
        _config["windowRulesEnabled"] = WindowRulesSwitch.IsOn;
        _config["hotkeyRulesEnabled"] = HotkeyRulesSwitch.IsOn;
        CommitAssistantConfigAsync();
    }

    private void RebuildWindowRulesList()
    {
        WindowRulesList.Children.Clear();
        if (_config == null)
            return;
        var arr = EnsureArr(_config, "windowRules");
        for (int i = 0; i < arr.Count; i++)
        {
            if (arr[i] is not JsonObject item)
                continue;
            int idx = i;
            string cond = Str(item, "condition", "");
            string label = $"{Str(item, "process")} [{(string.IsNullOrEmpty(cond) ? "focus" : cond)}] -> {Str(item, "trigger")}";
            WindowRulesList.Children.Add(BuildRemovableRow(label, () =>
            {
                arr.RemoveAt(idx);
                CommitAssistantConfigAsync();
                RebuildWindowRulesList();
            }));
        }
    }

    private void OnAddWindowRuleClicked(object s, RoutedEventArgs e)
    {
        if (_config == null || string.IsNullOrWhiteSpace(WinRuleProcInput.Text))
            return;
        string cond = GetComboTag(WinRuleCondCombo, "");
        string extra = WinRuleExtraInput.Text.Trim();
        _ = int.TryParse(WinRulePriorityInput.Text, out int prio);
        _ = int.TryParse(extra, out int idleMs);

        var arr = EnsureArr(_config, "windowRules");
        arr.Add(new JsonObject
        {
            ["id"] = Guid.NewGuid().ToString("N")[..8],
            ["enabled"] = true,
            ["process"] = WinRuleProcInput.Text.Trim(),
            ["condition"] = cond,
            ["windowClass"] = cond is "class" or "classAndTitle" ? extra : "",
            ["controlClass"] = "",
            ["title"] = cond == "title" ? extra : "",
            ["trigger"] = GetComboTag(WinRuleTriggerCombo, "switchStateEN-IME"),
            ["idleTimerMs"] = cond == "idleTimer" ? Math.Max(200, idleMs) : 0,
            ["textMonitorRegex"] = cond == "textMonitor" ? extra : "",
            ["hotkeyMonitorSeq"] = cond == "hotkeyMonitor" ? extra : "",
            ["priority"] = prio,
        });
        WinRuleProcInput.Text = "";
        WinRuleExtraInput.Text = "";
        CommitAssistantConfigAsync();
        RebuildWindowRulesList();
    }

    private void RebuildHotkeyRulesList()
    {
        HotkeyRulesList.Children.Clear();
        if (_config == null)
            return;
        var arr = EnsureArr(_config, "hotkeyRules");
        for (int i = 0; i < arr.Count; i++)
        {
            if (arr[i] is not JsonObject item)
                continue;
            int idx = i;
            string proc = Str(item, "process", "");
            string scope = string.IsNullOrEmpty(proc) ? Loc.T("Global") : proc;
            string label = $"{Str(item, "hotkey")} ({scope}) -> {Str(item, "trigger")}";
            HotkeyRulesList.Children.Add(BuildRemovableRow(label, () =>
            {
                arr.RemoveAt(idx);
                CommitAssistantConfigAsync();
                RebuildHotkeyRulesList();
            }));
        }
    }

    private void OnAddHotkeyRuleClicked(object s, RoutedEventArgs e)
    {
        if (_config == null || string.IsNullOrWhiteSpace(HkRuleKeyInput.Text))
            return;
        var arr = EnsureArr(_config, "hotkeyRules");
        arr.Add(new JsonObject
        {
            ["id"] = Guid.NewGuid().ToString("N")[..8],
            ["enabled"] = true,
            ["hotkey"] = HkRuleKeyInput.Text.Trim(),
            ["trigger"] = GetComboTag(HkRuleTriggerCombo, "switchStateCN/EN-IME"),
            ["process"] = HkRuleProcInput.Text.Trim(),
            ["condition"] = "",
            ["windowClass"] = "",
            ["controlClass"] = "",
            ["title"] = "",
        });
        HkRuleKeyInput.Text = "";
        HkRuleProcInput.Text = "";
        CommitAssistantConfigAsync();
        RebuildHotkeyRulesList();
    }

    private static Border BuildRemovableRow(string label, Action onRemove)
    {
        var grid = new Grid { ColumnSpacing = 10 };
        grid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        grid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        var tb = new TextBlock { Text = label, TextWrapping = TextWrapping.Wrap, VerticalAlignment = VerticalAlignment.Center };
        var btn = new Button { Content = Loc.T("Remove") };
        btn.Click += (_, _) => onRemove();
        Grid.SetColumn(btn, 1);
        grid.Children.Add(tb);
        grid.Children.Add(btn);
        return new Border
        {
            Background = Application.Current.Resources["PageBrush"] as Microsoft.UI.Xaml.Media.Brush,
            CornerRadius = new CornerRadius(10),
            Padding = new Thickness(12, 8, 12, 8),
            Child = grid,
        };
    }
}
