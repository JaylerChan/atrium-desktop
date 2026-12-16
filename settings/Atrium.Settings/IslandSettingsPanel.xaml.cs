using System.Collections.ObjectModel;
using System.Text.Json.Nodes;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace Atrium.Settings;

public sealed class MailAccountVm
{
    public string Id { get; init; } = "";
    public string ProviderLabel { get; init; } = "";
    public string Email { get; init; } = "";
    public string Status { get; init; } = "";
}

public sealed class CliModelVm
{
    public string Id { get; init; } = "";
    public string Label { get; init; } = "";
}

/// <summary>Dynamic Island module settings, LLM_in_Work local CLI picker, Claude hooks, and Direct Mail manager.</summary>
public sealed partial class IslandSettingsPanel : UserControl
{
    private Func<BarSettings>? _settings;
    private Func<bool>? _isLoading;
    private Action? _onChanged;
    private CoreClient? _client;
    private bool _syncing;
    private bool _probedOnce;
    private bool _refreshingModels;
    private bool _claudeHooksInstalled;
    private string _mailProvider = "qq";
    private JsonObject? _cliCatalog;
    private readonly ObservableCollection<MailAccountVm> _mailAccounts = [];
    private readonly ObservableCollection<CliModelVm> _models = [];

    public IslandSettingsPanel()
    {
        InitializeComponent();
        ModelCombo.ItemsSource = _models;
        MailAccountsList.ItemsSource = _mailAccounts;
        MailProvQq.IsChecked = true;
        MailProviderUi("qq");
    }

    internal void Bind(Func<BarSettings> settings, Func<bool> isLoading, Action onChanged, CoreClient client)
    {
        _settings = settings;
        _isLoading = isLoading;
        _onChanged = onChanged;
        _client = client;
        InlineTransitShelf.Bind(settings, isLoading, onChanged, client);
    }

    private bool IsBusy() => (_isLoading?.Invoke() ?? false) || _syncing;

    internal void Load(BarSettings s)
    {
        _syncing = true;
        try
        {
            TranslateEnabledSwitch.IsOn = s.IslandTranslateEnabled;
            TranslateOptionsPanel.Opacity = s.IslandTranslateEnabled ? 1 : 0.45;
            TranslateOptionsPanel.IsHitTestVisible = s.IslandTranslateEnabled;

            (s.IslandTranslateCli switch
            {
                "claude" => CliClaude,
                "codex" => CliCodex,
                "agy" => CliAgy,
                "grok" => CliGrok,
                _ => CliCodebuddy,
            }).IsChecked = true;

            (s.IslandTranslateEffort switch
            {
                "medium" => EffortMedium,
                "high" => EffortHigh,
                "xhigh" => EffortXHigh,
                "max" => EffortMax,
                _ => EffortLow,
            }).IsChecked = true;

            PrewarmSwitch.IsOn = s.IslandTranslatePrewarm;
            PrewarmSwitch.IsEnabled = s.IslandTranslateCli == "codebuddy";

            (s.IslandTranslateTarget switch
            {
                "zh-CN" => TargetZh,
                "en" => TargetEn,
                _ => TargetAuto,
            }).IsChecked = true;

            ClipboardSwitch.IsOn = s.IslandClipboardEnabled;
            ClipboardMaxBox.Value = s.IslandClipboardMax;
            (s.IslandClipboardRetentionDays switch
            {
                0 => ClipKeepNever,
                1 => ClipKeep1d,
                30 => ClipKeep30d,
                _ => ClipKeep7d,
            }).IsChecked = true;
            ScreenshotSwitch.IsOn = s.IslandScreenshotEnabled;
            AgentMonitorSwitch.IsOn = s.IslandAgentEnabled;
            MailSwitch.IsOn = s.IslandMailEnabled;
            MailProxyBox.Text = s.IslandMailProxy;
            OffWorkBox.Text = s.IslandOffWorkTime;

            PopulateModelsForCurrentCli(s);
            InlineTransitShelf.Load(s);
        }
        finally
        {
            _syncing = false;
        }
    }

