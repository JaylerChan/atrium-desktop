using System.Diagnostics;
using System.Text.Json.Nodes;

namespace Atrium.Settings;

// A thin shell around the installed Tailscale CLI. The real networking is done by tailscaled;
// this only reads its state and issues commands, so nothing here depends on a specific GUI.
internal static class TailscaleStatus
{
    internal sealed record Peer(string Name, string Address, bool Online);

    internal sealed record Snapshot(bool Installed, bool LoggedIn, bool Connected, string SelfAddress,
        string State, IReadOnlyList<Peer> Peers, string Error)
    {
        internal static Snapshot NotInstalled() => new(false, false, false, "", "", [], "");
    }

    private sealed record CommandResult(string Output, int ExitCode);
    internal sealed record ActionResult(bool Ok, string Message);

    // Stored next to settings.json (a per-user data folder). Deliberately plain text: no extra NuGet
    // dependency, and this is the user's own machine. Treat the file like settings.json.
    private static readonly string KeyPath = Path.Combine(CoreClient.DataDirectory, "tailscale-key.txt");

    private static string? FindExe()
    {
        string[] candidates =
        [
            @"C:\Program Files\Tailscale\tailscale.exe",
            @"C:\Program Files (x86)\Tailscale\tailscale.exe",
            Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "Tailscale", "tailscale.exe"),
        ];
        foreach (string path in candidates)
        {
            if (File.Exists(path))
                return path;
        }
        string? pathEnv = Environment.GetEnvironmentVariable("PATH");
        if (!string.IsNullOrWhiteSpace(pathEnv))
        {
            foreach (string dir in pathEnv.Split(Path.PathSeparator, StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries))
            {
                try
                {
                    string cand = Path.Combine(dir, "tailscale.exe");
                    if (File.Exists(cand))
                        return cand;
                }
                catch (ArgumentException)
                {
                }
            }
        }
        return null;
    }

    private static CommandResult Run(string exe, IReadOnlyList<string> args, int timeoutMs)
    {
        try
        {
            var psi = new ProcessStartInfo(exe)
            {
                UseShellExecute = false,
                RedirectStandardOutput = true,
                RedirectStandardError = true,
                CreateNoWindow = true,
            };
            foreach (string arg in args)
                psi.ArgumentList.Add(arg);
            using var process = Process.Start(psi);
            if (process == null)
                return new CommandResult("", -1);
            string output = process.StandardOutput.ReadToEnd();
            string error = process.StandardError.ReadToEnd();
            if (!process.WaitForExit(timeoutMs))
            {
                process.Kill(entireProcessTree: true);
                return new CommandResult("", -1);
            }
            return process.ExitCode == 0 ? new CommandResult(output, 0) : new CommandResult(error, process.ExitCode);
        }
        catch (Exception e) when (e is IOException or System.ComponentModel.Win32Exception or InvalidOperationException)
        {
            return new CommandResult(e.Message, -1);
        }
    }

    internal static Snapshot Read()
    {
        string? exe = FindExe();
        if (exe == null)
            return Snapshot.NotInstalled();

        var status = Run(exe, ["status", "--json"], 5000);
        if (status.ExitCode != 0 || string.IsNullOrWhiteSpace(status.Output))
        {
            // A missing/empty status means the daemon is down or never logged in.
            string message = status.Output.Trim();
            if (message.Length == 0 || status.ExitCode == -1)
                message = Loc.T("Tailscale daemon is not running.");
            return new Snapshot(true, false, false, "", "", [], message);
        }

        try
        {
            var root = JsonNode.Parse(status.Output);
            if (root is not JsonObject obj)
                return new Snapshot(true, false, false, "", "", [], Loc.T("Could not read Tailscale status."));

            string self = "";
            bool loggedIn = false;
            bool connected = false;
            string state = "offline";
            if (obj["Self"] is JsonObject selfNode)
            {
                loggedIn = !string.IsNullOrEmpty(selfNode["ID"]?.GetValue<string>());
                connected = selfNode["Online"]?.GetValue<bool>() ?? false;
                state = loggedIn ? (connected ? "online" : "disconnected") : "logged out";
                if (selfNode["TailscaleIPs"] is JsonArray ips && ips.Count > 0)
                    self = ips[0]?.GetValue<string>() ?? "";
            }

            var peers = new List<Peer>();
            if (obj["Peer"] is JsonObject peerObj)
            {
                foreach (var kv in peerObj)
                {
                    if (kv.Value is not JsonObject peer)
                        continue;
                    string name = peer["HostName"]?.GetValue<string>() ?? kv.Key;
                    string address = "";
                    if (peer["TailscaleIPs"] is JsonArray pip && pip.Count > 0)
                        address = pip[0]?.GetValue<string>() ?? "";
                    bool online = peer["Online"]?.GetValue<bool>() ?? false;
                    peers.Add(new Peer(name, address, online));
                }
            }
            return new Snapshot(true, loggedIn, connected, self, state, peers, "");
        }
        catch (Exception e) when (e is System.Text.Json.JsonException or FormatException or InvalidOperationException)
        {
            return new Snapshot(true, false, false, "", "", [], Loc.T("Could not read Tailscale status."));
        }
    }

    internal static string LoadAuthKey()
    {
        try
        {
            return File.Exists(KeyPath) ? File.ReadAllText(KeyPath).Trim() : "";
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException)
        {
            return "";
        }
    }

    internal static bool SaveAuthKey(string key)
    {
        try
        {
            string? dir = Path.GetDirectoryName(KeyPath);
            if (dir == null)
                return false;
            Directory.CreateDirectory(dir);
            File.WriteAllText(KeyPath, key.Trim());
            return true;
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException)
        {
            return false;
        }
    }

    internal static ActionResult Join(string authKey)
    {
        string? exe = FindExe();
        if (exe == null)
            return new ActionResult(false, Loc.T("Tailscale is not installed."));
        if (string.IsNullOrWhiteSpace(authKey))
            return new ActionResult(false, Loc.T("Enter an auth key first"));

        var result = Run(exe, ["up", "--auth-key=" + authKey.Trim()], 30000);
        return result.ExitCode == 0
            ? new ActionResult(true, Loc.T("Connected to Tailscale."))
            : new ActionResult(false, string.IsNullOrWhiteSpace(result.Output) ? Loc.T("Could not join Tailscale.") : result.Output.Trim());
    }

    internal static ActionResult SetConnected(bool connect)
    {
        string? exe = FindExe();
        if (exe == null)
            return new ActionResult(false, Loc.T("Tailscale is not installed."));
        var result = Run(exe, [connect ? "up" : "down"], 15000);
        var snapshot = Read();
        bool ok = result.ExitCode == 0 || snapshot.Connected == connect;
        string message = result.ExitCode == 0
            ? (connect ? Loc.T("Connected to Tailscale.") : Loc.T("Disconnected from Tailscale."))
            : result.Output.Trim();
        return new ActionResult(ok, message);
    }

    internal static ActionResult SetUnattended(bool on)
    {
        string? exe = FindExe();
        if (exe == null)
            return new ActionResult(false, Loc.T("Tailscale is not installed."));
        // The flag exists on both login and set depending on the client version; try both.
        string flag = "--unattended=" + (on ? "true" : "false");
        var result = Run(exe, ["set", flag], 15000);
        if (result.ExitCode != 0)
            result = Run(exe, ["login", flag], 15000);
        return result.ExitCode == 0
            ? new ActionResult(true, on ? Loc.T("Unattended mode enabled.") : Loc.T("Unattended mode disabled."))
            : new ActionResult(false, string.IsNullOrWhiteSpace(result.Output) ? Loc.T("Could not change unattended mode.") : result.Output.Trim());
    }

    internal static bool OpenInstallPage()
    {
        try
        {
            var psi = new ProcessStartInfo("https://tailscale.com/download/windows") { UseShellExecute = true };
            Process.Start(psi);
            return true;
        }
        catch (System.ComponentModel.Win32Exception)
        {
            return false;
        }
    }

    internal static bool OpenAuthKeyPage()
    {
        try
        {
            var psi = new ProcessStartInfo("https://login.tailscale.com/admin/settings/keys") { UseShellExecute = true };
            Process.Start(psi);
            return true;
        }
        catch (System.ComponentModel.Win32Exception)
        {
            return false;
        }
    }
}
