// QuickDrop: AirDrop-ish file transfer over the LocalSend v2 protocol (multicast discovery on
// 224.0.0.167 plus an HTTPS endpoint on 53317), so phones running LocalSend can see this PC and
// push files to it. Received files land in Downloads\QuickDrop and are added to the island shelf.
#pragma once

#include "settings.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace atrium {

struct QuickDropApproval {
    uint64_t id = 0;
    std::wstring alias;
    std::wstring firstFile;
    size_t fileCount = 0;
    uint64_t totalBytes = 0;
};

class QuickDropService {
public:
    QuickDropService();
    ~QuickDropService();
    QuickDropService(const QuickDropService&) = delete;
    QuickDropService& operator=(const QuickDropService&) = delete;

    // Called on a transfer thread once every file of a session has arrived.
    std::function<void(const std::vector<std::wstring>&)> onFilesReceived;
    // Called on a transfer thread when an outgoing transfer ends; an empty error means success.
    std::function<void(const std::wstring& alias, size_t files, const std::wstring& error)> onTransferFinished;
    // Called when the pending incoming-transfer approval list changes (thread-safe notify).
    std::function<void()> onApprovalsChanged;

    // Starts or stops the listener and the discovery loop to match the settings.
    void Apply(const Settings& settings);
    void Shutdown();

    std::vector<QuickDropApproval> PendingApprovals() const;
    void ResolveApproval(uint64_t id, bool allow);

    // What the settings pipe hands to the UI.
    std::wstring StatusJson() const;
    std::wstring PeersJson() const;

    // Testing hooks: announce right away, or ask one address for its device info.
    std::wstring AnnounceJson();
    std::wstring ProbeJson(const std::wstring& host);

    // Sender: target is a known fingerprint, a known address, or "address[:port]"; paths are files.
    std::wstring SendJson(const std::wstring& target, const std::vector<std::wstring>& paths);
    // Progress of the outgoing transfers, newest first.
    std::wstring TransfersJson() const;
    std::wstring CancelSendJson(const std::wstring& id);

    // A nearby device for in-app pickers (the island's send menu).
    struct PeerView {
        std::wstring alias;
        std::wstring fingerprint;
        std::wstring detail;
    };
    std::vector<PeerView> PeerList() const;
    // Fire-and-forget send; the usual onTransferFinished callback reports the outcome.
    void SendTo(const std::wstring& fingerprint, const std::vector<std::wstring>& paths);

    struct Impl;

private:
    std::shared_ptr<Impl> impl_;
};

} // namespace atrium