    internal void EnsureModelsLoaded()
    {
        _ = EnsureModelsAndStateLoadedAsync();
        InlineTransitShelf.RefreshFromCore();
        InlineTransitShelf.RefreshTailscale();
    }

    private async Task EnsureModelsAndStateLoadedAsync()
    {
        await RefreshAgentAndMailStateAsync();
        if (!_probedOnce) await RefreshModelsAsync(false);
    }

    private async Task RefreshAgentAndMailStateAsync()
    {
        if (_client == null || !_client.Connected) return;
        var agent = await _client.GetAgentStatusAsync();
        if (agent?["op"]?.GetValue<string>() == "ok")
        {
            _claudeHooksInstalled = agent["claudeHooks"]?.GetValue<bool>() ?? false;
            UpdateClaudeHookUi();
        }
        var mail = await _client.GetMailAccountsAsync();
        PopulateMailAccounts(mail);
    }

    private void UpdateClaudeHookUi()
    {
        ClaudeHookStatusText.Text = _claudeHooksInstalled
            ? Loc.T("Claude Code hooks installed (interactive Allow/Deny enabled)")
            : Loc.T("Claude Code hooks not installed (read-only session scan active)");
        ClaudeHookButton.Content = _claudeHooksInstalled ? Loc.T("Remove hooks") : Loc.T("Install Claude hooks");
    }

    private void PopulateMailAccounts(JsonNode? node)
    {
        _mailAccounts.Clear();
        if (node?["op"]?.GetValue<string>() != "ok" || node["accounts"] is not JsonArray arr) return;
        foreach (var item in arr)
        {
            if (item is not JsonObject o) continue;
            string prov = o["provider"]?.GetValue<string>() ?? "custom";
            _mailAccounts.Add(new MailAccountVm
            {
                Id = o["id"]?.GetValue<string>() ?? "",
                ProviderLabel = prov switch { "qq" => "QQ", "163" => "163", "gmail" => "Gmail", _ => Loc.T("Custom") },
                Email = o["email"]?.GetValue<string>() ?? "",
                Status = o["status"]?.GetValue<string>() ?? "",
            });
        }
    }

    private async Task RefreshModelsAsync(bool force)
    {
        if (_refreshingModels) return;
        if (_client == null || !_client.Connected)
        {
            ModelStatusText.Text = Loc.T("Start Atrium to auto-detect local CLIs and models.");
            return;
        }
        _refreshingModels = true;
        RefreshModelsButton.IsEnabled = false;
        ModelStatusText.Text = Loc.T("Probing local CLIs and model catalogs…");
        try
        {
            var reply = await _client.GetCliModelsAsync(force);
            if (reply?["op"]?.GetValue<string>() == "ok" && reply["clis"] is JsonObject clis)
            {
                _cliCatalog = clis;
                _probedOnce = true;
                if (_settings != null)
                {
                    _syncing = true;
                    try { PopulateModelsForCurrentCli(_settings()); }
                    finally { _syncing = false; }
                }
            }
            else
            {
                ModelStatusText.Text = Loc.T("Could not probe local CLIs. Check that Atrium is running.");
            }
        }
        finally
        {
            _refreshingModels = false;
            RefreshModelsButton.IsEnabled = true;
        }
    }

