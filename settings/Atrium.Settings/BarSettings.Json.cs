using System.Globalization;
using System.Text.Json.Nodes;

namespace Atrium.Settings;

internal sealed partial class BarSettings
{
    public JsonObject ToJson()
    {
        var o = new JsonObject
        {
            ["version"] = CurrentVersion,
            ["preset"] = Preset,
            ["transparency"] = Transparency,
            ["cornerRadius"] = CornerRadius,
            ["blur"] = Blur,
            ["refraction"] = Refraction,
            ["edge"] = Edge,
            ["dispersion"] = Dispersion,
            ["highlight"] = Highlight,
            ["shadow"] = Shadow,
            ["tint"] = "#" + Tint.ToString("X6", CultureInfo.InvariantCulture),
            ["width"] = Width,
            ["height"] = Height,
            ["margin"] = Margin,
            ["iconSize"] = IconSize,
            ["iconSpacing"] = IconSpacing,
            ["magnify"] = Magnify,
            ["hoverRise"] = HoverRise,
            ["riseNear"] = RiseNear,
            ["magnifyNear"] = MagnifyNear,
            ["nearEnter"] = NearEnter,
            ["nearLeave"] = NearLeave,
            ["showClock"] = ShowClock,
            ["showClockSeconds"] = ShowClockSeconds,
            ["showTray"] = ShowTray,
            ["trayHost"] = TrayHost,
            ["showStart"] = ShowStart,
            ["startTray"] = StartTray,
            ["startStatus"] = StartStatus,
            ["startCentered"] = StartCentered,
            ["startWithBar"] = StartWithBar,
            ["startHideLabels"] = StartHideLabels,
            ["showStatus"] = ShowStatus,
            ["showNotifications"] = ShowNotifications,
            ["showDesktop"] = ShowDesktop,
            ["autoWidth"] = AutoWidth,
            ["showRunning"] = ShowRunning,
            ["showLaunchpad"] = ShowLaunchpad,
            ["launchpadMaterial"] = LaunchpadMaterial,
            ["launchpadLayout"] = LaunchpadLayout,
            ["launchpadHideLabels"] = LaunchpadHideLabels,
            ["showNowPlaying"] = ShowNowPlaying,
            ["nowPlayingShowPaused"] = NowPlayingShowPaused,
            ["nowPlayingMotion"] = NowPlayingMotion,
            ["nowPlayingRhythm"] = NowPlayingRhythm,
            ["nowPlayingAppMode"] = NowPlayingAppMode,
            ["showFolderStacks"] = ShowFolderStacks,
            ["folderStackLayout"] = FolderStackLayout,
            ["folderStackMax"] = (double)FolderStackMax, // as the other numbers: read back as a double in memory too
            ["textColor"] = TextColor,
            ["language"] = Language,
            ["autoHide"] = AutoHide,
            ["barDodge"] = BarDodge,
            ["barReserve"] = BarReserve,
            ["barFullscreenHide"] = BarFullscreenHide,
            ["barEdge"] = BarEdge,
            ["statusStyle"] = StatusStyle,
            ["menuBar"] = MenuBar,
            ["menuBarStyle"] = MenuBarStyle,
            ["menuBarFontSize"] = (double)MenuBarFontSize,
            ["dockDisplayMode"] = DockDisplayMode,
            ["dockDisplayDelay"] = DockDisplayDelay,
            ["dockDisplay"] = DockDisplay,
            ["desktopDisplay"] = DesktopDisplay,
            ["taskbarApps"] = TaskbarApps,
            ["taskbarRightPrimaryOnly"] = TaskbarRightPrimaryOnly,
            ["windowsContextMenu"] = WindowsContextMenu,
            ["clickWindowPicker"] = ClickWindowPicker,
            ["taskbarAppVolume"] = TaskbarAppVolume,
            ["taskbarAppVolumeStep"] = TaskbarAppVolumeStep,
            ["notifyTimeout"] = NotifyTimeout,
            ["notifyAlways"] = NotifyAlways,
            ["notifyPlacement"] = NotifyPlacement,
            ["notifyHideBody"] = NotifyHideBody,
            ["notifyFullscreen"] = NotifyFullscreen,
            ["imeStatus"] = ImeStatus,
            ["imeBubble"] = ImeBubble,
            ["imeAssistantEnabled"] = ImeAssistantEnabled,
            ["notifyListener"] = NotifyListener,
            ["notifyWeChat"] = NotifyWeChat,
            ["wechatBlockOfficial"] = WeChatBlockOfficial,
            ["wechatReadDb"] = WeChatReadDb,
            ["notifyFeishu"] = NotifyFeishu,
            ["notifyQQ"] = NotifyQQ,
            ["notifyWeCom"] = NotifyWeCom,
            ["notifyDingTalk"] = NotifyDingTalk,
            ["attentionLight"] = AttentionLight,
            ["attentionBounce"] = AttentionBounce,
            ["barBadges"] = BarBadges,
            ["bar"] = Bar,
            ["widgets"] = Widgets,
            ["widgetsOnRight"] = WidgetsOnRight,
            ["widgetBackdrop"] = WidgetBackdrop,
            ["stageManager"] = StageManager,
            ["stageDisplayMode"] = StageDisplayMode,
            ["stageOnRight"] = StageOnRight,
            ["stageOuterEdge"] = StageOuterEdge,
            ["stageAutoHide"] = StageAutoHide,
            ["stageMinimize"] = StageMinimize,
            ["stageDragMerge"] = StageDragMerge,
            ["stageAvoid"] = StageAvoid,
            ["stageCloseButton"] = StageCloseButton,
            ["stageScrollWrap"] = StageScrollWrap,
            ["stageNotFullscreen"] = StageNotFullscreen,
            ["stageManualShelve"] = StageManualShelve,
            ["stageEdgeShelve"] = StageEdgeShelve,
            ["stageGenieEffect"] = StageGenieEffect,
            ["stageFreezeBreathIntervalSec"] = (double)StageFreezeBreathIntervalSec,
            ["stageFreezeBreathWakeMs"] = (double)StageFreezeBreathWakeMs,
            ["stageFreezeTrimMemory"] = StageFreezeTrimMemory,
            ["stageFreezeHotkey"] = StageFreezeHotkey,
            ["widgetMaterial"] = WidgetMaterial,
            ["widgetLocationMode"] = WidgetLocationMode,
            ["widgetLocationCountry"] = WidgetLocationCountry,
            ["widgetLocationRegion"] = WidgetLocationRegion,
            ["widgetLocationCity"] = WidgetLocationCity,
            ["widgetLocationCoords"] = WidgetLocationCoords,
            ["widgetLocationTimezone"] = WidgetLocationTimezone,
            ["hideTaskbar"] = HideTaskbar,
            ["hideTaskbarKeepWindow"] = HideTaskbarKeepWindow,
            ["genieMinimize"] = GenieMinimize,
            ["genieSpeed"] = GenieSpeed,
            ["windowPeek"] = WindowPeek,
            ["hideBanners"] = HideBanners,
            ["remoteVisible"] = RemoteVisible,
            ["winKeyStart"] = WinKeyStart,
            ["winNumbers"] = WinNumbers,
            ["startOnLogin"] = StartOnLogin,
            ["startupMode"] = StartupMode,
            ["startupElevated"] = StartupElevated,
            ["alwaysRunAsAdmin"] = AlwaysRunAsAdmin,
            ["autoUpdate"] = AutoUpdate,
            ["statsOverlay"] = StatsOverlay,
            ["statsPlacement"] = StatsPlacement,
            ["statsClickThrough"] = StatsClickThrough,
            ["statsGlassMode"] = StatsGlassMode,
            ["statsTheme"] = StatsTheme,
            ["statsScale"] = (double)StatsScale,
            ["statsRefreshMs"] = (double)StatsRefreshMs,
            ["statsShowVram"] = StatsShowVram,
            ["statsHotkeys"] = StatsHotkeys,
            ["statsCustomPos"] = StatsCustomPos,
            ["statsPosX"] = (double)StatsPosX,
            ["statsPosY"] = (double)StatsPosY,
            ["notifyCardsEnabled"] = NotifyCardsEnabled,
            ["islandEnabled"] = IslandEnabled,
            ["islandEmbedMenuBar"] = IslandEmbedMenuBar,
            ["islandHoverExpand"] = IslandHoverExpand,
            ["islandGenieEffect"] = IslandGenieEffect,
            ["islandFontSize"] = (double)IslandFontSize,
            ["islandPreviewSeconds"] = (double)IslandPreviewSeconds,
            ["islandTranslateEnabled"] = IslandTranslateEnabled,
            ["islandTranslateCli"] = IslandTranslateCli,
            ["islandTranslateModel"] = IslandTranslateModel,
            ["islandTranslateEffort"] = IslandTranslateEffort,
            ["islandTranslatePrewarm"] = IslandTranslatePrewarm,
            ["islandTranslateTarget"] = IslandTranslateTarget,
            ["islandClipboardEnabled"] = IslandClipboardEnabled,
            ["islandClipboardMax"] = (double)IslandClipboardMax,
            ["islandClipboardRetentionDays"] = (double)IslandClipboardRetentionDays,
            ["islandFileShelfEnabled"] = IslandFileShelfEnabled,
            ["islandFileShelfCleanDays"] = (double)IslandFileShelfCleanDays,
            ["islandAgentEnabled"] = IslandAgentEnabled,
            ["islandMailEnabled"] = IslandMailEnabled,
            ["islandMailProxy"] = IslandMailProxy,
            ["islandScreenshotEnabled"] = IslandScreenshotEnabled,
            ["islandOffWorkTime"] = IslandOffWorkTime,
            ["quickDropEnabled"] = QuickDropEnabled,
            ["quickDropAlias"] = QuickDropAlias,
            ["quickDropAutoAccept"] = QuickDropAutoAccept,
            ["cwEnabled"] = CwEnabled,
            ["cwEdgeHideEnabled"] = CwEdgeHideEnabled,
            ["cwEdgeHideLeft"] = CwEdgeHideLeft,
            ["cwEdgeHideRight"] = CwEdgeHideRight,
            ["cwEdgeHideTop"] = CwEdgeHideTop,
            ["cwEdgeHideBottom"] = CwEdgeHideBottom,
            ["cwEdgeHideShowHint"] = CwEdgeHideShowHint,
            ["cwEdgeHideSpeedMs"] = (double)CwEdgeHideSpeedMs,
            ["cwEdgeHideHotkey"] = CwEdgeHideHotkey,
            ["cwEdgeHideRestoreAllHotkey"] = CwEdgeHideRestoreAllHotkey,
            ["cwEdgeHideExclusions"] = CwEdgeHideExclusions,
            ["cwHotCornersEnabled"] = CwHotCornersEnabled,
            ["cwHotCornersShowHint"] = CwHotCornersShowHint,
            ["cwHotCornersDelayMs"] = (double)CwHotCornersDelayMs,
            ["cwHotCornersSizePx"] = (double)CwHotCornersSizePx,
            ["cwHotCornersToggleHotkey"] = CwHotCornersToggleHotkey,
            ["cwGesturesEnabled"] = CwGesturesEnabled,
            ["cwGesturesButton"] = CwGesturesButton,
            ["cwGesturesShowTrail"] = CwGesturesShowTrail,
            ["cwGesturesToggleHotkey"] = CwGesturesToggleHotkey,
            ["cwGesturesExclusions"] = CwGesturesExclusions,
            ["cwLayoutsEnabled"] = CwLayoutsEnabled,
            ["cwLayoutsSaveHotkey"] = CwLayoutsSaveHotkey,
            ["cwLayoutsRestoreLastHotkey"] = CwLayoutsRestoreLastHotkey,
            ["cwAltDragEnabled"] = CwAltDragEnabled,
            ["cwAltDragModifier"] = CwAltDragModifier,
            ["cwAltDragExclusions"] = CwAltDragExclusions,
            ["cwPinTopEnabled"] = CwPinTopEnabled,
            ["cwPinTopShowBadge"] = CwPinTopShowBadge,
            ["cwPinTopHotkey"] = CwPinTopHotkey,
            ["cwPinWheelOpacity"] = CwPinWheelOpacity,
            ["cwScreenshotHotkey"] = CwScreenshotHotkey,
            ["cwQuickPinHotkey"] = CwQuickPinHotkey,
            ["cwQuickOcrHotkey"] = CwQuickOcrHotkey,
            ["cwQuickTranslateHotkey"] = CwQuickTranslateHotkey,
            ["cwQuickOcrAutoTranslate"] = CwQuickOcrAutoTranslate,
            ["cwSnapZonesEnabled"] = CwSnapZonesEnabled,
            ["cwSuppressSystemSnap"] = CwSuppressSystemSnap,
            ["cwSnapZonesGapPx"] = (double)CwSnapZonesGapPx,
            ["cwSnapZonesActiveLayoutId"] = CwSnapZonesActiveLayoutId,
            ["memCleanEnabled"] = MemCleanEnabled,
            ["memCleanAutoEnabled"] = MemCleanAutoEnabled,
            ["memCleanThresholdPercent"] = (double)MemCleanThresholdPercent,
            ["memCleanIntervalMinutes"] = (double)MemCleanIntervalMinutes,
            ["memCleanCooldownSeconds"] = (double)MemCleanCooldownSeconds,
            ["memCleanPauseInGame"] = MemCleanPauseInGame,
            ["memCleanOnGameExit"] = MemCleanOnGameExit,
            ["memCleanShowNotification"] = MemCleanShowNotification,
            ["memCleanProtectedProcesses"] = MemCleanProtectedProcesses,
            ["memCleanExtraGameProcesses"] = MemCleanExtraGameProcesses,
            ["memCleanHotkey"] = MemCleanHotkey,
        };
        static JsonArray ToStringArray(List<string> list)
        {
            var array = new JsonArray();
            foreach (string item in list)
                array.Add(item);
            return array;
        }
        o["stageExcluded"] = ToStringArray(StageExcluded);
        o["nowPlayingApps"] = ToStringArray(NowPlayingApps);
        o["folderStacks"] = ToStringArray(FolderStacks);
        o["folderStackFiles"] = ToStringArray(FolderStackFiles);
        o["controlModules"] = ToStringArray(ControlModules);
        o["menuBarItems"] = ToStringArray(MenuBarItems);
        if (StartSize.Length > 0)
            o["startSize"] = StartSize;
        if (StartIcon.Length > 0)
            o["startIcon"] = StartIcon;
        if (Pins != null) o["pins"] = PinsJson(Pins);
        o["menuBarApps"] = PinsJson(MenuBarApps);
        return o;
    }

