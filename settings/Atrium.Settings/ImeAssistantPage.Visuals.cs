using System.Text.Json.Nodes;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Controls.Primitives;

namespace Atrium.Settings;

public sealed partial class ImeAssistantPage
{
    private void LoadCursorThemeUi()
    {
        if (_config == null)
            return;
        var cur = EnsureObj(_config, "cursorTheme");
        CursorThemeEnabledSwitch.IsOn = Bool(cur, "enabled", false);
        OnlyIBeamSwitch.IsOn = Bool(cur, "onlyIBeam", false);

        var packsObj = EnsureObj(cur, "packs");
        ComboBox[] combos = [CursorPackCN, CursorPackEN, CursorPackCaps, CursorPackUS, CursorPackJP, CursorPackKR];
        var options = new List<(string Tag, string Label)> { ("", Loc.T("System default (no override)")) };
        foreach (string p in _cursorPacks)
            options.Add((p, p));

        for (int i = 0; i < 6; i++)
        {
            SetComboItems(combos[i], options, localizeLabels: false);
            SelectComboTag(combos[i], Str(packsObj, StateKeys[i], ""));
        }
    }

    private void OnCursorThemeToggled(object s, RoutedEventArgs e)
    {
        if (_suppressUiEvents || _config == null)
            return;
        var cur = EnsureObj(_config, "cursorTheme");
        cur["enabled"] = CursorThemeEnabledSwitch.IsOn;
        cur["onlyIBeam"] = OnlyIBeamSwitch.IsOn;
        CommitAssistantConfigAsync();
    }

    private void OnCursorPackChanged(object s, SelectionChangedEventArgs e)
    {
        if (_suppressUiEvents || _config == null || s is not ComboBox { Tag: string idxText } || !int.TryParse(idxText, out int idx))
            return;
        var packsObj = EnsureObj(EnsureObj(_config, "cursorTheme"), "packs");
        packsObj[StateKeys[idx]] = GetComboTag((ComboBox)s, "");
        CommitAssistantConfigAsync();
    }

    private JsonObject CurrentSymbolConfig() => EnsureObj(_config!, _symTarget == "cursor" ? "cursorSymbol" : "caretSymbol");

    private void LoadSymbolUi()
    {
        if (_config == null)
            return;
        var sym = CurrentSymbolConfig();
        SelectComboTag(SymTypeCombo, Int(sym, "type", 0).ToString());
        SelectComboTag(SymOriginYCombo, Str(sym, "originY", "below"));
        SelectComboTag(SymCornerCombo, Int(sym, "cornerPreference", 3).ToString());
        SelectComboTag(SymShowModeCombo, Str(sym, "showMode", "blacklist"));

        int hideDelay = Int(sym, "hideDelayMs", 0);
        SymHideDelaySlider.Value = hideDelay;
        SymHideDelayText.Text = hideDelay == 0 ? Loc.T("Always visible") : $"{hideDelay} ms";

        bool isCaret = _symTarget == "caret";
        SymOriginYCombo.IsEnabled = isCaret;
        SymJabSwitch.IsEnabled = isCaret;
        SymJabSwitch.IsOn = isCaret && Bool(sym, "jabEnabled", false);

        var imgOptions = new List<(string Tag, string Label)> { ("", Loc.T("None")) };
        foreach (string img in _symbolImages)
            imgOptions.Add((img, img));
        SetComboItems(SymPicCombo, imgOptions, localizeLabels: false);

        if (SymStateSelectCombo.SelectedIndex < 0)
            SymStateSelectCombo.SelectedIndex = 0;
        LoadSymbolStateStyleFields();
        RebuildSymFilterList();
        RebuildSymAdvancedList();
    }