    private void PopulateModelsForCurrentCli(BarSettings s)
    {
        _models.Clear();
        string backend = s.IslandTranslateCli;
        if (_cliCatalog?[backend] is JsonObject info)
        {
            bool avail = info["available"]?.GetValue<bool>() ?? false;
            string ver = info["version"]?.GetValue<string>() ?? "";
            string source = info["source"]?.GetValue<string>() ?? "";
            CliVersionText.Text = avail ? (string.IsNullOrEmpty(ver) ? Loc.T("Ready") : $"v{ver}") : Loc.T("Not installed");

            var models = info["models"] as JsonArray;
            CliModelVm? match = null;
            if (models != null)
            {
                foreach (var node in models)
                {
                    if (node is not JsonObject mo) continue;
                    string id = mo["id"]?.GetValue<string>() ?? "";
                    string label = mo["label"]?.GetValue<string>() ?? id;
                    if (string.IsNullOrEmpty(id)) continue;
                    string displayLabel = label == "Default" ? Loc.T("Default") : label;
                    var item = new CliModelVm { Id = id, Label = displayLabel };
                    _models.Add(item);
                    if (string.Equals(id, s.IslandTranslateModel, StringComparison.Ordinal))
                        match = item;
                }
            }
            if (_models.Count == 0)
            {
                var defItem = new CliModelVm { Id = "(default)", Label = Loc.T("Default") };
                _models.Add(defItem);
                if (string.IsNullOrEmpty(s.IslandTranslateModel) || s.IslandTranslateModel == "(default)")
                    match = defItem;
            }
            if (match == null && !string.IsNullOrEmpty(s.IslandTranslateModel) && s.IslandTranslateModel != "(default)")
            {
                var fallback = new CliModelVm { Id = s.IslandTranslateModel, Label = s.IslandTranslateModel };
                _models.Add(fallback);
                match = fallback;
            }
            if (match != null)
                ModelCombo.SelectedItem = match;
            else if (_models.Count > 0)
                ModelCombo.SelectedIndex = 0;

            int count = models?.Count ?? 0;
            ModelStatusText.Text = !avail
                ? Loc.F("{0} CLI was not found on PATH.", backend)
                : source == "probe-failed"
                    ? Loc.T("CLI detected, but model list could not be loaded. Click Refresh models to retry.")
                    : Loc.F("Detected {0} model option(s) automatically (zero-token probe).", count);
        }
        else
        {
            CliVersionText.Text = "";
            string id = string.IsNullOrEmpty(s.IslandTranslateModel) ? "(default)" : s.IslandTranslateModel;
            var item = new CliModelVm { Id = id, Label = id == "(default)" ? Loc.T("Default") : id };
            _models.Add(item);
            ModelCombo.SelectedItem = item;
            if (string.IsNullOrEmpty(ModelStatusText.Text))
                ModelStatusText.Text = Loc.T("Click Refresh models to auto-detect local CLIs.");
        }
    }

    private void MailProviderUi(string provider)
    {
        _mailProvider = provider;
        if (MailCustomPanel is null || MailUseProxyCheck is null)
            return;
        MailCustomPanel.Visibility = provider == "custom" ? Visibility.Visible : Visibility.Collapsed;
        MailUseProxyCheck.IsChecked = provider == "gmail";
    }

    private JsonObject BuildMailAccountJson() => new()
    {
        ["provider"] = _mailProvider,
        ["email"] = MailEmailBox.Text.Trim(),
        ["password"] = MailPasswordBox.Password,
        ["imapHost"] = MailImapHostBox.Text.Trim(),
        ["imapPort"] = 993,
        ["smtpHost"] = MailSmtpHostBox.Text.Trim(),
        ["smtpPort"] = 465,
        ["useProxy"] = MailUseProxyCheck.IsChecked == true,
    };

    private void OnTranslateEnabledToggled(object sender, RoutedEventArgs e)
    {
        if (IsBusy() || _settings == null) return;
        _settings().IslandTranslateEnabled = TranslateEnabledSwitch.IsOn;
        TranslateOptionsPanel.Opacity = TranslateEnabledSwitch.IsOn ? 1 : 0.45;
        TranslateOptionsPanel.IsHitTestVisible = TranslateEnabledSwitch.IsOn;
        _onChanged?.Invoke();
    }

