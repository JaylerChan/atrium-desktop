#define SECURITY_WIN32

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <security.h>
#include <schannel.h>
#include <wincrypt.h>

#include "shell/tls_socket.h"

#include <algorithm>
#include <cstring>
#include <mutex>
#include <vector>

namespace atrium {

namespace {

std::once_flag g_wsaOnce;
void EnsureWsa()
{
    std::call_once(g_wsaOnce, [] {
        WSADATA wsa{};
        WSAStartup(MAKEWORD(2, 2), &wsa);
    });
}

std::string WideToUtf8(const std::wstring& w)
{
    if (w.empty())
        return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0)
        return {};
    std::string out(size_t(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::wstring Utf8ToWide(const std::string& s)
{
    if (s.empty())
        return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    if (n <= 0)
        return {};
    std::wstring out(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), out.data(), n);
    return out;
}

std::string Base64Encode(std::string_view raw)
{
    if (raw.empty())
        return {};
    DWORD len = 0;
    CryptBinaryToStringA(reinterpret_cast<const BYTE*>(raw.data()), DWORD(raw.size()), CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, nullptr, &len);
    if (len == 0)
        return {};
    std::string out(len, '\0');
    if (!CryptBinaryToStringA(reinterpret_cast<const BYTE*>(raw.data()), DWORD(raw.size()), CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, out.data(), &len))
        return {};
    out.resize(len);
    return out;
}

struct ParsedProxy {
    enum class Kind { Direct, Http, Socks5 };
    Kind kind = Kind::Direct;
    std::string host;
    int port = 0;
    std::string user;
    std::string pass;
};

bool ParseProxyUrl(const std::wstring& proxyW, ParsedProxy& out, std::wstring& errorOut)
{
    out = {};
    std::string s = WideToUtf8(proxyW);
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t'))
        s.erase(s.begin());
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '/'))
        s.pop_back();
    if (s.empty())
        return true;

    std::string lower = s;
    for (char& c : lower)
        c = char(tolower(static_cast<unsigned char>(c)));

    size_t pos = 0;
    if (lower.starts_with("http://")) {
        out.kind = ParsedProxy::Kind::Http;
        pos = 7;
    } else if (lower.starts_with("socks5h://")) {
        out.kind = ParsedProxy::Kind::Socks5;
        pos = 10;
    } else if (lower.starts_with("socks5://")) {
        out.kind = ParsedProxy::Kind::Socks5;
        pos = 9;
    } else if (lower.find("://") == std::string::npos) {
        out.kind = ParsedProxy::Kind::Http;
    } else {
        errorOut = L"Unsupported proxy scheme (use http:// or socks5://)";
        return false;
    }

    std::string authHost = s.substr(pos);
    if (const size_t slash = authHost.find('/'); slash != std::string::npos)
        authHost.resize(slash);
    if (const size_t at = authHost.rfind('@'); at != std::string::npos) {
        const std::string creds = authHost.substr(0, at);
        authHost.erase(0, at + 1);
        const size_t colon = creds.find(':');
        if (colon == std::string::npos) {
            out.user = creds;
        } else {
            out.user = creds.substr(0, colon);
            out.pass = creds.substr(colon + 1);
        }
    }

    const size_t colon = authHost.rfind(':');
    if (colon == std::string::npos || colon == 0) {
        errorOut = L"Invalid proxy host:port";
        return false;
    }
    out.host = authHost.substr(0, colon);
    out.port = atoi(authHost.substr(colon + 1).c_str());
    if (out.host.empty() || out.port <= 0 || out.port > 65535) {
        errorOut = L"Invalid proxy port";
        return false;
    }
    return true;
}

SOCKET ConnectTcp(const std::string& host, int port, uint32_t timeoutMs, std::wstring& errorOut)
{
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;

    const std::string portStr = std::to_string(port);
    addrinfo* res = nullptr;
    const int gai = getaddrinfo(host.c_str(), portStr.c_str(), &hints, &res);
    if (gai != 0 || !res) {
        errorOut = L"DNS lookup failed for " + Utf8ToWide(host);
        return INVALID_SOCKET;
    }

    SOCKET s = INVALID_SOCKET;
    for (addrinfo* p = res; p; p = p->ai_next) {
        SOCKET cand = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (cand == INVALID_SOCKET)
            continue;
        u_long nb = 1;
        ioctlsocket(cand, FIONBIO, &nb);
        const int rc = connect(cand, p->ai_addr, int(p->ai_addrlen));
        if (rc == 0) {
            nb = 0;
            ioctlsocket(cand, FIONBIO, &nb);
            s = cand;
            break;
        }
        if (WSAGetLastError() == WSAEWOULDBLOCK) {
            fd_set wfds, efds;
            FD_ZERO(&wfds);
            FD_ZERO(&efds);
            FD_SET(cand, &wfds);
            FD_SET(cand, &efds);
            timeval tv{long(timeoutMs / 1000), long((timeoutMs % 1000) * 1000)};
            if (select(0, nullptr, &wfds, &efds, &tv) > 0 && FD_ISSET(cand, &wfds)) {
                int soErr = 0;
                int optLen = sizeof(soErr);
                if (getsockopt(cand, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&soErr), &optLen) == 0 && soErr == 0) {
                    nb = 0;
                    ioctlsocket(cand, FIONBIO, &nb);
                    s = cand;
                    break;
                }
            }
        }
        closesocket(cand);
    }
    freeaddrinfo(res);

