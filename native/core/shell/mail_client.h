// Direct IMAPS (993) + SMTPS (465) mail client (QQ / 163 / Gmail / Custom)
// with Windows DPAPI secret storage, RFC 2047 decoding, and HTTP/SOCKS5 proxy support.
#pragma once

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace atrium {

struct MailAccountInput {
    std::wstring id;       // empty on create
    std::wstring provider; // "qq" | "163" | "gmail" | "custom"
    std::wstring email;
    std::wstring password; // optional on update (if empty, keep existing secret)
    std::wstring imapHost;
    int imapPort = 993;
    std::wstring smtpHost;
    int smtpPort = 465;
    bool useProxy = false;
};

struct MailMessage {
    std::wstring accountId;
    std::wstring accountEmail;
    std::wstring provider;
    uint32_t uid = 0;
    std::wstring fromName;
    std::wstring fromAddr;
    std::wstring subject;
    std::wstring dateText;
    bool unread = true;
};

class MailManager {
public:
    MailManager();
    ~MailManager();
    MailManager(const MailManager&) = delete;
    MailManager& operator=(const MailManager&) = delete;

    std::function<void()> onUpdated;
    std::function<void(const MailMessage&)> onNewMail;

    void Apply(bool enabled, const std::wstring& proxyUrl);
    void Shutdown();
    void SyncNow();

    std::wstring AccountsJson() const;
    std::vector<MailMessage> RecentMessages() const;
    int UnreadCount() const;
    std::wstring LastError() const;

    bool TestConnection(const MailAccountInput& input, std::wstring& infoOut, std::wstring& errorOut) const;
    bool SaveAccount(const MailAccountInput& input, std::wstring& errorOut);
    bool DeleteAccount(const std::wstring& id);
    bool MarkRead(const std::wstring& accountId, uint32_t uid, std::wstring& errorOut);
    void MarkReadAsync(const std::wstring& accountId, uint32_t uid);
    bool SendMail(const std::wstring& accountId, const std::wstring& to, const std::wstring& subject, const std::wstring& body,
                  std::wstring& errorOut);

private:
    struct AccountRecord {
        std::wstring id;
        std::wstring provider;
        std::wstring email;
        std::wstring secretEnc; // DPAPI base64 encrypted password/auth code
        std::wstring imapHost;
        int imapPort = 993;
        std::wstring smtpHost;
        int smtpPort = 465;
        bool useProxy = false;
        std::wstring lastSyncStatus;
        std::set<uint32_t> seenUids;
        bool seeded = false;
    };

    void LoadAccountsLocked();
    bool SaveAccountsLocked() const;
    int UnreadCountLocked() const;
    void RunWorker();
    void PollAllAccounts();

    std::atomic_bool shuttingDown_{false};
    std::atomic_bool enabled_{false};

    mutable std::mutex mutex_;
    std::vector<AccountRecord> accounts_;
    std::vector<MailMessage> messages_;
    std::vector<std::pair<std::wstring, uint32_t>> pendingMarkRead_;
    std::wstring proxyUrl_;
    std::wstring lastError_;

    std::mutex workerMutex_;
    HANDLE wakeEvent_ = nullptr;
    std::thread worker_;
};

} // namespace atrium
