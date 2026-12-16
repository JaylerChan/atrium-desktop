using System.Text.Json.Nodes;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Input;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Shapes;
using Windows.UI;

namespace Atrium.Settings;

/// <summary>Shift+Drag Snap Zones configuration, layout gallery, and visual custom grid editor.</summary>
public sealed partial class SnapZonesPanel : UserControl
{
    private struct EditorZone
    {
        public float Left;
        public float Top;
        public float Right;
        public float Bottom;
    }

    private sealed record SnapLayoutVm(string Id, string Name, bool IsPreset, List<EditorZone> Zones);

    private sealed record SharedDivider(bool Vertical, float Coord, List<(int Index, bool IsEnd)> Edges);

    private Func<BarSettings>? _settings;
    private Func<bool>? _isLoading;
    private Action? _onChanged;
    private CoreClient? _core;

    private JsonObject? _cwConfig;
    private List<SnapLayoutVm> _layouts = DefaultLayouts();
    private List<EditorZone> _editorZones = DefaultGrid2x2();
    private int _selectedZoneIndex;
    private int _refreshSeq;
    private bool _suppressUi;

    private SharedDivider? _draggingDivider;
    private float _dragMinBound;
    private float _dragMaxBound;

    private const float EdgeTol = 0.008f;
    private const float MinCellSpan = 0.10f;

    public SnapZonesPanel()
    {
        InitializeComponent();
        UpdateEditorButtons();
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
        _suppressUi = true;
        try
        {
            SnapEnabledSwitch.IsOn = s.CwSnapZonesEnabled;
            SuppressSystemSnapSwitch.IsOn = s.CwSuppressSystemSnap;
            int gap = Math.Clamp(s.CwSnapZonesGapPx, 0, 32);
            GapSlider.Value = gap;
            GapValueText.Text = Loc.F("{0} px", gap);
        }
        finally
        {
            _suppressUi = false;
        }
        RenderLayoutsGallery();
        SyncEditorFromActiveIfEmpty();
        RenderEditorCanvas();
    }

    internal void RefreshFromCore() => _ = RefreshAsync();

    private async Task RefreshAsync()
    {
        int seq = ++_refreshSeq;
        if (_core == null || !_core.Connected)
        {
            _layouts = DefaultLayouts();
            RenderLayoutsGallery();
            SyncEditorFromActiveIfEmpty();
            RenderEditorCanvas();
            return;
        }
        var reply = await _core.GetWindowEnhanceConfigAsync();
        if (seq != _refreshSeq) return;
        if (reply is JsonObject obj && obj["op"]?.GetValue<string>() != "error")
        {
            _cwConfig = obj;
            _layouts = ParseLayouts(obj);
            if (_settings != null)
            {
                string activeId = _settings().CwSnapZonesActiveLayoutId;
                var active = _layouts.FirstOrDefault(l => l.Id == activeId);
                if (active != null)
                {
                    _editorZones = CloneZones(active.Zones);
                    _selectedZoneIndex = Math.Clamp(_selectedZoneIndex, 0, Math.Max(0, _editorZones.Count - 1));
                }
            }
        }
        RenderLayoutsGallery();
        RenderEditorCanvas();
        UpdateEditorButtons();
    }

    private void SyncEditorFromActiveIfEmpty()
    {
        if (_settings == null) return;
        string activeId = _settings().CwSnapZonesActiveLayoutId;
        var active = _layouts.FirstOrDefault(l => l.Id == activeId);
        if (active != null)
        {
            _editorZones = CloneZones(active.Zones);
            _selectedZoneIndex = Math.Clamp(_selectedZoneIndex, 0, Math.Max(0, _editorZones.Count - 1));
            UpdateEditorButtons();
        }
    }

    private void OnSnapEnabledToggled(object sender, RoutedEventArgs e)
    {
        if (_suppressUi || _isLoading?.Invoke() != false || _settings == null || SnapEnabledSwitch == null) return;
        _settings().CwSnapZonesEnabled = SnapEnabledSwitch.IsOn;
        _onChanged?.Invoke();
    }

