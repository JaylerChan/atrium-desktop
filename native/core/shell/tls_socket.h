// Native Winsock2 + Windows Schannel TLS 1.2/1.3 client socket with optional HTTP CONNECT / SOCKS5 proxy.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace atrium {

class TlsSocket {
public:
    TlsSocket();
    ~TlsSocket();
    TlsSocket(const TlsSocket&) = delete;
    TlsSocket& operator=(const TlsSocket&) = delete;

    // proxyUrl: "" for direct, "http://[user:pass@]host:port", or "socks5://[user:pass@]host:port"
    // allowAnyCert skips server certificate validation, for peers that pin a self-signed certificate
    // themselves (QuickDrop / LocalSend) instead of trusting a CA.
    bool Connect(const std::string& host, int port, const std::wstring& proxyUrl, uint32_t timeoutMs, std::wstring& errorOut,
                 bool allowAnyCert = false, bool useTls = true);
    void SetIoTimeout(uint32_t timeoutMs);
    void Close();
    bool Connected() const;

    bool SendAll(std::string_view data, std::wstring& errorOut);
    bool ReadLine(std::string& lineOut, uint32_t timeoutMs, std::wstring& errorOut);
    bool ReadExact(size_t bytes, std::string& out, uint32_t timeoutMs, std::wstring& errorOut);
    bool ReadToEnd(std::string& out, size_t maxBytes, uint32_t timeoutMs, std::wstring& errorOut);

private:
    bool TunnelHttp(const std::string& targetHost, int targetPort, const std::string& user, const std::string& pass, uint32_t timeoutMs,
                    std::wstring& errorOut);
    bool TunnelSocks5(const std::string& targetHost, int targetPort, const std::string& user, const std::string& pass, uint32_t timeoutMs,
                      std::wstring& errorOut);
    bool DoTlsHandshake(const std::string& targetHost, uint32_t timeoutMs, std::wstring& errorOut);
    bool PumpDecrypt(uint32_t timeoutMs, std::wstring& errorOut);
    bool RawSendAll(const char* data, size_t len, uint32_t timeoutMs, std::wstring& errorOut);
    int RawRecvSome(char* buf, int maxLen, uint32_t timeoutMs);

    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace atrium