    private void LoadSymbolStateStyleFields()
    {
        if (_config == null)
            return;
        var sym = CurrentSymbolConfig();
        int type = Int(sym, "type", 0);
        string state = GetComboTag(SymStateSelectCombo, "CN");
        var st = EnsureObj(EnsureObj(sym, "stateStyles"), state);

        SymTextBox.Text = Str(st, "textContent", "");
        SymTextColorBox.Text = Str(st, "textColor", "0xFFFFFF");
        if (type == 2)
        {
            SymBgColorBox.Text = Str(st, "shapeColor", "0xFF0000");
            SymSizeBox.Text = Int(st, "shapeW", 9).ToString();
            SymHeightBox.Text = Int(st, "shapeH", 9).ToString();
            SymOffXBox.Text = Int(st, "shapeOffsetX", 0).ToString();
            SymOffYBox.Text = Int(st, "shapeOffsetY", 10).ToString();
            SymOpacityBox.Text = Int(st, "shapeOpacity", 222).ToString();
        }
        else if (type == 1)
        {
            SymBgColorBox.Text = Str(st, "shapeColor", "0xFF0000");
            SymSizeBox.Text = Int(st, "pictureW", 15).ToString();
            SymHeightBox.Text = Int(st, "pictureH", 15).ToString();
            SymOffXBox.Text = Int(st, "pictureOffsetX", -25).ToString();
            SymOffYBox.Text = Int(st, "pictureOffsetY", 0).ToString();
            SymOpacityBox.Text = Int(st, "shapeOpacity", 255).ToString();
        }
        else
        {
            SymBgColorBox.Text = Str(st, "textBgColor", "0xFF0000");
            SymSizeBox.Text = Int(st, "textSize", 14).ToString();
            SymHeightBox.Text = Int(st, "textWeight", 600).ToString();
            SymOffXBox.Text = Int(st, "textOffsetX", 0).ToString();
            SymOffYBox.Text = Int(st, "textOffsetY", 10).ToString();
            SymOpacityBox.Text = Int(st, "textOpacity", 222).ToString();
        }
        SelectComboTag(SymPicCombo, Str(st, "picturePath", ""));
    }

    private void OnSymbolTargetChecked(object s, RoutedEventArgs e)
    {
        if (s is not RadioButton { Tag: string tag } || _config == null)
            return;
        _symTarget = tag == "cursor" ? "cursor" : "caret";
        _suppressUiEvents = true;
        try { LoadSymbolUi(); }
        finally { _suppressUiEvents = false; }
    }

    private void OnSymbolOptionChanged(object s, SelectionChangedEventArgs e)
    {
        if (_suppressUiEvents || _config == null)
            return;
        var sym = CurrentSymbolConfig();
        sym["type"] = int.TryParse(GetComboTag(SymTypeCombo, "0"), out int t) ? t : 0;
        sym["originY"] = GetComboTag(SymOriginYCombo, "below");
        sym["cornerPreference"] = int.TryParse(GetComboTag(SymCornerCombo, "3"), out int c) ? c : 3;
        sym["showMode"] = GetComboTag(SymShowModeCombo, "blacklist");

        _suppressUiEvents = true;
        try { LoadSymbolStateStyleFields(); }
        finally { _suppressUiEvents = false; }
        CommitAssistantConfigAsync();
    }

    private void OnSymbolSliderChanged(object s, RangeBaseValueChangedEventArgs e)
    {
        int val = (int)Math.Round(SymHideDelaySlider.Value);
        SymHideDelayText.Text = val == 0 ? Loc.T("Always visible") : $"{val} ms";
        if (_suppressUiEvents || _config == null)
            return;
        CurrentSymbolConfig()["hideDelayMs"] = val;
        CommitAssistantConfigAsync();
    }

    private void OnSymbolJabToggled(object s, RoutedEventArgs e)
    {
        if (_suppressUiEvents || _config == null || _symTarget != "caret")
            return;
        CurrentSymbolConfig()["jabEnabled"] = SymJabSwitch.IsOn;
        CommitAssistantConfigAsync();
    }

    private void OnSymStateSelected(object s, SelectionChangedEventArgs e)
    {
        if (_suppressUiEvents || _config == null)
            return;
        _suppressUiEvents = true;
        try { LoadSymbolStateStyleFields(); }
        finally { _suppressUiEvents = false; }
    }

    private void OnSymPicChanged(object s, SelectionChangedEventArgs e)
    {
        if (_suppressUiEvents || _config == null)
            return;
        string state = GetComboTag(SymStateSelectCombo, "CN");
        var st = EnsureObj(EnsureObj(CurrentSymbolConfig(), "stateStyles"), state);
        st["picturePath"] = GetComboTag(SymPicCombo, "");
        CommitAssistantConfigAsync();
    }

