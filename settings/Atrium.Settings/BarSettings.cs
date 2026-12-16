using System.Globalization;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace Atrium.Settings;

// One pinned app of the bar. Either Path (.lnk / .exe) or Aumid identifies it.
internal sealed record PinnedApp(string Name, string Path, string Args, string Aumid, bool? MultipleWindows = null)
{
    public bool AllowsMultipleWindows(string? resolvedPath = null)
    {
        if (MultipleWindows is bool multiple) return multiple;
        string exe = System.IO.Path.GetFileNameWithoutExtension(resolvedPath ?? Path).ToLowerInvariant();
        return exe is "explorer" or "chrome" or "msedge" or "firefox" or "brave" or "opera" or "vivaldi" or "chromium" ||
               Aumid.Equals("Microsoft.Windows.Explorer", StringComparison.OrdinalIgnoreCase);
    }
}

// Mirrors native/core/settings.h (same keys, ranges and presets). Lengths in DIP.
internal sealed partial class BarSettings
{
    public const int CurrentVersion = 2;

    public string Preset { get; set; } = "liquid";
    public double Transparency { get; set; } = 0.95;
    public double CornerRadius { get; set; } = 30;
    public double Blur { get; set; } = 0.50;
    public double Refraction { get; set; } = 30;
    public double Edge { get; set; } = 24;
    public double Dispersion { get; set; } = 0.30;
    public double Highlight { get; set; } = 0.80;
    public double Shadow { get; set; } = 0.30;
    public uint Tint { get; set; } = 0xFFFFFF;
    public double Width { get; set; } = 1200;
    public double Height { get; set; } = 60;
    public double Margin { get; set; } = 10;
    public double IconSize { get; set; } = 30;
    public double IconSpacing { get; set; } = 5;       // DIP between neighbouring icon plates (apps and right-hand entries)
    public double Magnify { get; set; } = 1.7;         // icon scale under the pointer, 1 = off
    public bool HoverRise { get; set; }               // glass follows the magnification wave (off unless chosen)
    public bool RiseNear { get; set; } = true;         // and for a pointer resting just above the bar
    public bool MagnifyNear { get; set; }              // the icons magnify for that pointer too, on its own switch (off unless chosen)
    public double NearEnter { get; set; } = 40;        // DIP above the glass where that starts
    public double NearLeave { get; set; } = 48;        // and where it lets go again
    public bool AutoWidth { get; set; } = true;
    public bool ShowClock { get; set; } = true;
    public bool ShowClockSeconds { get; set; }        // seconds after the minutes (off unless chosen)
    public bool ShowTray { get; set; } = true;
    public bool TrayHost { get; set; } = true;         // Atrium receives the apps' tray icons itself
    public bool ShowStart { get; set; } = true;        // the start button at the left of the taskbar
    public bool StartTray { get; set; } = true;        // the tray's button in the start menu
    public bool StartStatus { get; set; } = true;      // its network, volume and battery buttons
    public bool StartCentered { get; set; }            // it opens in the middle of the screen, not at the left
    public bool StartWithBar { get; set; }             // the Windows key brings an auto-hidden bar up with it
    public bool StartHideLabels { get; set; }          // hide app/folder names under Start menu grid tiles
    // The start menu's size and its icons' size: small | medium | large | xlarge;
    // empty: not known yet (the core fills it in from start.json).
    public string StartSize { get; set; } = "";
    public string StartIcon { get; set; } = "";
    public bool ShowStatus { get; set; } = true;
    public bool ShowNotifications { get; set; } = true;
    public bool ShowDesktop { get; set; }              // the Show Desktop slot at the bar's right end
    public bool ShowRunning { get; set; } = true;
    public bool ShowLaunchpad { get; set; } = true;
    public string LaunchpadMaterial { get; set; } = "bar"; // bar | tint
    public string LaunchpadLayout { get; set; } = "window"; // window | fullscreen
    public bool LaunchpadHideLabels { get; set; }      // hide app/folder names under Launchpad tiles
    public bool ShowNowPlaying { get; set; } = true;
    public bool NowPlayingShowPaused { get; set; } = true;
    public string NowPlayingMotion { get; set; } = "normal"; // off | subtle | normal | vivid
    public string NowPlayingRhythm { get; set; } = "live"; // live | loop
    public string NowPlayingAppMode { get; set; } = "all";   // all | allow | block
    public List<string> NowPlayingApps { get; set; } = [];
    public bool ShowFolderStacks { get; set; }
    public string FolderStackLayout { get; set; } = "fan";   // fan | column
    public int FolderStackMax { get; set; } = 8;
    public List<string> FolderStacks { get; set; } = [];
    public List<string> FolderStackFiles { get; set; } = [];
    public string TextColor { get; set; } = "auto"; // auto | light | dark
    public string Language { get; set; } = "auto"; // auto (follow Windows) | a locale tag: en, zh-Hans, ...
    public string AutoHide { get; set; } = "fullscreen"; // never | fullscreen | always
    public bool BarDodge { get; set; }                  // Visible / Full screen: also hide whenever a window overlaps the bar
    public bool BarReserve { get; set; } = true;        // always shown: the bar keeps its strip, maximized windows end before it
    public bool BarFullscreenHide { get; set; } = true; // always shown: a full-screen app in front (a video, F11) has the screen
    public string BarEdge { get; set; } = "bottom"; // bottom | top | left | right
    public string StatusStyle { get; set; } = "ring"; // ring | icons (network, volume, battery as on the Windows taskbar)
    public bool MenuBar { get; set; }                        // the menu bar at the top of the main display
    public string MenuBarStyle { get; set; } = "light";      // light | dark | transparent | system (Windows' light or dark)
    public int MenuBarFontSize { get; set; } = 13;           // DIP (10..28); bar height and icons scale proportionally from 13
    // The menu bar's entries on its right, in this order; kMenuBarItems in native/core/settings.h.
    public static readonly string[] MenuBarItemIds =
        ["atrium", "settings", "files", "ime", "weather", "bluetooth", "battery", "network", "control", "clock"];
    public List<string> MenuBarItems { get; set; } = [.. MenuBarItemIds];
    public const int MaxMenuBarApps = 16;
    public List<PinnedApp> MenuBarApps { get; set; } = []; // apps kept on the menu bar, left of its entries
    // The control centre's optional modules, in order; kControlModules in native/core/settings.h.
    public static readonly string[] ControlModuleIds = ["stage", "energysaver", "darkmode", "hotspot", "dnd", "airplane"];
    public List<string> ControlModules { get; set; } = ["stage"];
    public string DockDisplayMode { get; set; } = "follow"; // primary | follow | fixed | all
    public double DockDisplayDelay { get; set; } = 450; // milliseconds at another display's bottom edge
    public string DockDisplay { get; set; } = "";
    public string DesktopDisplay { get; set; } = ""; // empty follows the system primary
    public string TaskbarApps { get; set; } = "all"; // all | primaryAndWindow | window
    public bool TaskbarRightPrimaryOnly { get; set; } // hide the right-side group on non-primary displays
    // An icon's right-click menu lists the app's own jump list entries and the
    // system's ("run as administrator", "properties").
    public bool WindowsContextMenu { get; set; } = true;
    public bool ClickWindowPicker { get; set; }
    public bool TaskbarAppVolume { get; set; }
    public double TaskbarAppVolumeStep { get; set; } = 2;
    public double NotifyTimeout { get; set; } = 6;    // seconds a popup stays
    public bool NotifyAlways { get; set; }            // popups stay until dismissed
    public string NotifyPlacement { get; set; } = "dock"; // dock (default) | topLeft | topRight | bottomLeft | bottomRight
    public static readonly string[] NotifyCorners = ["topLeft", "topRight", "bottomLeft", "bottomRight"];
    public bool NotifyHideBody { get; set; }           // privacy: no message text, excluded from capture
    public bool NotifyFullscreen { get; set; }         // popups also over full-screen apps (never games)
    public bool ImeStatus { get; set; } = true;        // the status icon shows the foreground window's input language
    public bool ImeBubble { get; set; } = true;        // with ImeStatus: a bubble from the bottom announces a change while the bar is hidden
    public bool ImeAssistantEnabled { get; set; } = true; // extended IME assistant (cursor themes, symbols, overlay, border, rules)
    public bool NotifyListener { get; set; } = true;   // Windows notifications as Atrium cards
    public bool NotifyFeishu { get; set; } = true;     // Feishu messages as Atrium cards (its own popup, read only)
    public bool NotifyWeChat { get; set; } = true;     // WeChat messages as Atrium cards (its chat list, read only)
    public bool WeChatBlockOfficial { get; set; }       // ... but none for its official accounts (公众号, 订阅号, 服务号)
    public bool WeChatReadDb { get; set; }              // opt-in: read WeChat 4.x's local encrypted DB in memory (off by default)
    public bool NotifyQQ { get; set; } = true;         // QQ's messages (its Windows notifications)
    public bool NotifyWeCom { get; set; } = true;      // WeCom's messages (a card when it flashes for one)
    public bool NotifyDingTalk { get; set; } = true;   // DingTalk's messages (likewise)
    public bool AttentionLight { get; set; } = true;   // an app asking for attention: its icon lit white on the bar
    public bool AttentionBounce { get; set; }          // its icon hops a few times
    public bool BarBadges { get; set; } = true;        // unread count badges on taskbar icons
    public bool Bar { get; set; } = true;              // the glass bar module (off: Windows' taskbar and banners)
    public bool Widgets { get; set; } = true;          // desktop widgets (their layout is the core's widgets.json)
    public bool WidgetsOnRight { get; set; }
    public string WidgetBackdrop { get; set; } = "desktop"; // desktop (captured live) | wallpaper (the files, least work)
    public bool StageManager { get; set; }             // the app in front on the stage, the others in a strip at the side
    public string StageDisplayMode { get; set; } = "desktop"; // desktop | all
    public bool StageOnRight { get; set; }             // the strip's side; left by default (the widgets take the other side)
    public bool StageOuterEdge { get; set; }           // place each side-by-side display's strip on its outer edge
    public bool StageAutoHide { get; set; }            // the strip only comes out while the pointer rests on its edge
    public bool StageMinimize { get; set; }            // a window minimized on the stage goes to the strip (off unless chosen)
    public bool StageDragMerge { get; set; } = true;   // a window released over a group in the strip joins it
    public bool StageAvoid { get; set; } = true;       // always shown, a window taking the stage over the strip moves beside it
    public bool StageCloseButton { get; set; } = true; // a card in the strip shows a close button under the pointer
    public bool StageScrollWrap { get; set; } = true;  // scrolling the strip wraps past the last card back to the first
    public bool StageNotFullscreen { get; set; } = true; // the flight layer a pixel short of the screen: not taken for a full-screen app
    public bool StageManualShelve { get; set; } = true;  // manual shelve & multi-window coexistence; false = classic auto-switch
    public bool StageEdgeShelve { get; set; } = true;    // drag to screen edge 3-segment shelve & freeze
    public bool StageGenieEffect { get; set; } = true;   // horizontal Genie suction effect when shelving/unshelving windows
    public int StageFreezeBreathIntervalSec { get; set; } = 30;
    public int StageFreezeBreathWakeMs { get; set; } = 250;
    public bool StageFreezeTrimMemory { get; set; }
    public string StageFreezeHotkey { get; set; } = "Ctrl+Alt+F";
    // Apps Stage Manager leaves alone; the default is the Windows Snipping Tool, whose overlay
    // and control bar must stay on screen while recording. Other tools can be added.
    // Keep in step with DefaultStageExcluded() in native/core/stage_excluded.h.
    public static readonly string[] StageExcludedDefaults = ["snippingtool.exe", "screenclippinghost.exe", "microsoft.screensketch_"];
    public List<string> StageExcluded { get; set; } = [.. StageExcludedDefaults];
    public string WidgetMaterial { get; set; } = "glass"; // glass (the bar's) | dusk (dimmed glass, white ink) | color (their own faces)
    public string WidgetLocationMode { get; set; } = "auto"; // auto (Windows location) | manual (selected city)
    public string WidgetLocationCountry { get; set; } = "";
    public string WidgetLocationRegion { get; set; } = "";
    public string WidgetLocationCity { get; set; } = "";
    public string WidgetLocationCoords { get; set; } = "";
    public string WidgetLocationTimezone { get; set; } = "";
    public bool HideTaskbar { get; set; } = true;      // the system taskbar is hidden while Atrium runs
    public bool HideTaskbarKeepWindow { get; set; }    // hidden by an empty window region, the window kept visible
    public bool GenieMinimize { get; set; }            // windows minimize into their bar icon with the genie effect
    public string GenieSpeed { get; set; } = "normal"; // fastest | fast | normal | slow
    public bool WindowPeek { get; set; } = true;       // resting on a window's picture in the bar's preview shows that window, the others veiled
    public bool HideBanners { get; set; }              // Do Not Disturb: no system banners, notifications still become cards
    public bool RemoteVisible { get; set; }            // remote-control apps see Atrium; the glass shows the wallpaper
    public bool WinKeyStart { get; set; }              // the Windows key alone opens Atrium's start menu
    public bool WinNumbers { get; set; }               // Win + 1..9, 0 open the bar's apps
    public bool StartOnLogin { get; set; } = true;
    public string StartupMode { get; set; } = "run";   // run | task
    public bool StartupElevated { get; set; }
    public bool AlwaysRunAsAdmin { get; set; } = true;
    public bool AutoUpdate { get; set; } = true;
    public bool StatsOverlay { get; set; }
    public string StatsPlacement { get; set; } = "floating"; // floating | menubar
    public bool StatsClickThrough { get; set; } = true;
    public string StatsGlassMode { get; set; } = "crystal"; // liquid | crystal | frosted
    public string StatsTheme { get; set; } = "auto";        // auto | dark | light
    public int StatsScale { get; set; } = 150;              // 100 | 150 | 200 | 250
    public int StatsRefreshMs { get; set; } = 1000;         // 500 | 1000 | 2000
    public bool StatsShowVram { get; set; } = true;
    public bool StatsHotkeys { get; set; } = true;
    public bool StatsCustomPos { get; set; }
    public int StatsPosX { get; set; }
    public int StatsPosY { get; set; }
    public bool NotifyCardsEnabled { get; set; } = true;
    public bool IslandEnabled { get; set; } = true;
    public bool IslandEmbedMenuBar { get; set; } = true;
    public bool IslandHoverExpand { get; set; } = true;
    public bool IslandGenieEffect { get; set; } = true;
    public int IslandFontSize { get; set; } = 13;
    public static int NormalizeIslandFontSize(int size) => Math.Clamp(size, 11, 20);
    public int IslandPreviewSeconds { get; set; } = 5;
    public bool IslandTranslateEnabled { get; set; } = true;
    public string IslandTranslateCli { get; set; } = "codebuddy"; // codebuddy | claude | codex | agy | grok
    public string IslandTranslateModel { get; set; } = "(default)";
    public string IslandTranslateEffort { get; set; } = "low"; // low | medium | high | xhigh | max
    public bool IslandTranslatePrewarm { get; set; } = true;
    public string IslandTranslateTarget { get; set; } = "auto"; // auto | zh-CN | en
    public bool IslandClipboardEnabled { get; set; } = true;
    public int IslandClipboardMax { get; set; } = 200;
    public int IslandClipboardRetentionDays { get; set; } = 7; // 0 | 1 | 7 | 30
    public bool IslandFileShelfEnabled { get; set; } = true;
    public int IslandFileShelfCleanDays { get; set; } // 0 | 1 | 7 | 30
    public bool IslandAgentEnabled { get; set; } = true;
    public bool IslandMailEnabled { get; set; }
    public string IslandMailProxy { get; set; } = "";
    public bool IslandScreenshotEnabled { get; set; } = true;
    public string IslandOffWorkTime { get; set; } = "18:00";

