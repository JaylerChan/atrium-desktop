using System.Globalization;
using System.Text.Json.Nodes;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Input;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Shapes;
using Windows.Foundation;
using ShapePath = Microsoft.UI.Xaml.Shapes.Path;

namespace Atrium.Settings;

/// <summary>Native WinUI 3 AI usage ledger, quota monitor, and Claude Code provider switcher page.</summary>
public sealed partial class AiUsagePage : UserControl
{
    private CoreClient? _core;
    private bool _suppressUiEvents;
    private int _refreshSeq;
    private int _currentPage = 1;
    private const int PageSize = 30;
    private int _totalPages = 1;
    private string _period = "today";
    private string _appFilter = "all";
    private string _currency = "CNY";
    private double _exchangeRate = 7.0;
    private string _quotaDisplay = "left";
    private bool _agyKeepaliveEnabled;
    private bool _cursorEstEnabled = true;
    private string _cursorEstCachePctRaw = "";
    private double _effectiveCursorCachePct = 85.0;
    private string _latestGrokModel = "grok-4.7";
    private int _agySwitchLevel = 2;
    private bool _agyBusy;
    private bool _bannerSticky;
    private List<AntigravityAccountService.AccountEntry> _agyProfiles = [];
    private readonly List<TrendPoint> _trendPoints = [];
    private string _trendGranularity = "daily";
    private string _firstDate = "";
    private string _todayDate = "";
    private bool _heatmapExpanded;

    private readonly record struct TrendPoint(string Date, string Label, double CostUsd, long Requests, long Tokens, double RealCostUsd = 0, double EstExtraUsd = 0);

    public AiUsagePage()
    {
        InitializeComponent();
        _suppressUiEvents = true;
        try
        {
            CurrencyCombo.SelectedIndex = 0;
            AppFilterCombo.SelectedIndex = 0;
            _agySwitchLevel = AntigravityAccountService.NormalizeSwitchLevel(AntigravityAccountService.LoadPrefs().SwitchLevel);
            AgySwitchLevelCombo.SelectedIndex = SwitchLevelToComboIndex(_agySwitchLevel);
        }
        finally
        {
            _suppressUiEvents = false;
        }
    }

    internal void Bind(CoreClient core) => _core = core;

    internal async void RefreshFromCore(bool preserveBanner = false)
    {
        if (!preserveBanner)
            _bannerSticky = false;
        LoadAndRenderAgyAccounts(syncDaemon: true);
        if (_core == null || !_core.Connected)
        {
            _bannerSticky = false;
            StatusBanner.Severity = InfoBarSeverity.Warning;
            StatusBanner.Message = Loc.T("Start Atrium to inspect AI usage ledger and live quotas.");
            StatusBanner.IsOpen = true;
            return;
        }
        int seq = ++_refreshSeq;
        await LoadSummaryAndLogsAsync(seq, preserveBanner);
    }

    private async Task LoadSummaryAndLogsAsync(int seq, bool preserveBanner = false)
    {
        if (_core == null || !_core.Connected) return;
        var summaryTask = _core.GetAiSummaryAsync(_period, _appFilter);
        var logsTask = _core.GetAiLogsAsync(_currentPage, PageSize, _appFilter, ModelSearchBox.Text.Trim(), _period);
        await Task.WhenAll(summaryTask, logsTask);
        if (seq != _refreshSeq) return;

        if (summaryTask.Result is JsonObject sObj && sObj["op"]?.GetValue<string>() == "ok")
        {
            ApplySummary(sObj);
            if (!preserveBanner && !_bannerSticky)
                StatusBanner.IsOpen = false;
        }
        if (logsTask.Result is JsonObject lObj && lObj["op"]?.GetValue<string>() == "ok")
            ApplyLogs(lObj);
    }

    private void ShowBanner(InfoBarSeverity sev, string msg)
    {
        _bannerSticky = true;
        StatusBanner.Severity = sev;
        StatusBanner.Message = msg;
        StatusBanner.IsOpen = true;
    }

    private void ShowAgyBanner(InfoBarSeverity sev, string msg)
    {
        AgyStatusBanner.Severity = sev;
        AgyStatusBanner.Message = msg;
        AgyStatusBanner.IsOpen = true;
    }

    private string FormatMoney(double usd)
    {
        if (_currency == "USD")
            return "$" + usd.ToString(usd is < 0.01 and > 0 ? "0.0000" : "0.00", CultureInfo.InvariantCulture);
        double cny = usd * (_exchangeRate > 0 ? _exchangeRate : 7.0);
        return "¥" + cny.ToString(cny is < 0.01 and > 0 ? "0.0000" : "0.00", CultureInfo.InvariantCulture);
    }

    private static string FormatTokens(long n)
    {
        if (n >= 1_000_000_000) return $"{n / 1_000_000_000.0:0.00}B";
        if (n >= 1_000_000) return $"{n / 1_000_000.0:0.00}M";
        if (n >= 1_000) return $"{n / 1_000.0:0.0}K";
        return n.ToString(CultureInfo.InvariantCulture);
    }

    private static string ToolLabel(string app) => app switch
    {
        "agy" => "Antigravity",
        "codex" => "Codex",
        "claude" => "Claude Code",
        "workbuddy" => "WorkBuddy",
        "codebuddy" => "CodeBuddy",
        "cursor" => "Cursor",
        "grokbot" => "Grok Bot",
        "grokchat" => "Grok Chat",
        "grokbuild" => "Grok CLI",
        "dsh" => "DeepSeek Harness",
        _ => string.IsNullOrEmpty(app) ? "-" : app,
    };

    private static string FormatDurationCompact(long diffSeconds)
    {
        if (diffSeconds <= 0) return Loc.T("Resetting now");
        var ts = TimeSpan.FromSeconds(diffSeconds);
        if (ts.TotalDays >= 1) return $"{(int)ts.TotalDays}d {ts.Hours}h";
        if (ts.TotalHours >= 1) return $"{(int)ts.TotalHours}h {ts.Minutes}m";
        return $"{ts.Minutes}m";
    }

    private static string FormatResetLabel(long targetEpoch)
    {
        if (targetEpoch <= 0) return "";
        long diff = targetEpoch - DateTimeOffset.UtcNow.ToUnixTimeSeconds();
        return diff <= 0 ? Loc.T("Resetting now") : Loc.F("Resets in {0}", FormatDurationCompact(diff));
    }

    private void ApplySummary(JsonObject root)
    {
        _currency = root["currency"]?.GetValue<string>() ?? "CNY";
        _exchangeRate = root["exchangeRate"]?.GetValue<double>() ?? 7.0;
        _quotaDisplay = root["quotaDisplay"]?.GetValue<string>() ?? "left";
        _agyKeepaliveEnabled = root["agyKeepaliveEnabled"]?.GetValue<bool>() ?? false;
        _cursorEstEnabled = root["cursorEstEnabled"]?.GetValue<bool>() ?? true;
        _cursorEstCachePctRaw = root["cursorEstCachePct"]?.GetValue<string>() ?? "";
        _effectiveCursorCachePct = root["effectiveCursorEstCachePct"]?.GetValue<double>() ?? 85.0;
        _latestGrokModel = root["latestGrokModel"]?.GetValue<string>() ?? "grok-4.7";

        _suppressUiEvents = true;
        try
        {
            CurrencyCombo.SelectedIndex = _currency == "USD" ? 1 : 0;
            AgyKeepaliveToggle.IsOn = _agyKeepaliveEnabled;
            CursorPlanEstToggle.IsOn = _cursorEstEnabled;
            CursorEstCacheBox.Text = string.IsNullOrWhiteSpace(_cursorEstCachePctRaw) ? "" : $"{_cursorEstCachePctRaw}%";
        }
        finally
        {
            _suppressUiEvents = false;
        }

        string grokDisplay = string.IsNullOrWhiteSpace(_latestGrokModel) ? "grok-4.7" : _latestGrokModel;
        CursorEstHintText.Text = Loc.F(
            "Benchmark: {0} (Extra High thinking) · {1:0.#}% cache hit. Real billed amounts stay separate.",
            grokDisplay,
            _effectiveCursorCachePct);

        if (root["kpi"] is JsonObject kpi)
        {
            long reqs = (long)(kpi["requests"]?.GetValue<double>() ?? 0);
            long inTok = (long)(kpi["inputTokens"]?.GetValue<double>() ?? 0);
            long outTok = (long)(kpi["outputTokens"]?.GetValue<double>() ?? 0);
            long cacheRead = (long)(kpi["cacheReadTokens"]?.GetValue<double>() ?? 0);
            double costUsd = kpi["totalCostUsd"]?.GetValue<double>() ?? 0;
            double realUsd = kpi["realCostUsd"]?.GetValue<double>() ?? costUsd;
            double estExtraUsd = kpi["estExtraUsd"]?.GetValue<double>() ?? 0;

            KpiCostText.Text = FormatMoney(costUsd);
            if (_cursorEstEnabled && estExtraUsd > 1e-9)
            {
                KpiEstBadge.Visibility = Visibility.Visible;
                KpiCostBreakdownText.Text = Loc.F("Real {0} + Est. {1}", FormatMoney(realUsd), FormatMoney(estExtraUsd));
                KpiCostBreakdownText.Visibility = Visibility.Visible;
            }
            else if (!_cursorEstEnabled && estExtraUsd > 1e-9)
            {
                KpiEstBadge.Visibility = Visibility.Collapsed;
                KpiCostBreakdownText.Text = Loc.F("Unbilled est. ref. {0}", FormatMoney(estExtraUsd));
                KpiCostBreakdownText.Visibility = Visibility.Visible;
            }
            else
            {
                KpiEstBadge.Visibility = Visibility.Collapsed;
                KpiCostBreakdownText.Visibility = Visibility.Collapsed;
            }
            KpiRequestsText.Text = reqs.ToString("N0", CultureInfo.InvariantCulture);
            KpiIoTokensText.Text = $"{FormatTokens(inTok)} / {FormatTokens(outTok)}";
            KpiCacheTokensText.Text = FormatTokens(cacheRead);
            // Match backend byApp/byModel/daily token totals (input + output + cache read).
            KpiTotalTokensText.Text = FormatTokens(inTok + outTok + cacheRead);
        }

        RenderDailyChart(
            root["daily"] as JsonArray,
            root["trendGranularity"]?.GetValue<string>() ?? "daily",
            root["firstDate"]?.GetValue<string>() ?? "",
            root["todayDate"]?.GetValue<string>() ?? "");
        RenderBreakdown(ByAppPanel, root["byApp"] as JsonArray, isApp: true);
        RenderBreakdown(ByModelPanel, root["byModel"] as JsonArray, isApp: false);
        RenderProvidersAndSwitcher(root["providers"] as JsonArray);

        if (root["quotas"] is JsonObject quotas)
        {
            RenderCodexAndCopilot(quotas["codex"] as JsonObject, quotas["copilot"] as JsonObject);
        }
    }

