#pragma once

#include <set>
#include <string>

namespace atrium {

/// On-demand active Antigravity quota query (prefers local language_server.exe daemon, falls back cleanly).
std::wstring QueryAntigravityQuotaSafe();

/// Low-frequency 7-day OAuth keepalive pass over unified DPAPI-protected Antigravity profiles (zero quota API calls).
int RunAntigravityKeepalivePass(void* stopEventHandle, std::set<std::string>& backoffIds);

/// Queries OpenAI Codex / ChatGPT subscription rolling 5h & weekly usage via local ~/.codex/auth.json.
std::wstring QueryCodexQuota();

/// Queries GitHub Copilot quota snapshots via local ~/.cc-switch/copilot_auth.json.
std::wstring QueryCopilotQuota();

/// Queries third-party API provider balance via built-in templates (deepseek, newapi, custom).
std::wstring QueryProviderBalance(const std::wstring& templateName, const std::wstring& settingsConfigJson,
                                  const std::wstring& customUrl, const std::wstring& customJsonPath,
                                  const std::wstring& currency, double divisor);

} // namespace atrium
