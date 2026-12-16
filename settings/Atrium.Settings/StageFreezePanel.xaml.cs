using System.Text.Json.Nodes;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace Atrium.Settings;

/// <summary>Live list and controls for processes currently suspended by ProcessFreezer.</summary>
public sealed partial class StageFreezePanel : UserControl
{
    private sealed record FrozenItemVm(
        uint Pid,
        string Exe,
        string Title,
        bool AutoBreath,
        bool Breathing,
        uint BreathCount,
        uint ChildCount,
        ulong FrozenSec);

    private CoreClient? _core;
    private int _refreshSeq;
    private bool _suppressRowEvents;

    public StageFreezePanel()
    {
        InitializeComponent();
    }

    internal void Bind(CoreClient core) => _core = core;

    internal void RefreshFromCore() => _ = RefreshAsync();

    private void OnRefreshClicked(object sender, RoutedEventArgs e) => _ = RefreshAsync();

    private async void OnThawAllClicked(object sender, RoutedEventArgs e)
    {
        if (_core == null || !_core.Connected) return;
        await _core.StageFreezeThawAllAsync();
        await RefreshAsync();
    }

    private async Task RefreshAsync()
    {
        int seq = ++_refreshSeq;
        if (_core == null || !_core.Connected)
        {
            RenderItems([]);
            return;
        }
        var reply = await _core.StageFreezeListAsync();
        if (seq != _refreshSeq) return;
        if (reply?["op"]?.GetValue<string>() != "ok" || reply["items"] is not JsonArray arr)
        {
            RenderItems([]);
            return;
        }
        List<FrozenItemVm> items = [];
        foreach (var node in arr)
        {
            if (node is not JsonObject obj) continue;
            uint pid = (uint)Math.Max(0, obj["pid"]?.GetValue<double>() ?? 0);
            if (pid <= 4) continue;
            string exe = obj["exe"]?.GetValue<string>() ?? "";
            string title = obj["title"]?.GetValue<string>() ?? "";
            bool autoBreath = obj["autoBreath"]?.GetValue<bool>() ?? false;
            bool breathing = obj["breathing"]?.GetValue<bool>() ?? false;
            uint breathCount = (uint)Math.Max(0, obj["breathCount"]?.GetValue<double>() ?? 0);
            uint childCount = (uint)Math.Max(0, obj["childCount"]?.GetValue<double>() ?? 0);
            ulong frozenSec = (ulong)Math.Max(0, obj["frozenSec"]?.GetValue<double>() ?? 0);
            items.Add(new FrozenItemVm(pid, exe, title, autoBreath, breathing, breathCount, childCount, frozenSec));
        }
        RenderItems(items);
    }

    private void RenderItems(List<FrozenItemVm> items)
    {
        _suppressRowEvents = true;
        try
        {
            FrozenList.Children.Clear();
            ThawAllButton.IsEnabled = items.Count > 0;
            bool empty = items.Count == 0;
            FrozenEmpty.Visibility = empty ? Visibility.Visible : Visibility.Collapsed;
            FrozenList.Visibility = empty ? Visibility.Collapsed : Visibility.Visible;
            if (empty) return;

            for (int i = 0; i < items.Count; i++)
            {
                if (i > 0)
                {
                    FrozenList.Children.Add(new Border
                    {
                        Height = 1,
                        Margin = new Thickness(14, 0, 14, 0),
                        Background = Tokens.Brush("SeparatorBrush"),
                    });
                }
                FrozenList.Children.Add(BuildRow(items[i]));
            }
        }
        finally
        {
            _suppressRowEvents = false;
        }
    }

    private Grid BuildRow(FrozenItemVm item)
    {
        var row = new Grid
        {
            Padding = new Thickness(14, 10, 14, 10),
            ColumnSpacing = 12,
            MinHeight = 56,
        };
        row.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        row.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        row.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });

        string headline = !string.IsNullOrWhiteSpace(item.Title) ? item.Title : (!string.IsNullOrWhiteSpace(item.Exe) ? item.Exe : Loc.F("PID {0}", item.Pid));
        string sub = Loc.F("{0} · PID {1} · {2} child processes · {3} breaths · {4}",
            string.IsNullOrWhiteSpace(item.Exe) ? "-" : item.Exe,
            item.Pid,
            item.ChildCount,
            item.BreathCount,
            FormatDuration(item.FrozenSec));
        if (item.Breathing) sub = $"{sub} · {Loc.T("Breathing")}";

        var info = new StackPanel { Spacing = 2, VerticalAlignment = VerticalAlignment.Center };
        info.Children.Add(new TextBlock
        {
            Text = headline,
            Style = (Style)Application.Current.Resources["RowTitleStyle"],
            TextWrapping = TextWrapping.Wrap,
        });
        info.Children.Add(new TextBlock
        {
            Text = sub,
            Style = (Style)Application.Current.Resources["FootnoteStyle"],
            TextWrapping = TextWrapping.Wrap,
        });
        Grid.SetColumn(info, 0);
        row.Children.Add(info);

        var breathPanel = new StackPanel
        {
            Orientation = Orientation.Horizontal,
            Spacing = 8,
            VerticalAlignment = VerticalAlignment.Center,
        };
        breathPanel.Children.Add(new TextBlock
        {
            Text = Loc.T("Auto-breath"),
            Style = (Style)Application.Current.Resources["RowNoteStyle"],
            VerticalAlignment = VerticalAlignment.Center,
        });
        var breathSwitch = new ToggleSwitch
        {
            Style = (Style)Application.Current.Resources["SwitchStyle"],
            IsOn = item.AutoBreath,
            VerticalAlignment = VerticalAlignment.Center,
        };
        uint capturedPid = item.Pid;
        breathSwitch.Toggled += async (_, _) =>
        {
            if (_suppressRowEvents || _core == null || !_core.Connected) return;
            await _core.StageFreezeToggleBreathAsync(capturedPid, breathSwitch.IsOn);
            await RefreshAsync();
        };
        breathPanel.Children.Add(breathSwitch);
        Grid.SetColumn(breathPanel, 1);
        row.Children.Add(breathPanel);

        var thawBtn = new Button
        {
            Content = Loc.T("Thaw"),
            VerticalAlignment = VerticalAlignment.Center,
        };
        thawBtn.Click += async (_, _) =>
        {
            if (_core == null || !_core.Connected) return;
            await _core.StageFreezeThawAsync(capturedPid);
            await RefreshAsync();
        };
        Grid.SetColumn(thawBtn, 2);
        row.Children.Add(thawBtn);
        return row;
    }

    private static string FormatDuration(ulong seconds)
    {
        if (seconds < 60) return Loc.F("{0} s", seconds);
        ulong mins = seconds / 60;
        ulong rem = seconds % 60;
        if (mins < 60) return Loc.F("{0}m {1}s", mins, rem);
        ulong hours = mins / 60;
        return Loc.F("{0}h {1}m", hours, mins % 60);
    }
}
