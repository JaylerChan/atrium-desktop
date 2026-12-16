// A minimal HTTPS/1.1 server for QuickDrop (LocalSend v2): Windows Schannel in the server role,
// a persisted self-signed certificate, and a single request per connection. Kept deliberately
// small: the protocol we speak is a handful of JSON routes, so no keep-alive, no chunking, no TLS 1.3.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace atrium {

struct QuickDropRequest {
    std::string method;
    std::string path;  // without the query string
    std::string query; // after '?', or empty
    std::string remote; // dotted IPv4 of the peer that called us
    uint64_t contentLength = 0;
    // Reads the body straight off the TLS stream: > 0 bytes copied, 0 at the end, -1 on error.
    // Uploads are gigabytes, so the body is never buffered whole.
    std::function<int(char*, size_t)> read;
};

struct QuickDropReply {
    int status = 200;
    std::string contentType = "application/json";
    std::string body;
};

using QuickDropHandler = std::function<QuickDropReply(const QuickDropRequest&)>;

class QuickDropHttpServer {
public:
    ~QuickDropHttpServer();
    QuickDropHttpServer(const QuickDropHttpServer&) = delete;
    QuickDropHttpServer& operator=(const QuickDropHttpServer&) = delete;

    // Creates (or reuses) the self-signed certificate and its key. nullptr plus error on failure.
    static std::shared_ptr<QuickDropHttpServer> Create(std::wstring& error);

    bool Start(unsigned short port, QuickDropHandler handler, std::wstring& error);
    void Stop();
    bool Running() const;
    unsigned short Port() const;
    // SHA-256 of the DER certificate as uppercase hex (what LocalSend calls the fingerprint).
    std::string Fingerprint() const;

    struct Impl;

private:
    explicit QuickDropHttpServer(std::shared_ptr<Impl> impl);
    std::shared_ptr<Impl> impl_;
};

} // namespace atrium