    private static StackPanel BuildProgressRow(string title, string rightLabel, double pct, string? subText = null)
    {
        var sp = new StackPanel { Spacing = 4 };
        var top = new Grid();
        top.Children.Add(new TextBlock
        {
            Text = title,
            Style = (Style)Application.Current.Resources["RowTitleStyle"],
            FontSize = 13,
            TextWrapping = TextWrapping.Wrap,
        });
        top.Children.Add(new TextBlock
        {
            Text = rightLabel,
            Style = (Style)Application.Current.Resources["ValueStyle"],
            FontSize = 12,
            HorizontalAlignment = HorizontalAlignment.Right,
        });
        sp.Children.Add(top);

        var bar = new ProgressBar
        {
            Minimum = 0,
            Maximum = 100,
            Value = Math.Clamp(pct, 0, 100),
            Height = 6,
            HorizontalAlignment = HorizontalAlignment.Stretch,
        };
        sp.Children.Add(bar);

        if (!string.IsNullOrEmpty(subText))
        {
            sp.Children.Add(new TextBlock { Text = subText, Style = (Style)Application.Current.Resources["FootnoteStyle"] });
        }
        return sp;
    }

    private void LoadAndRenderAgyAccounts(bool syncDaemon)
    {
        _agyProfiles = AntigravityAccountService.LoadProfilesAndSyncActive();
        RenderAgyAccountsSection();

        if (syncDaemon && AntigravityAccountService.IsAntigravityRunning())
        {
            string? activeEmail = _agyProfiles.FirstOrDefault(p => p.IsActive)?.AccountEmail;
            _ = Task.Run(async () =>
            {
                var live = await AntigravityAccountService.TrySyncActiveQuotaPreferFullAsync(activeEmail, forceRefresh: false).ConfigureAwait(false);
                if (live == null) return;
                DispatcherQueue.TryEnqueue(() =>
                {
                    _agyProfiles = AntigravityAccountService.LoadProfilesAndSyncActive();
                    RenderAgyAccountsSection();
                });
            });
        }
    }

    private void RenderAgyAccountsSection()
    {
        AgyAccountsGrid.Children.Clear();
        AgyGlobalSummaryPanel.Children.Clear();

        AgyImportBtn.IsEnabled = !_agyBusy;
        AgyRefreshActiveSafeBtn.IsEnabled = !_agyBusy;
        AgyRefreshAllBtn.IsEnabled = !_agyBusy;
        AgySwitchLevelCombo.IsEnabled = !_agyBusy;

        int unifiedCount = _agyProfiles.Count(p => p.IsUnified && !p.IsLegacyIncompatible);
        AgyAccountsSummaryText.Text = _agyProfiles.Count == 0
            ? Loc.T("No Antigravity accounts saved yet. Sign in inside Antigravity and click Import current.")
            : Loc.F("{0} saved profile(s) ({1} unified v2.40+ ready).", _agyProfiles.Count, unifiedCount);

        // Global average 5h & Weekly summary across >= 2 profiles with cached quota
        double sum5h = 0, sumWk = 0;
        int cnt5h = 0, cntWk = 0;
        foreach (var p in _agyProfiles)
        {
            if (p.CachedQuota == null) continue;
            foreach (var g in p.CachedQuota.QuotaGroups)
            {
                foreach (var b in g.Buckets)
                {
                    if (b.BucketId == "gemini-5h") { sum5h += b.RemainingFraction; cnt5h++; }
                    else if (b.BucketId == "gemini-weekly") { sumWk += b.RemainingFraction; cntWk++; }
                }
            }
        }
        if (cnt5h >= 2 || cntWk >= 2)
        {
            AgyGlobalSummaryCard.Visibility = Visibility.Visible;
            AgyGlobalSummaryPanel.Children.Add(new TextBlock
            {
                Text = Loc.T("All-account Gemini quota overview"),
                Style = (Style)Application.Current.Resources["FootnoteStyle"],
            });
            var row = new Grid { ColumnSpacing = 14 };
            row.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
            row.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
            if (cnt5h > 0)
            {
                double pct = Math.Clamp(sum5h / cnt5h * 100.0, 0, 100);
                var r5 = BuildProgressRow(Loc.T("5-hour average"), $"{pct:0}%", pct);
                Grid.SetColumn(r5, 0);
                row.Children.Add(r5);
            }
            if (cntWk > 0)
            {
                double pct = Math.Clamp(sumWk / cntWk * 100.0, 0, 100);
                var rw = BuildProgressRow(Loc.T("Weekly average"), $"{pct:0}%", pct);
                Grid.SetColumn(rw, 1);
                row.Children.Add(rw);
            }
            AgyGlobalSummaryPanel.Children.Add(row);
        }
        else
        {
            AgyGlobalSummaryCard.Visibility = Visibility.Collapsed;
        }

        if (_agyProfiles.Count == 0)
        {
            AgyAccountsGrid.Children.Add(new TextBlock
            {
                Text = Loc.T("Click Import current after signing in inside Antigravity to add your first account."),
                Style = (Style)Application.Current.Resources["FootnoteStyle"],
            });
            return;
        }

        foreach (var entry in _agyProfiles)
        {
            AgyAccountsGrid.Children.Add(BuildAgyAccountCard(entry));
        }
    }