    // QuickDrop: LocalSend v2 device discovery and transfer on port 53317.
    public bool QuickDropEnabled { get; set; } = true;
    public string QuickDropAlias { get; set; } = "";
    public bool QuickDropAutoAccept { get; set; }

    // Window enhancement (migrated convenient_window_free features)
    public bool CwEnabled { get; set; } = true;
    public bool CwEdgeHideEnabled { get; set; } = true;
    public bool CwEdgeHideLeft { get; set; } = true;
    public bool CwEdgeHideRight { get; set; } = true;
    public bool CwEdgeHideTop { get; set; } = true;
    public bool CwEdgeHideBottom { get; set; }
    public bool CwEdgeHideShowHint { get; set; } = true;
    public int CwEdgeHideSpeedMs { get; set; } = 180;
    public string CwEdgeHideHotkey { get; set; } = "Ctrl+Alt+H";
    public string CwEdgeHideRestoreAllHotkey { get; set; } = "Ctrl+Alt+Shift+H";
    public string CwEdgeHideExclusions { get; set; } = "explorer.exe;SearchHost.exe;ShellExperienceHost.exe";

    public bool CwHotCornersEnabled { get; set; } = true;
    public bool CwHotCornersShowHint { get; set; } = true;
    public int CwHotCornersDelayMs { get; set; } = 150;
    public int CwHotCornersSizePx { get; set; } = 18;
    public string CwHotCornersToggleHotkey { get; set; } = "Ctrl+Alt+C";