    if (s == INVALID_SOCKET) {
        errorOut = L"TCP connect failed: " + Utf8ToWide(host) + L":" + std::to_wstring(port);
        return INVALID_SOCKET;
    }
    const DWORD to = timeoutMs;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&to), sizeof(to));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&to), sizeof(to));
    return s;
}

} // namespace

struct TlsSocket::Impl {
    SOCKET sock = INVALID_SOCKET;
    CredHandle cred{};
    CtxtHandle ctxt{};
    bool hasCred = false;
    bool hasCtxt = false;
    bool tlsReady = false;
    bool plainMode = false;
    bool allowAnyCert = false;
    uint32_t ioTimeoutMs = 15000;
    SecPkgContext_StreamSizes sizes{};
    std::string encBuf;
    std::string decBuf;
};

static bool IsIpLiteralHost(const std::string& host)
{
    IN_ADDR a4{};
    IN6_ADDR a6{};
    return inet_pton(AF_INET, host.c_str(), &a4) == 1 || inet_pton(AF_INET6, host.c_str(), &a6) == 1;
}

TlsSocket::TlsSocket() : impl_(std::make_unique<Impl>()) {}
TlsSocket::~TlsSocket() { Close(); }

bool TlsSocket::Connected() const { return impl_ && impl_->sock != INVALID_SOCKET && impl_->tlsReady; }

void TlsSocket::SetIoTimeout(uint32_t timeoutMs)
{
    if (!impl_)
        return;
    impl_->ioTimeoutMs = timeoutMs;
    if (impl_->sock != INVALID_SOCKET) {
        const DWORD to = timeoutMs;
        setsockopt(impl_->sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&to), sizeof(to));
        setsockopt(impl_->sock, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&to), sizeof(to));
    }
}

void TlsSocket::Close()
{
    if (!impl_)
        return;
    if (impl_->hasCtxt) {
        DeleteSecurityContext(&impl_->ctxt);
        impl_->hasCtxt = false;
    }
    if (impl_->hasCred) {
        FreeCredentialsHandle(&impl_->cred);
        impl_->hasCred = false;
    }
    if (impl_->sock != INVALID_SOCKET) {
        closesocket(impl_->sock);
        impl_->sock = INVALID_SOCKET;
    }
    impl_->tlsReady = false;
    impl_->plainMode = false;
    impl_->encBuf.clear();
    impl_->decBuf.clear();
}

bool TlsSocket::RawSendAll(const char* data, size_t len, uint32_t timeoutMs, std::wstring& errorOut)
{
    (void)timeoutMs;
    size_t sent = 0;
    while (sent < len) {
        const int n = send(impl_->sock, data + sent, int(len - sent), 0);
        if (n <= 0) {
            errorOut = L"Socket send failed";
            return false;
        }
        sent += size_t(n);
    }
    return true;
}

int TlsSocket::RawRecvSome(char* buf, int maxLen, uint32_t timeoutMs)
{
    const DWORD to = timeoutMs;
    setsockopt(impl_->sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&to), sizeof(to));
    return recv(impl_->sock, buf, maxLen, 0);
}

