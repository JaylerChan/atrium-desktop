using System.Globalization;
using System.Net;
using System.Text;
using System.Text.Json;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.Web.WebView2.Core;

namespace Atrium.Settings;

/// <summary>
/// Manages DPAPI-protected Cursor / unified Grok dashboard session state, WebView2 login/challenge
/// capture (including manual download interception), and direct in-memory CSV fetching.
/// </summary>
internal static class CursorCsvSyncService
{
    private const string DpapiDescription = "Atrium Cursor dashboard session";

    internal sealed record SavedSession(string Origin, string BasePath, string CookieHeader, string? CursorCookieHeader = null);

    internal enum FetchStatus
    {
        Success,
        MissingToken,
        AuthOrChallengeRequired,
        NetworkError,
        EmptyData,
    }

    internal sealed record FetchResult(FetchStatus Status, string? CsvText = null, string? ErrorMessage = null);

    private static readonly HttpClient Http = new(new HttpClientHandler
    {
        AllowAutoRedirect = true,
        AutomaticDecompression = DecompressionMethods.GZip | DecompressionMethods.Deflate | DecompressionMethods.Brotli,
    })
    {
        Timeout = TimeSpan.FromSeconds(30),
    };

    private static string SessionFilePath => Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
        "Atrium",
        "cursor_session.enc");

    internal static string WebViewUserDataDir => Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
        "Atrium",
        "WebView2");

    private static string WebViewDownloadCachePath => Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
        "Atrium",
        "cache",
        "cursor_webview_export.csv");

    public static SavedSession? TryLoadSession()
    {
        try
        {
            string path = SessionFilePath;
            if (!File.Exists(path)) return null;
            byte[] enc = File.ReadAllBytes(path);
            byte[]? plain = AntigravityAccountService.UnprotectDpapi(enc);
            if (plain == null || plain.Length == 0) return null;
            string text = Encoding.UTF8.GetString(plain).Trim();
            if (string.IsNullOrWhiteSpace(text)) return null;

            if (text.StartsWith('{'))
            {
                var session = JsonSerializer.Deserialize<SavedSession>(text);
                if (session != null && !string.IsNullOrWhiteSpace(session.Origin) && !string.IsNullOrWhiteSpace(session.CookieHeader))
                    return session;
                return null;
            }

            // Backward compatibility with plain WorkosCursorSessionToken format.
            return new SavedSession("https://cursor.com", "", $"WorkosCursorSessionToken={text}");
        }
        catch
        {
            return null;
        }
    }

    public static void SaveSession(SavedSession session)
    {
        if (string.IsNullOrWhiteSpace(session.Origin) || string.IsNullOrWhiteSpace(session.CookieHeader)) return;
        string path = SessionFilePath;
        Directory.CreateDirectory(Path.GetDirectoryName(path)!);
        string json = JsonSerializer.Serialize(session);
        byte[] enc = AntigravityAccountService.ProtectDpapi(Encoding.UTF8.GetBytes(json), DpapiDescription);
        string tmp = path + ".tmp." + Environment.ProcessId;
        File.WriteAllBytes(tmp, enc);
        File.Move(tmp, path, overwrite: true);
    }

    public static string BuildBillingItemsCsvUrl(string origin, string basePath, DateTimeOffset now, int lookbackDays = 90)
    {
        string startIso = Uri.EscapeDataString(now.AddDays(-Math.Clamp(lookbackDays, 1, 365)).ToString("O", CultureInfo.InvariantCulture));
        string endIso = Uri.EscapeDataString(now.ToString("O", CultureInfo.InvariantCulture));
        return $"{origin.TrimEnd('/')}{basePath}/api/dashboard/v2/export-billing-items-csv?scope=user&startTime={startIso}&endTime={endIso}";
    }

    public static string BuildLegacyEventsCsvUrl(string origin, string basePath, DateTimeOffset now, int lookbackDays = 90)
    {
        long endMs = now.ToUnixTimeMilliseconds();
        long startMs = now.AddDays(-Math.Clamp(lookbackDays, 1, 365)).ToUnixTimeMilliseconds();
        return $"{origin.TrimEnd('/')}{basePath}/api/dashboard/export-usage-events-csv?startDate={startMs}&endDate={endMs}&strategy=tokens";
    }

    public static string BuildDailyQueryUrl(string origin, string basePath) =>
        $"{origin.TrimEnd('/')}{basePath}/api/dashboard/v2/query-daily-usage";

    public static string? ConvertDailyUsageJsonToCsv(string jsonText, string groupByColumn, out bool identityUnlinked)
    {
        identityUnlinked = false;
        if (string.IsNullOrWhiteSpace(jsonText)) return null;
        try
        {
            using var doc = JsonDocument.Parse(jsonText);
            var root = doc.RootElement;
            if (root.ValueKind != JsonValueKind.Object) return null;

            if (root.TryGetProperty("availability", out var availEl) &&
                string.Equals(availEl.GetString(), "identity_unlinked", StringComparison.OrdinalIgnoreCase))
            {
                identityUnlinked = true;
                return null;
            }

            if (!root.TryGetProperty("series", out var seriesEl) || seriesEl.ValueKind != JsonValueKind.Array)
                return null;

            string colHeader = string.Equals(groupByColumn, "model", StringComparison.OrdinalIgnoreCase) ? "model" : "product";
            var sb = new StringBuilder();
            sb.Append("period_start,period_end,").Append(colHeader).Append(",usd,tokens\n");
            int rowCount = 0;

            foreach (var item in seriesEl.EnumerateArray())
            {
                string label = "unknown";
                if (item.TryGetProperty("dimensions", out var dims) && dims.ValueKind == JsonValueKind.Object)
                {
                    if (dims.TryGetProperty(groupByColumn, out var dimVal) && dimVal.ValueKind == JsonValueKind.String &&
                        !string.IsNullOrWhiteSpace(dimVal.GetString()))
                    {
                        label = dimVal.GetString()!;
                    }
                    else if (dims.TryGetProperty("model", out var mVal) && mVal.ValueKind == JsonValueKind.String &&
                             !string.IsNullOrWhiteSpace(mVal.GetString()))
                    {
                        label = mVal.GetString()!;
                    }
                    else if (dims.TryGetProperty("product", out var pVal) && pVal.ValueKind == JsonValueKind.String &&
                             !string.IsNullOrWhiteSpace(pVal.GetString()))
                    {
                        label = pVal.GetString()!;
                    }
                }

                if (!item.TryGetProperty("points", out var pts) || pts.ValueKind != JsonValueKind.Array)
                    continue;

                string escapedLabel = EscapeCsvField(label);
                foreach (var pt in pts.EnumerateArray())
                {
                    if (!pt.TryGetProperty("dayStartTime", out var dayEl)) continue;
                    string dayRaw = dayEl.GetString() ?? "";
                    if (dayRaw.Length < 10) continue;
                    string dateStr = dayRaw[..10];

                    string costStr = "0";
                    double costNum = 0;
                    if (pt.TryGetProperty("contractedCost", out var cEl))
                    {
                        if (cEl.ValueKind == JsonValueKind.String)
                        {
                            costStr = cEl.GetString() ?? "0";
                            double.TryParse(costStr, NumberStyles.Float, CultureInfo.InvariantCulture, out costNum);
                        }
                        else if (cEl.ValueKind == JsonValueKind.Number && cEl.TryGetDouble(out double d))
                        {
                            costNum = d;
                            costStr = d.ToString(CultureInfo.InvariantCulture);
                        }
                    }

                    long tokens = 0;
                    if (pt.TryGetProperty("tokens", out var tEl))
                    {
                        if (tEl.ValueKind == JsonValueKind.Number)
                        {
                            if (!tEl.TryGetInt64(out tokens) && tEl.TryGetDouble(out double dt))
                                tokens = (long)Math.Round(dt);
                        }
                        else if (tEl.ValueKind == JsonValueKind.String)
                        {
                            long.TryParse(tEl.GetString(), NumberStyles.Integer, CultureInfo.InvariantCulture, out tokens);
                        }
                    }

                    if (tokens <= 0 && costNum <= 0) continue;
                    sb.Append(dateStr).Append(',').Append(dateStr).Append(',').Append(escapedLabel)
                      .Append(',').Append(EscapeCsvField(costStr)).Append(',').Append(tokens.ToString(CultureInfo.InvariantCulture)).Append('\n');
                    rowCount++;
                }
            }

            return rowCount > 0 ? sb.ToString() : null;
        }
        catch
        {
            return null;
        }
    }

    private static string EscapeCsvField(string value)
    {
        if (string.IsNullOrEmpty(value)) return "";
        if (!value.Contains(',') && !value.Contains('"') && !value.Contains('\n') && !value.Contains('\r'))
            return value;
        return "\"" + value.Replace("\"", "\"\"", StringComparison.Ordinal) + "\"";
    }

    private static async Task<(FetchStatus Status, string? Body, string? Detail)> SendGetAsync(
        string url, string cookieHeader, string origin, string referer, CancellationToken ct)
    {
        try
        {
            using var req = new HttpRequestMessage(HttpMethod.Get, url);
            req.Headers.Add("Cookie", cookieHeader);
            req.Headers.Add("Origin", origin);
            req.Headers.Add("Referer", referer);
            req.Headers.Add("Accept", "text/csv,text/plain;q=0.9,*/*;q=0.8");
            req.Headers.Add("User-Agent", "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36");

            using var resp = await Http.SendAsync(req, ct).ConfigureAwait(false);
            string body = await resp.Content.ReadAsStringAsync(ct).ConfigureAwait(false);
            string mediaType = resp.Content.Headers.ContentType?.MediaType ?? "";

            if (resp.StatusCode is HttpStatusCode.Unauthorized or HttpStatusCode.Forbidden ||
                LooksLikeHtmlOrChallenge(body, mediaType))
            {
                return (FetchStatus.AuthOrChallengeRequired, null, $"HTTP {(int)resp.StatusCode}");
            }
            if (!resp.IsSuccessStatusCode)
                return (FetchStatus.NetworkError, null, $"HTTP {(int)resp.StatusCode}");
            if (LooksLikeUsageCsv(body))
                return (FetchStatus.Success, body, null);
            return (body.TrimStart().StartsWith('{') ? FetchStatus.AuthOrChallengeRequired : FetchStatus.EmptyData, null, null);
        }
        catch (OperationCanceledException) { throw; }
        catch (Exception ex) { return (FetchStatus.NetworkError, null, ex.Message); }
    }

    private static async Task<(FetchStatus Status, string? Csv, string? Detail)> SendDailyQueryAsync(
        string origin, string basePath, string groupBy, DateTimeOffset now, string cookieHeader, string referer, CancellationToken ct)
    {
        try
        {
            string url = BuildDailyQueryUrl(origin, basePath);
            var payload = new
            {
                scope = "user",
                startTime = now.AddDays(-90).ToString("O", CultureInfo.InvariantCulture),
                endTime = now.ToString("O", CultureInfo.InvariantCulture),
                groupBy = new[] { groupBy },
                topN = 20,
            };
            using var req = new HttpRequestMessage(HttpMethod.Post, url);
            req.Headers.Add("Cookie", cookieHeader);
            req.Headers.Add("Origin", origin);
            req.Headers.Add("Referer", referer);
            req.Headers.Add("User-Agent", "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36");
            req.Content = new StringContent(JsonSerializer.Serialize(payload), Encoding.UTF8, "application/json");

            using var resp = await Http.SendAsync(req, ct).ConfigureAwait(false);
            string body = await resp.Content.ReadAsStringAsync(ct).ConfigureAwait(false);
            string mediaType = resp.Content.Headers.ContentType?.MediaType ?? "";

            if (resp.StatusCode is HttpStatusCode.Unauthorized or HttpStatusCode.Forbidden ||
                LooksLikeHtmlOrChallenge(body, mediaType))
            {
                return (FetchStatus.AuthOrChallengeRequired, null, $"HTTP {(int)resp.StatusCode}");
            }
            if (!resp.IsSuccessStatusCode)
                return (FetchStatus.NetworkError, null, $"HTTP {(int)resp.StatusCode}");

            string? csv = ConvertDailyUsageJsonToCsv(body, groupBy, out bool unlinked);
            if (unlinked)
                return (FetchStatus.AuthOrChallengeRequired, null, "identity_unlinked");
            return csv != null ? (FetchStatus.Success, csv, null) : (FetchStatus.EmptyData, null, null);
        }
        catch (OperationCanceledException) { throw; }
        catch (Exception ex) { return (FetchStatus.NetworkError, null, ex.Message); }
    }

    public static async Task<FetchResult> DownloadUsageWithSessionAsync(SavedSession session, CancellationToken ct)
    {
        if (string.IsNullOrWhiteSpace(session.Origin) || string.IsNullOrWhiteSpace(session.CookieHeader))
            return new FetchResult(FetchStatus.MissingToken);

        var now = DateTimeOffset.UtcNow;
        string referer = $"{session.Origin.TrimEnd('/')}{session.BasePath}/usage";
        bool sawAuthOrChallenge = false;
        bool sawEmpty = false;
        string? lastErr = null;

        void Note(FetchStatus st, string? detail)
        {
            if (st == FetchStatus.AuthOrChallengeRequired) sawAuthOrChallenge = true;
            else if (st == FetchStatus.EmptyData) sawEmpty = true;
            if (!string.IsNullOrWhiteSpace(detail)) lastErr = detail;
        }

        // 1. Unified v2 billing items CSV
        var (s1, b1, d1) = await SendGetAsync(BuildBillingItemsCsvUrl(session.Origin, session.BasePath, now), session.CookieHeader, session.Origin, referer, ct).ConfigureAwait(false);
        if (s1 == FetchStatus.Success && b1 != null) return new FetchResult(FetchStatus.Success, b1);
        Note(s1, d1);

        // 2. Legacy/fallback usage events CSV on active origin
        var (s2, b2, d2) = await SendGetAsync(BuildLegacyEventsCsvUrl(session.Origin, session.BasePath, now), session.CookieHeader, session.Origin, referer, ct).ConfigureAwait(false);
        if (s2 == FetchStatus.Success && b2 != null) return new FetchResult(FetchStatus.Success, b2);
        Note(s2, d2);

        // 3. Daily summary query (model breakdown first, then product breakdown)
        foreach (string gb in new[] { "model", "product" })
        {
            var (s3, c3, d3) = await SendDailyQueryAsync(session.Origin, session.BasePath, gb, now, session.CookieHeader, referer, ct).ConfigureAwait(false);
            if (s3 == FetchStatus.Success && c3 != null) return new FetchResult(FetchStatus.Success, c3);
            Note(s3, d3);
        }

        // 4. Separate cursor.com cookie fallback if session is primarily on grok.com
        if (!string.IsNullOrWhiteSpace(session.CursorCookieHeader) &&
            !string.Equals(session.Origin, "https://cursor.com", StringComparison.OrdinalIgnoreCase))
        {
            var (s4, b4, d4) = await SendGetAsync(BuildLegacyEventsCsvUrl("https://cursor.com", "", now), session.CursorCookieHeader, "https://cursor.com", "https://cursor.com/dashboard?tab=usage", ct).ConfigureAwait(false);
            if (s4 == FetchStatus.Success && b4 != null) return new FetchResult(FetchStatus.Success, b4);
            Note(s4, d4);
        }

        if (sawAuthOrChallenge)
            return new FetchResult(FetchStatus.AuthOrChallengeRequired, ErrorMessage: lastErr);
        if (sawEmpty)
            return new FetchResult(FetchStatus.EmptyData);
        return new FetchResult(FetchStatus.NetworkError, ErrorMessage: lastErr);
    }

    internal static bool LooksLikeHtmlOrChallenge(string body, string mediaType)
    {
        if (mediaType.Contains("html", StringComparison.OrdinalIgnoreCase)) return true;
        string trimmed = body.TrimStart();
        return trimmed.StartsWith("<!DOCTYPE", StringComparison.OrdinalIgnoreCase) ||
               trimmed.StartsWith("<html", StringComparison.OrdinalIgnoreCase) ||
               trimmed.StartsWith('<') ||
               trimmed.Contains("__cf_chl", StringComparison.OrdinalIgnoreCase);
    }

    internal static bool LooksLikeUsageCsv(string body)
    {
        if (string.IsNullOrWhiteSpace(body)) return false;
        string trimmed = body.TrimStart();
        if (trimmed.StartsWith('<') || trimmed.StartsWith('{') || trimmed.StartsWith('['))
            return false;
        int nl = body.IndexOf('\n');
        if (nl <= 0 || nl + 1 >= body.Length) return false;
        if (string.IsNullOrWhiteSpace(body[(nl + 1)..])) return false;

        string header = body[..nl].Trim().ToLowerInvariant();
        if (!header.Contains(',')) return false;
        bool hasTime = header.Contains("date") || header.Contains("time") ||
                       header.Contains("period_start") || header.Contains("timestamp");
        bool hasMetric = header.Contains("token") || header.Contains("cost") ||
                         header.Contains("usd") || header.Contains("amount") ||
                         header.Contains("spend") || header.Contains("model") ||
                         header.Contains("product") || header.Contains("usage");
        return hasTime && hasMetric;
    }

    private static bool IsSiteNonAuthUrl(string? url, bool requireDashboardPath, out Uri? parsed)
    {
        parsed = null;
        if (string.IsNullOrWhiteSpace(url) || !Uri.TryCreate(url, UriKind.Absolute, out var uri))
            return false;
        if (!string.Equals(uri.Scheme, Uri.UriSchemeHttps, StringComparison.OrdinalIgnoreCase))
            return false;

        string host = uri.Host.ToLowerInvariant();
        if (host is not ("grok.com" or "www.grok.com" or "cursor.com" or "www.cursor.com"))
            return false;

        string path = uri.AbsolutePath.ToLowerInvariant();
        if (requireDashboardPath && !path.StartsWith("/dashboard", StringComparison.Ordinal))
            return false;
        if (path.Contains("/api/auth", StringComparison.Ordinal) ||
            path.Contains("/sign-in", StringComparison.Ordinal) ||
            path.Contains("/login", StringComparison.Ordinal) ||
            path.Contains("/check-login", StringComparison.Ordinal) ||
            path.Contains("/set-cookie", StringComparison.Ordinal) ||
            path.Contains("/callback", StringComparison.Ordinal))
        {
            return false;
        }
        if (uri.Query.Contains("__cf_chl", StringComparison.OrdinalIgnoreCase))
            return false;

        parsed = uri;
        return true;
    }

    private static async Task<string> BuildCookieHeaderAsync(CoreWebView2CookieManager mgr, params string[] origins)
    {
        var map = new Dictionary<string, string>(StringComparer.Ordinal);
        foreach (string origin in origins)
        {
            try
            {
                var cookies = await mgr.GetCookiesAsync(origin);
                foreach (var c in cookies)
                {
                    if (!string.IsNullOrWhiteSpace(c.Name) && !string.IsNullOrWhiteSpace(c.Value))
                        map[c.Name] = c.Value;
                }
            }
            catch { }
        }
        return string.Join("; ", map.Select(kv => $"{kv.Key}={kv.Value}"));
    }

    private static async Task<SavedSession?> CaptureSessionFromWebViewAsync(CoreWebView2 core, Uri currentUri)
    {
        string origin = $"https://{currentUri.Host}";
        bool isGrok = currentUri.Host.EndsWith("grok.com", StringComparison.OrdinalIgnoreCase);
        string basePath = isGrok ? "/dashboard" : "";

        string primaryCookies = isGrok
            ? await BuildCookieHeaderAsync(core.CookieManager, "https://grok.com", "https://www.grok.com")
            : await BuildCookieHeaderAsync(core.CookieManager, "https://cursor.com", "https://www.cursor.com");
        string cursorCookies = await BuildCookieHeaderAsync(core.CookieManager, "https://cursor.com", "https://www.cursor.com");

        if (string.IsNullOrWhiteSpace(primaryCookies))
            return null;

        return new SavedSession(
            Origin: origin,
            BasePath: basePath,
            CookieHeader: primaryCookies,
            CursorCookieHeader: string.IsNullOrWhiteSpace(cursorCookies) ? null : cursorCookies);
    }

    // ---- WebView2 Login, Async Message Fetch & Download Interception ----

    internal sealed record InteractiveLoginResult(bool Cancelled, bool PickLocalFileInstead, SavedSession? Session, string? DirectCsvText);

    public static async Task<InteractiveLoginResult> ShowCursorLoginDialogAsync(
        XamlRoot xamlRoot, bool refreshChallenge, SavedSession? existingSession = null)
    {
        SavedSession? capturedSession = null;
        string? directCsv = null;
        bool pickLocal = false;
        bool completing = false;
        bool emptyCheckedOnCurrentNav = false;
        int autoDashboardNavCount = 0;
        var lastAutoDashboardNavUtc = DateTime.MinValue;
        var lastAttemptUtc = DateTime.MinValue;
        TaskCompletionSource<string?>? pendingFetchTcs = null;
        string? pendingReqId = null;
        ContentDialog? dialog = null;

        var hintText = new TextBlock
        {
            Text = Loc.T(refreshChallenge
                ? "Cursor / Grok session expired or requires verification. Sign in or complete verification below; Atrium will automatically capture the token and import usage."
                : "Sign in to Cursor / Grok below. Once signed in, Atrium will encrypt and save your session with Windows DPAPI for automatic CSV imports."),
            Style = (Style)Application.Current.Resources["FootnoteStyle"],
            TextWrapping = TextWrapping.Wrap,
        };

        var webView = new WebView2
        {
            Width = 820,
            Height = 540,
            HorizontalAlignment = HorizontalAlignment.Stretch,
            VerticalAlignment = VerticalAlignment.Stretch,
        };

        var container = new StackPanel { Spacing = 10 };
        container.Children.Add(hintText);
        container.Children.Add(webView);

        dialog = new ContentDialog
        {
            Style = (Style)Application.Current.Resources["AtriumDialogStyle"],
            XamlRoot = xamlRoot,
            Title = Loc.T("Sign in to Cursor / Grok"),
            Content = container,
            PrimaryButtonText = Loc.T("Fetch now"),
            SecondaryButtonText = Loc.T("Choose local CSV..."),
            CloseButtonText = Loc.T("Cancel"),
            DefaultButton = ContentDialogButton.Close,
        };
        dialog.Resources["ContentDialogMaxWidth"] = 920.0;

        var timer = dialog.DispatcherQueue.CreateTimer();
        timer.Interval = TimeSpan.FromMilliseconds(900);

        async Task CompleteWithDataAsync(CoreWebView2 core, Uri uri, string csvText)
        {
            capturedSession = await CaptureSessionFromWebViewAsync(core, uri);
            if (capturedSession != null)
                SaveSession(capturedSession);
            directCsv = csvText;
            timer.Stop();
            dialog.Hide();
        }

        async Task TryInspectWebViewAsync(bool forceFetch = false)
        {
            if (completing || webView.CoreWebView2 == null) return;
            if (!forceFetch && emptyCheckedOnCurrentNav) return;

            string src = webView.CoreWebView2.Source ?? "";
            if (src.Contains("__cf_chl", StringComparison.OrdinalIgnoreCase))
            {
                hintText.Text = Loc.T("Waiting for Cloudflare verification to complete...");
                return;
            }

            if (!IsSiteNonAuthUrl(src, requireDashboardPath: false, out var siteUri) || siteUri == null)
                return;
            if (!forceFetch && (DateTime.UtcNow - lastAttemptUtc).TotalMilliseconds < 2500)
                return;

            completing = true;
            lastAttemptUtc = DateTime.UtcNow;
            try
            {
                string titleRaw = await webView.CoreWebView2.ExecuteScriptAsync(
                    "JSON.stringify({title: document.title || '', cf: !!(document.querySelector('#challenge-running,#cf-spinner-please-wait'))})");
                string? titlePayload = JsonSerializer.Deserialize<string>(titleRaw);
                if (!string.IsNullOrWhiteSpace(titlePayload))
                {
                    using var tdoc = JsonDocument.Parse(titlePayload);
                    string title = tdoc.RootElement.TryGetProperty("title", out var tEl) ? (tEl.GetString() ?? "") : "";
                    bool cf = tdoc.RootElement.TryGetProperty("cf", out var cfEl) && cfEl.GetBoolean();
                    if (cf || title.Contains("Just a moment", StringComparison.OrdinalIgnoreCase) ||
                        title.Contains("请稍候", StringComparison.Ordinal) ||
                        title.Contains("Checking your browser", StringComparison.OrdinalIgnoreCase))
                    {
                        hintText.Text = Loc.T("Waiting for Cloudflare verification to complete...");
                        return;
                    }
                }

                // After Cloudflare Turnstile passes on grok.com, Cloudflare often drops /dashboard/usage and
                // returns to grok.com/. Redirect cleanly back to /dashboard/usage so usage APIs are in scope.
                bool onDashboardPath = siteUri.AbsolutePath.StartsWith("/dashboard", StringComparison.OrdinalIgnoreCase);
                if (!onDashboardPath)
                {
                    if (!forceFetch &&
                        siteUri.Host.EndsWith("grok.com", StringComparison.OrdinalIgnoreCase) &&
                        autoDashboardNavCount < 2 &&
                        (DateTime.UtcNow - lastAutoDashboardNavUtc).TotalMilliseconds >= 3000)
                    {
                        autoDashboardNavCount++;
                        lastAutoDashboardNavUtc = DateTime.UtcNow;
                        capturedSession = await CaptureSessionFromWebViewAsync(webView.CoreWebView2, siteUri);
                        if (capturedSession != null) SaveSession(capturedSession);
                        hintText.Text = Loc.T("Verification passed — opening Grok usage dashboard...");
                        webView.CoreWebView2.Navigate("https://grok.com/dashboard/usage");
                        return;
                    }
                    if (!forceFetch)
                        return;
                }

                var uri = siteUri;
                hintText.Text = Loc.T("Signed in — automatically fetching usage data...");

                string reqId = Guid.NewGuid().ToString("N");
                var tcs = new TaskCompletionSource<string?>(TaskCreationOptions.RunContinuationsAsynchronously);
                pendingReqId = reqId;
                pendingFetchTcs = tcs;

                var now = DateTimeOffset.UtcNow;
                string startIso = now.AddDays(-90).ToString("O", CultureInfo.InvariantCulture);
                string endIso = now.ToString("O", CultureInfo.InvariantCulture);
                long startMs = now.AddDays(-90).ToUnixTimeMilliseconds();
                long endMs = now.ToUnixTimeMilliseconds();

                string script = $$"""
                    (() => {
                      const reqId = {{JsonSerializer.Serialize(reqId)}};
                      const startIso = {{JsonSerializer.Serialize(startIso)}};
                      const endIso = {{JsonSerializer.Serialize(endIso)}};
                      const startMs = {{startMs}};
                      const endMs = {{endMs}};
                      const bp = location.hostname.endsWith('grok.com') ? '/dashboard' : '';
                      const isHtmlOrJson = (t) => {
                        const s = (t || '').trimStart();
                        return !s || s.startsWith('<') || s.startsWith('{') || s.startsWith('[');
                      };
                      const looksCsv = (t) => {
                        if (isHtmlOrJson(t)) return false;
                        const nl = t.indexOf('\n');
                        if (nl <= 0 || t.slice(nl + 1).trim().length === 0) return false;
                        const h = t.slice(0, nl).toLowerCase();
                        return h.includes(',') && (h.includes('date') || h.includes('time') || h.includes('period_start') || h.includes('timestamp'));
                      };
                      (async () => {
                        let authBlocked = false;
                        let empty200 = false;
                        let detail = '';
                        const post = (obj) => window.chrome.webview.postMessage(JSON.stringify({ type: 'atrium_usage_fetch', reqId, ...obj }));
                        try {
                          const urls = [
                            `${bp}/api/dashboard/v2/export-billing-items-csv?scope=user&startTime=${encodeURIComponent(startIso)}&endTime=${encodeURIComponent(endIso)}`,
                            `${bp}/api/dashboard/export-usage-events-csv?startDate=${startMs}&endDate=${endMs}&strategy=tokens`
                          ];
                          for (const u of urls) {
                            try {
                              const r = await fetch(u, { credentials: 'include' });
                              const t = await r.text();
                              if (r.status === 401 || r.status === 403 || (t || '').trimStart().startsWith('<')) authBlocked = true;
                              else if (r.ok && looksCsv(t)) { post({ ok: true, kind: 'csv', csv: t }); return; }
                              else if (r.ok && !isHtmlOrJson(t)) empty200 = true;
                              else detail = `${u}: HTTP ${r.status}`;
                            } catch (e) { detail = String(e); }
                          }
                          for (const gb of ['model', 'product']) {
                            try {
                              const r = await fetch(`${bp}/api/dashboard/v2/query-daily-usage`, {
                                method: 'POST',
                                credentials: 'include',
                                headers: { 'Content-Type': 'application/json' },
                                body: JSON.stringify({ scope: 'user', startTime: startIso, endTime: endIso, groupBy: [gb], topN: 20 })
                              });
                              const t = await r.text();
                              if (r.status === 401 || r.status === 403 || (t || '').trimStart().startsWith('<')) authBlocked = true;
                              else if (r.ok) {
                                try {
                                  const j = JSON.parse(t);
                                  if (j && j.availability === 'identity_unlinked') authBlocked = true;
                                  else if (j && Array.isArray(j.series)) {
                                    if (j.series.some(s => Array.isArray(s.points) && s.points.some(p => Number(p.tokens || 0) > 0 || Number(p.contractedCost || 0) > 0))) {
                                      post({ ok: true, kind: 'daily_json', groupBy: gb, json: t });
                                      return;
                                    }
                                    empty200 = true;
                                  }
                                } catch {}
                              } else detail = `query-daily-usage(${gb}): HTTP ${r.status}`;
                            } catch (e) { detail = String(e); }
                          }
                        } catch (e) { detail = String(e); }
                        post({ ok: false, authBlocked, empty200, detail });
                      })();
                    })();
                    """;

                await webView.CoreWebView2.ExecuteScriptAsync(script);
                var finished = await Task.WhenAny(tcs.Task, Task.Delay(20000));
                if (finished != tcs.Task)
                    return;

                string? msgJson = await tcs.Task;
                if (string.IsNullOrWhiteSpace(msgJson))
                    return;

                using var msgDoc = JsonDocument.Parse(msgJson);
                var root = msgDoc.RootElement;
                bool ok = root.TryGetProperty("ok", out var okEl) && okEl.GetBoolean();
                if (ok)
                {
                    string kind = root.TryGetProperty("kind", out var kEl) ? (kEl.GetString() ?? "") : "";
                    string? resolvedCsv = null;
                    if (kind == "csv")
                    {
                        string rawCsv = root.TryGetProperty("csv", out var cEl) ? (cEl.GetString() ?? "") : "";
                        if (LooksLikeUsageCsv(rawCsv))
                            resolvedCsv = rawCsv;
                    }
                    else if (kind == "daily_json")
                    {
                        string rawJson = root.TryGetProperty("json", out var jEl) ? (jEl.GetString() ?? "") : "";
                        string gb = root.TryGetProperty("groupBy", out var gbEl) ? (gbEl.GetString() ?? "product") : "product";
                        resolvedCsv = ConvertDailyUsageJsonToCsv(rawJson, gb, out _);
                    }

                    if (resolvedCsv != null)
                    {
                        await CompleteWithDataAsync(webView.CoreWebView2, uri, resolvedCsv);
                        return;
                    }
                }

                bool empty200 = root.TryGetProperty("empty200", out var eEl) && eEl.GetBoolean();
                bool authBlocked = root.TryGetProperty("authBlocked", out var aEl) && aEl.GetBoolean();
                string detail = root.TryGetProperty("detail", out var dEl) ? (dEl.GetString() ?? "") : "";
                if (empty200 && !authBlocked)
                {
                    emptyCheckedOnCurrentNav = true;
                    capturedSession = await CaptureSessionFromWebViewAsync(webView.CoreWebView2, uri);
                    if (capturedSession != null)
                        SaveSession(capturedSession);
                    hintText.Text = Loc.T("Signed in; no usage data found via API yet. You can manually click Export CSV below and Atrium will capture it automatically, or pick a local CSV.");
                }
                else if (forceFetch || authBlocked || !string.IsNullOrWhiteSpace(detail))
                {
                    hintText.Text = authBlocked
                        ? Loc.T("Please finish signing in or complete the verification on the page below, then click Fetch now.")
                        : Loc.F("Usage fetch retry needed ({0}). You can also click Export CSV on the page or Fetch now.", string.IsNullOrWhiteSpace(detail) ? "empty" : detail);
                }
            }
            catch { }
            finally
            {
                pendingFetchTcs = null;
                pendingReqId = null;
                if (string.IsNullOrEmpty(directCsv))
                    completing = false;
            }
        }

        dialog.PrimaryButtonClick += async (_, args) =>
        {
            args.Cancel = true;
            emptyCheckedOnCurrentNav = false;
            lastAttemptUtc = DateTime.MinValue;
            await TryInspectWebViewAsync(forceFetch: true);
        };

        timer.Tick += async (_, _) => await TryInspectWebViewAsync();

        dialog.Loaded += async (_, _) =>
        {
            try
            {
                Directory.CreateDirectory(WebViewUserDataDir);
                var env = await CoreWebView2Environment.CreateWithOptionsAsync(null, WebViewUserDataDir, null);
                await webView.EnsureCoreWebView2Async(env);

                webView.CoreWebView2.WebMessageReceived += (_, args) =>
                {
                    try
                    {
                        string? raw = args.TryGetWebMessageAsString();
                        if (string.IsNullOrWhiteSpace(raw)) return;
                        using var doc = JsonDocument.Parse(raw);
                        if (!doc.RootElement.TryGetProperty("type", out var tEl) || tEl.GetString() != "atrium_usage_fetch")
                            return;
                        string? reqId = doc.RootElement.TryGetProperty("reqId", out var rEl) ? rEl.GetString() : null;
                        if (pendingReqId != null && string.Equals(reqId, pendingReqId, StringComparison.Ordinal))
                            pendingFetchTcs?.TrySetResult(raw);
                    }
                    catch { }
                };

                webView.CoreWebView2.DownloadStarting += (_, args) =>
                {
                    string origName = Path.GetFileName(args.ResultFilePath ?? "");
                    if (!origName.EndsWith(".csv", StringComparison.OrdinalIgnoreCase) &&
                        !(args.DownloadOperation?.MimeType?.Contains("csv", StringComparison.OrdinalIgnoreCase) ?? false))
                    {
                        return;
                    }
                    string targetPath = WebViewDownloadCachePath;
                    Directory.CreateDirectory(Path.GetDirectoryName(targetPath)!);
                    args.ResultFilePath = targetPath;
                    args.Handled = true;
                    var op = args.DownloadOperation;
                    if (op == null) return;
                    op.StateChanged += (_, _) =>
                    {
                        if (op.State != CoreWebView2DownloadState.Completed) return;
                        dialog.DispatcherQueue.TryEnqueue(async () =>
                        {
                            try
                            {
                                string csv = await File.ReadAllTextAsync(targetPath, Encoding.UTF8);
                                if (!LooksLikeUsageCsv(csv) || webView.CoreWebView2 == null) return;
                                string curUrl = webView.CoreWebView2.Source ?? "https://grok.com/dashboard/usage";
                                if (!Uri.TryCreate(curUrl, UriKind.Absolute, out var curUri))
                                    curUri = new Uri("https://grok.com/dashboard/usage");
                                await CompleteWithDataAsync(webView.CoreWebView2, curUri, csv);
                            }
                            catch { }
                        });
                    };
                };

                webView.CoreWebView2.NavigationCompleted += async (_, _) =>
                {
                    emptyCheckedOnCurrentNav = false;
                    await TryInspectWebViewAsync();
                };

                string initialUrl = existingSession?.Origin.Contains("grok.com", StringComparison.OrdinalIgnoreCase) == true
                    ? "https://grok.com/dashboard/usage"
                    : "https://cursor.com/dashboard?tab=usage";
                webView.CoreWebView2.Navigate(initialUrl);
                timer.Start();
            }
            catch (Exception ex)
            {
                hintText.Text = Loc.F("Could not initialize embedded browser: {0}", ex.Message);
            }
        };

        dialog.Closed += (_, _) =>
        {
            timer.Stop();
            pendingFetchTcs?.TrySetCanceled();
            try { webView.Close(); } catch { }
        };

        var result = await dialog.ShowAsync();
        if (result == ContentDialogResult.Secondary)
            pickLocal = true;

        return new InteractiveLoginResult(
            Cancelled: string.IsNullOrEmpty(directCsv) && capturedSession == null && !pickLocal,
            PickLocalFileInstead: pickLocal,
            Session: capturedSession,
            DirectCsvText: directCsv);
    }
}