    public bool CwGesturesEnabled { get; set; } = true;
    public string CwGesturesButton { get; set; } = "right"; // right | middle | x1 | x2
    public bool CwGesturesShowTrail { get; set; } = true;
    public string CwGesturesToggleHotkey { get; set; } = "Ctrl+Alt+G";
    public string CwGesturesExclusions { get; set; } = "";

    public bool CwLayoutsEnabled { get; set; } = true;
    public string CwLayoutsSaveHotkey { get; set; } = "Ctrl+Alt+S";
    public string CwLayoutsRestoreLastHotkey { get; set; } = "Ctrl+Alt+R";

    public bool CwAltDragEnabled { get; set; } = true;
    public string CwAltDragModifier { get; set; } = "alt"; // alt | ctrl_alt | shift_alt | ctrl_shift
    public string CwAltDragExclusions { get; set; } = "";

    public bool CwPinTopEnabled { get; set; } = true;
    public bool CwPinTopShowBadge { get; set; } = true;
    public string CwPinTopHotkey { get; set; } = "Ctrl+Alt+P";

    public bool CwPinWheelOpacity { get; set; } = true;
    public string CwScreenshotHotkey { get; set; } = "Alt+Shift+A";
    public string CwQuickPinHotkey { get; set; } = "Alt+Shift+D";
    public string CwQuickOcrHotkey { get; set; } = "Alt+Shift+O";
    public string CwQuickTranslateHotkey { get; set; } = "Alt+Shift+T";
    public bool CwQuickOcrAutoTranslate { get; set; }
    public bool CwSnapZonesEnabled { get; set; } = true;
    public bool CwSuppressSystemSnap { get; set; } = true;
    public int CwSnapZonesGapPx { get; set; } = 8;
    public string CwSnapZonesActiveLayoutId { get; set; } = "preset-3col";