    private static JsonArray PinsJson(IEnumerable<PinnedApp> pins)
    {
        var a = new JsonArray();
        foreach (var p in pins)
        {
            var pin = new JsonObject { ["name"] = p.Name, ["path"] = p.Path, ["args"] = p.Args, ["aumid"] = p.Aumid };
            if (p.MultipleWindows is bool multiple) pin["multipleWindows"] = multiple;
            a.Add(pin);
        }
        return a;
    }

    // Pins as settings.json keeps them (pins, menuBarApps): entries without a path or an AUMID dropped.
    private static List<PinnedApp> ReadPins(JsonArray arr)
    {
        var pins = new List<PinnedApp>();
        foreach (var node in arr)
        {
            if (node is not JsonObject e) continue;
            string PinStr(string k) => e[k] is JsonValue v && v.TryGetValue(out string? x) && x != null ? x : "";
            bool? multiple = e["multipleWindows"] is JsonValue flag && flag.TryGetValue(out bool value) ? value : null;
            var pin = new PinnedApp(PinStr("name"), PinStr("path"), PinStr("args"), PinStr("aumid"), multiple);
            if (pin.Path.Length > 0 || pin.Aumid.Length > 0) pins.Add(pin);
        }
        return pins;
    }

    // Missing or malformed keys keep the values of `fallback`.
    public static BarSettings FromJson(JsonObject? o, BarSettings fallback)
    {
        var s = new BarSettings();
        var f = fallback;
        double Num(string k, double d) => o?[k] is JsonValue v && v.TryGetValue(out double x) && double.IsFinite(x) ? x : d;
        string Str(string key, string value) => o?[key] is JsonValue v && v.TryGetValue(out string? text) && text != null ? text : value;
        string preset = Str("preset", f.Preset);
        s.Preset = preset is "liquid" or "frosted" ? preset : "custom";
        s.Transparency = Math.Clamp(Num("transparency", f.Transparency), 0, 1);
        s.CornerRadius = Math.Clamp(Num("cornerRadius", f.CornerRadius), 0, 200);
        s.Blur = Math.Clamp(Num("blur", f.Blur), 0, 1);
        s.Refraction = Math.Clamp(Num("refraction", f.Refraction), 0, 60);
        s.Edge = Math.Clamp(Num("edge", f.Edge), 1, 80);
        s.Dispersion = Math.Clamp(Num("dispersion", f.Dispersion), 0, 0.5);
        s.Highlight = Math.Clamp(Num("highlight", f.Highlight), 0, 1);
        s.Shadow = Math.Clamp(Num("shadow", f.Shadow), 0, 1);
        s.Width = Math.Clamp(Num("width", f.Width), 200, 8000);
        s.Height = Math.Clamp(Num("height", f.Height), 32, 160);
        s.Margin = Math.Clamp(Num("margin", f.Margin), 0, 400);
        s.IconSize = Math.Clamp(Num("iconSize", f.IconSize), 16, 64);
        s.IconSpacing = Math.Clamp(Num("iconSpacing", f.IconSpacing), 2, 40);
        s.Magnify = Math.Clamp(Num("magnify", f.Magnify), 1, 2);
        s.Tint = f.Tint & 0xFFFFFFu;
        if (o?["tint"] is JsonValue t && t.TryGetValue(out string? ts) && ts is { Length: 7 } && ts[0] == '#' &&
            ts.Skip(1).All(char.IsAsciiHexDigit) &&
            uint.TryParse(ts.AsSpan(1), NumberStyles.HexNumber, CultureInfo.InvariantCulture, out uint tint))
        {
            s.Tint = tint & 0xFFFFFFu;
        }

        bool Flag(string k, bool d) => o?[k] is JsonValue v && v.TryGetValue(out bool b) ? b : d;
        s.HoverRise = Flag("hoverRise", f.HoverRise);
        s.RiseNear = Flag("riseNear", f.RiseNear);
        s.MagnifyNear = Flag("magnifyNear", f.MagnifyNear);
        s.NearEnter = Math.Clamp(Num("nearEnter", f.NearEnter), 2, 160);
        s.NearLeave = Math.Clamp(Num("nearLeave", f.NearLeave), 2, 200);
        s.ShowClock = Flag("showClock", f.ShowClock);
        s.ShowClockSeconds = Flag("showClockSeconds", f.ShowClockSeconds);
        s.ShowTray = Flag("showTray", f.ShowTray);
        s.TrayHost = Flag("trayHost", f.TrayHost);
        s.ShowStart = Flag("showStart", f.ShowStart);
        s.StartTray = Flag("startTray", f.StartTray);
        s.StartStatus = Flag("startStatus", f.StartStatus);
        s.StartCentered = Flag("startCentered", f.StartCentered);
        s.StartWithBar = Flag("startWithBar", f.StartWithBar);
        s.StartHideLabels = Flag("startHideLabels", f.StartHideLabels);
        string startSize = Str("startSize", f.StartSize);
        s.StartSize = startSize is "small" or "medium" or "large" or "xlarge" ? startSize : "";
        string startIcon = Str("startIcon", f.StartIcon);
        s.StartIcon = startIcon is "small" or "medium" or "large" or "xlarge" ? startIcon : "";
        s.ShowStatus = Flag("showStatus", f.ShowStatus);
        s.ShowNotifications = Flag("showNotifications", f.ShowNotifications);
        s.ShowDesktop = Flag("showDesktop", f.ShowDesktop);
        s.AutoWidth = Flag("autoWidth", f.AutoWidth);
        s.ShowRunning = Flag("showRunning", f.ShowRunning);
        s.NotifyTimeout = Math.Clamp(Num("notifyTimeout", f.NotifyTimeout), 3, 30);
        s.NotifyAlways = Flag("notifyAlways", f.NotifyAlways);
        s.NotifyHideBody = Flag("notifyHideBody", f.NotifyHideBody);
        s.NotifyFullscreen = Flag("notifyFullscreen", f.NotifyFullscreen);
        s.ImeStatus = Flag("imeStatus", f.ImeStatus);
        s.ImeBubble = Flag("imeBubble", f.ImeBubble);
        s.ImeAssistantEnabled = Flag("imeAssistantEnabled", f.ImeAssistantEnabled);
        // Version 1 files saved the old default (off): from version 2 it is on (as in the core).
        bool v1 = o?["version"] is JsonValue ver && ver.TryGetValue(out double vn) && vn < 2;
        s.NotifyListener = v1 ? f.NotifyListener : Flag("notifyListener", f.NotifyListener);
        s.NotifyWeChat = Flag("notifyWeChat", f.NotifyWeChat);
        s.WeChatBlockOfficial = Flag("wechatBlockOfficial", f.WeChatBlockOfficial);
        s.WeChatReadDb = Flag("wechatReadDb", f.WeChatReadDb);
        s.NotifyFeishu = Flag("notifyFeishu", f.NotifyFeishu);
        s.NotifyQQ = Flag("notifyQQ", f.NotifyQQ);
        s.NotifyWeCom = Flag("notifyWeCom", f.NotifyWeCom);
        s.NotifyDingTalk = Flag("notifyDingTalk", f.NotifyDingTalk);
        s.AttentionLight = Flag("attentionLight", f.AttentionLight);
        s.AttentionBounce = Flag("attentionBounce", f.AttentionBounce);
        s.BarBadges = Flag("barBadges", f.BarBadges);
        s.Bar = Flag("bar", f.Bar);
        s.Widgets = Flag("widgets", f.Widgets);
        s.WidgetsOnRight = Flag("widgetsOnRight", f.WidgetsOnRight);
        string widgetBackdrop = Str("widgetBackdrop", f.WidgetBackdrop);
        s.WidgetBackdrop = widgetBackdrop == "wallpaper" ? "wallpaper" : "desktop";
        s.StageManager = Flag("stageManager", f.StageManager);
        string stageDisplayMode = Str("stageDisplayMode", f.StageDisplayMode);
        s.StageDisplayMode = stageDisplayMode == "all" ? "all" : "desktop";
        s.StageOnRight = Flag("stageOnRight", f.StageOnRight);
        s.StageOuterEdge = Flag("stageOuterEdge", f.StageOuterEdge);
        s.StageAutoHide = Flag("stageAutoHide", f.StageAutoHide);
        s.StageMinimize = Flag("stageMinimize", f.StageMinimize);
        s.StageDragMerge = Flag("stageDragMerge", f.StageDragMerge);
        s.StageAvoid = Flag("stageAvoid", f.StageAvoid);
        s.StageCloseButton = Flag("stageCloseButton", f.StageCloseButton);
        s.StageScrollWrap = Flag("stageScrollWrap", f.StageScrollWrap);
        s.StageNotFullscreen = Flag("stageNotFullscreen", f.StageNotFullscreen);
        s.StageManualShelve = Flag("stageManualShelve", f.StageManualShelve);
        s.StageEdgeShelve = Flag("stageEdgeShelve", f.StageEdgeShelve);
        s.StageGenieEffect = Flag("stageGenieEffect", f.StageGenieEffect);
        s.StageFreezeBreathIntervalSec = Math.Clamp((int)Math.Round(Num("stageFreezeBreathIntervalSec", f.StageFreezeBreathIntervalSec), MidpointRounding.AwayFromZero), 5, 300);
        s.StageFreezeBreathWakeMs = Math.Clamp((int)Math.Round(Num("stageFreezeBreathWakeMs", f.StageFreezeBreathWakeMs), MidpointRounding.AwayFromZero), 50, 2000);
        s.StageFreezeTrimMemory = Flag("stageFreezeTrimMemory", f.StageFreezeTrimMemory);
        s.StageFreezeHotkey = Str("stageFreezeHotkey", f.StageFreezeHotkey);
        s.StageExcluded = ReadStringArray(o, "stageExcluded", f.StageExcluded);
        ReadExtrasJson(o, s, f);
        string widgetMaterial = Str("widgetMaterial", f.WidgetMaterial);
        s.WidgetMaterial = widgetMaterial is "dusk" or "color" ? widgetMaterial : "glass";
        s.WidgetLocationMode = Str("widgetLocationMode", f.WidgetLocationMode) == "manual" ? "manual" : "auto";
        s.WidgetLocationCountry = Str("widgetLocationCountry", f.WidgetLocationCountry);
        s.WidgetLocationRegion = Str("widgetLocationRegion", f.WidgetLocationRegion);
        s.WidgetLocationCity = Str("widgetLocationCity", f.WidgetLocationCity);
        s.WidgetLocationCoords = Str("widgetLocationCoords", f.WidgetLocationCoords);
        s.WidgetLocationTimezone = Str("widgetLocationTimezone", f.WidgetLocationTimezone);
        s.HideTaskbar = Flag("hideTaskbar", f.HideTaskbar);
        s.HideTaskbarKeepWindow = Flag("hideTaskbarKeepWindow", f.HideTaskbarKeepWindow);
        s.GenieMinimize = Flag("genieMinimize", f.GenieMinimize);
        s.GenieSpeed = NormalizeGenieSpeed(Str("genieSpeed", f.GenieSpeed));
        s.WindowPeek = Flag("windowPeek", f.WindowPeek);
        s.HideBanners = Flag("hideBanners", f.HideBanners);
        s.RemoteVisible = Flag("remoteVisible", f.RemoteVisible);
        s.WinKeyStart = Flag("winKeyStart", f.WinKeyStart);
        s.WinNumbers = Flag("winNumbers", f.WinNumbers);
        s.StartOnLogin = Flag("startOnLogin", f.StartOnLogin);
        s.StartupMode = Str("startupMode", f.StartupMode) == "task" ? "task" : "run";
        s.StartupElevated = Flag("startupElevated", f.StartupElevated);
        s.AlwaysRunAsAdmin = Flag("alwaysRunAsAdmin", f.AlwaysRunAsAdmin);
        s.AutoUpdate = Flag("autoUpdate", f.AutoUpdate);
        s.StatsOverlay = Flag("statsOverlay", f.StatsOverlay);
        s.StatsPlacement = BarSettings.NormalizeStatsPlacement(Str("statsPlacement", f.StatsPlacement));
        s.StatsClickThrough = Flag("statsClickThrough", f.StatsClickThrough);
        s.StatsGlassMode = NormalizeStatsGlassMode(Str("statsGlassMode", f.StatsGlassMode));
        s.StatsTheme = NormalizeStatsTheme(Str("statsTheme", f.StatsTheme));
        s.StatsScale = NormalizeStatsScale((int)Math.Round(Num("statsScale", f.StatsScale), MidpointRounding.AwayFromZero));
        s.StatsRefreshMs = NormalizeStatsRefreshMs((int)Math.Round(Num("statsRefreshMs", f.StatsRefreshMs), MidpointRounding.AwayFromZero));
        s.StatsShowVram = Flag("statsShowVram", f.StatsShowVram);
        s.StatsHotkeys = Flag("statsHotkeys", f.StatsHotkeys);
        s.StatsCustomPos = Flag("statsCustomPos", f.StatsCustomPos);
        s.StatsPosX = (int)Math.Round(Math.Clamp(Num("statsPosX", f.StatsPosX), -32768, 32768), MidpointRounding.AwayFromZero);
        s.StatsPosY = (int)Math.Round(Math.Clamp(Num("statsPosY", f.StatsPosY), -32768, 32768), MidpointRounding.AwayFromZero);
        s.NotifyCardsEnabled = Flag("notifyCardsEnabled", f.NotifyCardsEnabled);
        s.IslandEnabled = Flag("islandEnabled", f.IslandEnabled);
        s.IslandEmbedMenuBar = Flag("islandEmbedMenuBar", f.IslandEmbedMenuBar);
        s.IslandHoverExpand = Flag("islandHoverExpand", f.IslandHoverExpand);
        s.IslandGenieEffect = Flag("islandGenieEffect", f.IslandGenieEffect);
        s.IslandFontSize = BarSettings.NormalizeIslandFontSize((int)Math.Round(Num("islandFontSize", f.IslandFontSize), MidpointRounding.AwayFromZero));
        s.IslandPreviewSeconds = Math.Clamp((int)Math.Round(Num("islandPreviewSeconds", f.IslandPreviewSeconds), MidpointRounding.AwayFromZero), 2, 15);
        s.IslandTranslateEnabled = Flag("islandTranslateEnabled", f.IslandTranslateEnabled);
        s.IslandTranslateCli = NormalizeIslandTranslateCli(Str("islandTranslateCli", f.IslandTranslateCli));
        s.IslandTranslateModel = Str("islandTranslateModel", f.IslandTranslateModel);
        s.IslandTranslateEffort = NormalizeIslandTranslateEffort(Str("islandTranslateEffort", f.IslandTranslateEffort));
        s.IslandTranslatePrewarm = Flag("islandTranslatePrewarm", f.IslandTranslatePrewarm);
        s.IslandTranslateTarget = NormalizeIslandTranslateTarget(Str("islandTranslateTarget", f.IslandTranslateTarget));
        s.IslandClipboardEnabled = Flag("islandClipboardEnabled", f.IslandClipboardEnabled);
        s.IslandClipboardMax = Math.Clamp((int)Math.Round(Num("islandClipboardMax", f.IslandClipboardMax), MidpointRounding.AwayFromZero), 20, 1000);
        s.IslandClipboardRetentionDays = NormalizeIslandShelfDays((int)Math.Round(Num("islandClipboardRetentionDays", f.IslandClipboardRetentionDays), MidpointRounding.AwayFromZero));
        s.IslandFileShelfEnabled = Flag("islandFileShelfEnabled", f.IslandFileShelfEnabled);
        s.IslandFileShelfCleanDays = NormalizeIslandShelfDays((int)Math.Round(Num("islandFileShelfCleanDays", f.IslandFileShelfCleanDays), MidpointRounding.AwayFromZero));
        s.IslandAgentEnabled = Flag("islandAgentEnabled", f.IslandAgentEnabled);
        s.IslandMailEnabled = Flag("islandMailEnabled", f.IslandMailEnabled);
        s.IslandMailProxy = Str("islandMailProxy", f.IslandMailProxy);
        s.IslandScreenshotEnabled = Flag("islandScreenshotEnabled", f.IslandScreenshotEnabled);
        s.IslandOffWorkTime = NormalizeOffWorkTime(Str("islandOffWorkTime", f.IslandOffWorkTime));
        s.QuickDropEnabled = Flag("quickDropEnabled", f.QuickDropEnabled);
        s.QuickDropAlias = Str("quickDropAlias", f.QuickDropAlias).Trim();
        s.QuickDropAutoAccept = Flag("quickDropAutoAccept", f.QuickDropAutoAccept);
        s.CwEnabled = Flag("cwEnabled", f.CwEnabled);
        s.CwEdgeHideEnabled = Flag("cwEdgeHideEnabled", f.CwEdgeHideEnabled);
        s.CwEdgeHideLeft = Flag("cwEdgeHideLeft", f.CwEdgeHideLeft);
        s.CwEdgeHideRight = Flag("cwEdgeHideRight", f.CwEdgeHideRight);
        s.CwEdgeHideTop = Flag("cwEdgeHideTop", f.CwEdgeHideTop);
        s.CwEdgeHideBottom = Flag("cwEdgeHideBottom", f.CwEdgeHideBottom);
        s.CwEdgeHideShowHint = Flag("cwEdgeHideShowHint", f.CwEdgeHideShowHint);
        s.CwEdgeHideSpeedMs = Math.Clamp((int)Math.Round(Num("cwEdgeHideSpeedMs", f.CwEdgeHideSpeedMs), MidpointRounding.AwayFromZero), 60, 600);
        s.CwEdgeHideHotkey = Str("cwEdgeHideHotkey", f.CwEdgeHideHotkey);
        s.CwEdgeHideRestoreAllHotkey = Str("cwEdgeHideRestoreAllHotkey", f.CwEdgeHideRestoreAllHotkey);
        s.CwEdgeHideExclusions = Str("cwEdgeHideExclusions", f.CwEdgeHideExclusions);
        s.CwHotCornersEnabled = Flag("cwHotCornersEnabled", f.CwHotCornersEnabled);
        s.CwHotCornersShowHint = Flag("cwHotCornersShowHint", f.CwHotCornersShowHint);
        s.CwHotCornersDelayMs = Math.Clamp((int)Math.Round(Num("cwHotCornersDelayMs", f.CwHotCornersDelayMs), MidpointRounding.AwayFromZero), 0, 1000);
        s.CwHotCornersSizePx = Math.Clamp((int)Math.Round(Num("cwHotCornersSizePx", f.CwHotCornersSizePx), MidpointRounding.AwayFromZero), 8, 48);
        s.CwHotCornersToggleHotkey = Str("cwHotCornersToggleHotkey", f.CwHotCornersToggleHotkey);
        s.CwGesturesEnabled = Flag("cwGesturesEnabled", f.CwGesturesEnabled);
        string gestureBtn = Str("cwGesturesButton", f.CwGesturesButton);
        s.CwGesturesButton = gestureBtn is "middle" or "x1" or "x2" ? gestureBtn : "right";
        s.CwGesturesShowTrail = Flag("cwGesturesShowTrail", f.CwGesturesShowTrail);
        s.CwGesturesToggleHotkey = Str("cwGesturesToggleHotkey", f.CwGesturesToggleHotkey);
        s.CwGesturesExclusions = Str("cwGesturesExclusions", f.CwGesturesExclusions);
        s.CwLayoutsEnabled = Flag("cwLayoutsEnabled", f.CwLayoutsEnabled);
        s.CwLayoutsSaveHotkey = Str("cwLayoutsSaveHotkey", f.CwLayoutsSaveHotkey);
        s.CwLayoutsRestoreLastHotkey = Str("cwLayoutsRestoreLastHotkey", f.CwLayoutsRestoreLastHotkey);
        s.CwAltDragEnabled = Flag("cwAltDragEnabled", f.CwAltDragEnabled);
        string altMod = Str("cwAltDragModifier", f.CwAltDragModifier);
        s.CwAltDragModifier = altMod is "ctrl_alt" or "shift_alt" or "ctrl_shift" ? altMod : "alt";
        s.CwAltDragExclusions = Str("cwAltDragExclusions", f.CwAltDragExclusions);
        s.CwPinTopEnabled = Flag("cwPinTopEnabled", f.CwPinTopEnabled);
        s.CwPinTopShowBadge = Flag("cwPinTopShowBadge", f.CwPinTopShowBadge);
        s.CwPinTopHotkey = Str("cwPinTopHotkey", f.CwPinTopHotkey);
        s.CwPinWheelOpacity = Flag("cwPinWheelOpacity", f.CwPinWheelOpacity);
        s.CwScreenshotHotkey = Str("cwScreenshotHotkey", f.CwScreenshotHotkey);
        s.CwQuickPinHotkey = Str("cwQuickPinHotkey", f.CwQuickPinHotkey);
        s.CwQuickOcrHotkey = Str("cwQuickOcrHotkey", f.CwQuickOcrHotkey);
        s.CwQuickTranslateHotkey = Str("cwQuickTranslateHotkey", f.CwQuickTranslateHotkey);
        s.CwQuickOcrAutoTranslate = Flag("cwQuickOcrAutoTranslate", f.CwQuickOcrAutoTranslate);
        s.CwSnapZonesEnabled = Flag("cwSnapZonesEnabled", f.CwSnapZonesEnabled);
        s.CwSuppressSystemSnap = Flag("cwSuppressSystemSnap", f.CwSuppressSystemSnap);
        s.CwSnapZonesGapPx = Math.Clamp((int)Math.Round(Num("cwSnapZonesGapPx", f.CwSnapZonesGapPx), MidpointRounding.AwayFromZero), 0, 32);
        string snapId = Str("cwSnapZonesActiveLayoutId", f.CwSnapZonesActiveLayoutId).Trim();
        s.CwSnapZonesActiveLayoutId = string.IsNullOrEmpty(snapId) ? "preset-3col" : snapId;
        s.MemCleanEnabled = Flag("memCleanEnabled", f.MemCleanEnabled);
        s.MemCleanAutoEnabled = Flag("memCleanAutoEnabled", f.MemCleanAutoEnabled);
        s.MemCleanThresholdPercent = Math.Clamp((int)Math.Round(Num("memCleanThresholdPercent", f.MemCleanThresholdPercent), MidpointRounding.AwayFromZero), 50, 95);
        int rawInterval = (int)Math.Round(Num("memCleanIntervalMinutes", f.MemCleanIntervalMinutes), MidpointRounding.AwayFromZero);
        s.MemCleanIntervalMinutes = rawInterval == 0 ? 0 : Math.Clamp(rawInterval, 5, 120);
        s.MemCleanCooldownSeconds = Math.Clamp((int)Math.Round(Num("memCleanCooldownSeconds", f.MemCleanCooldownSeconds), MidpointRounding.AwayFromZero), 30, 600);
        s.MemCleanPauseInGame = Flag("memCleanPauseInGame", f.MemCleanPauseInGame);
        s.MemCleanOnGameExit = Flag("memCleanOnGameExit", f.MemCleanOnGameExit);
        s.MemCleanShowNotification = Flag("memCleanShowNotification", f.MemCleanShowNotification);
        s.MemCleanProtectedProcesses = Str("memCleanProtectedProcesses", f.MemCleanProtectedProcesses);
        s.MemCleanExtraGameProcesses = Str("memCleanExtraGameProcesses", f.MemCleanExtraGameProcesses);
        s.MemCleanHotkey = Str("memCleanHotkey", f.MemCleanHotkey);
        string mode = Str("dockDisplayMode", f.DockDisplayMode);
        s.DockDisplayMode = mode is "primary" or "fixed" or "all" ? mode : "follow";
        s.DockDisplayDelay = Math.Clamp(Num("dockDisplayDelay", f.DockDisplayDelay), 100, 2000);
        s.DockDisplay = Str("dockDisplay", f.DockDisplay);
        s.DesktopDisplay = Str("desktopDisplay", f.DesktopDisplay);
        string apps = Str("taskbarApps", f.TaskbarApps);
        s.TaskbarApps = apps is "primaryAndWindow" or "window" ? apps : "all";
        s.TaskbarRightPrimaryOnly = Flag("taskbarRightPrimaryOnly", f.TaskbarRightPrimaryOnly);
        s.WindowsContextMenu = Flag("windowsContextMenu", f.WindowsContextMenu);
        s.ClickWindowPicker = Flag("clickWindowPicker", f.ClickWindowPicker);
        s.TaskbarAppVolume = Flag("taskbarAppVolume", f.TaskbarAppVolume);
        s.TaskbarAppVolumeStep = Math.Round(Math.Clamp(Num("taskbarAppVolumeStep", f.TaskbarAppVolumeStep), 1, 20), MidpointRounding.AwayFromZero);
        string placement = Str("notifyPlacement", f.NotifyPlacement);
        s.NotifyPlacement = NotifyCorners.Contains(placement) ? placement : "dock";
        string textColor = Str("textColor", f.TextColor);
        s.TextColor = textColor is "light" or "dark" ? textColor : "auto";
        string autoHide = Str("autoHide", f.AutoHide);
        s.AutoHide = autoHide is "never" or "always" ? autoHide : "fullscreen";
        s.BarDodge = Flag("barDodge", autoHide == "dodge" && o?["barDodge"] == null || f.BarDodge);
        s.BarReserve = Flag("barReserve", f.BarReserve);
        s.BarFullscreenHide = Flag("barFullscreenHide", f.BarFullscreenHide);
        string barEdge = Str("barEdge", f.BarEdge);
        s.BarEdge = barEdge is "top" or "left" or "right" ? barEdge : "bottom";
        string language = Str("language", f.Language);
        s.Language = !LocalizationValidation.ValidTag(language) ? "auto" : language == "zh" ? "zh-Hans" : language;
        string statusStyle = Str("statusStyle", f.StatusStyle);
        s.StatusStyle = statusStyle == "icons" ? "icons" : "ring";
        s.MenuBar = Flag("menuBar", f.MenuBar);
        string menuBarStyle = Str("menuBarStyle", f.MenuBarStyle);
        s.MenuBarStyle = menuBarStyle is "dark" or "transparent" or "system" ? menuBarStyle : "light";
        s.MenuBarFontSize = NormalizeMenuBarFontSize((int)Math.Round(Num("menuBarFontSize", f.MenuBarFontSize), MidpointRounding.AwayFromZero));
        var menuBarItems = ReadStringArray(o, "menuBarItems", f.MenuBarItems);
        s.MenuBarItems = [.. MenuBarItemIds.Where(menuBarItems.Contains)];
        // Known modules only, each once, in the order given; the night light module that was is dark mode now.
        s.ControlModules = [.. ReadStringArray(o, "controlModules", f.ControlModules).Select(id => id == "nightlight" ? "darkmode" : id)
            .Where(ControlModuleIds.Contains).Distinct()];
        s.Pins = f.Pins == null ? null : [.. f.Pins];
        if (o?["pins"] is JsonArray arr) s.Pins = ReadPins(arr);
        if (s.Pins is { Count: > 64 }) s.Pins.RemoveRange(64, s.Pins.Count - 64);
        s.MenuBarApps = o?["menuBarApps"] is JsonArray menuApps ? ReadPins(menuApps) : [.. f.MenuBarApps];
        if (s.MenuBarApps.Count > MaxMenuBarApps) s.MenuBarApps.RemoveRange(MaxMenuBarApps, s.MenuBarApps.Count - MaxMenuBarApps);
        s.Clamp();
        return s;
    }