bool TlsSocket::TunnelHttp(const std::string& targetHost, int targetPort, const std::string& user, const std::string& pass, uint32_t timeoutMs,
                           std::wstring& errorOut)
{
    std::string req = "CONNECT " + targetHost + ":" + std::to_string(targetPort) + " HTTP/1.1\r\nHost: " + targetHost + ":" +
                      std::to_string(targetPort) + "\r\n";
    if (!user.empty() || !pass.empty())
        req += "Proxy-Authorization: Basic " + Base64Encode(user + ":" + pass) + "\r\n";
    req += "\r\n";
    if (!RawSendAll(req.data(), req.size(), timeoutMs, errorOut))
        return false;

    std::string resp;
    char buf[1024];
    while (resp.find("\r\n\r\n") == std::string::npos && resp.size() < 16384) {
        const int n = RawRecvSome(buf, sizeof(buf), timeoutMs);
        if (n <= 0) {
            errorOut = L"HTTP proxy closed connection";
            return false;
        }
        resp.append(buf, buf + n);
    }
    const size_t eol = resp.find("\r\n");
    const std::string statusLine = eol == std::string::npos ? resp : resp.substr(0, eol);
    if (statusLine.find(" 200") == std::string::npos) {
        errorOut = L"HTTP proxy rejected CONNECT: " + Utf8ToWide(statusLine);
        return false;
    }
    const size_t hdrEnd = resp.find("\r\n\r\n");
    if (hdrEnd != std::string::npos && hdrEnd + 4 < resp.size())
        impl_->encBuf.append(resp.substr(hdrEnd + 4));
    return true;
}

bool TlsSocket::TunnelSocks5(const std::string& targetHost, int targetPort, const std::string& user, const std::string& pass, uint32_t timeoutMs,
                             std::wstring& errorOut)
{
    const bool useAuth = !user.empty() || !pass.empty();
    std::vector<uint8_t> greet = {0x05, uint8_t(useAuth ? 2 : 1), 0x00};
    if (useAuth)
        greet.push_back(0x02);
    if (!RawSendAll(reinterpret_cast<const char*>(greet.data()), greet.size(), timeoutMs, errorOut))
        return false;

    uint8_t sel[2]{};
    if (RawRecvSome(reinterpret_cast<char*>(sel), 2, timeoutMs) != 2 || sel[0] != 0x05) {
        errorOut = L"Invalid SOCKS5 greeting response";
        return false;
    }
    if (sel[1] == 0x02) {
        if (!useAuth || user.size() > 255 || pass.size() > 255) {
            errorOut = L"SOCKS5 proxy requested username/password";
            return false;
        }
        std::vector<uint8_t> auth;
        auth.push_back(0x01);
        auth.push_back(uint8_t(user.size()));
        auth.insert(auth.end(), user.begin(), user.end());
        auth.push_back(uint8_t(pass.size()));
        auth.insert(auth.end(), pass.begin(), pass.end());
        if (!RawSendAll(reinterpret_cast<const char*>(auth.data()), auth.size(), timeoutMs, errorOut))
            return false;
        uint8_t ares[2]{};
        if (RawRecvSome(reinterpret_cast<char*>(ares), 2, timeoutMs) != 2 || ares[1] != 0x00) {
            errorOut = L"SOCKS5 authentication failed";
            return false;
        }
    } else if (sel[1] != 0x00) {
        errorOut = L"SOCKS5 proxy refused auth methods";
        return false;
    }

    if (targetHost.size() > 255) {
        errorOut = L"Target hostname too long";
        return false;
    }
    std::vector<uint8_t> req = {0x05, 0x01, 0x00, 0x03, uint8_t(targetHost.size())};
    req.insert(req.end(), targetHost.begin(), targetHost.end());
    req.push_back(uint8_t((targetPort >> 8) & 0xFF));
    req.push_back(uint8_t(targetPort & 0xFF));
    if (!RawSendAll(reinterpret_cast<const char*>(req.data()), req.size(), timeoutMs, errorOut))
        return false;

    uint8_t hdr[4]{};
    if (RawRecvSome(reinterpret_cast<char*>(hdr), 4, timeoutMs) != 4 || hdr[0] != 0x05 || hdr[1] != 0x00) {
        errorOut = L"SOCKS5 CONNECT failed (code " + std::to_wstring(hdr[1]) + L")";
        return false;
    }
    size_t skip = 0;
    if (hdr[3] == 0x01) {
        skip = 4 + 2;
    } else if (hdr[3] == 0x04) {
        skip = 16 + 2;
    } else if (hdr[3] == 0x03) {
        uint8_t dlen = 0;
        if (RawRecvSome(reinterpret_cast<char*>(&dlen), 1, timeoutMs) != 1) {
            errorOut = L"SOCKS5 address read failed";
            return false;
        }
        skip = size_t(dlen) + 2;
    }
    std::vector<char> dummy(skip);
    size_t got = 0;
    while (got < skip) {
        const int n = RawRecvSome(dummy.data() + got, int(skip - got), timeoutMs);
        if (n <= 0) {
            errorOut = L"SOCKS5 response truncated";
            return false;
        }
        got += size_t(n);
    }
    return true;
}

