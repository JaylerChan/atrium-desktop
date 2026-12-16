using System.Diagnostics;
using System.IO.Compression;
using System.Text.Json.Nodes;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace Atrium.Settings;

public sealed partial class ImeAssistantPage
{
    private string EffectiveUserCursorsDir() =>
        string.IsNullOrWhiteSpace(_userCursorsDir) ? Path.Combine(CoreClient.DataDirectory, "ime", "cursors") : _userCursorsDir;

    private string EffectiveUserSymbolsDir() =>
        string.IsNullOrWhiteSpace(_userSymbolsDir) ? Path.Combine(CoreClient.DataDirectory, "ime", "symbols") : _userSymbolsDir;

    private async void OnImportCursorFolderClicked(object s, RoutedEventArgs e)
    {
        nint hwnd = App.CurrentWindow != null ? WinRT.Interop.WindowNative.GetWindowHandle(App.CurrentWindow) : IntPtr.Zero;
        string? folder = NativeFileDialog.PickFolder(hwnd);
        if (string.IsNullOrWhiteSpace(folder) || !Directory.Exists(folder))
            return;

        string packName = Path.GetFileName(folder.TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar));
        if (string.IsNullOrWhiteSpace(packName))
            packName = "custom-cursors";

        string[] files = [.. Directory.GetFiles(folder, "*.*", SearchOption.AllDirectories)
            .Where(f => Path.GetExtension(f).ToLowerInvariant() is ".cur" or ".ani")];
        if (files.Length == 0)
        {
            ShowCursorImportStatus(Loc.T("No .cur or .ani cursor files were found in the selected folder."));
            return;
        }

        string destDir = Path.Combine(EffectiveUserCursorsDir(), SanitizePackFolderName(packName));
        Directory.CreateDirectory(destDir);
        foreach (string src in files)
        {
            string dst = Path.Combine(destDir, Path.GetFileName(src));
            File.Copy(src, dst, overwrite: true);
        }