    // Native Memory Cleaner (MemCleanLite port)
    public bool MemCleanEnabled { get; set; } = true;
    public bool MemCleanAutoEnabled { get; set; } = true;
    public int MemCleanThresholdPercent { get; set; } = 75;
    public int MemCleanIntervalMinutes { get; set; } = 10;
    public int MemCleanCooldownSeconds { get; set; } = 90;
    public bool MemCleanPauseInGame { get; set; }
    public bool MemCleanOnGameExit { get; set; } = true;
    public bool MemCleanShowNotification { get; set; } = true;
    public string MemCleanProtectedProcesses { get; set; } = "WeChat.exe, QQ.exe, Feishu.exe, DingTalk.exe, Explorer.exe";
    public string MemCleanExtraGameProcesses { get; set; } = "";
    public string MemCleanHotkey { get; set; } = "Ctrl+Alt+M";

    // Null = the key was absent (never saved); the core then imports the Windows pins.
    public List<PinnedApp>? Pins { get; set; }

    public static BarSettings Liquid() => new();

    public static BarSettings Frosted() => new()
    {
        Preset = "frosted",
        Transparency = 0.80,
        Blur = 1.0,
        Refraction = 6,
        Edge = 10,
        Dispersion = 0.04,
        Highlight = 0.45,
        Shadow = 0.30,
        Tint = 0xF5F5FA,
    };

    // Copies the material of `preset`, keeping layout and content options.
    public void ApplyMaterial(BarSettings preset)
    {
        Preset = preset.Preset;
        Transparency = preset.Transparency;
        Blur = preset.Blur;
        Refraction = preset.Refraction;
        Edge = preset.Edge;
        Dispersion = preset.Dispersion;
        Highlight = preset.Highlight;
        Shadow = preset.Shadow;
        Tint = preset.Tint;
    }

    public BarSettings Clone()
    {
        var copy = (BarSettings)MemberwiseClone();
        copy.Pins = Pins == null ? null : [.. Pins];
        copy.StageExcluded = [.. StageExcluded];
        copy.NowPlayingApps = [.. NowPlayingApps];
        copy.FolderStacks = [.. FolderStacks];
        copy.FolderStackFiles = [.. FolderStackFiles];
        copy.ControlModules = [.. ControlModules];
        copy.MenuBarItems = [.. MenuBarItems];
        copy.MenuBarApps = [.. MenuBarApps];
        return copy;
    }

    public static string NormalizeGenieSpeed(string? speed) =>
        speed is "fastest" or "fast" or "normal" or "slow" ? speed : "normal";

    public static string NormalizeStatsPlacement(string? value) =>
        string.Equals(value, "menubar", StringComparison.OrdinalIgnoreCase) ? "menubar" : "floating";

    public static string NormalizeStatsGlassMode(string? mode) =>
        mode is "liquid" or "frosted" ? mode : "crystal";

    public static string NormalizeStatsTheme(string? theme) =>
        theme is "dark" or "light" ? theme : "auto";

    public static int NormalizeStatsScale(int scale) =>
        scale is 100 or 150 or 200 or 250 ? scale : 150;

    public static int NormalizeStatsRefreshMs(int ms) =>
        ms is 500 or 1000 or 2000 ? ms : 1000;

    public static int NormalizeMenuBarFontSize(int size) =>
        Math.Clamp(size, 10, 28);

    public static string NormalizeIslandTranslateCli(string? cli) =>
        cli is "claude" or "codex" or "agy" or "grok" ? cli : "codebuddy";

    public static string NormalizeIslandTranslateEffort(string? effort) =>
        effort is "medium" or "high" or "xhigh" or "max" ? effort : "low";

    public static string NormalizeIslandTranslateTarget(string? target) =>
        target is "zh-CN" or "en" ? target : "auto";

    public static int NormalizeIslandShelfDays(int days) =>
        days is 1 or 7 or 30 ? days : 0;

    public static string NormalizeOffWorkTime(string? value) =>
        !string.IsNullOrEmpty(value) && value.Length == 5 && value[2] == ':' &&
        int.TryParse(value.AsSpan(0, 2), out int h) && h is >= 0 and <= 23 &&
        int.TryParse(value.AsSpan(3, 2), out int m) && m is >= 0 and <= 59
            ? value : "18:00";