bool TlsSocket::DoTlsHandshake(const std::string& targetHost, uint32_t timeoutMs, std::wstring& errorOut)
{
    SCHANNEL_CRED cred{};
    cred.dwVersion = SCHANNEL_CRED_VERSION;
    cred.dwFlags = SCH_CRED_NO_DEFAULT_CREDS | SCH_USE_STRONG_CRYPTO |
                   (impl_->allowAnyCert ? SCH_CRED_MANUAL_CRED_VALIDATION : SCH_CRED_AUTO_CRED_VALIDATION);

    TimeStamp ts{};
    SECURITY_STATUS st = AcquireCredentialsHandleW(nullptr, const_cast<LPWSTR>(UNISP_NAME_W), SECPKG_CRED_OUTBOUND, nullptr, &cred, nullptr, nullptr,
                                                   &impl_->cred, &ts);
    if (st != SEC_E_OK) {
        errorOut = L"Schannel AcquireCredentialsHandle failed";
        return false;
    }
    impl_->hasCred = true;

    std::wstring targetW = Utf8ToWide(targetHost);
    // RFC 6066 forbids IP literals in TLS SNI; strict servers (such as rustls) reject IP-literal SNI.
    wchar_t* targetName = (impl_->allowAnyCert && IsIpLiteralHost(targetHost)) ? nullptr : targetW.data();
    const DWORD flags = ISC_REQ_SEQUENCE_DETECT | ISC_REQ_REPLAY_DETECT | ISC_REQ_CONFIDENTIALITY | ISC_REQ_EXTENDED_ERROR | ISC_REQ_ALLOCATE_MEMORY |
                        ISC_REQ_STREAM;
    DWORD outFlags = 0;

    SecBuffer outBuf{0, SECBUFFER_TOKEN, nullptr};
    SecBufferDesc outDesc{SECBUFFER_VERSION, 1, &outBuf};
    st = InitializeSecurityContextW(&impl_->cred, nullptr, targetName, flags, 0, 0, nullptr, 0, &impl_->ctxt, &outDesc, &outFlags, &ts);
    if (st != SEC_I_CONTINUE_NEEDED) {
        errorOut = L"TLS ClientHello failed";
        return false;
    }
    impl_->hasCtxt = true;
    if (outBuf.cbBuffer && outBuf.pvBuffer) {
        const bool ok = RawSendAll(static_cast<const char*>(outBuf.pvBuffer), outBuf.cbBuffer, timeoutMs, errorOut);
        FreeContextBuffer(outBuf.pvBuffer);
        if (!ok)
            return false;
    }

    while (st == SEC_I_CONTINUE_NEEDED || st == SEC_E_INCOMPLETE_MESSAGE || st == SEC_I_INCOMPLETE_CREDENTIALS) {
        if (impl_->encBuf.empty() || st == SEC_E_INCOMPLETE_MESSAGE) {
            char chunk[16384];
            const int n = RawRecvSome(chunk, sizeof(chunk), timeoutMs);
            if (n <= 0) {
                errorOut = L"TLS handshake connection closed/timed out";
                return false;
            }
            impl_->encBuf.append(chunk, chunk + n);
        }

        SecBuffer inBufs[2] = {
            {ULONG(impl_->encBuf.size()), SECBUFFER_TOKEN, impl_->encBuf.data()},
            {0, SECBUFFER_EMPTY, nullptr},
        };
        SecBufferDesc inDesc{SECBUFFER_VERSION, 2, inBufs};
        SecBuffer tokOut{0, SECBUFFER_TOKEN, nullptr};
        SecBufferDesc tokOutDesc{SECBUFFER_VERSION, 1, &tokOut};

        st = InitializeSecurityContextW(&impl_->cred, &impl_->ctxt, targetName, flags, 0, 0, &inDesc, 0, nullptr, &tokOutDesc, &outFlags, &ts);
        if (st == SEC_E_INCOMPLETE_MESSAGE)
            continue;

        if (tokOut.cbBuffer && tokOut.pvBuffer) {
            const bool ok = RawSendAll(static_cast<const char*>(tokOut.pvBuffer), tokOut.cbBuffer, timeoutMs, errorOut);
            FreeContextBuffer(tokOut.pvBuffer);
            if (!ok)
                return false;
        }

        if (FAILED(st) && st != SEC_I_CONTINUE_NEEDED && st != SEC_I_INCOMPLETE_CREDENTIALS) {
            wchar_t buf[64]{};
            swprintf_s(buf, L"TLS handshake failed (0x%08lx)", static_cast<unsigned long>(st));
            errorOut = buf;
            return false;
        }

        if (inBufs[1].BufferType == SECBUFFER_EXTRA && inBufs[1].cbBuffer > 0) {
            const size_t consumed = impl_->encBuf.size() - inBufs[1].cbBuffer;
            impl_->encBuf.erase(0, consumed);
        } else {
            impl_->encBuf.clear();
        }
    }

    if (QueryContextAttributesW(&impl_->ctxt, SECPKG_ATTR_STREAM_SIZES, &impl_->sizes) != SEC_E_OK) {
        errorOut = L"TLS QueryContextAttributes failed";
        return false;
    }
    impl_->tlsReady = true;
    return true;
}