        await RefreshAssetListsAsync();
        ShowCursorImportStatus(Loc.F("Imported cursor pack '{0}' ({1} files).", packName, files.Length));
    }

    private async void OnImportCursorZipClicked(object s, RoutedEventArgs e)
    {
        nint hwnd = App.CurrentWindow != null ? WinRT.Interop.WindowNative.GetWindowHandle(App.CurrentWindow) : IntPtr.Zero;
        string? zipPath = NativeFileDialog.PickZip(hwnd, Loc.T("Cursor archive (.zip)"));
        if (string.IsNullOrWhiteSpace(zipPath) || !File.Exists(zipPath))
            return;

        string packName = SanitizePackFolderName(Path.GetFileNameWithoutExtension(zipPath));
        string destDir = Path.Combine(EffectiveUserCursorsDir(), packName);
        Directory.CreateDirectory(destDir);
        string destFull = Path.GetFullPath(destDir);
        if (!destFull.EndsWith(Path.DirectorySeparatorChar))
            destFull += Path.DirectorySeparatorChar;

        int count = 0;
        try
        {
            using var archive = ZipFile.OpenRead(zipPath);
            foreach (var entry in archive.Entries)
            {
                if (string.IsNullOrEmpty(entry.Name))
                    continue;
                string ext = Path.GetExtension(entry.Name).ToLowerInvariant();
                if (ext is not ".cur" and not ".ani")
                    continue;
                string target = Path.GetFullPath(Path.Combine(destDir, Path.GetFileName(entry.Name)));
                if (!target.StartsWith(destFull, StringComparison.OrdinalIgnoreCase))
                    continue;
                entry.ExtractToFile(target, overwrite: true);
                count++;
            }
        }
        catch (Exception ex) when (ex is IOException or InvalidDataException or UnauthorizedAccessException)
        {
            ShowCursorImportStatus(Loc.F("Failed to import archive: {0}", ex.Message));
            return;
        }

        if (count == 0)
        {
            ShowCursorImportStatus(Loc.T("No .cur or .ani cursor files were found in the selected .zip archive."));
            return;
        }

        await RefreshAssetListsAsync();
        ShowCursorImportStatus(Loc.F("Imported cursor pack '{0}' ({1} files).", packName, count));
    }

    private async void OnOpenCursorsDirClicked(object s, RoutedEventArgs e)
    {
        if (_core != null)
        {
            await _core.OpenImeAssetsDirAsync("cursors");
            return;
        }
        string dir = EffectiveUserCursorsDir();
        Directory.CreateDirectory(dir);
        Process.Start(new ProcessStartInfo("explorer.exe", $"\"{dir}\"") { UseShellExecute = true });
    }

    private async void OnRestoreCursorsClicked(object s, RoutedEventArgs e)
    {
        if (_core != null)
            await _core.RevertImeCursorAsync();
        ShowCursorImportStatus(Loc.T("Restored default system cursors."));
    }

    private async void OnImportSymbolImageClicked(object s, RoutedEventArgs e)
    {
        nint hwnd = App.CurrentWindow != null ? WinRT.Interop.WindowNative.GetWindowHandle(App.CurrentWindow) : IntPtr.Zero;
        string? imgPath = NativeFileDialog.PickImage(hwnd, Loc.T("Symbol image"));
        if (string.IsNullOrWhiteSpace(imgPath) || !File.Exists(imgPath))
            return;

        string destDir = EffectiveUserSymbolsDir();
        Directory.CreateDirectory(destDir);
        string fileName = Path.GetFileName(imgPath);
        File.Copy(imgPath, Path.Combine(destDir, fileName), overwrite: true);
        await RefreshAssetListsAsync();
        SelectComboTag(SymPicCombo, fileName);
    }

    private async void OnOpenSymbolsDirClicked(object s, RoutedEventArgs e)
    {
        if (_core != null)
        {
            await _core.OpenImeAssetsDirAsync("symbols");
            return;
        }
        string dir = EffectiveUserSymbolsDir();
        Directory.CreateDirectory(dir);
        Process.Start(new ProcessStartInfo("explorer.exe", $"\"{dir}\"") { UseShellExecute = true });
    }

    private async Task RefreshAssetListsAsync()
    {
        if (_core != null)
        {
            var node = await _core.ListImeAssetsAsync();
            if (node is JsonObject root && root["op"]?.GetValue<string>() == "ok")
            {
                _suppressUiEvents = true;
                try
                {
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

                    LoadCursorThemeUi();
                    LoadSymbolUi();
                }
                finally
                {
                    _suppressUiEvents = false;
                }
                return;
            }
        }

        // Offline asset scan fallback
        string userDir = EffectiveUserCursorsDir();
        if (Directory.Exists(userDir))
        {
            foreach (string d in Directory.GetDirectories(userDir))
            {
                if (!_cursorPacks.Contains(Path.GetFileName(d)))
                    _cursorPacks.Add(Path.GetFileName(d));
            }
        }
        _cursorPacks.Sort(StringComparer.OrdinalIgnoreCase);

        string symDir = EffectiveUserSymbolsDir();
        if (Directory.Exists(symDir))
        {
            foreach (string f in Directory.GetFiles(symDir))
            {
                if (!_symbolImages.Contains(Path.GetFileName(f)))
                    _symbolImages.Add(Path.GetFileName(f));
            }
        }
        _symbolImages.Sort(StringComparer.OrdinalIgnoreCase);

        _suppressUiEvents = true;
        try
        {
            LoadCursorThemeUi();
            LoadSymbolUi();
        }
        finally
        {
            _suppressUiEvents = false;
        }
    }

    private void OnKeyStatsToggled(object s, RoutedEventArgs e)
    {
        if (_suppressUiEvents || _config == null)
            return;
        _config["keyStatsEnabled"] = KeyStatsSwitch.IsOn;
        CommitAssistantConfigAsync();
    }

    private void RebuildKeyStatsUi(JsonObject root)
    {
        long today = root["todayKeyCount"]?.GetValue<long>() ?? 0;
        KeyStatsSummaryText.Text = Loc.F("Today's valid keystrokes: {0}", today);
        KeyStatsHistoryList.Children.Clear();
        if (root["statsHistory"] is not JsonArray hist)
            return;
        foreach (var item in hist)
        {
            if (item is not JsonObject o)
                continue;
            string date = Str(o, "date", "");
            long count = o["count"]?.GetValue<long>() ?? 0;
            KeyStatsHistoryList.Children.Add(new TextBlock
            {
                Text = $"{date}: {count}",
                Style = Application.Current.Resources["FootnoteStyle"] as Style,
            });
        }
    }

    private async void OnResetDefaultsClicked(object s, RoutedEventArgs e)
    {
        if (_core != null)
        {
            var res = await _core.ResetImeDefaultsAsync();
            if (res is JsonObject root && root["op"]?.GetValue<string>() == "ok")
                ApplyCorePayload(root);
        }
    }

    private void ShowCursorImportStatus(string msg)
    {
        CursorImportStatusText.Text = msg;
        CursorImportStatusText.Visibility = Visibility.Visible;
    }

    private static string SanitizePackFolderName(string raw)
    {
        string cleaned = string.Concat(raw.Where(ch => !Path.GetInvalidFileNameChars().Contains(ch))).Trim();
        return string.IsNullOrWhiteSpace(cleaned) ? "custom-cursors" : cleaned;
    }
}