    public void Clamp()
    {
        GenieSpeed = NormalizeGenieSpeed(GenieSpeed);
        StatsPlacement = NormalizeStatsPlacement(StatsPlacement);
        StatsGlassMode = NormalizeStatsGlassMode(StatsGlassMode);
        StatsTheme = NormalizeStatsTheme(StatsTheme);
        StatsScale = NormalizeStatsScale(StatsScale);
        StatsRefreshMs = NormalizeStatsRefreshMs(StatsRefreshMs);
        MenuBarFontSize = NormalizeMenuBarFontSize(MenuBarFontSize);
        StatsPosX = Math.Clamp(StatsPosX, -32768, 32768);
        StatsPosY = Math.Clamp(StatsPosY, -32768, 32768);
        IslandPreviewSeconds = Math.Clamp(IslandPreviewSeconds, 2, 15);
        IslandTranslateCli = NormalizeIslandTranslateCli(IslandTranslateCli);
        IslandTranslateModel = string.IsNullOrWhiteSpace(IslandTranslateModel) ? "(default)" : IslandTranslateModel.Trim();
        IslandTranslateEffort = NormalizeIslandTranslateEffort(IslandTranslateEffort);
        IslandTranslateTarget = NormalizeIslandTranslateTarget(IslandTranslateTarget);
        IslandClipboardMax = Math.Clamp(IslandClipboardMax, 20, 1000);
        IslandClipboardRetentionDays = NormalizeIslandShelfDays(IslandClipboardRetentionDays);
        IslandFileShelfCleanDays = NormalizeIslandShelfDays(IslandFileShelfCleanDays);
        IslandMailProxy ??= "";
        IslandOffWorkTime = NormalizeOffWorkTime(IslandOffWorkTime);
        MemCleanThresholdPercent = Math.Clamp(MemCleanThresholdPercent, 50, 95);
        MemCleanIntervalMinutes = MemCleanIntervalMinutes == 0 ? 0 : Math.Clamp(MemCleanIntervalMinutes, 5, 120);
        MemCleanCooldownSeconds = Math.Clamp(MemCleanCooldownSeconds, 30, 600);
        MemCleanProtectedProcesses ??= "";
        MemCleanExtraGameProcesses ??= "";
        MemCleanHotkey = (MemCleanHotkey ?? "").Trim();
        StageFreezeBreathIntervalSec = Math.Clamp(StageFreezeBreathIntervalSec, 5, 300);
        StageFreezeBreathWakeMs = Math.Clamp(StageFreezeBreathWakeMs, 50, 2000);
        StageFreezeHotkey = (StageFreezeHotkey ?? "").Trim();
        CwSnapZonesGapPx = Math.Clamp(CwSnapZonesGapPx, 0, 32);
        CwSnapZonesActiveLayoutId = string.IsNullOrWhiteSpace(CwSnapZonesActiveLayoutId) ? "preset-3col" : CwSnapZonesActiveLayoutId.Trim();
    }