    private Border BuildAgyAccountCard(AntigravityAccountService.AccountEntry entry)
    {
        var card = new Border
        {
            Background = (Brush)Application.Current.Resources[
                entry.IsActive ? "CardBackgroundFillColorDefaultBrush" : "CardBackgroundFillColorSecondaryBrush"],
            BorderBrush = (Brush)Application.Current.Resources[
                entry.IsActive ? "AccentControlElevationBorderBrush" : "CardStrokeColorDefaultBrush"],
            BorderThickness = new Thickness(entry.IsActive ? 1.5 : 1),
            CornerRadius = new CornerRadius(10),
            Padding = new Thickness(12),
        };

        var root = new StackPanel { Spacing = 8 };

        // Top row: Name + status badge
        var top = new Grid { ColumnSpacing = 8 };
        top.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        top.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });

        var titleStack = new StackPanel { Spacing = 1 };
        titleStack.Children.Add(new TextBlock
        {
            Text = entry.DisplayName,
            Style = (Style)Application.Current.Resources["RowTitleStyle"],
            FontSize = 14,
            TextWrapping = TextWrapping.Wrap,
        });
        titleStack.Children.Add(new TextBlock
        {
            Text = string.IsNullOrWhiteSpace(entry.AccountEmail) ? Loc.T("Email unavailable") : entry.AccountEmail,
            Style = (Style)Application.Current.Resources["FootnoteStyle"],
            TextWrapping = TextWrapping.Wrap,
        });
        top.Children.Add(titleStack);

        string badgeText = entry.IsActive
            ? Loc.T("Active")
            : entry.IsLocked
                ? Loc.T("Locked")
                : entry.IsLegacyIncompatible
                    ? Loc.T("Legacy")
                    : entry.IsUnified
                        ? Loc.T("Unified")
                        : Loc.T("Expired");
        var badge = new Border
        {
            CornerRadius = new CornerRadius(6),
            Padding = new Thickness(8, 2, 8, 2),
            VerticalAlignment = VerticalAlignment.Top,
            Background = (Brush)Application.Current.Resources["SubtleFillColorSecondaryBrush"],
            Child = new TextBlock
            {
                Text = badgeText,
                FontSize = 11,
                Style = (Style)Application.Current.Resources["FootnoteStyle"],
            },
        };
        Grid.SetColumn(badge, 1);
        top.Children.Add(badge);
        root.Children.Add(top);

        // Quota summary bars if cached
        if (entry.CachedQuota != null)
        {
            double? f5 = null, fwk = null;
            foreach (var g in entry.CachedQuota.QuotaGroups)
            {
                foreach (var b in g.Buckets)
                {
                    if (b.BucketId == "gemini-5h") f5 = b.RemainingFraction;
                    else if (b.BucketId == "gemini-weekly") fwk = b.RemainingFraction;
                }
            }
            if (f5.HasValue || fwk.HasValue)
            {
                var bars = new StackPanel { Spacing = 4 };
                if (f5.HasValue)
                {
                    double p5 = Math.Clamp(f5.Value * 100.0, 0, 100);
                    bars.Children.Add(BuildProgressRow(Loc.T("5h"), $"{p5:0}%", p5));
                }
                if (fwk.HasValue)
                {
                    double pwk = Math.Clamp(fwk.Value * 100.0, 0, 100);
                    bars.Children.Add(BuildProgressRow(Loc.T("Weekly"), $"{pwk:0}%", pwk));
                }
                root.Children.Add(bars);
            }
        }

        // Weekly reset timestamp (persisted across 100% resets)
        var weeklyReset = entry.WeeklyResetAt ?? AntigravityAccountService.ExtractWeeklyResetAt(entry.CachedQuota);
        if (weeklyReset.HasValue)
        {
            string dt = weeklyReset.Value.ToLocalTime().ToString("MM-dd HH:mm");
            long diff = weeklyReset.Value.ToUnixTimeSeconds() - DateTimeOffset.UtcNow.ToUnixTimeSeconds();
            string resetLine = diff > 60
                ? Loc.F("Weekly reset: {0} (in {1})", dt, FormatDurationCompact(diff))
                : Loc.F("Last weekly reset: {0}", dt);
            root.Children.Add(new TextBlock
            {
                Text = resetLine,
                Style = (Style)Application.Current.Resources["FootnoteStyle"],
            });
        }

        // Metadata timestamps
        string metaLine = entry.LastKeepaliveAt.HasValue
            ? Loc.F("Keepalive: {0}", entry.LastKeepaliveAt.Value.ToLocalTime().ToString("MM-dd HH:mm"))
            : Loc.F("Last used: {0}", entry.LastActivatedAt.ToLocalTime().ToString("MM-dd HH:mm"));
        root.Children.Add(new TextBlock
        {
            Text = metaLine,
            Style = (Style)Application.Current.Resources["FootnoteStyle"],
        });

        // Action row
        var actions = new Grid { ColumnSpacing = 8 };
        actions.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        actions.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });

        var switchBtn = new Button
        {
            Content = entry.IsActive ? Loc.T("Active session") : Loc.T("Switch"),
            HorizontalAlignment = HorizontalAlignment.Stretch,
            IsEnabled = !_agyBusy && !entry.IsActive && entry.IsUnified && !entry.IsLegacyIncompatible && !entry.IsLocked,
        };
        if (!entry.IsActive && entry.IsUnified && !entry.IsLegacyIncompatible)
            switchBtn.Style = (Style)Application.Current.Resources["PrimaryButtonStyle"];
        switchBtn.Click += async (_, _) => await HandleSwitchAgyAccountAsync(entry);
        actions.Children.Add(switchBtn);

        var delBtn = new Button
        {
            Content = Loc.T("Delete"),
            IsEnabled = !_agyBusy,
        };
        delBtn.Click += async (_, _) => await HandleDeleteAgyAccountAsync(entry);
        Grid.SetColumn(delBtn, 1);
        actions.Children.Add(delBtn);

        root.Children.Add(actions);
        card.Child = root;
        return card;
    }

    private async Task HandleSwitchAgyAccountAsync(AntigravityAccountService.AccountEntry entry)
    {
        if (_agyBusy) return;
        _agyBusy = true;
        RenderAgyAccountsSection();
        ShowAgyBanner(InfoBarSeverity.Informational, Loc.F("Switching Antigravity account to {0}...", entry.DisplayName));
        try
        {
            var (ok, msg) = await AntigravityAccountService.SwitchProfileAsync(entry.ProfileId, _agySwitchLevel);
            ShowAgyBanner(ok ? InfoBarSeverity.Success : InfoBarSeverity.Error, msg);
            LoadAndRenderAgyAccounts(syncDaemon: true);
            if (ok && _core != null && _core.Connected && AntigravityAccountService.IsAntigravityRunning())
            {
                await Task.Delay(800);
                await _core.RefreshAiQuotaAsync("antigravity");
                RefreshFromCore(preserveBanner: true);
            }
        }
        finally
        {
            _agyBusy = false;
            RenderAgyAccountsSection();
        }
    }

    private async Task HandleDeleteAgyAccountAsync(AntigravityAccountService.AccountEntry entry)
    {
        if (_agyBusy || XamlRoot == null) return;
        var dlg = new ContentDialog
        {
            Style = (Style)Application.Current.Resources["AtriumDialogStyle"],
            XamlRoot = XamlRoot,
            Title = Loc.T("Delete saved account?"),
            Content = Loc.F("Remove saved Antigravity profile \"{0}\" ({1})? Local files in ~/.gemini/antigravity are not deleted.",
                entry.DisplayName, entry.AccountEmail ?? "-"),
            PrimaryButtonText = Loc.T("Delete"),
            CloseButtonText = Loc.T("Cancel"),
            DefaultButton = ContentDialogButton.Close,
        };
        if (await dlg.ShowAsync() != ContentDialogResult.Primary) return;
        var (ok, msg) = AntigravityAccountService.DeleteProfile(entry.ProfileId);
        ShowAgyBanner(ok ? InfoBarSeverity.Success : InfoBarSeverity.Error, msg);
        LoadAndRenderAgyAccounts(syncDaemon: false);
    }

    private void RenderCodexAndCopilot(JsonObject? codex, JsonObject? copilot)
    {
        CodexCopilotPanel.Children.Clear();
        var stamps = new List<string>();

        CodexCopilotPanel.Children.Add(new TextBlock
        {
            Text = "Codex (ChatGPT OAuth)",
            Style = (Style)Application.Current.Resources["RowTitleStyle"],
            FontSize = 13,
        });
        if (codex == null)
        {
            CodexCopilotPanel.Children.Add(new TextBlock { Text = Loc.T("Not queried yet"), Style = (Style)Application.Current.Resources["FootnoteStyle"] });
        }
        else if (codex["ok"]?.GetValue<bool>() != true)
        {
            CodexCopilotPanel.Children.Add(new TextBlock
            {
                Text = codex["message"]?.GetValue<string>() ?? Loc.T("Unavailable"),
                Style = (Style)Application.Current.Resources["FootnoteStyle"],
            });
        }
        else
        {
            long f = (long)(codex["fetchedAt"]?.GetValue<double>() ?? 0);
            if (f > 0) stamps.Add("Codex " + DateTimeOffset.FromUnixTimeSeconds(f).ToLocalTime().ToString("HH:mm"));
            if (codex["windows"] is JsonArray wins)
            {
                foreach (var wNode in wins)
                {
                    if (wNode is not JsonObject wo) continue;
                    string title = wo["title"]?.GetValue<string>() ?? "";
                    double rem = wo["remainingPercent"]?.GetValue<double>() ?? 0;
                    long resetAt = (long)(wo["resetAt"]?.GetValue<double>() ?? 0);
                    string sub = FormatResetLabel(resetAt);
                    CodexCopilotPanel.Children.Add(BuildProgressRow(title, $"{rem:0}%", rem, sub));
                }
            }
        }

        CodexCopilotPanel.Children.Add(new TextBlock
        {
            Text = "GitHub Copilot",
            Style = (Style)Application.Current.Resources["RowTitleStyle"],
            FontSize = 13,
            Margin = new Thickness(0, 6, 0, 0),
        });
        if (copilot == null)
        {
            CodexCopilotPanel.Children.Add(new TextBlock { Text = Loc.T("Not queried yet"), Style = (Style)Application.Current.Resources["FootnoteStyle"] });
        }
        else if (copilot["ok"]?.GetValue<bool>() != true)
        {
            CodexCopilotPanel.Children.Add(new TextBlock
            {
                Text = copilot["message"]?.GetValue<string>() ?? Loc.T("Unavailable"),
                Style = (Style)Application.Current.Resources["FootnoteStyle"],
            });
        }
        else
        {
            long f = (long)(copilot["fetchedAt"]?.GetValue<double>() ?? 0);
            if (f > 0) stamps.Add("Copilot " + DateTimeOffset.FromUnixTimeSeconds(f).ToLocalTime().ToString("HH:mm"));
            if (copilot["snapshots"] is JsonArray snaps)
            {
                foreach (var sNode in snaps)
                {
                    if (sNode is not JsonObject so) continue;
                    string sname = so["name"]?.GetValue<string>() ?? "";
                    bool unlim = so["unlimited"]?.GetValue<bool>() ?? false;
                    double pct = unlim ? 100.0 : (so["percentRemaining"]?.GetValue<double>() ?? 0);
                    string label = unlim ? Loc.T("Unlimited") : $"{pct:0.#}%";
                    CodexCopilotPanel.Children.Add(BuildProgressRow(sname, label, pct));
                }
            }
        }

        CodexCopilotStatusText.Text = stamps.Count > 0 ? string.Join(" · ", stamps) : Loc.T("Official OAuth subscription windows");
    }

    private void RenderProvidersAndSwitcher(JsonArray? providers)
    {
        _suppressUiEvents = true;
        try
        {
            ClaudeProviderCombo.Items.Clear();
            ProviderBalancesPanel.Children.Clear();
            if (providers == null) return;

            int activeIdx = -1;
            var customProviders = new List<JsonObject>();
            foreach (var pNode in providers)
            {
                if (pNode is not JsonObject po) continue;
                string pid = po["id"]?.GetValue<string>() ?? "";
                string app = po["appType"]?.GetValue<string>() ?? "";
                string name = po["name"]?.GetValue<string>() ?? pid;
                bool isCur = po["isCurrent"]?.GetValue<bool>() ?? false;
                bool hasKey = po["hasApiKey"]?.GetValue<bool>() ?? false;

                if (app == "claude")
                {
                    ClaudeProviderCombo.Items.Add(new ComboBoxItem { Tag = pid, Content = isCur ? $"{name} ({Loc.T("Current")})" : name });
                    if (isCur) activeIdx = ClaudeProviderCombo.Items.Count - 1;
                }
                if (hasKey)
                    customProviders.Add(po);
            }
            if (ClaudeProviderCombo.Items.Count > 0)
                ClaudeProviderCombo.SelectedIndex = activeIdx >= 0 ? activeIdx : 0;

            if (customProviders.Count == 0)
            {
                ProviderBalancesPanel.Children.Add(new TextBlock
                {
                    Text = Loc.T("No third-party API providers with keys found."),
                    Style = (Style)Application.Current.Resources["FootnoteStyle"],
                });
                return;
            }

            foreach (var po in customProviders)
            {
                string pid = po["id"]?.GetValue<string>() ?? "";
                string app = po["appType"]?.GetValue<string>() ?? "claude";
                string name = po["name"]?.GetValue<string>() ?? pid;
                string tmpl = po["balanceTemplate"]?.GetValue<string>() ?? "none";
                string url = po["balanceUrl"]?.GetValue<string>() ?? "";
                string jpath = po["balanceJsonPath"]?.GetValue<string>() ?? "";
                string cur = po["balanceCurrency"]?.GetValue<string>() ?? "USD";
                double div = po["balanceDivisor"]?.GetValue<double>() ?? 1.0;

                string balDisplay = Loc.T("Not checked");
                if (po["balanceResult"] is JsonObject br)
                {
                    balDisplay = br["ok"]?.GetValue<bool>() == true
                        ? (br["rawText"]?.GetValue<string>() ?? "--")
                        : (br["message"]?.GetValue<string>() ?? Loc.T("Query failed"));
                }

                var row = new Border
                {
                    Background = Tokens.Brush("PageBrush"),
                    CornerRadius = new CornerRadius(12),
                    Padding = new Thickness(12, 10, 12, 10),
                };
                var stack = new StackPanel { Spacing = 8 };
                var topGrid = new Grid { ColumnSpacing = 10 };
                topGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
                topGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
                topGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });

                var info = new StackPanel { Spacing = 2, VerticalAlignment = VerticalAlignment.Center };
                info.Children.Add(new TextBlock { Text = $"{name} ({ToolLabel(app)})", Style = (Style)Application.Current.Resources["RowTitleStyle"], FontSize = 13 });
                info.Children.Add(new TextBlock { Text = balDisplay, Style = (Style)Application.Current.Resources["FootnoteStyle"] });

                var checkBtn = new Button { Content = Loc.T("Check balance"), IsEnabled = tmpl != "none" };
                checkBtn.Click += async (_, _) =>
                {
                    if (_core == null) return;
                    checkBtn.IsEnabled = false;
                    try
                    {
                        await _core.RefreshAiQuotaAsync("provider:" + pid);
                        RefreshFromCore();
                    }
                    finally
                    {
                        checkBtn.IsEnabled = true;
                    }
                };

                var cfgExp = new Expander
                {
                    Header = Loc.T("Balance query template"),
                    IsExpanded = false,
                    HorizontalAlignment = HorizontalAlignment.Stretch,
                    HorizontalContentAlignment = HorizontalAlignment.Stretch,
                };
                var tmplCombo = new ComboBox { Header = Loc.T("Template"), HorizontalAlignment = HorizontalAlignment.Stretch };
                tmplCombo.Items.Add(new ComboBoxItem { Tag = "none", Content = Loc.T("Disabled") });
                tmplCombo.Items.Add(new ComboBoxItem { Tag = "deepseek", Content = "DeepSeek (/user/balance)" });
                tmplCombo.Items.Add(new ComboBoxItem { Tag = "newapi", Content = "NewAPI / OneAPI (/v1/dashboard/billing)" });
                tmplCombo.Items.Add(new ComboBoxItem { Tag = "custom", Content = Loc.T("Custom JSON endpoint") });
                tmplCombo.SelectedIndex = tmpl switch { "deepseek" => 1, "newapi" => 2, "custom" => 3, _ => 0 };

                var urlBox = new TextBox { Header = Loc.T("Endpoint URL (optional for NewAPI / required for Custom)"), Text = url };
                var pathBox = new TextBox { Header = Loc.T("JSON path (e.g. data.total_available)"), Text = jpath };
                var curBox = new TextBox { Header = Loc.T("Currency label"), Text = cur, Width = 100 };
                var divBox = new NumberBox { Header = Loc.T("Divisor"), Value = div > 0 ? div : 1.0, Minimum = 1, Width = 130 };
                var saveTplBtn = new Button { Content = Loc.T("Save template") };
                saveTplBtn.Click += async (_, _) =>
                {
                    if (_core == null) return;
                    string chosenTmpl = (tmplCombo.SelectedItem as ComboBoxItem)?.Tag as string ?? "none";
                    double chosenDiv = double.IsFinite(divBox.Value) && divBox.Value > 0 ? divBox.Value : 1.0;
                    await _core.SaveAiProviderBalanceAsync(new JsonObject
                    {
                        ["id"] = pid,
                        ["appType"] = app,
                        ["template"] = chosenTmpl,
                        ["url"] = urlBox.Text.Trim(),
                        ["jsonPath"] = pathBox.Text.Trim(),
                        ["currency"] = string.IsNullOrWhiteSpace(curBox.Text) ? "USD" : curBox.Text.Trim(),
                        ["divisor"] = chosenDiv,
                    });
                    RefreshFromCore();
                };

                var cfgBody = new StackPanel { Spacing = 8 };
                cfgBody.Children.Add(tmplCombo);
                cfgBody.Children.Add(urlBox);
                cfgBody.Children.Add(pathBox);
                var rowPair = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 10 };
                rowPair.Children.Add(curBox);
                rowPair.Children.Add(divBox);
                rowPair.Children.Add(saveTplBtn);
                saveTplBtn.VerticalAlignment = VerticalAlignment.Bottom;
                cfgBody.Children.Add(rowPair);
                cfgExp.Content = cfgBody;

                Grid.SetColumn(info, 0);
                Grid.SetColumn(checkBtn, 1);
                topGrid.Children.Add(info);
                topGrid.Children.Add(checkBtn);
                stack.Children.Add(topGrid);
                stack.Children.Add(cfgExp);
                row.Child = stack;
                ProviderBalancesPanel.Children.Add(row);
            }
        }
        finally
        {
            _suppressUiEvents = false;
        }
    }

    private void OnTrendChartSizeChanged(object sender, SizeChangedEventArgs e) => RedrawTrendChart();

    private void OnTrendHeatmapSizeChanged(object sender, SizeChangedEventArgs e)
    {
        if (_trendGranularity == "heatmap") RedrawHeatmap();
    }

    private void OnHeatmapExpandClicked(object sender, RoutedEventArgs e)
    {
        _heatmapExpanded = !_heatmapExpanded;
        RedrawHeatmap();
    }

    private void RenderDailyChart(JsonArray? daily, string granularity, string firstDate, string todayDate)
    {
        _trendPoints.Clear();
        _trendGranularity = granularity;
        _firstDate = firstDate;
        _todayDate = todayDate;

        if (daily is not null)
        {
            foreach (var node in daily)
            {
                if (node is not JsonObject o) continue;
                string date = o["date"]?.GetValue<string>() ?? "";
                string label = o["label"]?.GetValue<string>() ?? (date.Length >= 10 ? date[5..10] : date);
                double cost = o["costUsd"]?.GetValue<double>() ?? 0;
                double realCost = o["realCostUsd"]?.GetValue<double>() ?? cost;
                double estExtra = o["estExtraUsd"]?.GetValue<double>() ?? 0;
                long reqs = (long)(o["requests"]?.GetValue<double>() ?? 0);
                long tokens = (long)(o["tokens"]?.GetValue<double>() ?? 0);
                _trendPoints.Add(new TrendPoint(date, label, cost, reqs, tokens, realCost, estExtra));
            }
        }

        long totalReqs = 0;
        int activeBuckets = 0;
        foreach (var p in _trendPoints)
        {
            totalReqs += p.Requests;
            if (p.Requests > 0) activeBuckets++;
        }

        if (granularity == "heatmap")
        {
            TrendTitleText.Text = Loc.T("Usage heatmap");
            TrendSubtitleText.Text = Loc.T("Daily usage across 53-week spans");
            TrendSubtitleText.Visibility = Visibility.Visible;
            DailySummaryHintText.Text = (_trendPoints.Count == 0 || totalReqs == 0)
                ? Loc.T("No records in this period")
                : Loc.F("All time · {0} active day(s)", activeBuckets);
            TrendChartHost.Visibility = Visibility.Collapsed;
            TrendHeatmapHost.Visibility = Visibility.Visible;
            RedrawHeatmap();
            return;
        }

        TrendSubtitleText.Visibility = Visibility.Collapsed;
        TrendHeatmapHost.Visibility = Visibility.Collapsed;
        TrendChartHost.Visibility = Visibility.Visible;
        TrendTitleText.Text = Loc.T(granularity == "hourly" ? "Spend trend (Hourly)" : "Spend trend (Daily)");

        if (_trendPoints.Count == 0 || totalReqs == 0)
        {
            DailySummaryHintText.Text = Loc.T("No records in this period");
        }
        else if (granularity == "hourly")
        {
            DailySummaryHintText.Text = Loc.F("Today · {0} active hour(s)", activeBuckets);
        }
        else
        {
            DailySummaryHintText.Text = Loc.F("{0} day(s) · {1} active", _trendPoints.Count, activeBuckets);
        }

        RedrawTrendChart();
    }

    private static int DowMon0(DateOnly d) => ((int)d.DayOfWeek + 6) % 7;

    private static DateOnly SpanStartDate(DateOnly today, int spanIndex)
    {
        const int WeeksPerSpan = 53;
        var weekStart = today.AddDays(-DowMon0(today));
        return weekStart.AddDays(-((WeeksPerSpan - 1) * 7 + spanIndex * WeeksPerSpan * 7));
    }

    private void RedrawHeatmap()
    {
        HeatmapSpansPanel.Children.Clear();
        HeatmapLegendPanel.Children.Clear();

        const int WeeksPerSpan = 53;
        Dictionary<DateOnly, TrendPoint> byDay = [];
        List<double> positiveMetrics = [];
        double maxCost = 0;

        foreach (var p in _trendPoints)
        {
            string dayText = p.Date.Length >= 10 ? p.Date[..10] : p.Date;
            if (!DateOnly.TryParseExact(dayText, "yyyy-MM-dd", CultureInfo.InvariantCulture, DateTimeStyles.None, out var d))
                continue;
            byDay[d] = p;
            if (p.CostUsd > maxCost) maxCost = p.CostUsd;
        }

        bool useCostMetric = maxCost > 0;
        foreach (var p in byDay.Values)
        {
            double m = useCostMetric ? p.CostUsd : p.Requests;
            if (m > 0) positiveMetrics.Add(m);
        }

        if (byDay.Count == 0)
        {
            HeatmapExpandBtn.Visibility = Visibility.Collapsed;
            HeatmapSpansPanel.Children.Add(new TextBlock
            {
                Text = Loc.T("No records in this period"),
                Style = (Style)Application.Current.Resources["FootnoteStyle"],
            });
            return;
        }

        positiveMetrics.Sort();
        double q25 = positiveMetrics.Count > 0 ? positiveMetrics[Math.Min(positiveMetrics.Count - 1, (int)(positiveMetrics.Count * 0.25))] : 0;
        double q50 = positiveMetrics.Count > 0 ? positiveMetrics[Math.Min(positiveMetrics.Count - 1, (int)(positiveMetrics.Count * 0.50))] : 0;
        double q75 = positiveMetrics.Count > 0 ? positiveMetrics[Math.Min(positiveMetrics.Count - 1, (int)(positiveMetrics.Count * 0.75))] : 0;

        var today = DateOnly.TryParseExact(_todayDate, "yyyy-MM-dd", CultureInfo.InvariantCulture, DateTimeStyles.None, out var parsedToday)
            ? parsedToday
            : DateOnly.FromDateTime(DateTime.Now);
        var earliest = DateOnly.TryParseExact(_firstDate, "yyyy-MM-dd", CultureInfo.InvariantCulture, DateTimeStyles.None, out var parsedFirst)
            ? parsedFirst
            : today;
        foreach (var d in byDay.Keys)
        {
            if (d < earliest) earliest = d;
        }

        var span0Start = SpanStartDate(today, 0);
        int spanCount = 1;
        if (earliest < span0Start)
        {
            int daysBefore = span0Start.DayNumber - earliest.DayNumber;
            spanCount = 1 + (daysBefore + WeeksPerSpan * 7 - 1) / (WeeksPerSpan * 7);
        }

        int visibleSpans = _heatmapExpanded ? spanCount : 1;
        if (spanCount > 1)
        {
            HeatmapExpandBtn.Visibility = Visibility.Visible;
            HeatmapExpandBtn.Content = Loc.T(_heatmapExpanded ? "Collapse" : "Show earlier weeks");
        }
        else
        {
            HeatmapExpandBtn.Visibility = Visibility.Collapsed;
        }

        double availW = TrendHeatmapHost.ActualWidth > 120 ? TrendHeatmapHost.ActualWidth : 740.0;
        double cellSize = Math.Clamp(Math.Floor((availW - 36.0 - (WeeksPerSpan - 1) * 3.0) / WeeksPerSpan), 8.0, 14.0);
        double cornerR = cellSize >= 11.0 ? 3.0 : 2.0;

        for (int sIdx = 0; sIdx < visibleSpans; sIdx++)
        {
            var sStart = SpanStartDate(today, sIdx);
            var sEnd = sIdx == 0 ? today : SpanStartDate(today, sIdx - 1).AddDays(-1);

            long spanTok = 0;
            long spanReq = 0;
            double spanCost = 0;
            int?[] monthLabels = new int?[WeeksPerSpan];

            for (int w = 0; w < WeeksPerSpan; w++)
            {
                for (int r = 0; r < 7; r++)
                {
                    var cellDate = sStart.AddDays(w * 7 + r);
                    if (cellDate.Day == 1 && monthLabels[w] is null)
                        monthLabels[w] = cellDate.Month;
                    if (cellDate <= today && byDay.TryGetValue(cellDate, out var pt))
                    {
                        spanTok += pt.Tokens;
                        spanReq += pt.Requests;
                        spanCost += pt.CostUsd;
                    }
                }
            }

            if (monthLabels[0] is null)
            {
                int firstM = -1;
                for (int w = 1; w < WeeksPerSpan; w++)
                {
                    if (monthLabels[w] is not null)
                    {
                        firstM = w;
                        break;
                    }
                }
                if (firstM is -1 or >= 3)
                    monthLabels[0] = sStart.Month;
            }

            StackPanel spanBlock = new() { Spacing = 6 };
            StackPanel headerRow = new() { Orientation = Orientation.Horizontal, Spacing = 8 };
            headerRow.Children.Add(new TextBlock
            {
                Text = $"{sStart:yyyy-MM-dd} – {sEnd:yyyy-MM-dd}",
                Style = (Style)Application.Current.Resources["RowTitleStyle"],
                FontSize = 13,
            });
            headerRow.Children.Add(new TextBlock
            {
                Text = $"{FormatTokens(spanTok)} Token · {spanReq.ToString("N0", CultureInfo.InvariantCulture)} req · {FormatMoney(spanCost)}",
                Style = (Style)Application.Current.Resources["FootnoteStyle"],
                VerticalAlignment = VerticalAlignment.Center,
            });
            spanBlock.Children.Add(headerRow);

            Grid grid = new() { ColumnSpacing = 3, RowSpacing = 3 };
            grid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
            for (int w = 0; w < WeeksPerSpan; w++)
                grid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(cellSize) });

            grid.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
            for (int r = 0; r < 7; r++)
                grid.RowDefinitions.Add(new RowDefinition { Height = new GridLength(cellSize) });

            // Row 0: Month headers spanning up to 4 week columns so labels never widen columns
            for (int w = 0; w < WeeksPerSpan; w++)
            {
                if (monthLabels[w] is not int mNum) continue;
                int nextCol = WeeksPerSpan;
                for (int nw = w + 1; nw < WeeksPerSpan; nw++)
                {
                    if (monthLabels[nw] is not null)
                    {
                        nextCol = nw;
                        break;
                    }
                }
                int colSpan = Math.Max(1, Math.Min(4, nextCol - w));
                TextBlock mLbl = new()
                {
                    Text = new DateTime(2024, mNum, 1).ToString("MMM", Loc.DateCulture),
                    FontSize = 10,
                    Foreground = Tokens.Brush("InkTertiaryBrush"),
                    TextWrapping = TextWrapping.NoWrap,
                    HorizontalAlignment = HorizontalAlignment.Left,
                };
                Grid.SetRow(mLbl, 0);
                Grid.SetColumn(mLbl, w + 1);
                Grid.SetColumnSpan(mLbl, colSpan);
                grid.Children.Add(mLbl);
            }

            // Col 0: Weekday labels on even rows (Mon, Wed, Fri, Sun)
            for (int r = 0; r < 7; r += 2)
            {
                TextBlock wLbl = new()
                {
                    Text = new DateTime(2024, 1, 1 + r).ToString("ddd", Loc.DateCulture),
                    FontSize = 10,
                    Foreground = Tokens.Brush("InkTertiaryBrush"),
                    TextWrapping = TextWrapping.NoWrap,
                    VerticalAlignment = VerticalAlignment.Center,
                    Margin = new Thickness(0, 0, 4, 0),
                };
                Grid.SetRow(wLbl, r + 1);
                Grid.SetColumn(wLbl, 0);
                grid.Children.Add(wLbl);
            }

            // Cells (53 weeks x 7 days)
            for (int w = 0; w < WeeksPerSpan; w++)
            {
                for (int r = 0; r < 7; r++)
                {
                    var cellDate = sStart.AddDays(w * 7 + r);
                    if (cellDate > today) continue;

                    bool hasEntry = byDay.TryGetValue(cellDate, out var pt);
                    double metricVal = hasEntry ? (useCostMetric ? pt.CostUsd : pt.Requests) : 0;

                    int level = 0;
                    if (hasEntry && (pt.CostUsd > 0 || pt.Requests > 0))
                    {
                        if (metricVal <= 0) level = 1;
                        else if (metricVal <= q25) level = 1;
                        else if (metricVal <= q50) level = 2;
                        else if (metricVal <= q75) level = 3;
                        else level = 4;
                    }

                    double opacity = level switch
                    {
                        1 => 0.28,
                        2 => 0.50,
                        3 => 0.75,
                        _ => 1.0,
                    };

                    Border cell = new()
                    {
                        Width = cellSize,
                        Height = cellSize,
                        CornerRadius = new CornerRadius(cornerR),
                        Background = level == 0 ? Tokens.Brush("FillBrush") : Tokens.Brush("AccentBrush"),
                        Opacity = opacity,
                        BorderBrush = Tokens.Brush("TransparentBrush"),
                        BorderThickness = new Thickness(1),
                    };
                    cell.PointerEntered += (_, _) => cell.BorderBrush = Tokens.Brush("InkSecondaryBrush");
                    cell.PointerExited += (_, _) => cell.BorderBrush = Tokens.Brush("TransparentBrush");

                    string dateHeading = cellDate.ToDateTime(TimeOnly.MinValue).ToString("yyyy-MM-dd ddd", Loc.DateCulture);
                    string tip = hasEntry && pt.Requests > 0
                        ? $"{dateHeading}\n{FormatMoney(pt.CostUsd)} · {pt.Requests} req · {FormatTokens(pt.Tokens)}"
                        : $"{dateHeading}\n{FormatMoney(0)} · 0 req";
                    ToolTipService.SetToolTip(cell, tip);

                    Grid.SetRow(cell, r + 1);
                    Grid.SetColumn(cell, w + 1);
                    grid.Children.Add(cell);
                }
            }

            spanBlock.Children.Add(grid);
            HeatmapSpansPanel.Children.Add(spanBlock);
        }

        // Bottom right intensity legend
        HeatmapLegendPanel.Children.Add(new TextBlock
        {
            Text = Loc.T("Less"),
            FontSize = 10,
            Foreground = Tokens.Brush("InkTertiaryBrush"),
            VerticalAlignment = VerticalAlignment.Center,
            Margin = new Thickness(0, 0, 2, 0),
        });
        double[] swatchOpacities = [1.0, 0.28, 0.50, 0.75, 1.0];
        for (int i = 0; i < 5; i++)
        {
            HeatmapLegendPanel.Children.Add(new Border
            {
                Width = 10,
                Height = 10,
                CornerRadius = new CornerRadius(2),
                Background = i == 0 ? Tokens.Brush("FillBrush") : Tokens.Brush("AccentBrush"),
                Opacity = swatchOpacities[i],
            });
        }
        HeatmapLegendPanel.Children.Add(new TextBlock
        {
            Text = Loc.T("More"),
            FontSize = 10,
            Foreground = Tokens.Brush("InkTertiaryBrush"),
            VerticalAlignment = VerticalAlignment.Center,
            Margin = new Thickness(2, 0, 0, 0),
        });
    }

    private string FormatMoneyTick(double val)
    {
        string sym = _currency == "USD" ? "$" : "¥";
        if (val <= 0) return sym + "0";
        if (val >= 10)
        {
            double rounded = Math.Round(val);
            return Math.Abs(val - rounded) < 0.05
                ? sym + rounded.ToString("0", CultureInfo.InvariantCulture)
                : sym + val.ToString("0.#", CultureInfo.InvariantCulture);
        }
        if (val >= 1)
        {
            double rounded = Math.Round(val);
            return Math.Abs(val - rounded) < 0.01
                ? sym + rounded.ToString("0", CultureInfo.InvariantCulture)
                : sym + val.ToString("0.##", CultureInfo.InvariantCulture);
        }
        return val < 0.05
            ? sym + val.ToString("0.###", CultureInfo.InvariantCulture)
            : sym + val.ToString("0.##", CultureInfo.InvariantCulture);
    }

    private static double ComputeNiceMax(double rawMax)
    {
        if (rawMax <= 0) return 0.01;
        double exp = Math.Floor(Math.Log10(rawMax));
        double pow10 = Math.Pow(10.0, exp);
        double frac = rawMax / pow10;
        double niceFrac = 10.0;
        foreach (double candidate in (double[])[1.0, 1.2, 1.5, 2.0, 2.5, 3.0, 4.0, 5.0, 6.0, 8.0, 10.0])
        {
            if (frac <= candidate)
            {
                niceFrac = candidate;
                break;
            }
        }
        return Math.Max(0.01, niceFrac * pow10);
    }

    private void RedrawTrendChart()
    {
        TrendChartCanvas.Children.Clear();

        bool hasData = false;
        foreach (var p in _trendPoints)
        {
            if (p.CostUsd > 0 || p.Requests > 0)
            {
                hasData = true;
                break;
            }
        }

        if (_trendPoints.Count == 0 || !hasData)
        {
            YTickTopText.Text = "";
            YTickMidText.Text = "";
            YTickBottomText.Text = FormatMoneyTick(0);
            TrendEmptyText.Text = Loc.T("No records in this period");
            TrendEmptyText.Visibility = Visibility.Visible;
            return;
        }

        TrendEmptyText.Visibility = Visibility.Collapsed;
        double w = TrendChartCanvas.ActualWidth;
        double h = TrendChartCanvas.ActualHeight;
        if (w < 20 || h < 40) return;

        const double TopPad = 14.0;
        const double BottomPad = 24.0;
        const double LeftPad = 6.0;
        const double RightPad = 8.0;
        double plotW = Math.Max(1.0, w - LeftPad - RightPad);
        double plotH = Math.Max(1.0, h - TopPad - BottomPad);
        double bottomY = TopPad + plotH;

        double rate = _currency == "USD" ? 1.0 : (_exchangeRate > 0 ? _exchangeRate : 7.0);
        double maxDisplay = 0;
        foreach (var p in _trendPoints)
        {
            double v = p.CostUsd * rate;
            if (v > maxDisplay) maxDisplay = v;
        }

        double niceMax = ComputeNiceMax(maxDisplay);
        YTickTopText.Text = FormatMoneyTick(niceMax);
        YTickMidText.Text = FormatMoneyTick(niceMax / 2.0);
        YTickBottomText.Text = FormatMoneyTick(0);

        // Layer 1: Horizontal reference lines (top, mid, baseline)
        double[] gridYs = [TopPad, TopPad + plotH / 2.0, bottomY];
        foreach (double gy in gridYs)
        {
            TrendChartCanvas.Children.Add(new Line
            {
                X1 = 0,
                X2 = w,
                Y1 = gy,
                Y2 = gy,
                Stroke = Tokens.Brush("SeparatorBrush"),
                StrokeThickness = 1,
                IsHitTestVisible = false,
            });
        }

        int n = _trendPoints.Count;
        double slotW = plotW / n;
        double barW = Math.Clamp(slotW * 0.52, 4.0, 28.0);
        var pts = new Point[n];
        var bars = new Border?[n];

        for (int i = 0; i < n; i++)
        {
            double cx = LeftPad + (i + 0.5) * slotW;
            double val = _trendPoints[i].CostUsd * rate;
            double py = bottomY - Math.Clamp(val / niceMax, 0.0, 1.0) * plotH;
            pts[i] = new Point(cx, py);

            // Layer 2: Translucent vertical bars (capped width)
            if (val > 0 || _trendPoints[i].Requests > 0)
            {
                double barH = Math.Max(3.0, bottomY - py);
                var bar = new Border
                {
                    Width = barW,
                    Height = barH,
                    CornerRadius = new CornerRadius(3, 3, 0, 0),
                    Background = Tokens.Brush("AccentBrush"),
                    Opacity = 0.28,
                    IsHitTestVisible = false,
                };
                Canvas.SetLeft(bar, cx - barW / 2.0);
                Canvas.SetTop(bar, bottomY - barH);
                TrendChartCanvas.Children.Add(bar);
                bars[i] = bar;
            }
        }

        // Layer 3: Smooth monotone area fill + trend line drawn over the bars
        if (n >= 2)
        {
            double[] slopes = new double[n - 1];
            for (int i = 0; i < n - 1; i++)
            {
                double dx = pts[i + 1].X - pts[i].X;
                slopes[i] = dx > 0 ? (pts[i + 1].Y - pts[i].Y) / dx : 0.0;
            }

            double[] tangents = new double[n];
            tangents[0] = slopes[0];
            tangents[n - 1] = slopes[n - 2];
            for (int i = 1; i < n - 1; i++)
            {
                if (slopes[i - 1] * slopes[i] <= 0.0)
                {
                    tangents[i] = 0.0;
                }
                else
                {
                    tangents[i] = 2.0 * slopes[i - 1] * slopes[i] / (slopes[i - 1] + slopes[i]);
                }
            }

            var areaFig = new PathFigure { StartPoint = new Point(pts[0].X, bottomY), IsClosed = true, IsFilled = true };
            areaFig.Segments.Add(new LineSegment { Point = pts[0] });
            var lineFig = new PathFigure { StartPoint = pts[0], IsClosed = false, IsFilled = false };

            for (int i = 0; i < n - 1; i++)
            {
                double segDx = (pts[i + 1].X - pts[i].X) / 3.0;
                double c1Y = Math.Clamp(pts[i].Y + tangents[i] * segDx, TopPad, bottomY);
                double c2Y = Math.Clamp(pts[i + 1].Y - tangents[i + 1] * segDx, TopPad, bottomY);
                var c1 = new Point(pts[i].X + segDx, c1Y);
                var c2 = new Point(pts[i + 1].X - segDx, c2Y);

                areaFig.Segments.Add(new BezierSegment { Point1 = c1, Point2 = c2, Point3 = pts[i + 1] });
                lineFig.Segments.Add(new BezierSegment { Point1 = c1, Point2 = c2, Point3 = pts[i + 1] });
            }

            areaFig.Segments.Add(new LineSegment { Point = new Point(pts[n - 1].X, bottomY) });

            var areaGeom = new PathGeometry();
            areaGeom.Figures.Add(areaFig);
            TrendChartCanvas.Children.Add(new ShapePath
            {
                Data = areaGeom,
                Fill = Tokens.Brush("AccentBrush"),
                Opacity = 0.08,
                IsHitTestVisible = false,
            });

            var lineGeom = new PathGeometry();
            lineGeom.Figures.Add(lineFig);
            TrendChartCanvas.Children.Add(new ShapePath
            {
                Data = lineGeom,
                Stroke = Tokens.Brush("AccentBrush"),
                StrokeThickness = 2.0,
                StrokeLineJoin = PenLineJoin.Round,
                StrokeStartLineCap = PenLineCap.Round,
                StrokeEndLineCap = PenLineCap.Round,
                IsHitTestVisible = false,
            });
        }

        // Layer 4: Vertex dots on active buckets (or single data point)
        double dotSize = n <= 16 ? 6.0 : 5.0;
        for (int i = 0; i < n; i++)
        {
            if (n != 1 && _trendPoints[i].CostUsd <= 0 && _trendPoints[i].Requests <= 0) continue;
            var dot = new Ellipse
            {
                Width = dotSize,
                Height = dotSize,
                Fill = Tokens.Brush("CardBrush"),
                Stroke = Tokens.Brush("AccentBrush"),
                StrokeThickness = 1.75,
                IsHitTestVisible = false,
            };
            Canvas.SetLeft(dot, pts[i].X - dotSize / 2.0);
            Canvas.SetTop(dot, pts[i].Y - dotSize / 2.0);
            TrendChartCanvas.Children.Add(dot);
        }

        // Layer 5: X-axis labels (non-wrapping, adaptive stride)
        int step = Math.Max(1, (int)Math.Ceiling(48.0 / Math.Max(1.0, slotW)));
        double lastDrawnX = -999.0;
        for (int i = 0; i < n; i++)
        {
            bool show = i == 0 || i % step == 0 || (i == n - 1 && pts[i].X - lastDrawnX >= 42.0);
            if (!show) continue;

            var lbl = new TextBlock
            {
                Text = _trendPoints[i].Label,
                FontSize = 11,
                Foreground = Tokens.Brush("InkTertiaryBrush"),
                TextWrapping = TextWrapping.NoWrap,
                IsHitTestVisible = false,
            };
            lbl.Measure(new Size(double.PositiveInfinity, double.PositiveInfinity));
            double tw = lbl.DesiredSize.Width;
            double lx = Math.Clamp(pts[i].X - tw / 2.0, 0.0, Math.Max(0.0, w - tw));
            Canvas.SetLeft(lbl, lx);
            Canvas.SetTop(lbl, bottomY + 6.0);
            TrendChartCanvas.Children.Add(lbl);
            lastDrawnX = pts[i].X;
        }

        // Layer 6: Full-height interactive hover slots & detailed tooltips
        for (int i = 0; i < n; i++)
        {
            var p = _trendPoints[i];
            var linkedBar = bars[i];
            var hit = new Border
            {
                Width = Math.Max(4.0, slotW),
                Height = plotH,
                Background = Tokens.Brush("TransparentBrush"),
                CornerRadius = new CornerRadius(4),
            };
            hit.PointerEntered += (_, _) =>
            {
                hit.Background = Tokens.Brush("HoverBrush");
                linkedBar?.Opacity = 0.50;
            };
            hit.PointerExited += (_, _) =>
            {
                hit.Background = Tokens.Brush("TransparentBrush");
                linkedBar?.Opacity = 0.28;
            };
            string tipCost = (_cursorEstEnabled && p.EstExtraUsd > 1e-9)
                ? $"{FormatMoney(p.CostUsd)} ({Loc.F("Real {0} + Est. {1}", FormatMoney(p.RealCostUsd), FormatMoney(p.EstExtraUsd))})"
                : FormatMoney(p.CostUsd);
            ToolTipService.SetToolTip(hit, $"{p.Date}\n{tipCost} · {p.Requests} req · {FormatTokens(p.Tokens)}");
            Canvas.SetLeft(hit, LeftPad + i * slotW);
            Canvas.SetTop(hit, TopPad);
            TrendChartCanvas.Children.Add(hit);
        }
    }

    private void RenderBreakdown(Panel panel, JsonArray? arr, bool isApp)
    {
        panel.Children.Clear();
        if (arr == null || arr.Count == 0)
        {
            panel.Children.Add(new TextBlock { Text = Loc.T("No records yet"), Style = (Style)Application.Current.Resources["FootnoteStyle"] });
            return;
        }
        double maxCost = 0.0001;
        foreach (var n in arr)
        {
            if (n is JsonObject o)
            {
                double c = o["costUsd"]?.GetValue<double>() ?? 0;
                if (c > maxCost) maxCost = c;
            }
        }
        foreach (var n in arr)
        {
            if (n is not JsonObject o) continue;
            string name = isApp
                ? ToolLabel(o["app"]?.GetValue<string>() ?? "")
                : (o["model"]?.GetValue<string>() ?? "");
            long reqs = (long)(o["requests"]?.GetValue<double>() ?? 0);
            long toks = (long)(o["tokens"]?.GetValue<double>() ?? 0);
            double cost = o["costUsd"]?.GetValue<double>() ?? 0;
            double realCost = o["realCostUsd"]?.GetValue<double>() ?? cost;
            double estExtra = o["estExtraUsd"]?.GetValue<double>() ?? 0;
            bool isEst = o["isEstimated"]?.GetValue<bool>() ?? false;
            double pct = cost / maxCost * 100.0;
            string estTag = isEst ? Loc.T(" [Est.]") : "";
            var row = BuildProgressRow(name, $"{FormatMoney(cost)}{estTag} · {reqs} req · {FormatTokens(toks)}", pct);
            if (isEst)
                ToolTipService.SetToolTip(row, Loc.F("Real {0} + Est. {1}", FormatMoney(realCost), FormatMoney(estExtra)));
            panel.Children.Add(row);
        }
    }

    private void ApplyLogs(JsonObject root)
    {
        LogsPanel.Children.Clear();
        int total = (int)(root["totalCount"]?.GetValue<double>() ?? 0);
        _totalPages = Math.Max(1, (total + PageSize - 1) / PageSize);
        if (_currentPage > _totalPages) _currentPage = _totalPages;

        LogsPageInfoText.Text = Loc.F("Page {0} / {1} · {2} records", _currentPage, _totalPages, total);
        PrevPageBtn.IsEnabled = _currentPage > 1;
        NextPageBtn.IsEnabled = _currentPage < _totalPages;

        if (root["rows"] is not JsonArray rows || rows.Count == 0)
        {
            LogsPanel.Children.Add(new TextBlock { Text = Loc.T("No matching request records."), Style = (Style)Application.Current.Resources["FootnoteStyle"] });
            return;
        }

        foreach (var n in rows)
        {
            if (n is not JsonObject r) continue;
            long ts = (long)(r["createdAt"]?.GetValue<double>() ?? 0);
            string timeText = ts > 0 ? DateTimeOffset.FromUnixTimeSeconds(ts).ToLocalTime().ToString("MM-dd HH:mm:ss") : "-";
            string app = ToolLabel(r["app"]?.GetValue<string>() ?? "");
            string model = r["model"]?.GetValue<string>() ?? "";
            long inTok = (long)(r["inputTokens"]?.GetValue<double>() ?? 0);
            long outTok = (long)(r["outputTokens"]?.GetValue<double>() ?? 0);
            long cacheTok = (long)(r["cacheReadTokens"]?.GetValue<double>() ?? 0);
            long latMs = (long)(r["latencyMs"]?.GetValue<double>() ?? 0);
            double cost = r["costUsd"]?.GetValue<double>() ?? 0;
            double realCost = r["realCostUsd"]?.GetValue<double>() ?? cost;
            bool isEst = r["isEstimated"]?.GetValue<bool>() ?? false;
            string estModel = r["estModel"]?.GetValue<string>() ?? _latestGrokModel;

            var grid = new Grid { ColumnSpacing = 10 };
            grid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(116) });
            grid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(96) });
            grid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
            grid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
            grid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });

            var t0 = new TextBlock { Text = timeText, Style = (Style)Application.Current.Resources["FootnoteStyle"], VerticalAlignment = VerticalAlignment.Center };
            var t1 = new TextBlock { Text = app, Style = (Style)Application.Current.Resources["RowTitleStyle"], FontSize = 12, VerticalAlignment = VerticalAlignment.Center, TextTrimming = TextTrimming.CharacterEllipsis };
            var t2 = new TextBlock { Text = model, Style = (Style)Application.Current.Resources["RowTitleStyle"], FontSize = 12, VerticalAlignment = VerticalAlignment.Center, TextTrimming = TextTrimming.CharacterEllipsis };
            string tokSummary = $"in {FormatTokens(inTok)} · out {FormatTokens(outTok)} · cache {FormatTokens(cacheTok)}" + (latMs > 0 ? $" · {latMs / 1000.0:0.0}s" : "");
            var t3 = new TextBlock { Text = tokSummary, Style = (Style)Application.Current.Resources["FootnoteStyle"], VerticalAlignment = VerticalAlignment.Center };

            var costWrap = new StackPanel
            {
                Orientation = Orientation.Horizontal,
                Spacing = 5,
                HorizontalAlignment = HorizontalAlignment.Right,
                VerticalAlignment = VerticalAlignment.Center,
                MinWidth = 84,
            };
            if (isEst)
            {
                costWrap.Children.Add(new Border
                {
                    CornerRadius = new CornerRadius(4),
                    Padding = new Thickness(5, 1, 5, 1),
                    VerticalAlignment = VerticalAlignment.Center,
                    Background = (Brush)Application.Current.Resources["SubtleFillColorSecondaryBrush"],
                    Child = new TextBlock { Text = Loc.T("Est."), FontSize = 10, Style = (Style)Application.Current.Resources["FootnoteStyle"] },
                });
                ToolTipService.SetToolTip(costWrap, Loc.F("Real {0} · Est. ({1} xhigh · {2:0.#}% cache): {3}",
                    FormatMoney(realCost), string.IsNullOrEmpty(estModel) ? "grok-4.7" : estModel, _effectiveCursorCachePct, FormatMoney(cost)));
            }
            costWrap.Children.Add(new TextBlock
            {
                Text = FormatMoney(cost),
                Style = (Style)Application.Current.Resources["ValueStyle"],
                FontSize = 12,
                TextAlignment = TextAlignment.Right,
                VerticalAlignment = VerticalAlignment.Center,
            });

            Grid.SetColumn(t0, 0);
            Grid.SetColumn(t1, 1);
            Grid.SetColumn(t2, 2);
            Grid.SetColumn(t3, 3);
            Grid.SetColumn(costWrap, 4);
            grid.Children.Add(t0);
            grid.Children.Add(t1);
            grid.Children.Add(t2);
            grid.Children.Add(t3);
            grid.Children.Add(costWrap);

            LogsPanel.Children.Add(new Border
            {
                Background = Tokens.Brush("PageBrush"),
                CornerRadius = new CornerRadius(8),
                Padding = new Thickness(10, 6, 10, 6),
                Child = grid,
            });
        }
    }

    private async void OnSyncNowClicked(object sender, RoutedEventArgs e)
    {
        if (_core == null || !_core.Connected) return;
        SyncNowBtn.IsEnabled = false;
        try
        {
            var res = await _core.SyncAiUsageNowAsync(_period, _appFilter);
            if (res is JsonObject obj && obj["op"]?.GetValue<string>() == "ok")
            {
                ApplySummary(obj);
                _currentPage = 1;
                var logs = await _core.GetAiLogsAsync(_currentPage, PageSize, _appFilter, ModelSearchBox.Text.Trim(), _period);
                if (logs is JsonObject lObj && lObj["op"]?.GetValue<string>() == "ok") ApplyLogs(lObj);
                ShowBanner(InfoBarSeverity.Success, Loc.T("Usage logs synced with local CLI sessions."));
            }
            else
            {
                ShowBanner(InfoBarSeverity.Error, res?["message"]?.GetValue<string>() ?? Loc.T("Failed to sync usage logs."));
            }
        }
        finally
        {
            SyncNowBtn.IsEnabled = true;
        }
    }

    private async Task ImportLocalCursorCsvFallbackAsync()
    {
        if (_core == null || !_core.Connected) return;
        nint hwnd = App.CurrentWindow != null ? WinRT.Interop.WindowNative.GetWindowHandle(App.CurrentWindow) : IntPtr.Zero;
        string? path = NativeFileDialog.PickCsv(hwnd, Loc.T("CSV files (*.csv)"), App.LogCrash);
        if (string.IsNullOrWhiteSpace(path)) return;

        var res = await _core.ImportCursorCsvAsync(path, deleteAfter: true);
        if (res is JsonObject obj)
        {
            bool ok = obj["op"]?.GetValue<string>() == "ok";
            ShowBanner(ok ? InfoBarSeverity.Success : InfoBarSeverity.Error, obj["message"]?.GetValue<string>() ?? "");
            if (ok) RefreshFromCore(preserveBanner: true);
        }
    }

    private async Task<bool> RunCursorProgressDialogAsync(string initialText, Func<Action<string>, CancellationToken, Task> work)
    {
        using var cts = new CancellationTokenSource();
        var status = new TextBlock
        {
            Text = initialText,
            Style = (Style)Application.Current.Resources["FootnoteStyle"],
            TextWrapping = TextWrapping.Wrap,
            VerticalAlignment = VerticalAlignment.Center,
        };
        var dlg = new ContentDialog
        {
            Style = (Style)Application.Current.Resources["AtriumDialogStyle"],
            XamlRoot = XamlRoot!,
            Title = Loc.T("Import Cursor CSV"),
            Content = new StackPanel
            {
                Orientation = Orientation.Horizontal,
                Spacing = 12,
                Children =
                {
                    new ProgressRing { IsActive = true, Width = 24, Height = 24 },
                    status,
                },
            },
            CloseButtonText = Loc.T("Cancel"),
        };
        dlg.CloseButtonClick += (_, _) => cts.Cancel();

        void SetStatus(string msg) => DispatcherQueue.TryEnqueue(() => status.Text = msg);

        Task? running = null;
        dlg.Opened += (_, _) => running = Task.Run(async () =>
        {
            try
            {
                await work(SetStatus, cts.Token).ConfigureAwait(false);
            }
            catch (OperationCanceledException) { }
            finally
            {
                DispatcherQueue.TryEnqueue(() => { try { dlg.Hide(); } catch { } });
            }
        });
        await dlg.ShowAsync();
        if (running != null) await running;
        return !cts.IsCancellationRequested;
    }

    private async void OnImportCursorCsvClicked(object sender, RoutedEventArgs e)
    {
        if (_core == null || !_core.Connected) return;
        if (XamlRoot == null)
        {
            await ImportLocalCursorCsvFallbackAsync();
            return;
        }

        ImportCursorCsvBtn.IsEnabled = false;
        try
        {
            string? csvText = null;
            var session = CursorCsvSyncService.TryLoadSession();

            if (session == null)
            {
                var login = await CursorCsvSyncService.ShowCursorLoginDialogAsync(XamlRoot, refreshChallenge: false);
                if (login.PickLocalFileInstead)
                {
                    await ImportLocalCursorCsvFallbackAsync();
                    return;
                }
                if (login.Cancelled || (login.Session == null && string.IsNullOrWhiteSpace(login.DirectCsvText)))
                    return;
                session = login.Session;
                csvText = login.DirectCsvText;
            }

            bool needInteractiveAuth = false;
            JsonNode? importRes = null;
            string? fetchError = null;

            async Task FetchAndImportAsync(Action<string> setStatus, CancellationToken ct)
            {
                if (string.IsNullOrWhiteSpace(csvText))
                {
                    if (session == null)
                    {
                        needInteractiveAuth = true;
                        return;
                    }
                    setStatus(Loc.T("Fetching Cursor CSV..."));
                    var fetched = await CursorCsvSyncService.DownloadUsageWithSessionAsync(session, ct).ConfigureAwait(false);
                    if (fetched.Status is CursorCsvSyncService.FetchStatus.AuthOrChallengeRequired
                                           or CursorCsvSyncService.FetchStatus.MissingToken)
                    {
                        needInteractiveAuth = true;
                        return;
                    }
                    if (fetched.Status == CursorCsvSyncService.FetchStatus.EmptyData)
                    {
                        fetchError = Loc.T("No Cursor usage CSV rows found for the recent period.");
                        return;
                    }
                    if (fetched.Status != CursorCsvSyncService.FetchStatus.Success || string.IsNullOrWhiteSpace(fetched.CsvText))
                    {
                        fetchError = Loc.F("Failed to download Cursor CSV: {0}", fetched.ErrorMessage ?? "Unknown error");
                        return;
                    }
                    csvText = fetched.CsvText;
                }

                setStatus(Loc.T("Verifying and importing data, this may take a while..."));
                importRes = await _core.ImportCursorCsvTextAsync(csvText).ConfigureAwait(false);
            }

            bool notCancelled = await RunCursorProgressDialogAsync(
                Loc.T(csvText == null ? "Fetching Cursor CSV..." : "Verifying and importing data, this may take a while..."),
                FetchAndImportAsync);
            if (!notCancelled) return;

            if (needInteractiveAuth)
            {
                var relogin = await CursorCsvSyncService.ShowCursorLoginDialogAsync(XamlRoot, refreshChallenge: true, session);
                if (relogin.PickLocalFileInstead)
                {
                    await ImportLocalCursorCsvFallbackAsync();
                    return;
                }
                if (relogin.Cancelled) return;
                session = relogin.Session ?? session;
                csvText = relogin.DirectCsvText;
                needInteractiveAuth = false;
                if (session == null && string.IsNullOrWhiteSpace(csvText)) return;

                notCancelled = await RunCursorProgressDialogAsync(
                    Loc.T(csvText == null ? "Fetching Cursor CSV..." : "Verifying and importing data, this may take a while..."),
                    FetchAndImportAsync);
                if (!notCancelled) return;
            }

            if (needInteractiveAuth)
                fetchError ??= Loc.T("Cursor authentication or verification did not complete.");

            if (!string.IsNullOrWhiteSpace(fetchError))
            {
                ShowBanner(InfoBarSeverity.Error, fetchError);
                return;
            }
            if (importRes is JsonObject obj)
            {
                bool ok = obj["op"]?.GetValue<string>() == "ok";
                ShowBanner(ok ? InfoBarSeverity.Success : InfoBarSeverity.Error, obj["message"]?.GetValue<string>() ?? "");
                if (ok) RefreshFromCore(preserveBanner: true);
            }
        }
        finally
        {
            ImportCursorCsvBtn.IsEnabled = true;
        }
    }

    private async void OnImportCcSwitchClicked(object sender, RoutedEventArgs e)
    {
        if (_core == null || !_core.Connected) return;
        ImportCcSwitchBtn.IsEnabled = false;
        try
        {
            var res = await _core.ImportCcSwitchAsync();
            if (res is JsonObject obj)
            {
                bool ok = obj["op"]?.GetValue<string>() == "ok";
                ShowBanner(ok ? InfoBarSeverity.Success : InfoBarSeverity.Error, obj["message"]?.GetValue<string>() ?? "");
                if (ok) RefreshFromCore(preserveBanner: true);
            }
        }
        finally
        {
            ImportCcSwitchBtn.IsEnabled = true;
        }
    }

    private async void OnUpdatePricingClicked(object sender, RoutedEventArgs e)
    {
        if (_core == null || !_core.Connected) return;
        UpdatePricingBtn.IsEnabled = false;
        UpdatePricingBtn.Content = Loc.T("Updating...");
        try
        {
            var res = await _core.SyncAiPricingAsync();
            if (res is JsonObject obj)
            {
                bool ok = obj["op"]?.GetValue<string>() == "ok";
                ShowBanner(ok ? InfoBarSeverity.Success : InfoBarSeverity.Error, obj["message"]?.GetValue<string>() ?? "");
                if (ok) RefreshFromCore(preserveBanner: true);
            }
        }
        finally
        {
            UpdatePricingBtn.Content = Loc.T("Update pricing");
            UpdatePricingBtn.IsEnabled = true;
        }
    }

    private async void OnSwitchClaudeClicked(object sender, RoutedEventArgs e)
    {
        if (_core == null || !_core.Connected) return;
        if (ClaudeProviderCombo.SelectedItem is not ComboBoxItem item || item.Tag is not string pid) return;
        SwitchClaudeBtn.IsEnabled = false;
        try
        {
            var res = await _core.SwitchClaudeProviderAsync(pid);
            if (res is JsonObject obj && obj["op"]?.GetValue<string>() == "ok")
            {
                string pname = obj["activeProviderName"]?.GetValue<string>() ?? pid;
                ShowBanner(InfoBarSeverity.Success, Loc.F("Switched Claude Code active provider to {0}", pname));
                RefreshFromCore(preserveBanner: true);
            }
            else
            {
                ShowBanner(InfoBarSeverity.Error, res?["message"]?.GetValue<string>() ?? Loc.T("Failed to switch provider"));
            }
        }
        finally
        {
            SwitchClaudeBtn.IsEnabled = true;
        }
    }

    private async void OnCurrencyChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_suppressUiEvents || _core == null || !_core.Connected) return;
        _currency = (CurrencyCombo.SelectedItem as ComboBoxItem)?.Tag as string ?? "CNY";
        await _core.SaveAiUsageSettingsAsync(_currency, _exchangeRate, _quotaDisplay);
        RefreshFromCore();
    }

    private static int SwitchLevelToComboIndex(int level) => level switch
    {
        4 => 1,
        1 => 2,
        _ => 0,
    };

    private void OnAgySwitchLevelChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_suppressUiEvents) return;
        string tag = (AgySwitchLevelCombo.SelectedItem as ComboBoxItem)?.Tag as string ?? "2";
        _agySwitchLevel = AntigravityAccountService.NormalizeSwitchLevel(int.TryParse(tag, out int parsed) ? parsed : 2);
        var prefs = AntigravityAccountService.LoadPrefs();
        prefs.SwitchLevel = _agySwitchLevel;
        AntigravityAccountService.SavePrefs(prefs);
    }

    private async void OnAgyKeepaliveToggled(object sender, RoutedEventArgs e)
    {
        if (_suppressUiEvents || _core == null || !_core.Connected) return;
        bool next = AgyKeepaliveToggle.IsOn;
        _agyKeepaliveEnabled = next;
        await _core.SaveAiUsageSettingsAsync(_currency, _exchangeRate, _quotaDisplay, next);
        ShowBanner(InfoBarSeverity.Informational, Loc.T(next
            ? "Enabled 7-day low-frequency OAuth keepalive for unified Antigravity backups."
            : "Disabled 7-day OAuth keepalive."));
    }

    private async void OnCursorPlanEstToggled(object sender, RoutedEventArgs e)
    {
        if (_suppressUiEvents || _core == null || !_core.Connected) return;
        bool next = CursorPlanEstToggle.IsOn;
        _cursorEstEnabled = next;
        await _core.SaveAiUsageSettingsAsync(_currency, _exchangeRate, _quotaDisplay, cursorEstEnabled: next);
        ShowBanner(InfoBarSeverity.Informational, Loc.T(next
            ? "Enabled Cursor plan equivalent estimate."
            : "Disabled Cursor plan equivalent estimate."));
        RefreshFromCore(preserveBanner: true);
    }

    private void OnCursorEstCacheKeyDown(object sender, KeyRoutedEventArgs e)
    {
        if (e.Key == Windows.System.VirtualKey.Enter)
        {
            e.Handled = true;
            _ = CommitCursorEstCachePctAsync();
        }
    }

    private void OnCursorEstCacheLostFocus(object sender, RoutedEventArgs e) => _ = CommitCursorEstCachePctAsync();

    private async Task CommitCursorEstCachePctAsync()
    {
        if (_suppressUiEvents || _core == null || !_core.Connected) return;
        string raw = CursorEstCacheBox.Text.Trim();
        while (raw.EndsWith('%'))
            raw = raw[..^1].Trim();

        if (string.IsNullOrEmpty(raw))
        {
            if (string.IsNullOrEmpty(_cursorEstCachePctRaw))
            {
                CursorEstCacheBox.Text = "";
                return;
            }
            _cursorEstCachePctRaw = "";
            await _core.SaveAiUsageSettingsAsync(_currency, _exchangeRate, _quotaDisplay, cursorEstCachePct: "");
            ShowBanner(InfoBarSeverity.Informational, Loc.T("Cursor cache hit assumption reset to default 85%."));
            RefreshFromCore(preserveBanner: true);
            return;
        }

        if (!double.TryParse(raw, NumberStyles.Float, CultureInfo.InvariantCulture, out double pct) || !double.IsFinite(pct))
        {
            CursorEstCacheBox.Text = string.IsNullOrEmpty(_cursorEstCachePctRaw) ? "" : $"{_cursorEstCachePctRaw}%";
            ShowBanner(InfoBarSeverity.Warning, Loc.T("Invalid cache hit percentage. Enter 0–100 or leave empty for 85%."));
            return;
        }

        double clamped = Math.Clamp(pct, 0.0, 100.0);
        string formatted = Math.Abs(clamped - Math.Round(clamped)) < 1e-6
            ? ((int)Math.Round(clamped)).ToString(CultureInfo.InvariantCulture)
            : clamped.ToString("0.0", CultureInfo.InvariantCulture);

        if (formatted == _cursorEstCachePctRaw)
        {
            CursorEstCacheBox.Text = $"{formatted}%";
            return;
        }

        _cursorEstCachePctRaw = formatted;
        CursorEstCacheBox.Text = $"{formatted}%";
        await _core.SaveAiUsageSettingsAsync(_currency, _exchangeRate, _quotaDisplay, cursorEstCachePct: formatted);
        ShowBanner(InfoBarSeverity.Informational, Loc.F("Updated Cursor cache hit assumption to {0}%.", formatted));
        RefreshFromCore(preserveBanner: true);
    }

    private async void OnImportAgyAccountClicked(object sender, RoutedEventArgs e)
    {
        if (_agyBusy || XamlRoot == null) return;
        var nameBox = new TextBox
        {
            Header = Loc.T("Account alias (optional)"),
            PlaceholderText = Loc.T("Leave empty to use current account email"),
        };
        var dlg = new ContentDialog
        {
            Style = (Style)Application.Current.Resources["AtriumDialogStyle"],
            XamlRoot = XamlRoot,
            Title = Loc.T("Import current Antigravity account"),
            Content = new StackPanel
            {
                Spacing = 8,
                Children =
                {
                    new TextBlock
                    {
                        Text = Loc.T("Saves the currently signed-in Antigravity v2.40+ unified credential locally with Windows DPAPI encryption."),
                        Style = (Style)Application.Current.Resources["FootnoteStyle"],
                        TextWrapping = TextWrapping.Wrap,
                    },
                    nameBox,
                },
            },
            PrimaryButtonText = Loc.T("Import"),
            CloseButtonText = Loc.T("Cancel"),
            DefaultButton = ContentDialogButton.Primary,
        };
        if (await dlg.ShowAsync() != ContentDialogResult.Primary) return;

        var (ok, msg, _) = AntigravityAccountService.ImportCurrentSession(nameBox.Text);
        ShowAgyBanner(ok ? InfoBarSeverity.Success : InfoBarSeverity.Error, msg);
        LoadAndRenderAgyAccounts(syncDaemon: ok);
    }

    private async void OnRefreshAllAgyClicked(object sender, RoutedEventArgs e)
    {
        if (_agyBusy) return;
        if (XamlRoot != null)
        {
            var confirmDlg = new ContentDialog
            {
                Style = (Style)Application.Current.Resources["AtriumDialogStyle"],
                XamlRoot = XamlRoot,
                Title = Loc.T("Confirm batch quota refresh"),
                Content = new TextBlock
                {
                    Text = Loc.T("This will send batch cloud quota requests for all saved Antigravity accounts. For daily checks of the currently active account, use \"Refresh active (safe)\" instead."),
                    Style = (Style)Application.Current.Resources["FootnoteStyle"],
                    TextWrapping = TextWrapping.Wrap,
                },
                PrimaryButtonText = Loc.T("Continue refresh"),
                CloseButtonText = Loc.T("Cancel"),
                DefaultButton = ContentDialogButton.Close,
            };
            if (await confirmDlg.ShowAsync() != ContentDialogResult.Primary)
                return;
        }
        _agyBusy = true;
        AgyRefreshAllBtn.Content = Loc.T("Refreshing...");
        RenderAgyAccountsSection();
        try
        {
            var summary = await AntigravityAccountService.RefreshAllQuotasAsync((_, _) =>
                DispatcherQueue.TryEnqueue(() =>
                {
                    _agyProfiles = AntigravityAccountService.LoadProfilesAndSyncActive();
                    RenderAgyAccountsSection();
                }));

            LoadAndRenderAgyAccounts(syncDaemon: false);

            if (summary.Refreshed == 0 && summary.Failed == 0 && summary.SkippedLegacy > 0)
                ShowAgyBanner(InfoBarSeverity.Informational, Loc.T("No unified v2.40+ Antigravity accounts found to refresh."));
            else if (summary.Failed == 0 && summary.SkippedLegacy == 0)
                ShowAgyBanner(InfoBarSeverity.Success, Loc.F("Refreshed quotas for {0} Antigravity account(s).", summary.Refreshed));
            else
                ShowAgyBanner(InfoBarSeverity.Informational, Loc.F("Refreshed {0} account(s) ({1} failed, {2} legacy skipped).", summary.Refreshed, summary.Failed, summary.SkippedLegacy));
        }
        finally
        {
            _agyBusy = false;
            AgyRefreshAllBtn.Content = Loc.T("Refresh all");
            RenderAgyAccountsSection();
        }
    }

    private async void OnRefreshActiveAgySafeClicked(object sender, RoutedEventArgs e)
    {
        if (_agyBusy) return;
        if (!AntigravityAccountService.IsAntigravityRunning())
        {
            ShowAgyBanner(InfoBarSeverity.Informational, Loc.T("Antigravity is not running. Start Antigravity first to safely read the active account quota locally."));
            return;
        }
        _agyBusy = true;
        AgyRefreshActiveSafeBtn.Content = Loc.T("Refreshing...");
        RenderAgyAccountsSection();
        try
        {
            _agyProfiles = AntigravityAccountService.LoadProfilesAndSyncActive();
            string? activeEmail = _agyProfiles.FirstOrDefault(p => p.IsActive)?.AccountEmail;
            var live = await Task.Run(() => AntigravityAccountService.TrySyncActiveQuotaPreferFullAsync(activeEmail, forceRefresh: true));
            LoadAndRenderAgyAccounts(syncDaemon: false);
            if (live != null)
                ShowAgyBanner(InfoBarSeverity.Success, Loc.T("Safely refreshed active account quota via local daemon (no OAuth)."));
            else
                ShowAgyBanner(InfoBarSeverity.Informational, Loc.T("Could not read active quota from local Antigravity daemon."));
        }
        finally
        {
            _agyBusy = false;
            AgyRefreshActiveSafeBtn.Content = Loc.T("Refresh active (safe)");
            RenderAgyAccountsSection();
        }
    }

    private async void OnRefreshCodexCopilotClicked(object sender, RoutedEventArgs e)
    {
        if (_core == null || !_core.Connected) return;
        RefreshCodexCopilotBtn.IsEnabled = false;
        CodexCopilotStatusText.Text = Loc.T("Querying...");
        try
        {
            await _core.RefreshAiQuotaAsync("codex");
            await _core.RefreshAiQuotaAsync("copilot");
            RefreshFromCore();
        }
        finally
        {
            RefreshCodexCopilotBtn.IsEnabled = true;
        }
    }

    private async void OnRefreshSafeQuotasClicked(object sender, RoutedEventArgs e)
    {
        if (_core == null || !_core.Connected) return;
        RefreshAllSafeBtn.IsEnabled = false;
        try
        {
            await _core.RefreshAiQuotaAsync("all_safe");
            ShowBanner(InfoBarSeverity.Success, Loc.T("Refreshed safe quota cards."));
            RefreshFromCore(preserveBanner: true);
        }
        finally
        {
            RefreshAllSafeBtn.IsEnabled = true;
        }
    }

    private void OnPeriodChecked(object sender, RoutedEventArgs e)
    {
        if (_suppressUiEvents || sender is not RadioButton { Tag: string tag }) return;
        _period = tag;
        _currentPage = 1;
        RefreshFromCore();
    }

    private void OnAppFilterChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_suppressUiEvents) return;
        _appFilter = (AppFilterCombo.SelectedItem as ComboBoxItem)?.Tag as string ?? "all";
        _currentPage = 1;
        RefreshFromCore();
    }

    private void OnModelSearchKeyDown(object sender, KeyRoutedEventArgs e)
    {
        if (e.Key == Windows.System.VirtualKey.Enter)
        {
            _currentPage = 1;
            RefreshFromCore();
        }
    }

    private void OnSearchLogsClicked(object sender, RoutedEventArgs e)
    {
        _currentPage = 1;
        RefreshFromCore();
    }

    private void OnPrevPageClicked(object sender, RoutedEventArgs e)
    {
        if (_currentPage <= 1) return;
        _currentPage--;
        RefreshFromCore();
    }

    private void OnNextPageClicked(object sender, RoutedEventArgs e)
    {
        if (_currentPage >= _totalPages) return;
        _currentPage++;
        RefreshFromCore();
    }
}