bool TlsSocket::Connect(const std::string& host, int port, const std::wstring& proxyUrl, uint32_t timeoutMs, std::wstring& errorOut,
                       bool allowAnyCert, bool useTls)
{
    Close();
    EnsureWsa();
    impl_->allowAnyCert = allowAnyCert;
    impl_->ioTimeoutMs = timeoutMs;

    ParsedProxy proxy;
    if (!ParseProxyUrl(proxyUrl, proxy, errorOut))
        return false;

    const std::string tcpHost = proxy.kind == ParsedProxy::Kind::Direct ? host : proxy.host;
    const int tcpPort = proxy.kind == ParsedProxy::Kind::Direct ? port : proxy.port;
    impl_->sock = ConnectTcp(tcpHost, tcpPort, timeoutMs, errorOut);
    if (impl_->sock == INVALID_SOCKET)
        return false;

    if (proxy.kind == ParsedProxy::Kind::Http && !TunnelHttp(host, port, proxy.user, proxy.pass, timeoutMs, errorOut)) {
        Close();
        return false;
    }
    if (proxy.kind == ParsedProxy::Kind::Socks5 && !TunnelSocks5(host, port, proxy.user, proxy.pass, timeoutMs, errorOut)) {
        Close();
        return false;
    }
    if (!useTls) {
        if (!impl_->encBuf.empty()) {
            impl_->decBuf = std::move(impl_->encBuf);
            impl_->encBuf.clear();
        }
        impl_->plainMode = true;
        impl_->tlsReady = true;
        return true;
    }
    if (!DoTlsHandshake(host, timeoutMs, errorOut)) {
        Close();
        return false;
    }
    return true;
}

bool TlsSocket::SendAll(std::string_view data, std::wstring& errorOut)
{
    if (!Connected()) {
        errorOut = L"Not connected";
        return false;
    }
    if (impl_->plainMode)
        return RawSendAll(data.data(), data.size(), impl_->ioTimeoutMs, errorOut);
    size_t offset = 0;
    const size_t maxPayload = std::max<size_t>(1, impl_->sizes.cbMaximumMessage);
    while (offset < data.size()) {
        const size_t chunk = std::min(maxPayload, data.size() - offset);
        std::vector<uint8_t> buf(impl_->sizes.cbHeader + chunk + impl_->sizes.cbTrailer);
        std::memcpy(buf.data() + impl_->sizes.cbHeader, data.data() + offset, chunk);

        SecBuffer sb[4] = {
            {impl_->sizes.cbHeader, SECBUFFER_STREAM_HEADER, buf.data()},
            {ULONG(chunk), SECBUFFER_DATA, buf.data() + impl_->sizes.cbHeader},
            {impl_->sizes.cbTrailer, SECBUFFER_STREAM_TRAILER, buf.data() + impl_->sizes.cbHeader + chunk},
            {0, SECBUFFER_EMPTY, nullptr},
        };
        SecBufferDesc desc{SECBUFFER_VERSION, 4, sb};
        const SECURITY_STATUS st = EncryptMessage(&impl_->ctxt, 0, &desc, 0);
        if (st != SEC_E_OK) {
            errorOut = L"TLS EncryptMessage failed";
            return false;
        }
        const size_t total = size_t(sb[0].cbBuffer) + sb[1].cbBuffer + sb[2].cbBuffer;
        if (!RawSendAll(reinterpret_cast<const char*>(buf.data()), total, 15000, errorOut))
            return false;
        offset += chunk;
    }
    return true;
}

