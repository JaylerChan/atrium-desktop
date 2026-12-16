using System.Text.Json.Nodes;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Input;
using Microsoft.UI.Xaml.Media;
using Windows.System;

namespace Atrium.Settings;

/// <summary>The transit shelf (files parked on the island) plus QuickDrop: the devices found on the local
/// network and the files pushed to them.</summary>
public sealed partial class TransitShelfPage : UserControl
{
    private Func<BarSettings>? _settings;
    private Func<bool>? _isLoading;
    private Action? _onChanged;
    private CoreClient? _core;
    private bool _suppressUiEvents;
    private bool _refreshing;
    private bool _refreshingTailscale;
    private readonly Microsoft.UI.Dispatching.DispatcherQueueTimer _poll;
    private readonly Microsoft.UI.Dispatching.DispatcherQueueTimer _tailscalePoll;

    public TransitShelfPage()
    {
        InitializeComponent();
        // Keep the radio group isolated to this control instance even if another host embeds it.
        string shelfGroup = $"shelfdays_{Guid.NewGuid():N}";
        foreach (var radio in new[] { ShelfNever, Shelf1d, Shelf7d, Shelf30d })
            radio.GroupName = shelfGroup;

        // The page stays alive while collapsed; check actual ancestor visibility before polling.
        _poll = DispatcherQueue.CreateTimer();
        _poll.Interval = TimeSpan.FromMilliseconds(1500);
        _poll.Tick += (_, _) =>
        {
            if (IsEffectivelyVisible()) RefreshFromCore();
        };
        _poll.Start();

        _tailscalePoll = DispatcherQueue.CreateTimer();
        _tailscalePoll.Interval = TimeSpan.FromSeconds(10);
        _tailscalePoll.Tick += (_, _) =>
        {
            if (IsEffectivelyVisible()) RefreshTailscale();
        };
        _tailscalePoll.Start();

        Loaded += (_, _) =>
        {
            if (IsEffectivelyVisible())
            {
                RefreshFromCore();
                RefreshTailscale();
            }
        };
    }

