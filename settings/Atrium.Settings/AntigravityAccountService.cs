using System.Diagnostics;
using System.Globalization;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace Atrium.Settings;

/// <summary>
/// Manages saved Antigravity accounts, Windows Credential Manager + DPAPI storage
/// (compatible with %LOCALAPPDATA%\AntigravitySwitcher\profiles), fast/restart account switching,
/// local daemon live quota sync, and manual all-account quota refreshes directly inside Atrium.Settings.
/// </summary>
internal static class AntigravityAccountService
{
    private const string UnifiedTarget = "gemini:antigravity-unified";
    private const string UnifiedDisplayTarget = "LegacyGeneric:target=gemini:antigravity-unified";
    private const string UnifiedUserName = "antigravity-unified";
    private const string LegacyTarget = "gemini:antigravity";
    private const string LegacyDisplayTarget = "LegacyGeneric:target=gemini:antigravity";
    private const string UnifiedOAuthClientId = "884354919052-36trc1jjb3tguiac32ov6cod268c5blh.apps.googleusercontent.com";
    private const string DpapiDescription = "Antigravity Account Switcher profile credential";

    private static readonly HttpClient LocalDaemonHttp = new(new HttpClientHandler { UseProxy = false })
    {
        Timeout = TimeSpan.FromMilliseconds(1800),
    };

    private static readonly HttpClient ForceRefreshDaemonHttp = new(new HttpClientHandler { UseProxy = false })
    {
        Timeout = TimeSpan.FromSeconds(10),
    };

    private static readonly HttpClient CloudHttp = new()
    {
        Timeout = TimeSpan.FromSeconds(15),
    };

    private static readonly Lock OAuthCacheLock = new();
    private static string? _cachedLsPath;
    private static DateTime _cachedLsMtimeUtc;
    private static long _cachedLsLen;
    private static string? _cachedUnifiedSecret;

    internal sealed class ProfileQuotaBucket
    {
        public string BucketId { get; set; } = "";
        public string DisplayName { get; set; } = "";
        public string Window { get; set; } = "";
        public double RemainingFraction { get; set; }
        public string? ResetTime { get; set; }
        public string? Description { get; set; }
    }

    internal sealed class ProfileQuotaGroup
    {
        public string DisplayName { get; set; } = "";
        public string Description { get; set; } = "";
        public List<ProfileQuotaBucket> Buckets { get; set; } = [];
    }

    internal sealed class ProfileQuotaInfo
    {
        public string SubscriptionTier { get; set; } = "Google AI Pro";
        public List<ProfileQuotaGroup> QuotaGroups { get; set; } = [];
    }

    internal sealed class AccountEntry
    {
        public Guid ProfileId { get; set; }
        public string DisplayName { get; set; } = "";
        public string? AccountEmail { get; set; }
        public DateTimeOffset CreatedAt { get; set; }
        public DateTimeOffset LastActivatedAt { get; set; }
        public DateTimeOffset? LastKeepaliveAt { get; set; }
        public DateTimeOffset? TokenExpiry { get; set; }
        public DateTimeOffset? QuotaUpdatedAt { get; set; }
        public DateTimeOffset? WeeklyResetAt { get; set; }
        public ProfileQuotaInfo? CachedQuota { get; set; }
        public bool IsUnified { get; set; }
        public bool IsLegacyIncompatible { get; set; }
        public bool IsLocked { get; set; }
        public bool IsActive { get; set; }
        public bool HasRefreshToken { get; set; }
    }

    internal sealed class SwitcherPrefs
    {
        public int SwitchLevel { get; set; } = 2; // 2 = Fast (language_server restart), 4 = Optimized restart, 1 = Full restart
        public Guid? ActiveProfileId { get; set; }
    }

    internal static int NormalizeSwitchLevel(int level) => level is 1 or 4 ? level : 2;

    internal static bool IsLegacyAllModelsGroup(string? displayName) =>
        string.Equals(displayName?.Trim(), "All Models", StringComparison.OrdinalIgnoreCase);

    internal sealed record RefreshAllSummary(int Refreshed, int Failed, int SkippedLegacy);