    private void OnSuppressSystemSnapToggled(object sender, RoutedEventArgs e)
    {
        if (_suppressUi || _isLoading?.Invoke() != false || _settings == null || SuppressSystemSnapSwitch == null) return;
        _settings().CwSuppressSystemSnap = SuppressSystemSnapSwitch.IsOn;
        _onChanged?.Invoke();
    }

    private void OnGapSliderChanged(object sender, Microsoft.UI.Xaml.Controls.Primitives.RangeBaseValueChangedEventArgs e)
    {
        if (GapSlider == null || GapValueText == null) return;
        int gap = Math.Clamp((int)Math.Round(GapSlider.Value, MidpointRounding.AwayFromZero), 0, 32);
        GapValueText.Text = Loc.F("{0} px", gap);
        if (_suppressUi || _isLoading?.Invoke() != false || _settings == null) return;
        _settings().CwSnapZonesGapPx = gap;
        _onChanged?.Invoke();
    }

    private void RenderLayoutsGallery()
    {
        if (LayoutsGrid == null) return;
        LayoutsGrid.Children.Clear();
        string activeId = _settings?.Invoke().CwSnapZonesActiveLayoutId ?? "preset-3col";

        foreach (var layout in _layouts)
        {
            var captured = layout;
            bool isActive = string.Equals(layout.Id, activeId, StringComparison.Ordinal);

            var cardGrid = new Grid { RowSpacing = 8 };
            cardGrid.RowDefinitions.Add(new RowDefinition { Height = new GridLength(68) });
            cardGrid.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });

            var thumbBorder = new Border
            {
                CornerRadius = new CornerRadius(10),
                Background = Tokens.Brush("PageBrush"),
                BorderBrush = Tokens.Brush("CardStrokeBrush"),
                BorderThickness = new Thickness(1),
                Padding = new Thickness(5),
                Child = BuildMiniLayoutVisual(layout.Zones, isActive),
            };
            Grid.SetRow(thumbBorder, 0);
            cardGrid.Children.Add(thumbBorder);

            var footer = new Grid { ColumnSpacing = 6 };
            footer.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
            footer.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
            string displayName = layout.IsPreset ? Loc.T(layout.Name) : layout.Name;
            var nameText = new TextBlock
            {
                Text = displayName,
                Style = (Style)Application.Current.Resources["RowTitleStyle"],
                FontSize = 13,
                VerticalAlignment = VerticalAlignment.Center,
                TextWrapping = TextWrapping.Wrap,
            };
            Grid.SetColumn(nameText, 0);
            footer.Children.Add(nameText);

            if (!layout.IsPreset)
            {
                var delBtn = new Button
                {
                    Style = (Style)Application.Current.Resources["IconButtonStyle"],
                    Width = 26,
                    Height = 26,
                    Content = new FontIcon { Glyph = "\uE711", FontSize = 11 },
                };
                ToolTipService.SetToolTip(delBtn, Loc.T("Remove"));
                delBtn.Click += async (_, _) => await DeleteCustomLayoutAsync(captured.Id);
                Grid.SetColumn(delBtn, 1);
                footer.Children.Add(delBtn);
            }
            Grid.SetRow(footer, 1);
            cardGrid.Children.Add(footer);