    public bool SameAs(BarSettings o) =>
        SameMaterial(o) && Preset == o.Preset && CornerRadius == o.CornerRadius && Width == o.Width && Height == o.Height &&
        Margin == o.Margin && IconSize == o.IconSize && IconSpacing == o.IconSpacing && Magnify == o.Magnify &&
        HoverRise == o.HoverRise && RiseNear == o.RiseNear && MagnifyNear == o.MagnifyNear && NearEnter == o.NearEnter &&
        NearLeave == o.NearLeave && AutoWidth == o.AutoWidth && ShowClock == o.ShowClock &&
        ShowClockSeconds == o.ShowClockSeconds &&
        ShowTray == o.ShowTray && TrayHost == o.TrayHost && ShowStart == o.ShowStart && StartTray == o.StartTray &&
        StartStatus == o.StartStatus && StartCentered == o.StartCentered && StartWithBar == o.StartWithBar &&
        StartHideLabels == o.StartHideLabels && StartSize == o.StartSize && StartIcon == o.StartIcon &&
        ShowStatus == o.ShowStatus && ShowNotifications == o.ShowNotifications && ShowDesktop == o.ShowDesktop &&
        ShowRunning == o.ShowRunning && ShowLaunchpad == o.ShowLaunchpad &&
        LaunchpadMaterial == o.LaunchpadMaterial && LaunchpadLayout == o.LaunchpadLayout && LaunchpadHideLabels == o.LaunchpadHideLabels &&
        ShowNowPlaying == o.ShowNowPlaying &&
        NowPlayingShowPaused == o.NowPlayingShowPaused && NowPlayingMotion == o.NowPlayingMotion && NowPlayingRhythm == o.NowPlayingRhythm &&
        NowPlayingAppMode == o.NowPlayingAppMode && NowPlayingApps.SequenceEqual(o.NowPlayingApps, StringComparer.OrdinalIgnoreCase) &&
        ShowFolderStacks == o.ShowFolderStacks &&
        FolderStackLayout == o.FolderStackLayout && FolderStackMax == o.FolderStackMax &&
        FolderStacks.SequenceEqual(o.FolderStacks, StringComparer.OrdinalIgnoreCase) &&
        FolderStackFiles.SequenceEqual(o.FolderStackFiles, StringComparer.OrdinalIgnoreCase) &&
        TextColor == o.TextColor && Language == o.Language && AutoHide == o.AutoHide &&
        BarDodge == o.BarDodge && BarReserve == o.BarReserve && BarFullscreenHide == o.BarFullscreenHide &&
        BarEdge == o.BarEdge && StatusStyle == o.StatusStyle && MenuBar == o.MenuBar && MenuBarStyle == o.MenuBarStyle &&
        MenuBarFontSize == o.MenuBarFontSize &&
        MenuBarItems.SequenceEqual(o.MenuBarItems) && MenuBarApps.SequenceEqual(o.MenuBarApps) &&
        ControlModules.SequenceEqual(o.ControlModules) && NotifyTimeout == o.NotifyTimeout &&
        NotifyAlways == o.NotifyAlways &&
        NotifyHideBody == o.NotifyHideBody && NotifyFullscreen == o.NotifyFullscreen &&
        ImeStatus == o.ImeStatus && ImeBubble == o.ImeBubble && ImeAssistantEnabled == o.ImeAssistantEnabled &&
        NotifyListener == o.NotifyListener && NotifyWeChat == o.NotifyWeChat &&
        WeChatBlockOfficial == o.WeChatBlockOfficial && WeChatReadDb == o.WeChatReadDb && NotifyFeishu == o.NotifyFeishu &&
        NotifyQQ == o.NotifyQQ && NotifyWeCom == o.NotifyWeCom && NotifyDingTalk == o.NotifyDingTalk &&
        AttentionLight == o.AttentionLight && AttentionBounce == o.AttentionBounce && BarBadges == o.BarBadges && Bar == o.Bar && Widgets == o.Widgets &&
        WidgetsOnRight == o.WidgetsOnRight && WidgetBackdrop == o.WidgetBackdrop &&
        StageManager == o.StageManager && StageDisplayMode == o.StageDisplayMode && StageOnRight == o.StageOnRight && StageOuterEdge == o.StageOuterEdge &&
        StageAutoHide == o.StageAutoHide && StageMinimize == o.StageMinimize &&
        StageDragMerge == o.StageDragMerge && StageCloseButton == o.StageCloseButton &&
        StageScrollWrap == o.StageScrollWrap && StageNotFullscreen == o.StageNotFullscreen &&
        StageManualShelve == o.StageManualShelve && StageEdgeShelve == o.StageEdgeShelve &&
        StageGenieEffect == o.StageGenieEffect &&
        StageFreezeBreathIntervalSec == o.StageFreezeBreathIntervalSec && StageFreezeBreathWakeMs == o.StageFreezeBreathWakeMs &&
        StageFreezeTrimMemory == o.StageFreezeTrimMemory && StageFreezeHotkey == o.StageFreezeHotkey &&
        StageAvoid == o.StageAvoid &&
        StageExcluded.SequenceEqual(o.StageExcluded, StringComparer.OrdinalIgnoreCase) && WidgetMaterial == o.WidgetMaterial &&
        WidgetLocationMode == o.WidgetLocationMode && WidgetLocationCountry == o.WidgetLocationCountry &&
        WidgetLocationRegion == o.WidgetLocationRegion && WidgetLocationCity == o.WidgetLocationCity &&
        WidgetLocationCoords == o.WidgetLocationCoords && WidgetLocationTimezone == o.WidgetLocationTimezone &&
        HideTaskbar == o.HideTaskbar && HideTaskbarKeepWindow == o.HideTaskbarKeepWindow && GenieMinimize == o.GenieMinimize && GenieSpeed == o.GenieSpeed &&
        WindowPeek == o.WindowPeek && HideBanners == o.HideBanners &&
        RemoteVisible == o.RemoteVisible &&
        WinKeyStart == o.WinKeyStart && WinNumbers == o.WinNumbers &&
        StartOnLogin == o.StartOnLogin && StartupMode == o.StartupMode && StartupElevated == o.StartupElevated &&
        AlwaysRunAsAdmin == o.AlwaysRunAsAdmin && AutoUpdate == o.AutoUpdate &&
        StatsOverlay == o.StatsOverlay && StatsPlacement == o.StatsPlacement && StatsClickThrough == o.StatsClickThrough && StatsGlassMode == o.StatsGlassMode &&
        StatsTheme == o.StatsTheme && StatsScale == o.StatsScale && StatsRefreshMs == o.StatsRefreshMs &&
        StatsShowVram == o.StatsShowVram && StatsHotkeys == o.StatsHotkeys && StatsCustomPos == o.StatsCustomPos &&
        StatsPosX == o.StatsPosX && StatsPosY == o.StatsPosY &&
        NotifyCardsEnabled == o.NotifyCardsEnabled && IslandEnabled == o.IslandEnabled &&
        IslandEmbedMenuBar == o.IslandEmbedMenuBar && IslandHoverExpand == o.IslandHoverExpand && IslandGenieEffect == o.IslandGenieEffect &&
        IslandFontSize == o.IslandFontSize &&
        IslandPreviewSeconds == o.IslandPreviewSeconds && IslandTranslateEnabled == o.IslandTranslateEnabled &&
        IslandTranslateCli == o.IslandTranslateCli && IslandTranslateModel == o.IslandTranslateModel &&
        IslandTranslateEffort == o.IslandTranslateEffort && IslandTranslatePrewarm == o.IslandTranslatePrewarm &&
        IslandTranslateTarget == o.IslandTranslateTarget && IslandClipboardEnabled == o.IslandClipboardEnabled &&
        IslandClipboardMax == o.IslandClipboardMax && IslandClipboardRetentionDays == o.IslandClipboardRetentionDays &&
        IslandFileShelfEnabled == o.IslandFileShelfEnabled &&
        IslandFileShelfCleanDays == o.IslandFileShelfCleanDays && IslandAgentEnabled == o.IslandAgentEnabled &&
        IslandMailEnabled == o.IslandMailEnabled && IslandMailProxy == o.IslandMailProxy &&
        IslandScreenshotEnabled == o.IslandScreenshotEnabled &&
        IslandOffWorkTime == o.IslandOffWorkTime &&
        QuickDropEnabled == o.QuickDropEnabled && QuickDropAlias == o.QuickDropAlias &&
        QuickDropAutoAccept == o.QuickDropAutoAccept &&
        CwEnabled == o.CwEnabled &&
        CwEdgeHideEnabled == o.CwEdgeHideEnabled && CwEdgeHideLeft == o.CwEdgeHideLeft &&
        CwEdgeHideRight == o.CwEdgeHideRight && CwEdgeHideTop == o.CwEdgeHideTop &&
        CwEdgeHideBottom == o.CwEdgeHideBottom && CwEdgeHideShowHint == o.CwEdgeHideShowHint &&
        CwEdgeHideSpeedMs == o.CwEdgeHideSpeedMs && CwEdgeHideHotkey == o.CwEdgeHideHotkey &&
        CwEdgeHideRestoreAllHotkey == o.CwEdgeHideRestoreAllHotkey && CwEdgeHideExclusions == o.CwEdgeHideExclusions &&
        CwHotCornersEnabled == o.CwHotCornersEnabled && CwHotCornersShowHint == o.CwHotCornersShowHint &&
        CwHotCornersDelayMs == o.CwHotCornersDelayMs && CwHotCornersSizePx == o.CwHotCornersSizePx &&
        CwHotCornersToggleHotkey == o.CwHotCornersToggleHotkey &&
        CwGesturesEnabled == o.CwGesturesEnabled && CwGesturesButton == o.CwGesturesButton &&
        CwGesturesShowTrail == o.CwGesturesShowTrail && CwGesturesToggleHotkey == o.CwGesturesToggleHotkey &&
        CwGesturesExclusions == o.CwGesturesExclusions &&
        CwLayoutsEnabled == o.CwLayoutsEnabled && CwLayoutsSaveHotkey == o.CwLayoutsSaveHotkey &&
        CwLayoutsRestoreLastHotkey == o.CwLayoutsRestoreLastHotkey &&
        CwAltDragEnabled == o.CwAltDragEnabled && CwAltDragModifier == o.CwAltDragModifier &&
        CwAltDragExclusions == o.CwAltDragExclusions &&
        CwPinTopEnabled == o.CwPinTopEnabled && CwPinTopShowBadge == o.CwPinTopShowBadge &&
        CwPinTopHotkey == o.CwPinTopHotkey &&
        CwPinWheelOpacity == o.CwPinWheelOpacity && CwScreenshotHotkey == o.CwScreenshotHotkey &&
        CwQuickPinHotkey == o.CwQuickPinHotkey && CwQuickOcrHotkey == o.CwQuickOcrHotkey &&
        CwQuickTranslateHotkey == o.CwQuickTranslateHotkey && CwQuickOcrAutoTranslate == o.CwQuickOcrAutoTranslate &&
        CwSnapZonesEnabled == o.CwSnapZonesEnabled && CwSuppressSystemSnap == o.CwSuppressSystemSnap && CwSnapZonesGapPx == o.CwSnapZonesGapPx &&
        CwSnapZonesActiveLayoutId == o.CwSnapZonesActiveLayoutId &&
        MemCleanEnabled == o.MemCleanEnabled && MemCleanAutoEnabled == o.MemCleanAutoEnabled &&
        MemCleanThresholdPercent == o.MemCleanThresholdPercent && MemCleanIntervalMinutes == o.MemCleanIntervalMinutes &&
        MemCleanCooldownSeconds == o.MemCleanCooldownSeconds && MemCleanPauseInGame == o.MemCleanPauseInGame &&
        MemCleanOnGameExit == o.MemCleanOnGameExit && MemCleanShowNotification == o.MemCleanShowNotification &&
        MemCleanProtectedProcesses == o.MemCleanProtectedProcesses && MemCleanExtraGameProcesses == o.MemCleanExtraGameProcesses &&
        MemCleanHotkey == o.MemCleanHotkey &&
        DockDisplayMode == o.DockDisplayMode && DockDisplayDelay == o.DockDisplayDelay && DockDisplay == o.DockDisplay && DesktopDisplay == o.DesktopDisplay &&
        TaskbarApps == o.TaskbarApps && TaskbarRightPrimaryOnly == o.TaskbarRightPrimaryOnly &&
        WindowsContextMenu == o.WindowsContextMenu && ClickWindowPicker == o.ClickWindowPicker && TaskbarAppVolume == o.TaskbarAppVolume &&
        TaskbarAppVolumeStep == o.TaskbarAppVolumeStep && NotifyPlacement == o.NotifyPlacement &&
        (Pins == o.Pins || (Pins != null && o.Pins != null && Pins.SequenceEqual(o.Pins)));