    private void OnCliChecked(object sender, RoutedEventArgs e)
    {
        if (IsBusy() || _settings == null || sender is not RadioButton { Tag: string cli }) return;
        var s = _settings();
        if (s.IslandTranslateCli == cli) return;
        s.IslandTranslateCli = cli;
        s.IslandTranslateModel = "(default)";
        PrewarmSwitch.IsEnabled = cli == "codebuddy";
        _syncing = true;
        try { PopulateModelsForCurrentCli(s); }
        finally { _syncing = false; }
        _onChanged?.Invoke();
        bool needProbe = _cliCatalog?[cli] is not JsonObject info
            || info["source"]?.GetValue<string>() == "probe-failed";
        if (needProbe && !_refreshingModels)
            _ = RefreshModelsAsync(true);
    }

    private void OnModelSelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (IsBusy() || _settings == null) return;
        if (ModelCombo.SelectedItem is CliModelVm { Id: string modelId } && !string.IsNullOrEmpty(modelId))
        {
            _settings().IslandTranslateModel = modelId;
            _onChanged?.Invoke();
        }
    }

    private void OnRefreshModelsClicked(object sender, RoutedEventArgs e) => _ = RefreshModelsAsync(true);

    private void OnEffortChecked(object sender, RoutedEventArgs e)
    {
        if (IsBusy() || _settings == null || sender is not RadioButton { Tag: string effort }) return;
        _settings().IslandTranslateEffort = effort;
        _onChanged?.Invoke();
    }

    private void OnPrewarmToggled(object sender, RoutedEventArgs e)
    {
        if (IsBusy() || _settings == null) return;
        _settings().IslandTranslatePrewarm = PrewarmSwitch.IsOn;
        _onChanged?.Invoke();
    }

    private void OnTargetChecked(object sender, RoutedEventArgs e)
    {
        if (IsBusy() || _settings == null || sender is not RadioButton { Tag: string target }) return;
        _settings().IslandTranslateTarget = target;
        _onChanged?.Invoke();
    }

    private async void OnOpenTranslateClicked(object sender, RoutedEventArgs e)
    {
        if (_client == null || !_client.Connected)
        {
            ModelStatusText.Text = Loc.T("Start Atrium to open the quick translator.");
            return;
        }
        await _client.OpenTranslateAsync();
    }

    private async void OnOpenClipboardClicked(object sender, RoutedEventArgs e)
    {
        if (_client != null && _client.Connected)
            await _client.OpenClipboardAsync();
    }

    private async void OnOpenScreenshotClicked(object sender, RoutedEventArgs e)
    {
        if (_client != null && _client.Connected)
            await _client.OpenScreenshotAsync();
    }

    private async void OnOpenWorkspaceClicked(object sender, RoutedEventArgs e)
    {
        if (_client != null && _client.Connected)
            await _client.OpenWorkspaceAsync();
    }

    private async void OnClaudeHookButtonClicked(object sender, RoutedEventArgs e)
    {
        if (_client == null || !_client.Connected)
        {
            ClaudeHookStatusText.Text = Loc.T("Start Atrium to configure Claude Code hooks.");
            return;
        }
        ClaudeHookButton.IsEnabled = false;
        try
        {
            var reply = await _client.SetAgentHooksAsync("claude", !_claudeHooksInstalled);
            if (reply?["op"]?.GetValue<string>() == "ok")
            {
                _claudeHooksInstalled = reply["claudeHooks"]?.GetValue<bool>() ?? !_claudeHooksInstalled;
                UpdateClaudeHookUi();
            }
            else
            {
                ClaudeHookStatusText.Text = reply?["message"]?.GetValue<string>() ?? Loc.T("Hook update failed.");
            }
        }
        finally
        {
            ClaudeHookButton.IsEnabled = true;
        }
    }

    private void OnModuleSwitchToggled(object sender, RoutedEventArgs e)
    {
        if (IsBusy() || _settings == null) return;
        var s = _settings();
        s.IslandClipboardEnabled = ClipboardSwitch.IsOn;
        s.IslandScreenshotEnabled = ScreenshotSwitch.IsOn;
        s.IslandAgentEnabled = AgentMonitorSwitch.IsOn;
        s.IslandMailEnabled = MailSwitch.IsOn;
        _onChanged?.Invoke();
    }

    private void OnClipRetentionChecked(object sender, RoutedEventArgs e)
    {
        if (IsBusy() || _settings == null || sender is not RadioButton { Tag: string tag } || !int.TryParse(tag, out int days)) return;
        _settings().IslandClipboardRetentionDays = days;
        _onChanged?.Invoke();
    }

    private void OnClipboardMaxChanged(NumberBox sender, NumberBoxValueChangedEventArgs args)
    {
        if (IsBusy() || _settings == null || double.IsNaN(args.NewValue) || !double.IsFinite(args.NewValue)) return;
        _settings().IslandClipboardMax = Math.Clamp((int)Math.Round(args.NewValue, MidpointRounding.AwayFromZero), 20, 1000);
        _onChanged?.Invoke();
    }

    private void OnClipboardMaxLostFocus(object sender, RoutedEventArgs e)
    {
        if (_settings == null) return;
        if (double.IsNaN(ClipboardMaxBox.Value) || !double.IsFinite(ClipboardMaxBox.Value))
            ClipboardMaxBox.Value = _settings().IslandClipboardMax;
    }

    private void OnMailProxyChanged(object sender, TextChangedEventArgs e)
    {
        if (IsBusy() || _settings == null) return;
        _settings().IslandMailProxy = MailProxyBox.Text.Trim();
        _onChanged?.Invoke();
    }

    private void OnMailProviderChecked(object sender, RoutedEventArgs e)
    {
        if (sender is RadioButton { Tag: string prov })
            MailProviderUi(prov);
    }

    private async void OnTestMailClicked(object sender, RoutedEventArgs e)
    {
        if (_client == null || !_client.Connected)
        {
            MailStatusText.Text = Loc.T("Start Atrium first.");
            return;
        }
        TestMailButton.IsEnabled = false;
        MailStatusText.Text = Loc.T("Testing IMAPS (993) connection…");
        try
        {
            var r = await _client.TestMailAccountAsync(BuildMailAccountJson());
            MailStatusText.Text = r?["message"]?.GetValue<string>() ?? Loc.T("Connection test failed.");
        }
        finally
        {
            TestMailButton.IsEnabled = true;
        }
    }

    private async void OnSaveMailClicked(object sender, RoutedEventArgs e)
    {
        if (_client == null || !_client.Connected)
        {
            MailStatusText.Text = Loc.T("Start Atrium first.");
            return;
        }
        SaveMailButton.IsEnabled = false;
        try
        {
            var r = await _client.SaveMailAccountAsync(BuildMailAccountJson());
            if (r?["op"]?.GetValue<string>() == "ok")
            {
                MailPasswordBox.Password = "";
                MailStatusText.Text = Loc.T("Account saved.");
                PopulateMailAccounts(r);
            }
            else
            {
                MailStatusText.Text = r?["message"]?.GetValue<string>() ?? Loc.T("Could not save account.");
            }
        }
        finally
        {
            SaveMailButton.IsEnabled = true;
        }
    }

    private async void OnSyncMailClicked(object sender, RoutedEventArgs e)
    {
        if (_client == null || !_client.Connected) return;
        var r = await _client.SyncMailAsync();
        PopulateMailAccounts(r);
    }

    private async void OnDeleteMailAccountClicked(object sender, RoutedEventArgs e)
    {
        if (_client == null || !_client.Connected || sender is not Button { Tag: string id } || string.IsNullOrEmpty(id)) return;
        var r = await _client.DeleteMailAccountAsync(id);
        PopulateMailAccounts(r);
    }

    private void OnOffWorkLostFocus(object sender, RoutedEventArgs e)
    {
        if (IsBusy() || _settings == null) return;
        string norm = BarSettings.NormalizeOffWorkTime(OffWorkBox.Text.Trim());
        if (OffWorkBox.Text != norm)
            OffWorkBox.Text = norm;
        if (_settings().IslandOffWorkTime != norm)
        {
            _settings().IslandOffWorkTime = norm;
            _onChanged?.Invoke();
        }
    }
}