    private static List<string> ReadStringArray(JsonObject? o, string key, List<string>? fallback, int maxCount = int.MaxValue)
    {
        const string AsciiWs = " \t\r\n\v\f";
        var result = new List<string>();
        void AddTrimmed(string? raw)
        {
            if (raw == null || result.Count >= maxCount) return;
            string trimmed = raw.AsSpan().Trim(AsciiWs).ToString();
            if (trimmed.Length > 0) result.Add(trimmed);
        }
        if (o?[key] is JsonArray array)
        {
            foreach (var node in array)
            {
                if (node is JsonValue value && value.TryGetValue(out string? item))
                    AddTrimmed(item);
            }
        }
        else if (fallback != null)
        {
            foreach (string item in fallback)
                AddTrimmed(item);
        }
        return result;
    }

    private static bool IsFolderRootSlash(ReadOnlySpan<char> path)
    {
        if (path.Length == 1) return path[0] is '\\' or '/';
        if (path.Length == 2) return path[0] == '\\' && path[1] == '\\';
        if (path.Length == 3) return char.IsAsciiLetter(path[0]) && path[1] == ':' && path[2] is '\\' or '/';
        if (path.Length == 7 && (path.StartsWith(@"\\?\") || path.StartsWith(@"\\.\")))
            return char.IsAsciiLetter(path[4]) && path[5] == ':' && path[6] is '\\' or '/';
        return false;
    }

    private static List<string> ReadUniquePaths(JsonObject? o, string key, List<string>? fallback, bool trimTrailingSlashes, int maxCount = 32)
    {
        var raw = ReadStringArray(o, key, fallback);
        var result = new List<string>(Math.Min(raw.Count, maxCount));
        var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        foreach (string item in raw)
        {
            var span = item.AsSpan();
            if (trimTrailingSlashes)
            {
                while (span.Length > 0 && span[^1] is '\\' or '/' && !IsFolderRootSlash(span))
                    span = span[..^1];
                if (span.Length == 0) continue;
            }
            string norm = span.ToString();
            string dedupeKey = norm.Replace('/', '\\');
            if (seen.Add(dedupeKey))
            {
                result.Add(norm);
                if (result.Count >= maxCount) break;
            }
        }
        return result;
    }

    private static void ReadExtrasJson(JsonObject? o, BarSettings s, BarSettings f)
    {
        bool Flag(string k, bool d) => o?[k] is JsonValue v && v.TryGetValue(out bool b) ? b : d;
        string Str(string k, string d) => o?[k] is JsonValue v && v.TryGetValue(out string? t) && t != null ? t : d;
        s.ShowLaunchpad = Flag("showLaunchpad", f.ShowLaunchpad);
        s.LaunchpadMaterial = Str("launchpadMaterial", f.LaunchpadMaterial) == "tint" ? "tint" : "bar";
        s.LaunchpadLayout = Str("launchpadLayout", f.LaunchpadLayout) == "fullscreen" ? "fullscreen" : "window";
        s.LaunchpadHideLabels = Flag("launchpadHideLabels", f.LaunchpadHideLabels);
        s.ShowNowPlaying = Flag("showNowPlaying", f.ShowNowPlaying);
        s.NowPlayingShowPaused = Flag("nowPlayingShowPaused", f.NowPlayingShowPaused);
        string motion = Str("nowPlayingMotion", f.NowPlayingMotion);
        s.NowPlayingMotion = motion is "off" or "subtle" or "vivid" ? motion : "normal";
        s.NowPlayingRhythm = Str("nowPlayingRhythm", f.NowPlayingRhythm) == "loop" ? "loop" : "live";
        string appMode = Str("nowPlayingAppMode", f.NowPlayingAppMode);
        s.NowPlayingAppMode = appMode is "allow" or "block" ? appMode : "all";
        s.NowPlayingApps = ReadStringArray(o, "nowPlayingApps", f.NowPlayingApps, 64);
        s.ShowFolderStacks = Flag("showFolderStacks", f.ShowFolderStacks);
        string stackLayout = Str("folderStackLayout", f.FolderStackLayout);
        s.FolderStackLayout = stackLayout == "column" ? "column" : "fan";
        double rawMax = o?["folderStackMax"] is JsonValue mv && mv.TryGetValue(out double mx) && double.IsFinite(mx) ? mx : f.FolderStackMax;
        s.FolderStackMax = (int)Math.Round(Math.Clamp(rawMax, 4, 24), MidpointRounding.AwayFromZero);
        s.FolderStacks = ReadUniquePaths(o, "folderStacks", f.FolderStacks, trimTrailingSlashes: true, 32);
        s.FolderStackFiles = ReadUniquePaths(o, "folderStackFiles", f.FolderStackFiles, trimTrailingSlashes: false, 32);
    }
}