    private void OnSymStyleLostFocus(object s, RoutedEventArgs e)
    {
        if (_suppressUiEvents || _config == null)
            return;
        var sym = CurrentSymbolConfig();
        int type = Int(sym, "type", 0);
        string state = GetComboTag(SymStateSelectCombo, "CN");
        var st = EnsureObj(EnsureObj(sym, "stateStyles"), state);

        st["textContent"] = SymTextBox.Text;
        st["textColor"] = SymTextColorBox.Text.Trim();
        _ = int.TryParse(SymSizeBox.Text, out int sz);
        _ = int.TryParse(SymHeightBox.Text, out int ht);
        _ = int.TryParse(SymOffXBox.Text, out int ox);
        _ = int.TryParse(SymOffYBox.Text, out int oy);
        _ = int.TryParse(SymOpacityBox.Text, out int op);

        if (type == 2)
        {
            st["shapeColor"] = SymBgColorBox.Text.Trim();
            if (sz > 0) st["shapeW"] = sz;
            if (ht > 0) st["shapeH"] = ht;
            st["shapeOffsetX"] = ox;
            st["shapeOffsetY"] = oy;
            if (op > 0) st["shapeOpacity"] = op;
        }
        else if (type == 1)
        {
            if (sz > 0) st["pictureW"] = sz;
            if (ht > 0) st["pictureH"] = ht;
            st["pictureOffsetX"] = ox;
            st["pictureOffsetY"] = oy;
        }
        else
        {
            st["textBgColor"] = SymBgColorBox.Text.Trim();
            if (sz > 0) st["textSize"] = sz;
            if (ht >= 100) st["textWeight"] = ht;
            st["textOffsetX"] = ox;
            st["textOffsetY"] = oy;
            if (op > 0) st["textOpacity"] = op;
        }
        CommitAssistantConfigAsync();
    }

    private void LoadOverlayUi()
    {
        if (_config == null)
            return;
        var ov = EnsureObj(_config, "overlay");
        OverlayEnabledSwitch.IsOn = Bool(ov, "enabled", false);
        OverlayGlassSwitch.IsOn = Bool(ov, "liquidGlass", true);
        OverlayFocusScreenSwitch.IsOn = Bool(ov, "onlyFocusScreen", true);

        SelectComboTag(OverlayAnimCombo, Int(ov, "animation", 1).ToString());
        SelectComboTag(OverlayCornerCombo, Int(ov, "cornerPreference", 2).ToString());
        SelectComboTag(OverlayShowModeCombo, Str(ov, "showMode", "blacklist"));

        int delay = Int(ov, "hideDelayMs", 1800);
        OverlayHideDelaySlider.Value = delay;
        OverlayHideDelayText.Text = delay == 0 ? Loc.T("Always visible") : $"{delay} ms";

        OvReshowProcCheck.IsChecked = Bool(ov, "reshowOnProcess", false);
        OvReshowTitleCheck.IsChecked = Bool(ov, "reshowOnTitle", false);
        OvReshowClassCheck.IsChecked = Bool(ov, "reshowOnClass", false);
        OvNormalCheck.IsChecked = Bool(ov, "showOnNormal", true);
        OvMaxCheck.IsChecked = Bool(ov, "showOnMaximized", true);
        OvFullCheck.IsChecked = Bool(ov, "showOnFullscreen", true);

        if (OverlayStateCombo.SelectedIndex < 0)
            OverlayStateCombo.SelectedIndex = 0;
        LoadOverlayStateFields();
    }

    private void LoadOverlayStateFields()
    {
        if (_config == null)
            return;
        string state = GetComboTag(OverlayStateCombo, "CN");
        var st = EnsureObj(EnsureObj(EnsureObj(_config, "overlay"), "stateStyles"), state);
        OvTextBox.Text = Str(st, "text", state);
        SelectComboTag(OvPosCombo, Str(st, "basePosition", "center"));
        OvBgColorBox.Text = Str(st, "bgColor", "0xFF0000");
        OvTextColorBox.Text = Str(st, "textColor", "0xFFFFFF");
        OvSizeBox.Text = Int(st, "size", 18).ToString();
        OvOffXBox.Text = Int(st, "offsetX", 0).ToString();
        OvOffYBox.Text = Int(st, "offsetY", 0).ToString();
        OvOpacityBox.Text = Int(st, "opacity", 222).ToString();
    }