    private bool IsEffectivelyVisible()
    {
        if (!IsLoaded) return false;
        DependencyObject? cur = this;
        while (cur != null)
        {
            if (cur is UIElement el && el.Visibility != Visibility.Visible)
                return false;
            cur = VisualTreeHelper.GetParent(cur);
        }
        return true;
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
            ShelfSwitch.IsOn = s.IslandFileShelfEnabled;
            (s.IslandFileShelfCleanDays switch
            {
                1 => Shelf1d,
                7 => Shelf7d,
                30 => Shelf30d,
                _ => ShelfNever,
            }).IsChecked = true;
            QuickDropSwitch.IsOn = s.QuickDropEnabled;
            AutoAcceptSwitch.IsOn = s.QuickDropAutoAccept;
            AliasBox.Text = s.QuickDropAlias;
            TailscaleKeyBox.Password = TailscaleStatus.LoadAuthKey();
        }
        finally
        {
            _suppressUiEvents = false;
        }
    }

    internal void RefreshFromCore() => _ = RefreshFromCoreAsync();

    private async Task RefreshFromCoreAsync()
    {
        if (_core == null || _refreshing || _isLoading?.Invoke() == true) return;
        _refreshing = true;
        try
        {
            var peers = await _core.QuickDropPeersAsync();
            var transfers = await _core.QuickDropTransfersAsync();
            if (peers == null)
            {
                StatusText.Text = Loc.T("Atrium is not running");
                return;
            }
            if (peers["op"]?.GetValue<string>() == "error")
            {
                string err = peers["message"]?.GetValue<string>() ?? "";
                StatusText.Text = err.Length > 0 ? err : Loc.T("Atrium is not running");
                return;
            }
            bool enabled = peers["enabled"]?.GetValue<bool>() ?? false;
            bool listening = peers["listening"]?.GetValue<bool>() ?? false;
            string error = peers["error"]?.GetValue<string>() ?? "";
            StatusText.Text = !enabled ? Loc.T("QuickDrop is switched off")
                : listening ? Loc.F("Listening on port {0}", peers["port"]?.GetValue<int>() ?? 53317)
                : error.Length > 0 ? error : Loc.T("QuickDrop is starting");

            DeviceList.Children.Clear();
            int shown = 0;
            if (peers["peers"] is JsonArray list)
            {
                foreach (var node in list)
                {
                    if (node is not JsonObject peer) continue;
                    DeviceList.Children.Add(BuildDeviceRow(peer));
                    ++shown;
                }
            }
            EmptyNote.Visibility = shown == 0 ? Visibility.Visible : Visibility.Collapsed;

            TransferList.Children.Clear();
            int running = 0;
            if (transfers?["transfers"] is JsonArray jobs)
            {
                foreach (var node in jobs)
                {
                    if (node is not JsonObject job) continue;
                    TransferList.Children.Add(BuildTransferRow(job));
                    ++running;
                }
            }
            TransferSection.Visibility = running == 0 ? Visibility.Collapsed : Visibility.Visible;
        }
        catch (Exception e) when (e is IOException or ObjectDisposedException or InvalidOperationException)
        {
            // The window is closing, or the pipe went away: the next tick starts over.
        }
        finally
        {
            _refreshing = false;
        }
    }

    private Border BuildDeviceRow(JsonObject peer)
    {
        string Str(string key) => peer[key]?.GetValue<string>() ?? "";
        var row = new Border { Style = (Style)Application.Current.Resources["TileStyle"] };
        var grid = new Grid { ColumnSpacing = 12 };
        grid.ColumnDefinitions.Add(new ColumnDefinition());
        grid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });

        var text = new StackPanel { Spacing = 2 };
        text.Children.Add(new TextBlock
        {
            Text = Str("alias"),
            Style = (Style)Application.Current.Resources["RowTitleStyle"],
            FontSize = 14,
        });
        var detail = new List<string> { Str("deviceModel"), Str("deviceType"), Str("ip") };
        detail.RemoveAll(string.IsNullOrWhiteSpace);
        text.Children.Add(new TextBlock
        {
            Text = string.Join(" · ", detail),
            Style = (Style)Application.Current.Resources["FootnoteStyle"],
        });
        grid.Children.Add(text);

        var send = new Button
        {
            Content = Loc.T("QuickDrop"),
            VerticalAlignment = VerticalAlignment.Center,
            Tag = Str("fingerprint"),
        };
        send.Click += OnSendClicked;
        Grid.SetColumn(send, 1);
        grid.Children.Add(send);

        row.Child = grid;
        return row;
    }

    private Border BuildTransferRow(JsonObject job)
    {
        string Str(string key) => job[key]?.GetValue<string>() ?? "";
        double Num(string key) => job[key]?.GetValue<double>() ?? 0;

        string state = Str("state");
        string label = state switch
        {
            "queued" => Loc.T("Waiting"),
            "preparing" => Loc.T("Waiting for acceptance"),
            "uploading" => Loc.T("Uploading"),
            "done" => Loc.T("Sent"),
            "failed" => Loc.T("Failed"),
            "cancelled" => Loc.T("Cancelled"),
            _ => state,
        };

        var row = new Border { Style = (Style)Application.Current.Resources["TileStyle"] };
        var grid = new Grid { ColumnSpacing = 12 };
        grid.ColumnDefinitions.Add(new ColumnDefinition());
        grid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });

        var stack = new StackPanel { Spacing = 6 };
        var head = new Grid();
        head.ColumnDefinitions.Add(new ColumnDefinition());
        head.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        head.Children.Add(new TextBlock
        {
            Text = Str("name"),
            Style = (Style)Application.Current.Resources["RowTitleStyle"],
            FontSize = 14,
            TextWrapping = TextWrapping.Wrap,
        });
        var stateText = new TextBlock
        {
            Text = label,
            Style = (Style)Application.Current.Resources["FootnoteStyle"],
        };
        Grid.SetColumn(stateText, 1);
        head.Children.Add(stateText);
        stack.Children.Add(head);

        double total = Num("total"), sent = Num("sent");
        if (state is "queued" or "preparing" or "uploading")
        {
            stack.Children.Add(new ProgressBar
            {
                Maximum = 100,
                Value = total > 0 ? Math.Clamp(sent * 100 / total, 0, 100) : 0,
                Height = 3,
            });
        }
        string error = Str("error");
        stack.Children.Add(new TextBlock
        {
            Text = error.Length > 0 ? error : Loc.F("{0} · {1} of {2}", Str("alias"), (int)Num("done"), (int)Num("files")),
            Style = (Style)Application.Current.Resources["FootnoteStyle"],
            TextWrapping = TextWrapping.Wrap,
        });
        grid.Children.Add(stack);

        if (state is "queued" or "preparing" or "uploading")
        {
            var cancel = new Button
            {
                Content = Loc.T("Cancel"),
                VerticalAlignment = VerticalAlignment.Center,
                Tag = Str("id"),
            };
            cancel.Click += OnCancelClicked;
            Grid.SetColumn(cancel, 1);
            grid.Children.Add(cancel);
        }

        row.Child = grid;
        return row;
    }

    private async Task SendFilesToTargetAsync(string target)
    {
        if (_core == null || string.IsNullOrWhiteSpace(target)) return;
        nint hwnd = App.CurrentWindow != null ? WinRT.Interop.WindowNative.GetWindowHandle(App.CurrentWindow) : IntPtr.Zero;
        string[] picked = NativeFileDialog.PickFiles(hwnd, Loc.T("Files"), App.LogCrash);
        if (picked.Length == 0) return;
        var reply = await _core.QuickDropSendAsync(target, picked);
        if (reply == null)
        {
            StatusText.Text = Loc.T("Atrium is not running");
            return;
        }
        if (reply["op"]?.GetValue<string>() == "error")
        {
            string err = reply["message"]?.GetValue<string>() ?? "";
            StatusText.Text = err.Length > 0 ? err : Loc.T("Failed");
            return;
        }
        string message = reply["ok"]?.GetValue<string>() ?? "";
        StatusText.Text = message.Length > 0 ? message : Loc.T("Sending");
        RefreshFromCore();
    }

    private async void OnSendClicked(object sender, RoutedEventArgs e)
    {
        if (sender is not Button { Tag: string target } || string.IsNullOrEmpty(target)) return;
        await SendFilesToTargetAsync(target);
    }

    private async void OnManualSendClicked(object sender, RoutedEventArgs e)
    {
        if (_core == null) return;
        string target = ManualTargetBox.Text.Trim();
        if (target.Length == 0)
        {
            StatusText.Text = Loc.T("Enter the device address first");
            return;
        }
        await SendFilesToTargetAsync(target);
    }

    private async void OnCancelClicked(object sender, RoutedEventArgs e)
    {
        if (sender is not Button { Tag: string id } || _core == null) return;
        await _core.QuickDropCancelAsync(id);
        RefreshFromCore();
    }

    private async void OnRefreshClicked(object sender, RoutedEventArgs e)
    {
        if (_core != null)
        {
            RefreshButton.IsEnabled = false;
            try
            {
                await _core.QuickDropAnnounceAsync();
                await Task.Delay(300);
            }
            finally
            {
                RefreshButton.IsEnabled = true;
            }
        }
        await RefreshFromCoreAsync();
    }

    internal void RefreshTailscale() => _ = RefreshTailscaleAsync();

    private Grid BuildTailscalePeerRow(TailscaleStatus.Peer peer)
    {
        var grid = new Grid { ColumnSpacing = 10 };
        grid.ColumnDefinitions.Add(new ColumnDefinition());
        grid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });

        var info = new StackPanel { Spacing = 2, VerticalAlignment = VerticalAlignment.Center };
        info.Children.Add(new TextBlock
        {
            Text = peer.Online ? peer.Name : peer.Name + " (" + Loc.T("Offline") + ")",
            Style = (Style)Application.Current.Resources["RowNoteStyle"],
        });
        if (!string.IsNullOrWhiteSpace(peer.Address))
        {
            info.Children.Add(new TextBlock
            {
                Text = peer.Address,
                Style = (Style)Application.Current.Resources["FootnoteStyle"],
            });
        }
        grid.Children.Add(info);

        if (!string.IsNullOrWhiteSpace(peer.Address))
        {
            var send = new Button
            {
                Content = Loc.T("QuickDrop"),
                VerticalAlignment = VerticalAlignment.Center,
                IsEnabled = peer.Online,
                Tag = peer.Address,
            };
            send.Click += OnSendClicked;
            Grid.SetColumn(send, 1);
            grid.Children.Add(send);
        }
        return grid;
    }

    private async Task RefreshTailscaleAsync()
    {
        if (_refreshingTailscale) return;
        _refreshingTailscale = true;
        try
        {
            var snapshot = await Task.Run(TailscaleStatus.Read);
            TailscaleInstallButton.Visibility = snapshot.Installed ? Visibility.Collapsed : Visibility.Visible;
            TailscaleJoinPanel.Visibility = snapshot.Installed && !snapshot.LoggedIn ? Visibility.Visible : Visibility.Collapsed;
            TailscaleControls.Visibility = snapshot.Installed && snapshot.LoggedIn ? Visibility.Visible : Visibility.Collapsed;
            TailscalePeerList.Children.Clear();
            TailscalePeerList.Visibility = Visibility.Collapsed;

            if (!snapshot.Installed)
            {
                TailscaleStatusText.Text = Loc.T("Tailscale is not installed on this PC. Install it to share files across networks.");
                return;
            }
            if (snapshot.Error.Length > 0)
            {
                TailscaleStatusText.Text = snapshot.Error;
                return;
            }
            if (!snapshot.LoggedIn)
            {
                TailscaleStatusText.Text = Loc.T("Tailscale is installed but not logged in.");
                return;
            }

            TailscaleStatusText.Text = snapshot.SelfAddress.Length > 0
                ? Loc.F("This PC: {0} ({1})", snapshot.SelfAddress, snapshot.State)
                : Loc.F("Tailscale: {0}", snapshot.State);
            if (snapshot.Peers.Count > 0)
            {
                foreach (var peer in snapshot.Peers)
                    TailscalePeerList.Children.Add(BuildTailscalePeerRow(peer));
                TailscalePeerList.Visibility = Visibility.Visible;
            }
            _suppressUiEvents = true;
            try { TailscaleConnectSwitch.IsOn = snapshot.Connected; }
            finally { _suppressUiEvents = false; }
        }
        finally
        {
            _refreshingTailscale = false;
        }
    }

    private void OnTailscaleRefreshClicked(object sender, RoutedEventArgs e) => RefreshTailscale();

    private void OnTailscaleInstallClicked(object sender, RoutedEventArgs e) => TailscaleStatus.OpenInstallPage();

    private void OnTailscaleKeyLinkClicked(object sender, RoutedEventArgs e) => TailscaleStatus.OpenAuthKeyPage();

    private async void OnTailscaleJoinClicked(object sender, RoutedEventArgs e)
    {
        string key = TailscaleKeyBox.Password.Trim();
        if (key.Length == 0)
        {
            TailscaleStatusText.Text = Loc.T("Enter an auth key first");
            return;
        }
        TailscaleJoinButton.IsEnabled = false;
        TailscaleStatusText.Text = Loc.T("Joining Tailscale");
        try
        {
            var result = await Task.Run(() => TailscaleStatus.Join(key));
            TailscaleStatusText.Text = result.Message;
            if (result.Ok)
            {
                TailscaleStatus.SaveAuthKey(key);
                TailscaleKeyBox.Password = "";
                RefreshTailscale();
            }
        }
        finally
        {
            TailscaleJoinButton.IsEnabled = true;
        }
    }

    private async void OnTailscaleConnectToggled(object sender, RoutedEventArgs e)
    {
        if (_suppressUiEvents) return;
        TailscaleConnectSwitch.IsEnabled = false;
        try
        {
            var result = await Task.Run(() => TailscaleStatus.SetConnected(TailscaleConnectSwitch.IsOn));
            TailscaleStatusText.Text = result.Message;
        }
        finally
        {
            TailscaleConnectSwitch.IsEnabled = true;
            RefreshTailscale();
        }
    }

    private async void OnTailscaleUnattendedToggled(object sender, RoutedEventArgs e)
    {
        if (_suppressUiEvents) return;
        TailscaleUnattendedSwitch.IsEnabled = false;
        try
        {
            var result = await Task.Run(() => TailscaleStatus.SetUnattended(TailscaleUnattendedSwitch.IsOn));
            TailscaleStatusText.Text = result.Message;
        }
        finally
        {
            TailscaleUnattendedSwitch.IsEnabled = true;
        }
    }

    private void OnShelfSwitchToggled(object sender, RoutedEventArgs e)
    {
        if (_suppressUiEvents || _settings == null) return;
        _settings().IslandFileShelfEnabled = ShelfSwitch.IsOn;
        _onChanged?.Invoke();
    }

    private void OnShelfDaysChecked(object sender, RoutedEventArgs e)
    {
        if (_suppressUiEvents || _settings == null || sender is not RadioButton { Tag: string tag } || !int.TryParse(tag, out int days)) return;
        if (_settings().IslandFileShelfCleanDays == days) return;
        _settings().IslandFileShelfCleanDays = days;
        _onChanged?.Invoke();
    }

    private async void OnQuickDropToggled(object sender, RoutedEventArgs e)
    {
        if (_suppressUiEvents || _settings == null) return;
        bool on = QuickDropSwitch.IsOn;
        _settings().QuickDropEnabled = on;
        StatusText.Text = on ? Loc.T("QuickDrop is starting") : Loc.T("Stopping QuickDrop");
        _onChanged?.Invoke();
        // Let the async Preview RPC reach the core and bind/unbind port 53317 before polling status.
        await Task.Delay(260);
        await RefreshFromCoreAsync();
    }

    private void OnAutoAcceptToggled(object sender, RoutedEventArgs e)
    {
        if (_suppressUiEvents || _settings == null) return;
        _settings().QuickDropAutoAccept = AutoAcceptSwitch.IsOn;
        _onChanged?.Invoke();
    }

    private void OnAliasKeyDown(object sender, KeyRoutedEventArgs e)
    {
        if (e.Key == VirtualKey.Enter)
        {
            CommitAlias();
            e.Handled = true;
        }
    }

    private void OnAliasCommitted(object sender, RoutedEventArgs e) => CommitAlias();

    private void CommitAlias()
    {
        if (_suppressUiEvents || _settings == null) return;
        string alias = AliasBox.Text.Trim();
        if (alias == _settings().QuickDropAlias) return;
        _settings().QuickDropAlias = alias;
        _onChanged?.Invoke();
    }
}