    private static string SwitcherRootDir =>
        Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "AntigravitySwitcher");

    private static string ProfilesDir => Path.Combine(SwitcherRootDir, "profiles");

    private static string AtriumPrefsPath =>
        Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "Atrium", "agy_switcher_prefs.json");

    private static string SwitcherConfigPath => Path.Combine(SwitcherRootDir, "config.json");

    private static string UserProfileDir => Environment.GetFolderPath(Environment.SpecialFolder.UserProfile);

    private static string UnifiedMarkerPath => Path.Combine(UserProfileDir, ".gemini", "antigravity-unified-session");

    private static string DaemonDir => Path.Combine(UserProfileDir, ".gemini", "antigravity", "daemon");

    public static SwitcherPrefs LoadPrefs()
    {
        try
        {
            if (File.Exists(AtriumPrefsPath) &&
                JsonNode.Parse(File.ReadAllText(AtriumPrefsPath, Encoding.UTF8)) is JsonObject o)
            {
                int lvl = NormalizeSwitchLevel(o["switchLevel"]?.GetValue<int?>() ?? 2);
                var active = Guid.TryParse(o["activeProfileId"]?.GetValue<string?>(), out var g) ? g : (Guid?)null;
                return new SwitcherPrefs { SwitchLevel = lvl, ActiveProfileId = active };
            }
        }
        catch { }

        try
        {
            if (File.Exists(SwitcherConfigPath) &&
                JsonNode.Parse(File.ReadAllText(SwitcherConfigPath, Encoding.UTF8)) is JsonObject sc)
            {
                int rawLvl = sc["switchLevel"]?.GetValue<int?>() ?? 2;
                int lvl = NormalizeSwitchLevel(rawLvl);
                Guid? active = Guid.TryParse(sc["activeProfileId"]?.GetValue<string?>(), out var g) ? g : null;
                return new SwitcherPrefs { SwitchLevel = lvl, ActiveProfileId = active };
            }
        }
        catch { }

        return new SwitcherPrefs();
    }

    public static void SavePrefs(SwitcherPrefs prefs)
    {
        try
        {
            string? dir = Path.GetDirectoryName(AtriumPrefsPath);
            if (!string.IsNullOrEmpty(dir)) Directory.CreateDirectory(dir);
            var obj = new JsonObject
            {
                ["switchLevel"] = NormalizeSwitchLevel(prefs.SwitchLevel),
                ["activeProfileId"] = prefs.ActiveProfileId?.ToString(),
            };
            AtomicWriteText(AtriumPrefsPath, obj.ToJsonString(new JsonSerializerOptions { WriteIndented = true }));
        }
        catch { }
    }

    public static bool IsAntigravityRunning() =>
        Process.GetProcessesByName("Antigravity").Length > 0;

    public static List<AccountEntry> LoadProfilesAndSyncActive()
    {
        Directory.CreateDirectory(ProfilesDir);
        var prefs = LoadPrefs();

        byte[]? activeBytes = ReadActiveCredential(out _);
        bool activeIsUnified = activeBytes != null && IsUnifiedCredential(activeBytes);
        string? activeEmail = activeBytes != null ? TryParseEmail(activeBytes) : null;
        bool unifiedMode = activeIsUnified ||
                           CredExists(UnifiedTarget) ||
                           CredExists(UnifiedDisplayTarget) ||
                           File.Exists(UnifiedMarkerPath);

        var syncedActiveId = prefs.ActiveProfileId;
        if (!string.IsNullOrWhiteSpace(activeEmail))
        {
            var matched = SyncActiveCredentialIntoProfile(activeEmail, activeBytes!);
            if (matched.HasValue && matched != syncedActiveId)
            {
                syncedActiveId = matched;
                prefs.ActiveProfileId = matched;
                SavePrefs(prefs);
            }
        }

        var list = new List<AccountEntry>();
        foreach (string dir in Directory.EnumerateDirectories(ProfilesDir))
        {
            if (!Guid.TryParse(Path.GetFileName(dir), out var pid) || pid == Guid.Empty)
                continue;

            string metaPath = Path.Combine(dir, "metadata.json");
            string metaEncPath = Path.Combine(dir, "metadata.enc");
            if (!File.Exists(metaPath))
            {
                if (File.Exists(metaEncPath))
                {
                    list.Add(new AccountEntry
                    {
                        ProfileId = pid,
                        DisplayName = pid.ToString()[..8],
                        IsLocked = true,
                        IsActive = syncedActiveId == pid,
                    });
                }
                continue;
            }

            if (!TryLoadMetadata(metaPath, out var meta) || meta == null)
                continue;

            bool isActive = syncedActiveId == pid;
            byte[]? credBytes = isActive && activeBytes != null && IsSameEmailOrEmpty(activeEmail, GetStr(meta, "accountEmail"))
                ? activeBytes
                : TryReadEncryptedCredential(Path.Combine(dir, "credentials.enc"));

            bool credUnified = credBytes != null && IsUnifiedCredential(credBytes);
            bool legacyIncompatible = unifiedMode && !credUnified;
            bool hasRt = !legacyIncompatible && credBytes != null && !string.IsNullOrWhiteSpace(ParseRefreshToken(credBytes));

            string? email = GetStr(meta, "accountEmail");
            if (string.IsNullOrWhiteSpace(email) && credBytes != null)
                email = TryParseEmail(credBytes);

            var expiry = isActive && credBytes != null
                ? ParseTokenExpiry(credBytes) ?? ParseIso(GetStr(meta, "tokenExpiry"))
                : ParseIso(GetStr(meta, "tokenExpiry"));

            var cachedQuota = ParseCachedQuota(meta["cachedQuota"] as JsonObject);
            list.Add(new AccountEntry
            {
                ProfileId = pid,
                DisplayName = GetStr(meta, "displayName") ?? email ?? pid.ToString()[..8],
                AccountEmail = email,
                CreatedAt = ParseIso(GetStr(meta, "createdAt")) ?? DateTimeOffset.UtcNow,
                LastActivatedAt = ParseIso(GetStr(meta, "lastActivatedAt")) ?? DateTimeOffset.UtcNow,
                LastKeepaliveAt = ParseIso(GetStr(meta, "lastKeepaliveAt")),
                TokenExpiry = expiry,
                QuotaUpdatedAt = ParseIso(GetStr(meta, "quotaUpdatedAt")),
                WeeklyResetAt = ParseIso(GetStr(meta, "weeklyResetAt")) ?? ExtractWeeklyResetAt(cachedQuota),
                CachedQuota = cachedQuota,
                IsUnified = credUnified,
                IsLegacyIncompatible = legacyIncompatible,
                IsActive = isActive,
                HasRefreshToken = hasRt,
            });
        }

        list.Sort((a, b) =>
        {
            int c = b.IsActive.CompareTo(a.IsActive);
            return c != 0 ? c : b.LastActivatedAt.CompareTo(a.LastActivatedAt);
        });
        return list;
    }

    public static (bool Ok, string Message, AccountEntry? Profile) ImportCurrentSession(string? displayName)
    {
        byte[]? credBytes = ReadActiveCredential(out _);
        if (credBytes == null || credBytes.Length == 0)
            return (false, Loc.T("No signed-in Antigravity session found in Windows Credential Manager."), null);

        if (!IsUnifiedCredential(credBytes))
            return (false, Loc.T("Current Antigravity session is legacy format. Please sign in once inside Antigravity v2.40+ first."), null);

        string? email = TryParseEmail(credBytes);
        var expiry = ParseTokenExpiry(credBytes);
        var now = DateTimeOffset.UtcNow;

        Directory.CreateDirectory(ProfilesDir);
        string? trimmed = displayName?.Trim();

        // Check existing matching email
        if (!string.IsNullOrWhiteSpace(email))
        {
            foreach (string dir in Directory.EnumerateDirectories(ProfilesDir))
            {
                if (!Guid.TryParse(Path.GetFileName(dir), out var pid) || pid == Guid.Empty) continue;
                string metaPath = Path.Combine(dir, "metadata.json");
                if (!TryLoadMetadata(metaPath, out var meta) || meta == null) continue;
                string? existingEmail = GetStr(meta, "accountEmail");
                if (!string.Equals(existingEmail, email, StringComparison.OrdinalIgnoreCase)) continue;

                if (!string.IsNullOrEmpty(trimmed))
                    meta["displayName"] = trimmed;
                meta["accountEmail"] = email;
                meta["lastActivatedAt"] = now.ToString("O", CultureInfo.InvariantCulture);
                if (expiry.HasValue)
                    meta["tokenExpiry"] = expiry.Value.ToString("O", CultureInfo.InvariantCulture);
                meta["snapshotInitialized"] = true;

                SaveProtectedCredential(Path.Combine(dir, "credentials.enc"), credBytes);
                AtomicWriteText(metaPath, meta.ToJsonString(new JsonSerializerOptions { WriteIndented = true }));
                EnsureUnifiedSessionMarker();
                UpdateActivePrefs(pid);

                var entry = LoadProfilesAndSyncActive().FirstOrDefault(p => p.ProfileId == pid);
                return (true, Loc.F("Updated existing account {0}.", meta["displayName"]?.GetValue<string>() ?? email), entry);
            }
        }

        var newId = Guid.NewGuid();
        string profDir = Path.Combine(ProfilesDir, newId.ToString());
        Directory.CreateDirectory(profDir);

        string finalName = !string.IsNullOrEmpty(trimmed)
            ? trimmed
            : (!string.IsNullOrWhiteSpace(email) ? email.Split('@')[0] : "Antigravity");

        var newMeta = new JsonObject
        {
            ["profileId"] = newId.ToString(),
            ["displayName"] = finalName,
            ["accountEmail"] = email,
            ["createdAt"] = now.ToString("O", CultureInfo.InvariantCulture),
            ["lastActivatedAt"] = now.ToString("O", CultureInfo.InvariantCulture),
            ["tokenExpiry"] = expiry?.ToString("O", CultureInfo.InvariantCulture),
            ["snapshotInitialized"] = true,
        };

        SaveProtectedCredential(Path.Combine(profDir, "credentials.enc"), credBytes);
        AtomicWriteText(Path.Combine(profDir, "metadata.json"), newMeta.ToJsonString(new JsonSerializerOptions { WriteIndented = true }));
        EnsureUnifiedSessionMarker();
        UpdateActivePrefs(newId);

        var created = LoadProfilesAndSyncActive().FirstOrDefault(p => p.ProfileId == newId);
        return (true, Loc.F("Saved account {0}.", finalName), created);
    }

    public static (bool Ok, string Message) DeleteProfile(Guid profileId)
    {
        try
        {
            string profDir = Path.Combine(ProfilesDir, profileId.ToString());
            if (Directory.Exists(profDir))
                Directory.Delete(profDir, recursive: true);

            var prefs = LoadPrefs();
            if (prefs.ActiveProfileId == profileId)
            {
                prefs.ActiveProfileId = null;
                SavePrefs(prefs);
            }
            SyncSwitcherConfigActive(null);
            return (true, Loc.T("Account profile removed."));
        }
        catch (Exception ex)
        {
            return (false, ex.Message);
        }
    }

    public static async Task<(bool Ok, string Message)> SwitchProfileAsync(Guid targetProfileId, int switchLevel)
    {
        return await Task.Run(async () =>
        {
            string targetDir = Path.Combine(ProfilesDir, targetProfileId.ToString());
            string targetMetaPath = Path.Combine(targetDir, "metadata.json");
            string targetCredPath = Path.Combine(targetDir, "credentials.enc");

            if (!TryLoadMetadata(targetMetaPath, out var targetMeta) || targetMeta == null)
                return (false, Loc.T("Target profile metadata missing or locked with a master password."));

            byte[]? targetCred = TryReadEncryptedCredential(targetCredPath);
            if (targetCred == null || targetCred.Length == 0)
                return (false, Loc.T("Failed to decrypt target account credential."));

            if (!IsUnifiedCredential(targetCred))
                return (false, Loc.T("Legacy credential is incompatible with Antigravity v2.40+. Please sign in inside Antigravity and re-import."));

            // Backup currently active credential first so nothing is lost
            byte[]? currentActiveCred = ReadActiveCredential(out _);
            if (currentActiveCred != null && IsUnifiedCredential(currentActiveCred))
            {
                string? curEmail = TryParseEmail(currentActiveCred);
                if (!string.IsNullOrWhiteSpace(curEmail))
                    SyncActiveCredentialIntoProfile(curEmail, currentActiveCred);
            }

            switchLevel = NormalizeSwitchLevel(switchLevel);
            string? antigravityExe = FindAntigravityExe();
            bool wasRunning = IsAntigravityRunning();

            if (switchLevel is 1 or 4)
            {
                await CloseAntigravityForRestartAsync(
                    gracefulTimeoutMs: switchLevel == 4 ? 1500 : 8000,
                    killLanguageServerFirst: switchLevel == 4).ConfigureAwait(false);
            }

            if (!WriteUnifiedActiveCredential(targetCred))
                return (false, Loc.T("Failed to write target credential into Windows Credential Manager."));

            EnsureUnifiedSessionMarker();

            if (switchLevel == 2)
            {
                TerminateProcesses("language_server");
                await Task.Delay(1200).ConfigureAwait(false);
            }
            else if (wasRunning && !string.IsNullOrEmpty(antigravityExe) && File.Exists(antigravityExe))
            {
                try
                {
                    Process.Start(new ProcessStartInfo(antigravityExe) { UseShellExecute = true });
                }
                catch { }
            }

            var now = DateTimeOffset.UtcNow;
            targetMeta["lastActivatedAt"] = now.ToString("O", CultureInfo.InvariantCulture);
            AtomicWriteText(targetMetaPath, targetMeta.ToJsonString(new JsonSerializerOptions { WriteIndented = true }));

            var prefs = LoadPrefs();
            prefs.SwitchLevel = switchLevel;
            prefs.ActiveProfileId = targetProfileId;
            SavePrefs(prefs);
            SyncSwitcherConfigActive(targetProfileId);

            string name = GetStr(targetMeta, "displayName") ?? GetStr(targetMeta, "accountEmail") ?? "Account";
            return (true, Loc.F("Switched active Antigravity account to {0}.", name));
        }).ConfigureAwait(false);
    }

    public static DateTimeOffset? ExtractWeeklyResetAt(ProfileQuotaInfo? quota)
    {
        if (quota == null) return null;
        DateTimeOffset? fallback = null;
        foreach (var g in quota.QuotaGroups)
        {
            foreach (var b in g.Buckets)
            {
                if (b.BucketId is not "gemini-weekly" and not "3p-weekly") continue;
                var parsed = ParseIso(b.ResetTime);
                if (!parsed.HasValue) continue;
                if (b.BucketId == "gemini-weekly") return parsed;
                fallback ??= parsed;
            }
        }
        return fallback;
    }

    public static async Task<ProfileQuotaInfo?> TrySyncActiveQuotaPreferFullAsync(string? expectedEmail, bool forceRefresh = false)
    {
        var full = await TryFetchFullDaemonQuotaAsync(expectedEmail, forceRefresh).ConfigureAwait(false);
        if (full != null)
        {
            if (!string.IsNullOrWhiteSpace(expectedEmail))
            {
                var matched = LoadProfilesAndSyncActive().FirstOrDefault(
                    p => string.Equals(p.AccountEmail, expectedEmail, StringComparison.OrdinalIgnoreCase));
                if (matched != null)
                    SaveCachedQuotaToProfile(matched.ProfileId, full);
            }
            return full;
        }
        return await TrySyncActiveQuotaFromLocalDaemonAsync(expectedEmail).ConfigureAwait(false);
    }

    public static async Task<ProfileQuotaInfo?> TrySyncActiveQuotaFromLocalDaemonAsync(string? expectedEmail)
    {
        try
        {
            if (!Directory.Exists(DaemonDir)) return null;
            var hubFiles = new DirectoryInfo(DaemonDir)
                .GetFiles("hub_*.json")
                .OrderByDescending(f => f.LastWriteTimeUtc);

            foreach (var fi in hubFiles)
            {
                JsonObject? hub = null;
                try { hub = JsonNode.Parse(File.ReadAllText(fi.FullName, Encoding.UTF8)) as JsonObject; }
                catch { }
                if (hub == null) continue;

                int port = hub["httpPort"]?.GetValue<int?>() ?? 0;
                string? csrf = hub["csrfToken"]?.GetValue<string?>();
                if (port <= 0 || string.IsNullOrWhiteSpace(csrf)) continue;

                using var req = new HttpRequestMessage(HttpMethod.Post,
                    $"http://127.0.0.1:{port}/exa.language_server_pb.LanguageServerService/GetUserStatus");
                req.Headers.Add("Connect-Protocol-Version", "1");
                req.Headers.Add("x-codeium-csrf-token", csrf.Trim());
                req.Content = new StringContent("{}", Encoding.UTF8, "application/json");

                HttpResponseMessage resp;
                try { resp = await LocalDaemonHttp.SendAsync(req).ConfigureAwait(false); }
                catch { continue; }
                if (!resp.IsSuccessStatusCode) continue;

                string body = await resp.Content.ReadAsStringAsync().ConfigureAwait(false);
                if (JsonNode.Parse(body) is not JsonObject root || root["userStatus"] is not JsonObject us)
                    continue;

                string? actualEmail = GetStr(us, "email");
                if (!string.IsNullOrWhiteSpace(expectedEmail) && !string.IsNullOrWhiteSpace(actualEmail) &&
                    !string.Equals(expectedEmail.Trim(), actualEmail.Trim(), StringComparison.OrdinalIgnoreCase))
                {
                    continue;
                }

                string tier = (us["userTier"] as JsonObject)?["name"]?.GetValue<string?>()
                              ?? ((us["planStatus"] as JsonObject)?["planInfo"] as JsonObject)?["planName"]?.GetValue<string?>()
                              ?? "Google AI Pro";

                double? gemFrac = null;
                string? gemReset = null;
                double? tpFrac = null;
                string? tpReset = null;

                if ((us["cascadeModelConfigData"] as JsonObject)?["clientModelConfigs"] is JsonArray models)
                {
                    foreach (var node in models)
                    {
                        if (node is not JsonObject mo || mo["quotaInfo"] is not JsonObject qi) continue;
                        string label = (GetStr(mo, "label") ?? "").ToLowerInvariant();
                        double f = Math.Clamp(qi["remainingFraction"]?.GetValue<double?>() ?? 0.0, 0.0, 1.0);
                        string? rt = GetStr(qi, "resetTime");
                        if (label.Contains("gemini") || label.Contains("orchestrator"))
                        {
                            if (!gemFrac.HasValue || f < gemFrac.Value)
                            {
                                gemFrac = f;
                                gemReset = rt;
                            }
                        }
                        else if (label.Contains("claude") || label.Contains("gpt") || label.Contains("opus") || label.Contains("sonnet"))
                        {
                            if (!tpFrac.HasValue || f < tpFrac.Value)
                            {
                                tpFrac = f;
                                tpReset = rt;
                            }
                        }
                    }
                }

                if (!gemFrac.HasValue && !tpFrac.HasValue) return null;

                // Merge with existing cached weekly quota if present
                var matchedEntry = !string.IsNullOrWhiteSpace(actualEmail)
                    ? LoadProfilesAndSyncActive().FirstOrDefault(p => string.Equals(p.AccountEmail, actualEmail, StringComparison.OrdinalIgnoreCase))
                    : null;

                ProfileQuotaInfo info;
                if (matchedEntry?.CachedQuota is ProfileQuotaInfo prev && prev.QuotaGroups.Count > 0)
                {
                    info = CloneQuota(prev);
                    info.SubscriptionTier = tier;
                    foreach (var g in info.QuotaGroups)
                    {
                        foreach (var b in g.Buckets)
                        {
                            if (b.BucketId == "gemini-5h" && gemFrac.HasValue)
                            {
                                b.RemainingFraction = gemFrac.Value;
                                if (!string.IsNullOrWhiteSpace(gemReset)) b.ResetTime = gemReset;
                            }
                            else if (b.BucketId == "3p-5h" && tpFrac.HasValue)
                            {
                                bool disabled = b.Description?.Contains("does not currently apply", StringComparison.OrdinalIgnoreCase) ?? false;
                                if (!disabled || tpFrac.Value < 1.0)
                                {
                                    b.RemainingFraction = tpFrac.Value;
                                    if (!string.IsNullOrWhiteSpace(tpReset)) b.ResetTime = tpReset;
                                }
                            }
                        }
                    }
                }
                else
                {
                    info = new ProfileQuotaInfo { SubscriptionTier = tier };
                    if (gemFrac.HasValue)
                    {
                        info.QuotaGroups.Add(new ProfileQuotaGroup
                        {
                            DisplayName = "Gemini Models",
                            Buckets =
                            [
                                new ProfileQuotaBucket
                                {
                                    BucketId = "gemini-5h",
                                    DisplayName = "Five Hour Limit Remaining",
                                    Window = "5h",
                                    RemainingFraction = gemFrac.Value,
                                    ResetTime = gemReset,
                                }
                            ]
                        });
                    }
                    if (tpFrac.HasValue)
                    {
                        info.QuotaGroups.Add(new ProfileQuotaGroup
                        {
                            DisplayName = "Claude and GPT models",
                            Buckets =
                            [
                                new ProfileQuotaBucket
                                {
                                    BucketId = "3p-5h",
                                    DisplayName = "Five Hour Limit Remaining",
                                    Window = "5h",
                                    RemainingFraction = tpFrac.Value,
                                    ResetTime = tpReset,
                                }
                            ]
                        });
                    }
                }

                if (matchedEntry != null)
                    SaveCachedQuotaToProfile(matchedEntry.ProfileId, info);
                return info;
            }
        }
        catch { }
        return null;
    }

    public static async Task<ProfileQuotaInfo?> TryFetchFullDaemonQuotaAsync(string? expectedEmail, bool forceRefresh = false)
    {
        try
        {
            if (!Directory.Exists(DaemonDir)) return null;
            var hubFiles = new DirectoryInfo(DaemonDir)
                .GetFiles("hub_*.json")
                .OrderByDescending(f => f.LastWriteTimeUtc);

            var http = forceRefresh ? ForceRefreshDaemonHttp : LocalDaemonHttp;
            string quotaPayload = forceRefresh ? "{\"forceRefresh\": true}" : "{}";

            foreach (var fi in hubFiles)
            {
                JsonObject? hub = null;
                try { hub = JsonNode.Parse(File.ReadAllText(fi.FullName, Encoding.UTF8)) as JsonObject; }
                catch { }
                if (hub == null) continue;

                int port = hub["httpPort"]?.GetValue<int?>() ?? 0;
                string? csrf = hub["csrfToken"]?.GetValue<string?>();
                if (port <= 0 || string.IsNullOrWhiteSpace(csrf)) continue;

                using var stReq = new HttpRequestMessage(HttpMethod.Post,
                    $"http://127.0.0.1:{port}/exa.language_server_pb.LanguageServerService/GetUserStatus");
                stReq.Headers.Add("Connect-Protocol-Version", "1");
                stReq.Headers.Add("x-codeium-csrf-token", csrf.Trim());
                stReq.Content = new StringContent("{}", Encoding.UTF8, "application/json");

                HttpResponseMessage stResp;
                try { stResp = await LocalDaemonHttp.SendAsync(stReq).ConfigureAwait(false); }
                catch { continue; }
                if (!stResp.IsSuccessStatusCode) continue;

                string stBody = await stResp.Content.ReadAsStringAsync().ConfigureAwait(false);
                if (JsonNode.Parse(stBody) is not JsonObject stRoot || stRoot["userStatus"] is not JsonObject us)
                    continue;
                string? actualEmail = GetStr(us, "email");
                if (!string.IsNullOrWhiteSpace(expectedEmail) && !string.IsNullOrWhiteSpace(actualEmail) &&
                    !string.Equals(expectedEmail.Trim(), actualEmail.Trim(), StringComparison.OrdinalIgnoreCase))
                {
                    continue;
                }
                string tier = (us["userTier"] as JsonObject)?["name"]?.GetValue<string?>() ?? "Google AI Pro";

                using var qReq = new HttpRequestMessage(HttpMethod.Post,
                    $"http://127.0.0.1:{port}/exa.language_server_pb.LanguageServerService/RetrieveUserQuotaSummary");
                qReq.Headers.Add("Connect-Protocol-Version", "1");
                qReq.Headers.Add("x-codeium-csrf-token", csrf.Trim());
                qReq.Content = new StringContent(quotaPayload, Encoding.UTF8, "application/json");

                HttpResponseMessage qResp;
                try { qResp = await http.SendAsync(qReq).ConfigureAwait(false); }
                catch { continue; }
                if (!qResp.IsSuccessStatusCode) continue;

                string qBody = await qResp.Content.ReadAsStringAsync().ConfigureAwait(false);
                if (JsonNode.Parse(qBody) is not JsonObject qRoot) continue;
                var inner = qRoot["response"] as JsonObject ?? qRoot;
                var info = ParseGoogleQuotaGroups(inner["groups"] as JsonArray, tier);
                return info;
            }
        }
        catch { }
        return null;
    }

    public static async Task<RefreshAllSummary> RefreshAllQuotasAsync(Action<Guid, ProfileQuotaInfo>? onProfileUpdated = null)
    {
        var profiles = LoadProfilesAndSyncActive();
        bool antigravityRunning = IsAntigravityRunning();
        string ua = FormatHubUserAgent();

        int refreshed = 0;
        int failed = 0;
        int skippedLegacy = 0;

        for (int i = 0; i < profiles.Count; i++)
        {
            var p = profiles[i];
            if (p.IsLocked || p.IsLegacyIncompatible || !p.IsUnified)
            {
                skippedLegacy++;
                continue;
            }

            string profDir = Path.Combine(ProfilesDir, p.ProfileId.ToString());
            byte[]? credBytes = p.IsActive
                ? (ReadActiveCredential(out _) ?? TryReadEncryptedCredential(Path.Combine(profDir, "credentials.enc")))
                : TryReadEncryptedCredential(Path.Combine(profDir, "credentials.enc"));

            if (credBytes == null || !IsUnifiedCredential(credBytes))
            {
                skippedLegacy++;
                continue;
            }

            ProfileQuotaInfo? fetched = null;
            if (p.IsActive && antigravityRunning)
                fetched = await TryFetchFullDaemonQuotaAsync(p.AccountEmail).ConfigureAwait(false);

            fetched ??= await FetchRemoteProfileQuotaAsync(p.ProfileId, credBytes, ua, p.IsActive && !antigravityRunning).ConfigureAwait(false);

            if (fetched != null)
            {
                SaveCachedQuotaToProfile(p.ProfileId, fetched);
                refreshed++;
                onProfileUpdated?.Invoke(p.ProfileId, fetched);
            }
            else
            {
                failed++;
            }

            if (i + 1 < profiles.Count)
                await Task.Delay(450).ConfigureAwait(false);
        }

        return new RefreshAllSummary(refreshed, failed, skippedLegacy);
    }

    private static async Task<ProfileQuotaInfo?> FetchRemoteProfileQuotaAsync(
        Guid profileId,
        byte[] credBytes,
        string userAgent,
        bool writeBackActiveCred)
    {
        try
        {
            string? accessToken = ParseValidAccessToken(credBytes, DateTimeOffset.UtcNow, TimeSpan.FromSeconds(60));
            if (string.IsNullOrEmpty(accessToken))
            {
                byte[]? updated = await RefreshUnifiedProfileTokenAsync(profileId, credBytes, writeBackActiveCred).ConfigureAwait(false);
                if (updated == null) return null;
                credBytes = updated;
                accessToken = ParseAccessToken(credBytes);
            }
            if (string.IsNullOrEmpty(accessToken)) return null;

            var res = await CallGoogleQuotaSummaryAsync(accessToken, userAgent).ConfigureAwait(false);
            if (res.StatusCode == 401)
            {
                byte[]? updated = await RefreshUnifiedProfileTokenAsync(profileId, credBytes, writeBackActiveCred).ConfigureAwait(false);
                if (updated == null) return null;
                accessToken = ParseAccessToken(updated);
                if (string.IsNullOrEmpty(accessToken)) return null;
                res = await CallGoogleQuotaSummaryAsync(accessToken, userAgent).ConfigureAwait(false);
            }
            if (res.Quota != null)
                return res.Quota;
        }
        catch { }
        return null;
    }

    private static async Task<(int StatusCode, ProfileQuotaInfo? Quota)> CallGoogleQuotaSummaryAsync(string accessToken, string userAgent)
    {
        using var req = new HttpRequestMessage(HttpMethod.Post,
            "https://daily-cloudcode-pa.googleapis.com/v1internal:retrieveUserQuotaSummary");
        req.Headers.TryAddWithoutValidation("Authorization", "Bearer " + accessToken.Trim());
        req.Headers.TryAddWithoutValidation("User-Agent", userAgent);
        req.Content = new StringContent("{}", Encoding.UTF8, "application/json");

        var resp = await CloudHttp.SendAsync(req).ConfigureAwait(false);
        int code = (int)resp.StatusCode;
        if (!resp.IsSuccessStatusCode)
            return (code, null);

        string body = await resp.Content.ReadAsStringAsync().ConfigureAwait(false);
        if (JsonNode.Parse(body) is not JsonObject obj)
            return (code, null);
        return (code, ParseGoogleQuotaGroups(obj["groups"] as JsonArray, "Google AI Pro"));
    }

    private static async Task<byte[]?> RefreshUnifiedProfileTokenAsync(Guid profileId, byte[] credBytes, bool writeBackActiveCred)
    {
        string? rt = ParseRefreshToken(credBytes);
        string? secret = GetUnifiedOAuthSecret();
        if (string.IsNullOrWhiteSpace(rt) || string.IsNullOrWhiteSpace(secret))
            return null;

        using var form = new FormUrlEncodedContent(new Dictionary<string, string>
        {
            ["client_id"] = UnifiedOAuthClientId,
            ["client_secret"] = secret,
            ["refresh_token"] = rt,
            ["grant_type"] = "refresh_token",
        });

        var resp = await CloudHttp.PostAsync("https://oauth2.googleapis.com/token", form).ConfigureAwait(false);
        if (!resp.IsSuccessStatusCode)
            return null;

        string jsonText = await resp.Content.ReadAsStringAsync().ConfigureAwait(false);
        if (JsonNode.Parse(jsonText) is not JsonObject tokResp)
            return null;

        string? newAccess = GetStr(tokResp, "access_token");
        if (string.IsNullOrWhiteSpace(newAccess))
            return null;

        int expiresIn = Math.Clamp(tokResp["expires_in"]?.GetValue<int?>() ?? 3599, 60, 86400 * 30);
        string? newType = GetStr(tokResp, "token_type");
        string? rotatedRt = GetStr(tokResp, "refresh_token");
        var now = DateTimeOffset.UtcNow;
        var newExpiry = now.AddSeconds(expiresIn);

        if (JsonNode.Parse(Encoding.UTF8.GetString(credBytes)) is not JsonObject root ||
            root["token"] is not JsonObject tokObj)
        {
            return null;
        }

        tokObj["access_token"] = newAccess.Trim();
        tokObj["token_type"] = string.IsNullOrWhiteSpace(newType) ? "Bearer" : newType.Trim();
        tokObj["expiry"] = newExpiry.ToString("O", CultureInfo.InvariantCulture);
        if (!string.IsNullOrWhiteSpace(rotatedRt))
            tokObj["refresh_token"] = rotatedRt.Trim();

        byte[] updatedBytes = Encoding.UTF8.GetBytes(root.ToJsonString());
        string profDir = Path.Combine(ProfilesDir, profileId.ToString());
        SaveProtectedCredential(Path.Combine(profDir, "credentials.enc"), updatedBytes);

        string metaPath = Path.Combine(profDir, "metadata.json");
        if (TryLoadMetadata(metaPath, out var meta) && meta != null)
        {
            meta["tokenExpiry"] = newExpiry.ToString("O", CultureInfo.InvariantCulture);
            meta["lastKeepaliveAt"] = now.ToString("O", CultureInfo.InvariantCulture);
            AtomicWriteText(metaPath, meta.ToJsonString(new JsonSerializerOptions { WriteIndented = true }));
        }

        if (writeBackActiveCred)
            WriteUnifiedActiveCredential(updatedBytes);

        return updatedBytes;
    }

    private static string? GetUnifiedOAuthSecret()
    {
        string? exe = FindLanguageServerExe();
        if (string.IsNullOrEmpty(exe) || !File.Exists(exe))
            return null;

        var fi = new FileInfo(exe);
        lock (OAuthCacheLock)
        {
            if (_cachedUnifiedSecret != null &&
                string.Equals(_cachedLsPath, exe, StringComparison.OrdinalIgnoreCase) &&
                _cachedLsMtimeUtc == fi.LastWriteTimeUtc &&
                _cachedLsLen == fi.Length)
            {
                return _cachedUnifiedSecret;
            }
        }

        try
        {
            byte[] bytes = File.ReadAllBytes(exe);
            string? secret = ExtractUnifiedSecretFromPe(bytes);
            if (!string.IsNullOrEmpty(secret))
            {
                lock (OAuthCacheLock)
                {
                    _cachedLsPath = exe;
                    _cachedLsMtimeUtc = fi.LastWriteTimeUtc;
                    _cachedLsLen = fi.Length;
                    _cachedUnifiedSecret = secret;
                }
            }
            return secret;
        }
        catch
        {
            return null;
        }
    }

    private static string? ExtractUnifiedSecretFromPe(byte[] bytes)
    {
        if (bytes.Length < 0x40 || bytes[0] != (byte)'M' || bytes[1] != (byte)'Z')
            return null;
        int peOff = BitConverter.ToInt32(bytes, 0x3C);
        if (peOff <= 0 || peOff + 24 >= bytes.Length ||
            bytes[peOff] != (byte)'P' || bytes[peOff + 1] != (byte)'E' ||
            bytes[peOff + 2] != 0 || bytes[peOff + 3] != 0)
        {
            return null;
        }

        ushort numSecs = BitConverter.ToUInt16(bytes, peOff + 6);
        ushort optSize = BitConverter.ToUInt16(bytes, peOff + 20);
        int secTable = peOff + 24 + optSize;

        var sections = new List<(string Name, uint VAddr, uint RPtr, uint RSize)>();
        uint textVA = 0, textRPtr = 0, textRSize = 0;
        for (int i = 0; i < numSecs; i++)
        {
            int off = secTable + i * 40;
            if (off + 40 > bytes.Length) break;
            string name = Encoding.ASCII.GetString(bytes, off, 8).TrimEnd('\0');
            uint vAddr = BitConverter.ToUInt32(bytes, off + 12);
            uint rSize = BitConverter.ToUInt32(bytes, off + 16);
            uint rPtr = BitConverter.ToUInt32(bytes, off + 20);
            sections.Add((name, vAddr, rPtr, rSize));
            if (name == ".text")
            {
                textVA = vAddr;
                textRPtr = rPtr;
                textRSize = rSize;
            }
        }
        if (textRSize <= 7 || textRPtr + textRSize > bytes.Length)
            return null;

        long OffToRva(long fileOff)
        {
            foreach (var (_, vAddr, rPtr, rSize) in sections)
            {
                if (fileOff >= rPtr && fileOff < (long)rPtr + rSize)
                    return vAddr + (fileOff - rPtr);
            }
            return -1;
        }

        byte[] cidPattern = Encoding.ASCII.GetBytes(UnifiedOAuthClientId);
        var cidRvas = new HashSet<long>();
        foreach (int idx in FindAllBytes(bytes, cidPattern))
        {
            long rva = OffToRva(idx);
            if (rva >= 0) cidRvas.Add(rva);
        }
        if (cidRvas.Count == 0) return null;

        byte[] prefix = Encoding.ASCII.GetBytes("GOCSPX-");
        var secretCands = new List<(long Rva, string Secret)>();
        foreach (int idx in FindAllBytes(bytes, prefix))
        {
            if (idx + 35 <= bytes.Length && IsSecretBodyValid(bytes, idx + 7, 28))
            {
                long rva = OffToRva(idx);
                if (rva >= 0)
                    secretCands.Add((rva, Encoding.ASCII.GetString(bytes, idx, 35)));
            }
        }
        if (secretCands.Count == 0) return null;

        var secRvaMap = new Dictionary<long, int>();
        for (int i = 0; i < secretCands.Count; i++)
            secRvaMap[secretCands[i].Rva] = i;

        var cidHits = new List<long>();
        var secHits = new List<(long InstrRva, int CandIdx)>();

        int end = (int)(textRPtr + textRSize - 7);
        for (int p = (int)textRPtr; p < end; p++)
        {
            byte b0 = bytes[p];
            if ((b0 == 0x48 || b0 == 0x4C) && bytes[p + 1] == 0x8D && (bytes[p + 2] & 0xC7) == 0x05)
            {
                int disp = BitConverter.ToInt32(bytes, p + 3);
                long instrRva = textVA + (p - textRPtr);
                long target = instrRva + 7 + disp;
                if (cidRvas.Contains(target))
                    cidHits.Add(instrRva);
                if (secRvaMap.TryGetValue(target, out int candIdx))
                    secHits.Add((instrRva, candIdx));
            }
        }

        long bestDist = 129;
        int bestCand = -1;
        foreach (long cRva in cidHits)
        {
            foreach (var (sRva, idx) in secHits)
            {
                long d = Math.Abs(cRva - sRva);
                if (d < bestDist)
                {
                    bestDist = d;
                    bestCand = idx;
                }
            }
        }

        if (bestCand >= 0)
            return secretCands[bestCand].Secret;
        return secretCands.Count == 1 ? secretCands[0].Secret : null;
    }

    private static List<int> FindAllBytes(byte[] haystack, byte[] needle)
    {
        var list = new List<int>();
        ReadOnlySpan<byte> span = haystack;
        ReadOnlySpan<byte> pat = needle;
        int offset = 0;
        while (offset <= haystack.Length - needle.Length)
        {
            int pos = span[offset..].IndexOf(pat);
            if (pos < 0) break;
            list.Add(offset + pos);
            offset += pos + needle.Length;
        }
        return list;
    }

    private static bool IsSecretBodyValid(byte[] bytes, int start, int len)
    {
        for (int i = 0; i < len; i++)
        {
            byte b = bytes[start + i];
            bool ok = b is >= (byte)'A' and <= (byte)'Z' or
                           >= (byte)'a' and <= (byte)'z' or
                           >= (byte)'0' and <= (byte)'9' or
                           (byte)'_' or (byte)'-';
            if (!ok) return false;
        }
        return true;
    }

    private static string? FindAntigravityRoot()
    {
        string local = Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData);
        string pf = Environment.GetFolderPath(Environment.SpecialFolder.ProgramFiles);
        string pf86 = Environment.GetFolderPath(Environment.SpecialFolder.ProgramFilesX86);
        string[] roots =
        [
            Path.Combine(local, "Programs", "Antigravity"),
            Path.Combine(local, "Antigravity"),
            Path.Combine(pf, "Antigravity"),
            Path.Combine(pf86, "Antigravity"),
        ];
        return roots.FirstOrDefault(r => File.Exists(Path.Combine(r, "Antigravity.exe")));
    }

    private static string? FindAntigravityExe()
    {
        string? root = FindAntigravityRoot();
        return root != null ? Path.Combine(root, "Antigravity.exe") : null;
    }

    private static string? FindLanguageServerExe()
    {
        string? root = FindAntigravityRoot();
        if (root == null) return null;
        string p = Path.Combine(root, "resources", "bin", "language_server.exe");
        return File.Exists(p) ? p : null;
    }

    private static string FormatHubUserAgent()
    {
        string ver = "2.40.0";
        try
        {
            string? root = FindAntigravityRoot();
            if (root != null)
            {
                string pkg = Path.Combine(root, "resources", "app", "package.json");
                if (File.Exists(pkg) && JsonNode.Parse(File.ReadAllText(pkg, Encoding.UTF8)) is JsonObject o)
                {
                    string? raw = GetStr(o, "version");
                    if (!string.IsNullOrWhiteSpace(raw) && raw.Split('.').Length >= 3)
                        ver = string.Join('.', raw.Trim().Split('.').Take(3));
                }
            }
        }
        catch { }
        return $"antigravity/hub/{ver} (os_type=windows; arch=amd64)";
    }

    private static async Task CloseAntigravityForRestartAsync(int gracefulTimeoutMs, bool killLanguageServerFirst)
    {
        bool hadLs = Process.GetProcessesByName("language_server").Length > 0;
        if (killLanguageServerFirst && hadLs)
        {
            TerminateProcesses("language_server");
        }

        bool hadGui = false;
        foreach (var proc in Process.GetProcessesByName("Antigravity"))
        {
            hadGui = true;
            try
            {
                if (!proc.HasExited)
                {
                    _ = proc.CloseMainWindow();
                }
            }
            catch { }
            finally
            {
                proc.Dispose();
            }
        }

        if (hadGui)
        {
            int elapsed = 0;
            const int StepMs = 150;
            while (elapsed < gracefulTimeoutMs && IsAntigravityRunning())
            {
                await Task.Delay(StepMs).ConfigureAwait(false);
                elapsed += StepMs;
            }
        }

        bool killed = false;
        if (IsAntigravityRunning())
        {
            TerminateProcesses("Antigravity");
            killed = true;
        }
        if (Process.GetProcessesByName("language_server").Length > 0)
        {
            TerminateProcesses("language_server");
            killed = true;
        }
        if (hadGui || hadLs || killed)
        {
            await Task.Delay(250).ConfigureAwait(false);
        }
    }

    private static void TerminateProcesses(string processName)
    {
        foreach (var proc in Process.GetProcessesByName(processName))
        {
            try
            {
                if (!proc.HasExited)
                {
                    proc.Kill(entireProcessTree: true);
                    proc.WaitForExit(3000);
                }
            }
            catch { }
            finally
            {
                proc.Dispose();
            }
        }
    }

    private static Guid? SyncActiveCredentialIntoProfile(string email, byte[] credBytes)
    {
        if (!Directory.Exists(ProfilesDir)) return null;
        var expiry = ParseTokenExpiry(credBytes);
        var now = DateTimeOffset.UtcNow;

        foreach (string dir in Directory.EnumerateDirectories(ProfilesDir))
        {
            if (!Guid.TryParse(Path.GetFileName(dir), out var pid) || pid == Guid.Empty) continue;
            string metaPath = Path.Combine(dir, "metadata.json");
            if (!TryLoadMetadata(metaPath, out var meta) || meta == null) continue;
            if (!string.Equals(GetStr(meta, "accountEmail"), email, StringComparison.OrdinalIgnoreCase)) continue;

            string credPath = Path.Combine(dir, "credentials.enc");
            byte[]? existing = TryReadEncryptedCredential(credPath);
            if (existing == null || !existing.SequenceEqual(credBytes))
                SaveProtectedCredential(credPath, credBytes);

            bool metaChanged = false;
            if (expiry.HasValue)
            {
                string expIso = expiry.Value.ToString("O", CultureInfo.InvariantCulture);
                if (!string.Equals(GetStr(meta, "tokenExpiry"), expIso, StringComparison.Ordinal))
                {
                    meta["tokenExpiry"] = expIso;
                    metaChanged = true;
                }
            }
            if (metaChanged)
            {
                meta["lastActivatedAt"] = now.ToString("O", CultureInfo.InvariantCulture);
                AtomicWriteText(metaPath, meta.ToJsonString(new JsonSerializerOptions { WriteIndented = true }));
            }
            return pid;
        }
        return null;
    }

    private static void SaveCachedQuotaToProfile(Guid profileId, ProfileQuotaInfo quota)
    {
        try
        {
            string metaPath = Path.Combine(ProfilesDir, profileId.ToString(), "metadata.json");
            if (!TryLoadMetadata(metaPath, out var meta) || meta == null) return;
            meta["cachedQuota"] = SerializeQuotaInfo(quota);
            meta["quotaUpdatedAt"] = DateTimeOffset.UtcNow.ToString("O", CultureInfo.InvariantCulture);
            // Preserve previously recorded weeklyResetAt when Google omits reset_time at 100%.
            var weeklyReset = ExtractWeeklyResetAt(quota);
            if (weeklyReset.HasValue)
                meta["weeklyResetAt"] = weeklyReset.Value.ToUniversalTime().ToString("O", CultureInfo.InvariantCulture);
            AtomicWriteText(metaPath, meta.ToJsonString(new JsonSerializerOptions { WriteIndented = true }));
        }
        catch { }
    }

    private static void UpdateActivePrefs(Guid activeId)
    {
        var prefs = LoadPrefs();
        prefs.ActiveProfileId = activeId;
        SavePrefs(prefs);
        SyncSwitcherConfigActive(activeId);
    }

    private static void SyncSwitcherConfigActive(Guid? activeId)
    {
        try
        {
            if (!File.Exists(SwitcherConfigPath)) return;
            if (JsonNode.Parse(File.ReadAllText(SwitcherConfigPath, Encoding.UTF8)) is not JsonObject o) return;
            o["activeProfileId"] = activeId?.ToString();
            AtomicWriteText(SwitcherConfigPath, o.ToJsonString(new JsonSerializerOptions { WriteIndented = true }));
        }
        catch { }
    }

    private static void EnsureUnifiedSessionMarker()
    {
        try
        {
            string? dir = Path.GetDirectoryName(UnifiedMarkerPath);
            if (!string.IsNullOrEmpty(dir)) Directory.CreateDirectory(dir);
            if (!File.Exists(UnifiedMarkerPath))
                File.WriteAllBytes(UnifiedMarkerPath, []);
        }
        catch { }
    }

    private static ProfileQuotaInfo ParseGoogleQuotaGroups(JsonArray? arr, string tier)
    {
        var info = new ProfileQuotaInfo { SubscriptionTier = tier };
        if (arr == null) return info;
        foreach (var gn in arr)
        {
            if (gn is not JsonObject go) continue;
            string gName = GetStr(go, "displayName") ?? "";
            if (IsLegacyAllModelsGroup(gName)) continue;
            var g = new ProfileQuotaGroup
            {
                DisplayName = gName,
                Description = GetStr(go, "description") ?? "",
            };
            if (go["buckets"] is JsonArray buckets)
            {
                foreach (var bn in buckets)
                {
                    if (bn is not JsonObject bo) continue;
                    double frac = bo["remainingFraction"]?.GetValue<double?>() ?? 0.0;
                    if (!double.IsFinite(frac)) frac = 0.0;
                    g.Buckets.Add(new ProfileQuotaBucket
                    {
                        BucketId = GetStr(bo, "bucketId") ?? "",
                        DisplayName = GetStr(bo, "displayName") ?? "",
                        Window = GetStr(bo, "window") ?? "",
                        RemainingFraction = Math.Clamp(frac, 0.0, 1.0),
                        ResetTime = GetStr(bo, "resetTime"),
                        Description = GetStr(bo, "description"),
                    });
                }
            }
            info.QuotaGroups.Add(g);
        }
        return info;
    }

    private static ProfileQuotaInfo? ParseCachedQuota(JsonObject? obj)
    {
        if (obj == null) return null;
        string tier = GetStr(obj, "subscription_tier") ?? GetStr(obj, "subscriptionTier") ?? "Google AI Pro";
        var groupsArr = obj["quota_groups"] as JsonArray ?? obj["quotaGroups"] as JsonArray;
        var info = new ProfileQuotaInfo { SubscriptionTier = tier };
        if (groupsArr == null) return info;

        foreach (var gn in groupsArr)
        {
            if (gn is not JsonObject go) continue;
            string gName = GetStr(go, "display_name") ?? GetStr(go, "displayName") ?? "";
            if (IsLegacyAllModelsGroup(gName)) continue;
            var g = new ProfileQuotaGroup
            {
                DisplayName = gName,
                Description = GetStr(go, "description") ?? "",
            };
            if (go["buckets"] is JsonArray buckets)
            {
                foreach (var bn in buckets)
                {
                    if (bn is not JsonObject bo) continue;
                    double frac = bo["remaining_fraction"]?.GetValue<double?>()
                                  ?? bo["remainingFraction"]?.GetValue<double?>() ?? 0.0;
                    g.Buckets.Add(new ProfileQuotaBucket
                    {
                        BucketId = GetStr(bo, "bucket_id") ?? GetStr(bo, "bucketId") ?? "",
                        DisplayName = GetStr(bo, "display_name") ?? GetStr(bo, "displayName") ?? "",
                        Window = GetStr(bo, "window") ?? "",
                        RemainingFraction = Math.Clamp(double.IsFinite(frac) ? frac : 0.0, 0.0, 1.0),
                        ResetTime = GetStr(bo, "reset_time") ?? GetStr(bo, "resetTime"),
                        Description = GetStr(bo, "description"),
                    });
                }
            }
            info.QuotaGroups.Add(g);
        }
        return info.QuotaGroups.Count > 0 ? info : null;
    }

    private static JsonObject SerializeQuotaInfo(ProfileQuotaInfo info)
    {
        var groupsArr = new JsonArray();
        foreach (var g in info.QuotaGroups)
        {
            var bucketsArr = new JsonArray();
            foreach (var b in g.Buckets)
            {
                var bo = new JsonObject
                {
                    ["bucket_id"] = b.BucketId,
                    ["window"] = b.Window,
                    ["remaining_fraction"] = b.RemainingFraction,
                    ["display_name"] = b.DisplayName,
                };
                if (!string.IsNullOrEmpty(b.ResetTime)) bo["reset_time"] = b.ResetTime;
                if (!string.IsNullOrEmpty(b.Description)) bo["description"] = b.Description;
                bucketsArr.Add(bo);
            }
            groupsArr.Add(new JsonObject
            {
                ["display_name"] = g.DisplayName,
                ["description"] = g.Description,
                ["buckets"] = bucketsArr,
            });
        }
        return new JsonObject
        {
            ["subscription_tier"] = info.SubscriptionTier,
            ["quota_groups"] = groupsArr,
        };
    }

    private static ProfileQuotaInfo CloneQuota(ProfileQuotaInfo src)
    {
        var copy = new ProfileQuotaInfo { SubscriptionTier = src.SubscriptionTier };
        foreach (var g in src.QuotaGroups)
        {
            var gc = new ProfileQuotaGroup { DisplayName = g.DisplayName, Description = g.Description };
            foreach (var b in g.Buckets)
            {
                gc.Buckets.Add(new ProfileQuotaBucket
                {
                    BucketId = b.BucketId,
                    DisplayName = b.DisplayName,
                    Window = b.Window,
                    RemainingFraction = b.RemainingFraction,
                    ResetTime = b.ResetTime,
                    Description = b.Description,
                });
            }
            copy.QuotaGroups.Add(gc);
        }
        return copy;
    }

    private static bool TryLoadMetadata(string path, out JsonObject? obj)
    {
        obj = null;
        try
        {
            if (!File.Exists(path)) return false;
            obj = JsonNode.Parse(File.ReadAllText(path, Encoding.UTF8)) as JsonObject;
            return obj != null;
        }
        catch { return false; }
    }

    private static bool IsUnifiedCredential(byte[] bytes)
    {
        try
        {
            if (JsonNode.Parse(Encoding.UTF8.GetString(bytes)) is not JsonObject o) return false;
            return o["unified"]?.GetValue<bool?>() == true;
        }
        catch { return false; }
    }

    private static string? TryParseEmail(byte[] bytes)
    {
        try
        {
            if (JsonNode.Parse(Encoding.UTF8.GetString(bytes)) is not JsonObject o) return null;
            return GetStr(o, "id_token_email") ?? GetStr(o, "email");
        }
        catch { return null; }
    }

    private static string? ParseRefreshToken(byte[] bytes)
    {
        try
        {
            if (JsonNode.Parse(Encoding.UTF8.GetString(bytes)) is not JsonObject o) return null;
            var tok = o["token"] as JsonObject ?? o;
            return GetStr(tok, "refresh_token");
        }
        catch { return null; }
    }

    private static string? ParseAccessToken(byte[] bytes)
    {
        try
        {
            if (JsonNode.Parse(Encoding.UTF8.GetString(bytes)) is not JsonObject o) return null;
            var tok = o["token"] as JsonObject ?? o;
            return GetStr(tok, "access_token");
        }
        catch { return null; }
    }

    private static string? ParseValidAccessToken(byte[] bytes, DateTimeOffset now, TimeSpan minRemaining)
    {
        var exp = ParseTokenExpiry(bytes);
        if (!exp.HasValue || exp.Value - now < minRemaining)
            return null;
        return ParseAccessToken(bytes);
    }

    private static DateTimeOffset? ParseTokenExpiry(byte[] bytes)
    {
        try
        {
            if (JsonNode.Parse(Encoding.UTF8.GetString(bytes)) is not JsonObject o) return null;
            var tok = o["token"] as JsonObject ?? o;
            var node = tok["expiry"] ?? tok["expires_at"];
            if (node == null) return null;
            if (node is JsonValue val)
            {
                if (val.TryGetValue(out long num))
                {
                    if (num > 10_000_000_000L) num /= 1000L;
                    return DateTimeOffset.FromUnixTimeSeconds(num);
                }
                if (val.TryGetValue(out string? str) && DateTimeOffset.TryParse(str, CultureInfo.InvariantCulture, DateTimeStyles.AssumeUniversal, out var dto))
                    return dto;
            }
        }
        catch { }
        return null;
    }

    private static bool IsSameEmailOrEmpty(string? activeEmail, string? profileEmail)
    {
        if (string.IsNullOrWhiteSpace(activeEmail) || string.IsNullOrWhiteSpace(profileEmail))
            return true;
        return string.Equals(activeEmail.Trim(), profileEmail.Trim(), StringComparison.OrdinalIgnoreCase);
    }

    private static string? GetStr(JsonObject? o, string key)
    {
        if (o == null || !o.TryGetPropertyValue(key, out var n) || n == null) return null;
        return n is JsonValue v && v.TryGetValue(out string? s) && !string.IsNullOrWhiteSpace(s) ? s.Trim() : null;
    }

    private static DateTimeOffset? ParseIso(string? s)
    {
        if (string.IsNullOrWhiteSpace(s)) return null;
        return DateTimeOffset.TryParse(s, CultureInfo.InvariantCulture, DateTimeStyles.AssumeUniversal, out var dto)
            ? dto
            : null;
    }

    private static void AtomicWriteText(string path, string content)
    {
        string tmp = path + ".tmp." + Environment.ProcessId;
        File.WriteAllText(tmp, content, new UTF8Encoding(false));
        File.Move(tmp, path, overwrite: true);
    }

    private static byte[]? TryReadEncryptedCredential(string path)
    {
        try
        {
            if (!File.Exists(path)) return null;
            byte[] enc = File.ReadAllBytes(path);
            return UnprotectDpapi(enc);
        }
        catch { return null; }
    }

    private static void SaveProtectedCredential(string path, byte[] plain)
    {
        byte[] enc = ProtectDpapi(plain);
        string tmp = path + ".tmp." + Environment.ProcessId;
        File.WriteAllBytes(tmp, enc);
        File.Move(tmp, path, overwrite: true);
    }

    // ---- Win32 Credential Manager & DPAPI P/Invoke ----

    private static byte[]? ReadActiveCredential(out string? targetMatched)
    {
        foreach (string target in new[] { UnifiedTarget, UnifiedDisplayTarget, LegacyTarget, LegacyDisplayTarget })
        {
            byte[]? data = CredReadTarget(target);
            if (data != null && data.Length > 0)
            {
                targetMatched = target;
                return data;
            }
        }
        targetMatched = null;
        return null;
    }

    private static bool WriteUnifiedActiveCredential(byte[] bytes)
    {
        string target = CredExists(UnifiedDisplayTarget) && !CredExists(UnifiedTarget)
            ? UnifiedDisplayTarget
            : UnifiedTarget;
        return CredWriteTarget(target, UnifiedUserName, bytes);
    }

    private static bool CredExists(string target)
    {
        if (!CredReadW(target, 1 /* CRED_TYPE_GENERIC */, 0, out IntPtr ptr) || ptr == IntPtr.Zero)
            return false;
        CredFree(ptr);
        return true;
    }

    private static byte[]? CredReadTarget(string target)
    {
        if (!CredReadW(target, 1 /* CRED_TYPE_GENERIC */, 0, out IntPtr ptr) || ptr == IntPtr.Zero)
            return null;
        try
        {
            var cred = Marshal.PtrToStructure<NATIVE_CREDENTIAL>(ptr);
            if (cred.CredentialBlob == IntPtr.Zero || cred.CredentialBlobSize == 0)
                return null;
            byte[] buf = new byte[cred.CredentialBlobSize];
            Marshal.Copy(cred.CredentialBlob, buf, 0, (int)cred.CredentialBlobSize);
            return buf;
        }
        finally
        {
            CredFree(ptr);
        }
    }

    private static bool CredWriteTarget(string target, string userName, byte[] blob)
    {
        IntPtr tPtr = Marshal.StringToCoTaskMemUni(target);
        IntPtr uPtr = Marshal.StringToCoTaskMemUni(userName);
        IntPtr bPtr = Marshal.AllocHGlobal(blob.Length);
        try
        {
            Marshal.Copy(blob, 0, bPtr, blob.Length);
            var cred = new NATIVE_CREDENTIAL
            {
                Flags = 0,
                Type = 1, // CRED_TYPE_GENERIC
                TargetName = tPtr,
                Comment = IntPtr.Zero,
                LastWritten = 0,
                CredentialBlobSize = (uint)blob.Length,
                CredentialBlob = bPtr,
                Persist = 2, // CRED_PERSIST_LOCAL_MACHINE
                AttributeCount = 0,
                Attributes = IntPtr.Zero,
                TargetAlias = IntPtr.Zero,
                UserName = uPtr,
            };
            return CredWriteW(ref cred, 0);
        }
        finally
        {
            Marshal.FreeHGlobal(bPtr);
            Marshal.FreeCoTaskMem(uPtr);
            Marshal.FreeCoTaskMem(tPtr);
        }
    }

    internal static byte[] ProtectDpapi(byte[] plain, string description = DpapiDescription)
    {
        IntPtr inPtr = Marshal.AllocHGlobal(plain.Length);
        try
        {
            Marshal.Copy(plain, 0, inPtr, plain.Length);
            var inBlob = new DATA_BLOB { CbData = (uint)plain.Length, PbData = inPtr };
            if (!CryptProtectData(ref inBlob, description, IntPtr.Zero, IntPtr.Zero, IntPtr.Zero, 0x01 /* CRYPTPROTECT_UI_FORBIDDEN */, out var outBlob))
                throw new InvalidOperationException($"CryptProtectData failed: {Marshal.GetLastWin32Error()}");
            try
            {
                byte[] res = new byte[outBlob.CbData];
                Marshal.Copy(outBlob.PbData, res, 0, (int)outBlob.CbData);
                return res;
            }
            finally
            {
                if (outBlob.PbData != IntPtr.Zero) LocalFree(outBlob.PbData);
            }
        }
        finally
        {
            Marshal.FreeHGlobal(inPtr);
        }
    }

    internal static byte[]? UnprotectDpapi(byte[] enc)
    {
        if (enc.Length == 0) return null;
        IntPtr inPtr = Marshal.AllocHGlobal(enc.Length);
        try
        {
            Marshal.Copy(enc, 0, inPtr, enc.Length);
            var inBlob = new DATA_BLOB { CbData = (uint)enc.Length, PbData = inPtr };
            if (!CryptUnprotectData(ref inBlob, out IntPtr desc, IntPtr.Zero, IntPtr.Zero, IntPtr.Zero, 0x01 /* CRYPTPROTECT_UI_FORBIDDEN */, out var outBlob))
                return null;
            if (desc != IntPtr.Zero) LocalFree(desc);
            try
            {
                byte[] res = new byte[outBlob.CbData];
                Marshal.Copy(outBlob.PbData, res, 0, (int)outBlob.CbData);
                return res;
            }
            finally
            {
                if (outBlob.PbData != IntPtr.Zero) LocalFree(outBlob.PbData);
            }
        }
        finally
        {
            Marshal.FreeHGlobal(inPtr);
        }
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct NATIVE_CREDENTIAL
    {
        public uint Flags;
        public uint Type;
        public IntPtr TargetName;
        public IntPtr Comment;
        public long LastWritten;
        public uint CredentialBlobSize;
        public IntPtr CredentialBlob;
        public uint Persist;
        public uint AttributeCount;
        public IntPtr Attributes;
        public IntPtr TargetAlias;
        public IntPtr UserName;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct DATA_BLOB
    {
        public uint CbData;
        public IntPtr PbData;
    }

    [DllImport("advapi32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern bool CredReadW(string target, uint type, uint reservedFlag, out IntPtr credentialPtr);

    [DllImport("advapi32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern bool CredWriteW(ref NATIVE_CREDENTIAL userCredential, uint flags);

    [DllImport("advapi32.dll", SetLastError = true)]
    private static extern void CredFree(IntPtr buffer);

    [DllImport("crypt32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern bool CryptProtectData(
        ref DATA_BLOB dataIn,
        string dataDescr,
        IntPtr optionalEntropy,
        IntPtr reserved,
        IntPtr promptStruct,
        uint flags,
        out DATA_BLOB dataOut);

    [DllImport("crypt32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern bool CryptUnprotectData(
        ref DATA_BLOB dataIn,
        out IntPtr dataDescr,
        IntPtr optionalEntropy,
        IntPtr reserved,
        IntPtr promptStruct,
        uint flags,
        out DATA_BLOB dataOut);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern IntPtr LocalFree(IntPtr hMem);
}