    private void OnOverlaySwitchToggled(object s, RoutedEventArgs e)
    {
        if (_suppressUiEvents || _config == null)
            return;
        var ov = EnsureObj(_config, "overlay");
        ov["enabled"] = OverlayEnabledSwitch.IsOn;
        ov["liquidGlass"] = OverlayGlassSwitch.IsOn;
        ov["onlyFocusScreen"] = OverlayFocusScreenSwitch.IsOn;
        CommitAssistantConfigAsync();
    }

    private void OnOverlayOptionChanged(object s, SelectionChangedEventArgs e)
    {
        if (_suppressUiEvents || _config == null)
            return;
        var ov = EnsureObj(_config, "overlay");
        ov["animation"] = int.TryParse(GetComboTag(OverlayAnimCombo, "1"), out int a) ? a : 1;
        ov["cornerPreference"] = int.TryParse(GetComboTag(OverlayCornerCombo, "2"), out int c) ? c : 2;
        ov["showMode"] = GetComboTag(OverlayShowModeCombo, "blacklist");
        CommitAssistantConfigAsync();
    }

    private void OnOverlaySliderChanged(object s, RangeBaseValueChangedEventArgs e)
    {
        int val = (int)Math.Round(OverlayHideDelaySlider.Value);
        OverlayHideDelayText.Text = val == 0 ? Loc.T("Always visible") : $"{val} ms";
        if (_suppressUiEvents || _config == null)
            return;
        EnsureObj(_config, "overlay")["hideDelayMs"] = val;
        CommitAssistantConfigAsync();
    }

    private void OnOverlayCheckChanged(object s, RoutedEventArgs e)
    {
        if (_suppressUiEvents || _config == null)
            return;
        var ov = EnsureObj(_config, "overlay");
        ov["reshowOnProcess"] = OvReshowProcCheck.IsChecked == true;
        ov["reshowOnTitle"] = OvReshowTitleCheck.IsChecked == true;
        ov["reshowOnClass"] = OvReshowClassCheck.IsChecked == true;
        ov["showOnNormal"] = OvNormalCheck.IsChecked == true;
        ov["showOnMaximized"] = OvMaxCheck.IsChecked == true;
        ov["showOnFullscreen"] = OvFullCheck.IsChecked == true;
        CommitAssistantConfigAsync();
    }

    private void OnOverlayStateSelected(object s, SelectionChangedEventArgs e)
    {
        if (_suppressUiEvents || _config == null)
            return;
        _suppressUiEvents = true;
        try { LoadOverlayStateFields(); }
        finally { _suppressUiEvents = false; }
    }

    private void OnOverlayPosChanged(object s, SelectionChangedEventArgs e)
    {
        if (_suppressUiEvents || _config == null)
            return;
        string state = GetComboTag(OverlayStateCombo, "CN");
        EnsureObj(EnsureObj(EnsureObj(_config, "overlay"), "stateStyles"), state)["basePosition"] = GetComboTag(OvPosCombo, "center");
        CommitAssistantConfigAsync();
    }

    private void OnOverlayStyleLostFocus(object s, RoutedEventArgs e)
    {
        if (_suppressUiEvents || _config == null)
            return;
        string state = GetComboTag(OverlayStateCombo, "CN");
        var st = EnsureObj(EnsureObj(EnsureObj(_config, "overlay"), "stateStyles"), state);
        st["text"] = OvTextBox.Text;
        st["bgColor"] = OvBgColorBox.Text.Trim();
        st["textColor"] = OvTextColorBox.Text.Trim();
        if (int.TryParse(OvSizeBox.Text, out int sz) && sz > 0) st["size"] = sz;
        if (int.TryParse(OvOffXBox.Text, out int ox)) st["offsetX"] = ox;
        if (int.TryParse(OvOffYBox.Text, out int oy)) st["offsetY"] = oy;
        if (int.TryParse(OvOpacityBox.Text, out int op) && op > 0) st["opacity"] = op;
        CommitAssistantConfigAsync();
    }