bool TlsSocket::PumpDecrypt(uint32_t timeoutMs, std::wstring& errorOut)
{
    if (!Connected()) {
        errorOut = L"Not connected";
        return false;
    }
    if (impl_->plainMode) {
        char raw[16384];
        const int n = RawRecvSome(raw, sizeof(raw), timeoutMs);
        if (n <= 0) {
            errorOut = n == 0 ? L"Connection closed by server" : L"Read timed out";
            return false;
        }
        impl_->decBuf.append(raw, raw + n);
        return true;
    }
    for (;;) {
        if (!impl_->encBuf.empty()) {
            SecBuffer sb[4] = {
                {ULONG(impl_->encBuf.size()), SECBUFFER_DATA, impl_->encBuf.data()},
                {0, SECBUFFER_EMPTY, nullptr},
                {0, SECBUFFER_EMPTY, nullptr},
                {0, SECBUFFER_EMPTY, nullptr},
            };
            SecBufferDesc desc{SECBUFFER_VERSION, 4, sb};
            const SECURITY_STATUS st = DecryptMessage(&impl_->ctxt, &desc, 0, nullptr);
            if (st == SEC_E_OK || st == SEC_I_RENEGOTIATE) {
                std::string extra;
                for (int i = 0; i < 4; ++i) {
                    if (sb[i].BufferType == SECBUFFER_DATA && sb[i].cbBuffer > 0)
                        impl_->decBuf.append(static_cast<const char*>(sb[i].pvBuffer), sb[i].cbBuffer);
                    else if (sb[i].BufferType == SECBUFFER_EXTRA && sb[i].cbBuffer > 0)
                        extra.assign(static_cast<const char*>(sb[i].pvBuffer), sb[i].cbBuffer);
                }
                impl_->encBuf = std::move(extra);
                if (!impl_->decBuf.empty())
                    return true;
                continue;
            }
            if (st == SEC_I_CONTEXT_EXPIRED) {
                errorOut = L"Server closed TLS connection";
                return false;
            }
            if (st != SEC_E_INCOMPLETE_MESSAGE) {
                errorOut = L"TLS DecryptMessage failed";
                return false;
            }
        }
        char raw[16384];
        const int n = RawRecvSome(raw, sizeof(raw), timeoutMs);
        if (n <= 0) {
            errorOut = n == 0 ? L"Connection closed by server" : L"TLS read timed out";
            return false;
        }
        impl_->encBuf.append(raw, raw + n);
    }
}

bool TlsSocket::ReadLine(std::string& lineOut, uint32_t timeoutMs, std::wstring& errorOut)
{
    lineOut.clear();
    for (;;) {
        if (const size_t nl = impl_->decBuf.find('\n'); nl != std::string::npos) {
            lineOut = impl_->decBuf.substr(0, nl);
            impl_->decBuf.erase(0, nl + 1);
            if (!lineOut.empty() && lineOut.back() == '\r')
                lineOut.pop_back();
            return true;
        }
        if (!PumpDecrypt(timeoutMs, errorOut))
            return false;
    }
}

bool TlsSocket::ReadExact(size_t bytes, std::string& out, uint32_t timeoutMs, std::wstring& errorOut)
{
    out.clear();
    while (impl_->decBuf.size() < bytes) {
        if (!PumpDecrypt(timeoutMs, errorOut))
            return false;
    }
    out = impl_->decBuf.substr(0, bytes);
    impl_->decBuf.erase(0, bytes);
    return true;
}

bool TlsSocket::ReadToEnd(std::string& out, size_t maxBytes, uint32_t timeoutMs, std::wstring& errorOut)
{
    out = std::move(impl_->decBuf);
    impl_->decBuf.clear();
    while (out.size() <= maxBytes) {
        if (!PumpDecrypt(timeoutMs, errorOut)) {
            if (errorOut == L"Connection closed by server" || errorOut == L"Server closed TLS connection") {
                errorOut.clear();
                return true;
            }
            return false;
        }
        if (out.size() + impl_->decBuf.size() > maxBytes) {
            errorOut = L"Response exceeded size limit";
            return false;
        }
        out.append(impl_->decBuf);
        impl_->decBuf.clear();
    }
    errorOut = L"Response exceeded size limit";
    return false;
}

} // namespace atrium