    public bool SameMaterial(BarSettings o) =>
        Transparency == o.Transparency && Blur == o.Blur && Refraction == o.Refraction && Edge == o.Edge && Dispersion == o.Dispersion &&
        Highlight == o.Highlight && Shadow == o.Shadow && Tint == o.Tint;
}

internal static class SettingsPersistence
{
    private static readonly SemaphoreSlim WriteGate = new(1, 1);

    public static void WriteAtomicText(string path, string text)
    {
        string full = Path.GetFullPath(path);
        string tmp = $"{full}.{Environment.ProcessId}.{Guid.NewGuid():N}.tmp";
        try
        {
            byte[] bytes = new UTF8Encoding(false).GetBytes(text);
            using (var stream = new FileStream(tmp, FileMode.CreateNew, FileAccess.Write, FileShare.None))
            {
                stream.Write(bytes, 0, bytes.Length);
                stream.Flush(flushToDisk: true);
            }
            File.Move(tmp, full, overwrite: true);
        }
        catch
        {
            try { File.Delete(tmp); }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException) { }
            throw;
        }
    }

    public static bool TryBackupCorrupt(string path, int maxBackups = 3)
    {
        if (!File.Exists(path)) return false;
        string full = Path.GetFullPath(path);
        string dir = Path.GetDirectoryName(full) ?? ".";
        string stem = Path.GetFileNameWithoutExtension(full);
        if (string.IsNullOrEmpty(stem)) stem = "settings";
        string ext = Path.GetExtension(full);
        if (string.IsNullOrEmpty(ext)) ext = ".json";
        var existing = FindCorruptBackups(dir, stem, ext);
        if (existing.Count > 0 && FilesEqual(full, existing[^1].Path)) return true;
        string stamp = DateTime.Now.ToString("yyyyMMdd-HHmmss", CultureInfo.InvariantCulture);
        for (int i = 0; i < 100; i++)
        {
            string suffix = i == 0 ? "" : "." + i.ToString(CultureInfo.InvariantCulture);
            string candidate = Path.Combine(dir, $"{stem}.corrupt.{stamp}{suffix}{ext}");
            try
            {
                File.Copy(full, candidate, overwrite: false);
                PruneCorruptBackups(dir, stem, ext, maxBackups);
                return true;
            }
            catch (IOException) when (File.Exists(candidate)) { continue; }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException) { return false; }
        }
        return false;
    }

    public static BarSettings ReadSettings(string path)
    {
        try
        {
            if (!File.Exists(path)) return new BarSettings();
            string text = File.ReadAllText(path, Encoding.UTF8);
            if (text.Length == 0) return new BarSettings();
            if (JsonNode.Parse(text) is JsonObject obj)
                return BarSettings.FromJson(obj, new());
        }
        catch (JsonException) { }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException) { return new BarSettings(); }
        TryBackupCorrupt(path);
        return new BarSettings();
    }

    private static bool StartupDiffers(BarSettings prev, BarSettings next) =>
        prev.StartOnLogin != next.StartOnLogin ||
        (next.StartOnLogin && (prev.StartupMode != next.StartupMode ||
                               (next.StartupMode == "task" && prev.StartupElevated != next.StartupElevated)));

    public static bool WriteSettings(
        string path, BarSettings s, Func<string, object?[], string>? formatError = null, Func<string, bool>? backupCorrupt = null)
    {
        WriteGate.Wait();
        try
        {
            bool startupChanged = StartupDiffers(new BarSettings(), s);
            if (File.Exists(path))
            {
                string text = File.ReadAllText(path, Encoding.UTF8);
                if (text.Length > 0)
                {
                    JsonObject? obj = null;
                    try { obj = JsonNode.Parse(text) as JsonObject; }
                    catch (JsonException) { }
                    if (obj == null)
                    {
                        bool backedUp = backupCorrupt != null ? backupCorrupt(path) : TryBackupCorrupt(path);
                        if (!backedUp)
                        {
                            throw new IOException(Format(
                                formatError,
                                "Could not back up corrupt settings file {0} before saving; original file was kept.",
                                path));
                        }
                    }
                    else
                    {
                        if (obj["version"] is JsonValue verNode && verNode.TryGetValue(out double ver) &&
                            double.IsFinite(ver) && ver > BarSettings.CurrentVersion)
                        {
                            throw new IOException(Format(
                                formatError,
                                "Could not save {0}: settings file uses a newer format version (v{1} > v{2}). Update Atrium before saving.",
                                path, ver, BarSettings.CurrentVersion));
                        }
                        startupChanged = StartupDiffers(BarSettings.FromJson(obj, new()), s);
                    }
                }
            }
            string? dir = Path.GetDirectoryName(Path.GetFullPath(path));
            if (!string.IsNullOrEmpty(dir)) Directory.CreateDirectory(dir);
            WriteAtomicText(path, s.ToJson().ToJsonString());
            return startupChanged;
        }
        finally
        {
            WriteGate.Release();
        }
    }

    private static string Format(Func<string, object?[], string>? formatError, string key, params object?[] args) =>
        formatError != null ? formatError(key, args) : string.Format(CultureInfo.InvariantCulture, key, args);

    private static bool FilesEqual(string a, string b)
    {
        try
        {
            if (new FileInfo(a).Length != new FileInfo(b).Length) return false;
            return File.ReadAllBytes(a).AsSpan().SequenceEqual(File.ReadAllBytes(b));
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException)
        {
            return false;
        }
    }

    private static List<(string Stamp, int Seq, string Path)> FindCorruptBackups(string dir, string stem, string ext)
    {
        var entries = new List<(string Stamp, int Seq, string Path)>();
        if (!Directory.Exists(dir)) return entries;
        string prefix = stem + ".corrupt.";
        foreach (string file in Directory.EnumerateFiles(dir, $"{prefix}*{ext}"))
        {
            string name = Path.GetFileName(file);
            if (name.Length <= prefix.Length + ext.Length ||
                !name.StartsWith(prefix, StringComparison.OrdinalIgnoreCase) ||
                !name.EndsWith(ext, StringComparison.OrdinalIgnoreCase))
            {
                continue;
            }
            var middle = name.AsSpan(prefix.Length, name.Length - prefix.Length - ext.Length);
            if (TryParseBackupSuffix(middle, out string stamp, out int seq))
                entries.Add((stamp, seq, file));
        }
        entries.Sort((a, b) =>
        {
            int cmp = StringComparer.Ordinal.Compare(a.Stamp, b.Stamp);
            return cmp != 0 ? cmp : a.Seq.CompareTo(b.Seq);
        });
        return entries;
    }

    private static void PruneCorruptBackups(string dir, string stem, string ext, int maxBackups)
    {
        if (maxBackups < 1) return;
        var entries = FindCorruptBackups(dir, stem, ext);
        if (entries.Count <= maxBackups) return;
        for (int i = 0; i < entries.Count - maxBackups; i++)
        {
            try { File.Delete(entries[i].Path); }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException) { }
        }
    }

    private static bool TryParseBackupSuffix(ReadOnlySpan<char> middle, out string stamp, out int seq)
    {
        stamp = "";
        seq = 0;
        if (middle.Length < 15 || middle[8] != '-') return false;
        for (int i = 0; i < 15; i++)
        {
            if (i != 8 && !char.IsAsciiDigit(middle[i])) return false;
        }
        stamp = middle[..15].ToString();
        if (middle.Length == 15) return true;
        return middle[15] == '.' && middle.Length > 16 &&
            int.TryParse(middle[16..], NumberStyles.None, CultureInfo.InvariantCulture, out seq);
    }
}