            var cardBtn = new Button
            {
                HorizontalAlignment = HorizontalAlignment.Stretch,
                HorizontalContentAlignment = HorizontalAlignment.Stretch,
                Padding = new Thickness(10),
                CornerRadius = new CornerRadius(16),
                Background = Tokens.Brush(isActive ? "TileActiveBrush" : "CardBrush"),
                BorderBrush = Tokens.Brush(isActive ? "AccentBrush" : "CardStrokeBrush"),
                BorderThickness = new Thickness(isActive ? 2 : 1),
                Content = cardGrid,
            };
            cardBtn.Click += async (_, _) => await ActivateLayoutAsync(captured);
            LayoutsGrid.Children.Add(cardBtn);
        }
    }

    private static Grid BuildMiniLayoutVisual(List<EditorZone> zones, bool isActive)
    {
        var canvas = new Canvas();
        var border = new Border { Child = canvas };
        border.SizeChanged += (_, e) =>
        {
            canvas.Children.Clear();
            double w = e.NewSize.Width;
            double h = e.NewSize.Height;
            if (w <= 4 || h <= 4) return;
            foreach (var z in zones)
            {
                double x = z.Left * w + 1.5;
                double y = z.Top * h + 1.5;
                double zw = Math.Max(4, (z.Right - z.Left) * w - 3.0);
                double zh = Math.Max(4, (z.Bottom - z.Top) * h - 3.0);
                var cell = new Border
                {
                    Width = zw,
                    Height = zh,
                    CornerRadius = new CornerRadius(4),
                    Background = new SolidColorBrush(isActive
                        ? Color.FromArgb(65, 10, 132, 255)
                        : Color.FromArgb(30, 128, 136, 150)),
                    BorderBrush = new SolidColorBrush(isActive
                        ? Color.FromArgb(200, 10, 132, 255)
                        : Color.FromArgb(110, 128, 136, 150)),
                    BorderThickness = new Thickness(1),
                };
                Canvas.SetLeft(cell, x);
                Canvas.SetTop(cell, y);
                canvas.Children.Add(cell);
            }
        };
        var host = new Grid();
        host.Children.Add(border);
        return host;
    }

    private async Task ActivateLayoutAsync(SnapLayoutVm layout)
    {
        if (_settings != null)
        {
            _settings().CwSnapZonesActiveLayoutId = layout.Id;
            _onChanged?.Invoke();
        }
        _editorZones = CloneZones(layout.Zones);
        _selectedZoneIndex = 0;
        RenderLayoutsGallery();
        RenderEditorCanvas();
        UpdateEditorButtons();

        if (_core != null && _core.Connected && _cwConfig != null)
        {
            _cwConfig["activeSnapLayoutId"] = layout.Id;
            await SaveCwConfigAsync();
        }
    }

    private async Task DeleteCustomLayoutAsync(string id)
    {
        _layouts.RemoveAll(l => !l.IsPreset && string.Equals(l.Id, id, StringComparison.Ordinal));
        if (_settings != null && string.Equals(_settings().CwSnapZonesActiveLayoutId, id, StringComparison.Ordinal))
        {
            _settings().CwSnapZonesActiveLayoutId = "preset-3col";
            _onChanged?.Invoke();
        }
        if (_core != null && _core.Connected && _cwConfig != null)
        {
            _cwConfig["snapLayouts"] = SerializeLayouts(_layouts);
            _cwConfig["activeSnapLayoutId"] = _settings?.Invoke().CwSnapZonesActiveLayoutId ?? "preset-3col";
            await SaveCwConfigAsync();
        }
        RenderLayoutsGallery();
    }

    private async void OnSaveCustomLayoutClicked(object sender, RoutedEventArgs e)
    {
        if (_editorZones.Count == 0) return;
        string rawName = LayoutNameBox.Text.Trim();
        string name = string.IsNullOrEmpty(rawName) ? Loc.F("Custom {0}", _layouts.Count + 1) : rawName;
        string id = $"custom-{DateTimeOffset.UtcNow.ToUnixTimeMilliseconds()}";

        var created = new SnapLayoutVm(id, name, false, CloneZones(_editorZones));
        _layouts.Add(created);
        LayoutNameBox.Text = "";

        if (_settings != null)
        {
            _settings().CwSnapZonesActiveLayoutId = id;
            _onChanged?.Invoke();
        }

        if (_core != null && _core.Connected)
        {
            _cwConfig ??= [];
            _cwConfig["snapLayouts"] = SerializeLayouts(_layouts);
            _cwConfig["activeSnapLayoutId"] = id;
            await SaveCwConfigAsync();
            ShowEditorStatus(Loc.F("Saved custom layout \"{0}\".", name));
        }
        else
        {
            ShowEditorStatus(Loc.T("Atrium core is not connected; layout was only updated locally."));
        }
        RenderLayoutsGallery();
    }

    private async Task SaveCwConfigAsync()
    {
        if (_core == null || !_core.Connected || _cwConfig == null) return;
        var res = await _core.SaveWindowEnhanceConfigAsync(_cwConfig);
        if (res is JsonObject obj && obj["op"]?.GetValue<string>() != "error")
        {
            _cwConfig = obj;
            _layouts = ParseLayouts(obj);
        }
    }

    private void ShowEditorStatus(string message)
    {
        EditorStatusText.Text = message;
        EditorStatusText.Visibility = string.IsNullOrWhiteSpace(message) ? Visibility.Collapsed : Visibility.Visible;
    }

    // ---- Visual Interactive Custom Grid Editor ----

    private void OnEditorCanvasSizeChanged(object sender, SizeChangedEventArgs e) => RenderEditorCanvas();

    private void OnSplitVertClicked(object sender, RoutedEventArgs e)
    {
        if (_selectedZoneIndex < 0 || _selectedZoneIndex >= _editorZones.Count) return;
        var z = _editorZones[_selectedZoneIndex];
        float w = z.Right - z.Left;
        if (w < MinCellSpan * 2f) return;
        float mid = MathF.Round(0.5f * (z.Left + z.Right), 2);
        var left = new EditorZone { Left = z.Left, Top = z.Top, Right = mid, Bottom = z.Bottom };
        var right = new EditorZone { Left = mid, Top = z.Top, Right = z.Right, Bottom = z.Bottom };
        _editorZones[_selectedZoneIndex] = left;
        _editorZones.Insert(_selectedZoneIndex + 1, right);
        RenderEditorCanvas();
        UpdateEditorButtons();
    }

    private void OnSplitHorizClicked(object sender, RoutedEventArgs e)
    {
        if (_selectedZoneIndex < 0 || _selectedZoneIndex >= _editorZones.Count) return;
        var z = _editorZones[_selectedZoneIndex];
        float h = z.Bottom - z.Top;
        if (h < MinCellSpan * 2f) return;
        float mid = MathF.Round(0.5f * (z.Top + z.Bottom), 2);
        var top = new EditorZone { Left = z.Left, Top = z.Top, Right = z.Right, Bottom = mid };
        var bottom = new EditorZone { Left = z.Left, Top = mid, Right = z.Right, Bottom = z.Bottom };
        _editorZones[_selectedZoneIndex] = top;
        _editorZones.Insert(_selectedZoneIndex + 1, bottom);
        RenderEditorCanvas();
        UpdateEditorButtons();
    }

    private void OnMergeAdjacentClicked(object sender, RoutedEventArgs e)
    {
        int partner = FindMergeableNeighborIndex(_selectedZoneIndex);
        if (partner < 0) return;
        var a = _editorZones[_selectedZoneIndex];
        var b = _editorZones[partner];
        var merged = new EditorZone
        {
            Left = Math.Min(a.Left, b.Left),
            Top = Math.Min(a.Top, b.Top),
            Right = Math.Max(a.Right, b.Right),
            Bottom = Math.Max(a.Bottom, b.Bottom),
        };
        int keep = Math.Min(_selectedZoneIndex, partner);
        int remove = Math.Max(_selectedZoneIndex, partner);
        _editorZones[keep] = merged;
        _editorZones.RemoveAt(remove);
        _selectedZoneIndex = keep;
        RenderEditorCanvas();
        UpdateEditorButtons();
    }

    private void OnDeleteZoneClicked(object sender, RoutedEventArgs e)
    {
        if (_editorZones.Count <= 1 || _selectedZoneIndex < 0 || _selectedZoneIndex >= _editorZones.Count) return;
        _editorZones.RemoveAt(_selectedZoneIndex);
        _selectedZoneIndex = Math.Clamp(_selectedZoneIndex, 0, _editorZones.Count - 1);
        RenderEditorCanvas();
        UpdateEditorButtons();
    }

    private void OnResetEditorClicked(object sender, RoutedEventArgs e)
    {
        _editorZones = DefaultGrid2x2();
        _selectedZoneIndex = 0;
        RenderEditorCanvas();
        UpdateEditorButtons();
        ShowEditorStatus("");
    }

    private int FindMergeableNeighborIndex(int idx)
    {
        if (idx < 0 || idx >= _editorZones.Count) return -1;
        var a = _editorZones[idx];
        for (int i = 0; i < _editorZones.Count; i++)
        {
            if (i == idx) continue;
            var b = _editorZones[i];
            bool sameVertical = Math.Abs(a.Top - b.Top) < EdgeTol && Math.Abs(a.Bottom - b.Bottom) < EdgeTol;
            bool touchHoriz = Math.Abs(a.Right - b.Left) < EdgeTol || Math.Abs(b.Right - a.Left) < EdgeTol;
            if (sameVertical && touchHoriz) return i;

            bool sameHorizontal = Math.Abs(a.Left - b.Left) < EdgeTol && Math.Abs(a.Right - b.Right) < EdgeTol;
            bool touchVert = Math.Abs(a.Bottom - b.Top) < EdgeTol || Math.Abs(b.Bottom - a.Top) < EdgeTol;
            if (sameHorizontal && touchVert) return i;
        }
        return -1;
    }

    private void UpdateEditorButtons()
    {
        if (SplitVertBtn == null) return;
        bool hasSel = _selectedZoneIndex >= 0 && _selectedZoneIndex < _editorZones.Count;
        var sel = hasSel ? _editorZones[_selectedZoneIndex] : default;
        SplitVertBtn.IsEnabled = hasSel && (sel.Right - sel.Left) >= MinCellSpan * 2f;
        SplitHorizBtn.IsEnabled = hasSel && (sel.Bottom - sel.Top) >= MinCellSpan * 2f;
        MergeBtn.IsEnabled = hasSel && FindMergeableNeighborIndex(_selectedZoneIndex) >= 0;
        DeleteZoneBtn.IsEnabled = hasSel && _editorZones.Count > 1;
    }

    private List<SharedDivider> CollectSharedDividers()
    {
        List<SharedDivider> dividers = [];
        List<float> vCoords = [];
        List<float> hCoords = [];
        foreach (var z in _editorZones)
        {
            if (z.Right > 0.05f && z.Right < 0.95f && !vCoords.Any(c => Math.Abs(c - z.Right) < EdgeTol)) vCoords.Add(z.Right);
            if (z.Bottom > 0.05f && z.Bottom < 0.95f && !hCoords.Any(c => Math.Abs(c - z.Bottom) < EdgeTol)) hCoords.Add(z.Bottom);
        }

        foreach (float x in vCoords)
        {
            List<(int Index, bool IsEnd)> edges = [];
            bool hasLeft = false;
            bool hasRight = false;
            for (int i = 0; i < _editorZones.Count; i++)
            {
                if (Math.Abs(_editorZones[i].Right - x) < EdgeTol)
                {
                    edges.Add((i, true));
                    hasLeft = true;
                }
                if (Math.Abs(_editorZones[i].Left - x) < EdgeTol)
                {
                    edges.Add((i, false));
                    hasRight = true;
                }
            }
            if (hasLeft && hasRight) dividers.Add(new SharedDivider(true, x, edges));
        }

        foreach (float y in hCoords)
        {
            List<(int Index, bool IsEnd)> edges = [];
            bool hasTop = false;
            bool hasBottom = false;
            for (int i = 0; i < _editorZones.Count; i++)
            {
                if (Math.Abs(_editorZones[i].Bottom - y) < EdgeTol)
                {
                    edges.Add((i, true));
                    hasTop = true;
                }
                if (Math.Abs(_editorZones[i].Top - y) < EdgeTol)
                {
                    edges.Add((i, false));
                    hasBottom = true;
                }
            }
            if (hasTop && hasBottom) dividers.Add(new SharedDivider(false, y, edges));
        }
        return dividers;
    }

    private void OnEditorPointerPressed(object sender, PointerRoutedEventArgs e)
    {
        double w = EditorCanvas.ActualWidth;
        double h = EditorCanvas.ActualHeight;
        if (w <= 10 || h <= 10) return;
        var pt = e.GetCurrentPoint(EditorCanvas).Position;
        float nx = (float)(pt.X / w);
        float ny = (float)(pt.Y / h);

        double hitTolPx = 9.0;
        foreach (var div in CollectSharedDividers())
        {
            if (div.Vertical && Math.Abs(pt.X - div.Coord * w) <= hitTolPx)
            {
                if (SpanMatches(div, ny))
                {
                    StartDividerDrag(div, e.Pointer);
                    return;
                }
            }
            else if (!div.Vertical && Math.Abs(pt.Y - div.Coord * h) <= hitTolPx)
            {
                if (SpanMatches(div, nx))
                {
                    StartDividerDrag(div, e.Pointer);
                    return;
                }
            }
        }

        for (int i = 0; i < _editorZones.Count; i++)
        {
            var z = _editorZones[i];
            if (nx >= z.Left && nx <= z.Right && ny >= z.Top && ny <= z.Bottom)
            {
                _selectedZoneIndex = i;
                RenderEditorCanvas();
                UpdateEditorButtons();
                break;
            }
        }
    }

    private bool SpanMatches(SharedDivider div, float orthoNorm)
    {
        foreach (var (idx, _) in div.Edges)
        {
            var z = _editorZones[idx];
            float lo = div.Vertical ? z.Top : z.Left;
            float hi = div.Vertical ? z.Bottom : z.Right;
            if (orthoNorm >= lo - 0.02f && orthoNorm <= hi + 0.02f) return true;
        }
        return false;
    }

    private void StartDividerDrag(SharedDivider div, Pointer pointer)
    {
        float lo = 0.05f;
        float hi = 0.95f;
        foreach (var (idx, isEnd) in div.Edges)
        {
            var z = _editorZones[idx];
            if (div.Vertical)
            {
                if (isEnd) lo = Math.Max(lo, z.Left + MinCellSpan);
                else hi = Math.Min(hi, z.Right - MinCellSpan);
            }
            else
            {
                if (isEnd) lo = Math.Max(lo, z.Top + MinCellSpan);
                else hi = Math.Min(hi, z.Bottom - MinCellSpan);
            }
        }
        if (hi <= lo) return;
        _draggingDivider = div;
        _dragMinBound = lo;
        _dragMaxBound = hi;
        EditorCanvas.CapturePointer(pointer);
    }

    private void OnEditorPointerMoved(object sender, PointerRoutedEventArgs e)
    {
        if (_draggingDivider == null) return;
        double w = EditorCanvas.ActualWidth;
        double h = EditorCanvas.ActualHeight;
        if (w <= 10 || h <= 10) return;
        var pt = e.GetCurrentPoint(EditorCanvas).Position;
        float raw = _draggingDivider.Vertical ? (float)(pt.X / w) : (float)(pt.Y / h);
        float snapped = Math.Clamp(MathF.Round(raw, 2), _dragMinBound, _dragMaxBound);

        foreach (var (idx, isEnd) in _draggingDivider.Edges)
        {
            var z = _editorZones[idx];
            if (_draggingDivider.Vertical)
            {
                if (isEnd) z.Right = snapped;
                else z.Left = snapped;
            }
            else
            {
                if (isEnd) z.Bottom = snapped;
                else z.Top = snapped;
            }
            _editorZones[idx] = z;
        }
        RenderEditorCanvas();
        UpdateEditorButtons();
    }

    private void OnEditorPointerReleased(object sender, PointerRoutedEventArgs e)
    {
        if (_draggingDivider == null) return;
        _draggingDivider = null;
        EditorCanvas.ReleasePointerCapture(e.Pointer);
    }

    private void OnEditorPointerCaptureLost(object sender, PointerRoutedEventArgs e) => _draggingDivider = null;

    private void RenderEditorCanvas()
    {
        if (EditorCanvas == null) return;
        EditorCanvas.Children.Clear();
        double w = EditorCanvas.ActualWidth;
        double h = EditorCanvas.ActualHeight;
        if (w <= 10 || h <= 10) return;

        for (int i = 0; i < _editorZones.Count; i++)
        {
            var z = _editorZones[i];
            bool sel = i == _selectedZoneIndex;
            double x = z.Left * w + 4;
            double y = z.Top * h + 4;
            double cw = Math.Max(12, (z.Right - z.Left) * w - 8);
            double ch = Math.Max(12, (z.Bottom - z.Top) * h - 8);

            var label = new TextBlock
            {
                Text = (i + 1).ToString(System.Globalization.CultureInfo.InvariantCulture),
                FontSize = 16,
                FontFamily = (FontFamily)Application.Current.Resources["EmphasisFont"],
                Foreground = Tokens.Brush(sel ? "AccentBrush" : "InkSecondaryBrush"),
                HorizontalAlignment = HorizontalAlignment.Center,
                VerticalAlignment = VerticalAlignment.Center,
            };
            var box = new Border
            {
                Width = cw,
                Height = ch,
                CornerRadius = new CornerRadius(10),
                Background = new SolidColorBrush(sel
                    ? Color.FromArgb(46, 10, 132, 255)
                    : Color.FromArgb(20, 128, 136, 150)),
                BorderBrush = Tokens.Brush(sel ? "AccentBrush" : "CardStrokeBrush"),
                BorderThickness = new Thickness(sel ? 2 : 1),
                Child = label,
                IsHitTestVisible = false,
            };
            Canvas.SetLeft(box, x);
            Canvas.SetTop(box, y);
            EditorCanvas.Children.Add(box);
        }

        // Draw subtle grab pills on shared internal dividers.
        foreach (var div in CollectSharedDividers())
        {
            float spanMin = 1f;
            float spanMax = 0f;
            foreach (var (idx, _) in div.Edges)
            {
                var z = _editorZones[idx];
                spanMin = Math.Min(spanMin, div.Vertical ? z.Top : z.Left);
                spanMax = Math.Max(spanMax, div.Vertical ? z.Bottom : z.Right);
            }
            if (spanMax <= spanMin) continue;
            var handle = new Rectangle
            {
                Width = div.Vertical ? 4 : Math.Max(18, (spanMax - spanMin) * w * 0.35),
                Height = div.Vertical ? Math.Max(18, (spanMax - spanMin) * h * 0.35) : 4,
                RadiusX = 2,
                RadiusY = 2,
                Fill = new SolidColorBrush(Color.FromArgb(145, 10, 132, 255)),
                IsHitTestVisible = false,
            };
            double cx = div.Vertical ? div.Coord * w - 2 : 0.5 * (spanMin + spanMax) * w - handle.Width * 0.5;
            double cy = div.Vertical ? 0.5 * (spanMin + spanMax) * h - handle.Height * 0.5 : div.Coord * h - 2;
            Canvas.SetLeft(handle, cx);
            Canvas.SetTop(handle, cy);
            EditorCanvas.Children.Add(handle);
        }
    }

    private static List<EditorZone> DefaultGrid2x2() =>
    [
        new() { Left = 0f, Top = 0f, Right = 0.5f, Bottom = 0.5f },
        new() { Left = 0.5f, Top = 0f, Right = 1f, Bottom = 0.5f },
        new() { Left = 0f, Top = 0.5f, Right = 0.5f, Bottom = 1f },
        new() { Left = 0.5f, Top = 0.5f, Right = 1f, Bottom = 1f },
    ];

    private static List<EditorZone> CloneZones(List<EditorZone> src)
    {
        List<EditorZone> copy = [];
        foreach (var z in src) copy.Add(z);
        return copy;
    }

    private static List<SnapLayoutVm> DefaultLayouts() =>
    [
        new("preset-2col", "2 Columns", true,
        [
            new() { Left = 0f, Top = 0f, Right = 0.5f, Bottom = 1f },
            new() { Left = 0.5f, Top = 0f, Right = 1f, Bottom = 1f },
        ]),
        new("preset-3col", "3 Columns", true,
        [
            new() { Left = 0f, Top = 0f, Right = 1f / 3f, Bottom = 1f },
            new() { Left = 1f / 3f, Top = 0f, Right = 2f / 3f, Bottom = 1f },
            new() { Left = 2f / 3f, Top = 0f, Right = 1f, Bottom = 1f },
        ]),
        new("preset-priority3", "Focus 3-Column", true,
        [
            new() { Left = 0f, Top = 0f, Right = 0.25f, Bottom = 1f },
            new() { Left = 0.25f, Top = 0f, Right = 0.75f, Bottom = 1f },
            new() { Left = 0.75f, Top = 0f, Right = 1f, Bottom = 1f },
        ]),
        new("preset-2x2", "2×2 Grid", true, DefaultGrid2x2()),
        new("preset-left-main", "Main + 2 Side", true,
        [
            new() { Left = 0f, Top = 0f, Right = 0.6f, Bottom = 1f },
            new() { Left = 0.6f, Top = 0f, Right = 1f, Bottom = 0.5f },
            new() { Left = 0.6f, Top = 0.5f, Right = 1f, Bottom = 1f },
        ]),
        new("preset-3x2", "3×2 Grid", true,
        [
            new() { Left = 0f, Top = 0f, Right = 1f / 3f, Bottom = 0.5f },
            new() { Left = 1f / 3f, Top = 0f, Right = 2f / 3f, Bottom = 0.5f },
            new() { Left = 2f / 3f, Top = 0f, Right = 1f, Bottom = 0.5f },
            new() { Left = 0f, Top = 0.5f, Right = 1f / 3f, Bottom = 1f },
            new() { Left = 1f / 3f, Top = 0.5f, Right = 2f / 3f, Bottom = 1f },
            new() { Left = 2f / 3f, Top = 0.5f, Right = 1f, Bottom = 1f },
        ]),
        new("preset-4x2", "4×2 Grid", true,
        [
            new() { Left = 0f, Top = 0f, Right = 0.25f, Bottom = 0.5f },
            new() { Left = 0.25f, Top = 0f, Right = 0.5f, Bottom = 0.5f },
            new() { Left = 0.5f, Top = 0f, Right = 0.75f, Bottom = 0.5f },
            new() { Left = 0.75f, Top = 0f, Right = 1f, Bottom = 0.5f },
            new() { Left = 0f, Top = 0.5f, Right = 0.25f, Bottom = 1f },
            new() { Left = 0.25f, Top = 0.5f, Right = 0.5f, Bottom = 1f },
            new() { Left = 0.5f, Top = 0.5f, Right = 0.75f, Bottom = 1f },
            new() { Left = 0.75f, Top = 0.5f, Right = 1f, Bottom = 1f },
        ]),
    ];

    private static List<SnapLayoutVm> ParseLayouts(JsonObject cfg)
    {
        if (cfg["snapLayouts"] is not JsonArray arr || arr.Count == 0) return DefaultLayouts();
        List<SnapLayoutVm> list = [];
        foreach (var node in arr)
        {
            if (node is not JsonObject obj) continue;
            string id = obj["id"]?.GetValue<string>() ?? "";
            string name = obj["name"]?.GetValue<string>() ?? id;
            bool isPreset = obj["isPreset"]?.GetValue<bool>() ?? false;
            if (string.IsNullOrEmpty(id) || obj["zones"] is not JsonArray za) continue;
            List<EditorZone> zones = [];
            foreach (var zNode in za)
            {
                if (zNode is not JsonObject zo) continue;
                zones.Add(new EditorZone
                {
                    Left = (float)(zo["left"]?.GetValue<double>() ?? 0),
                    Top = (float)(zo["top"]?.GetValue<double>() ?? 0),
                    Right = (float)(zo["right"]?.GetValue<double>() ?? 1),
                    Bottom = (float)(zo["bottom"]?.GetValue<double>() ?? 1),
                });
            }
            if (zones.Count > 0) list.Add(new SnapLayoutVm(id, name, isPreset, zones));
        }
        return list.Count > 0 ? list : DefaultLayouts();
    }

    private static JsonArray SerializeLayouts(List<SnapLayoutVm> layouts)
    {
        var arr = new JsonArray();
        foreach (var l in layouts)
        {
            var za = new JsonArray();
            foreach (var z in l.Zones)
            {
                za.Add(new JsonObject
                {
                    ["left"] = z.Left,
                    ["top"] = z.Top,
                    ["right"] = z.Right,
                    ["bottom"] = z.Bottom,
                });
            }
            arr.Add(new JsonObject
            {
                ["id"] = l.Id,
                ["name"] = l.Name,
                ["isPreset"] = l.IsPreset,
                ["zones"] = za,
            });
        }
        return arr;
    }
}