    private void LoadBorderUi()
    {
        if (_config == null)
            return;
        var bd = EnsureObj(_config, "border");
        BorderEnabledSwitch.IsOn = Bool(bd, "enabled", false);
        SelectComboTag(BorderShowModeCombo, Str(bd, "showMode", "blacklist"));
        BorderPinnedColorBox.Text = Str(bd, "pinnedColor", "0x00CCCC");
        BorderPinnedWidthBox.Text = Int(bd, "pinnedWidth", 3).ToString();
        BorderHideDelayBox.Text = Int(bd, "hideDelayMs", 0).ToString();
        BdNormalCheck.IsChecked = Bool(bd, "showOnNormal", true);
        BdMaxCheck.IsChecked = Bool(bd, "showOnMaximized", true);
        BdFullCheck.IsChecked = Bool(bd, "showOnFullscreen", true);
        BdMaxTopCheck.IsChecked = Bool(bd, "maxTop", true);
        BdMaxBottomCheck.IsChecked = Bool(bd, "maxBottom", true);
        BdMaxLeftCheck.IsChecked = Bool(bd, "maxLeft", true);
        BdMaxRightCheck.IsChecked = Bool(bd, "maxRight", true);
        if (BorderStateCombo.SelectedIndex < 0)
            BorderStateCombo.SelectedIndex = 0;
        LoadBorderStateFields();
    }

    private void LoadBorderStateFields()
    {
        if (_config == null)
            return;
        string state = GetComboTag(BorderStateCombo, "CN");
        var st = EnsureObj(EnsureObj(EnsureObj(_config, "border"), "stateStyles"), state);
        BorderStateColorBox.Text = Str(st, "color", "0xFF0000");
        BorderStateWidthBox.Text = Int(st, "width", 3).ToString();
    }

    private void OnBorderSwitchToggled(object s, RoutedEventArgs e)
    {
        if (_suppressUiEvents || _config == null)
            return;
        EnsureObj(_config, "border")["enabled"] = BorderEnabledSwitch.IsOn;
        CommitAssistantConfigAsync();
    }

    private void OnBorderOptionChanged(object s, SelectionChangedEventArgs e)
    {
        if (_suppressUiEvents || _config == null)
            return;
        EnsureObj(_config, "border")["showMode"] = GetComboTag(BorderShowModeCombo, "blacklist");
        CommitAssistantConfigAsync();
    }

    private void OnBorderStateSelected(object s, SelectionChangedEventArgs e)
    {
        if (_suppressUiEvents || _config == null)
            return;
        _suppressUiEvents = true;
        try { LoadBorderStateFields(); }
        finally { _suppressUiEvents = false; }
    }

    private void OnBorderStyleLostFocus(object s, RoutedEventArgs e)
    {
        if (_suppressUiEvents || _config == null)
            return;
        var bd = EnsureObj(_config, "border");
        bd["pinnedColor"] = BorderPinnedColorBox.Text.Trim();
        if (int.TryParse(BorderPinnedWidthBox.Text, out int pw) && pw > 0) bd["pinnedWidth"] = pw;
        if (int.TryParse(BorderHideDelayBox.Text, out int hd) && hd >= 0) bd["hideDelayMs"] = hd;

        string state = GetComboTag(BorderStateCombo, "CN");
        var st = EnsureObj(EnsureObj(bd, "stateStyles"), state);
        st["color"] = BorderStateColorBox.Text.Trim();
        if (int.TryParse(BorderStateWidthBox.Text, out int sw) && sw > 0) st["width"] = sw;
        CommitAssistantConfigAsync();
    }

    private void OnBorderCheckChanged(object s, RoutedEventArgs e)
    {
        if (_suppressUiEvents || _config == null)
            return;
        var bd = EnsureObj(_config, "border");
        bd["showOnNormal"] = BdNormalCheck.IsChecked == true;
        bd["showOnMaximized"] = BdMaxCheck.IsChecked == true;
        bd["showOnFullscreen"] = BdFullCheck.IsChecked == true;
        bd["maxTop"] = BdMaxTopCheck.IsChecked == true;
        bd["maxBottom"] = BdMaxBottomCheck.IsChecked == true;
        bd["maxLeft"] = BdMaxLeftCheck.IsChecked == true;
        bd["maxRight"] = BdMaxRightCheck.IsChecked == true;
        CommitAssistantConfigAsync();
    }
}
