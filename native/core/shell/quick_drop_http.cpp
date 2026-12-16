#define SECURITY_WIN32

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <security.h>
#include <schannel.h>
#include <shlobj.h>
#include <wincrypt.h>

#include "shell/quick_drop_http.h"

#include "log.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <set>
#include <string>
#include <thread>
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

std::wstring LocalAppDataDir()
{
    PWSTR raw = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &raw)) || !raw) {
        if (raw)
            CoTaskMemFree(raw);
        return {};
    }
    std::wstring path(raw);
    CoTaskMemFree(raw);
    return path;
}

std::string FingerprintOf(PCCERT_CONTEXT cert)
{
    BYTE hash[64]{};
    DWORD cb = DWORD(sizeof(hash));
    if (!cert || !CryptHashCertificate(0, CALG_SHA_256, 0, cert->pbCertEncoded, cert->cbCertEncoded, hash, &cb))
        return {};
    static const char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(size_t(cb) * 2);
    for (DWORD i = 0; i < cb; ++i) {
        out.push_back(kHex[hash[i] >> 4]);
        out.push_back(kHex[hash[i] & 0x0F]);
    }
    return out;
}

// The certificate lives in %LOCALAPPDATA%\Atrium so the fingerprint stays the same across restarts
// (peers remember a device by it). Its 2048-bit RSA key sits in a named user key container.
PCCERT_CONTEXT LoadOrCreateCertificate(std::wstring& error)
{
    const std::wstring local = LocalAppDataDir();
    if (local.empty()) {
        error = L"cannot locate LOCALAPPDATA";
        return nullptr;
    }
    const std::wstring dir = local + L"\\Atrium";
    CreateDirectoryW(dir.c_str(), nullptr);
    const std::wstring file = dir + L"\\quickdrop_cert.der";

    // Dedicated 2048-bit container so older 1024-bit keys from earlier builds are cleanly superseded.
    static const wchar_t kContainer[] = L"AtriumQuickDrop2048";
    CRYPT_KEY_PROV_INFO kpi{};
    kpi.pwszContainerName = const_cast<LPWSTR>(kContainer);
    kpi.pwszProvName = const_cast<LPWSTR>(MS_ENH_RSA_AES_PROV_W);
    kpi.dwProvType = PROV_RSA_AES;
    kpi.dwKeySpec = AT_KEYEXCHANGE;
    kpi.dwFlags = 0;

    auto containerHas2048Key = []() -> bool {
        HCRYPTPROV hProv = 0;
        if (!CryptAcquireContextW(&hProv, kContainer, MS_ENH_RSA_AES_PROV_W, PROV_RSA_AES, CRYPT_SILENT))
            return false;
        HCRYPTKEY hKey = 0;
        DWORD bits = 0, cb = DWORD(sizeof(bits));
        const bool ok = CryptGetUserKey(hProv, AT_KEYEXCHANGE, &hKey) &&
                        CryptGetKeyParam(hKey, KP_KEYLEN, reinterpret_cast<BYTE*>(&bits), &cb, 0) &&
                        bits >= 2048;
        if (hKey)
            CryptDestroyKey(hKey);
        CryptReleaseContext(hProv, 0);
        return ok;
    };

    HANDLE f = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
        LARGE_INTEGER size{};
        std::vector<BYTE> der;
        if (GetFileSizeEx(f, &size) && size.QuadPart > 0 && size.QuadPart <= 65536) {
            der.resize(size_t(size.QuadPart));
            DWORD read = 0;
            if (ReadFile(f, der.data(), DWORD(der.size()), &read, nullptr) && read == DWORD(der.size()))
                der.resize(read);
            else
                der.clear();
        }
        CloseHandle(f);
        if (!der.empty()) {
            PCCERT_CONTEXT cert = CertCreateCertificateContext(X509_ASN_ENCODING, der.data(), DWORD(der.size()));
            if (cert) {
                FILETIME nowFt{};
                GetSystemTimeAsFileTime(&nowFt);
                const DWORD bits = cert->pCertInfo
                                       ? CertGetPublicKeyLength(X509_ASN_ENCODING, &cert->pCertInfo->SubjectPublicKeyInfo)
                                       : 0;
                const bool notExpired = cert->pCertInfo && CompareFileTime(&nowFt, &cert->pCertInfo->NotAfter) < 0;
                if (bits >= 2048 && notExpired && containerHas2048Key() &&
                    CertSetCertificateContextProperty(cert, CERT_KEY_PROV_INFO_PROP_ID, 0, &kpi)) {
                    return cert;
                }
                CertFreeCertificateContext(cert);
            }
        }
    }

    HCRYPTPROV hProv = 0;
    if (!CryptAcquireContextW(&hProv, kContainer, MS_ENH_RSA_AES_PROV_W, PROV_RSA_AES, CRYPT_SILENT)) {
        if (!CryptAcquireContextW(&hProv, kContainer, MS_ENH_RSA_AES_PROV_W, PROV_RSA_AES, CRYPT_NEWKEYSET | CRYPT_SILENT)) {
            error = L"cannot open QuickDrop key container (" + std::to_wstring(GetLastError()) + L")";
            return nullptr;
        }
    }
    HCRYPTKEY hKey = 0;
    DWORD bits = 0, cb = DWORD(sizeof(bits));
    const bool existing2048 = CryptGetUserKey(hProv, AT_KEYEXCHANGE, &hKey) &&
                              CryptGetKeyParam(hKey, KP_KEYLEN, reinterpret_cast<BYTE*>(&bits), &cb, 0) &&
                              bits >= 2048;
    if (!existing2048) {
        if (hKey) {
            CryptDestroyKey(hKey);
            hKey = 0;
        }
        if (!CryptGenKey(hProv, AT_KEYEXCHANGE, (2048u << 16), &hKey)) {
            const DWORD code = GetLastError();
            CryptReleaseContext(hProv, 0);
            error = L"cannot generate 2048-bit QuickDrop key (" + std::to_wstring(code) + L")";
            return nullptr;
        }
    }
    if (hKey)
        CryptDestroyKey(hKey);

    std::wstring commonName = L"CN=Atrium QuickDrop";
    DWORD nameBytes = 0;
    CertStrToNameW(X509_ASN_ENCODING, commonName.c_str(), CERT_X500_NAME_STR, nullptr, nullptr, &nameBytes, nullptr);
    std::vector<BYTE> nameBuffer(nameBytes);
    CERT_NAME_BLOB subject{};
    if (nameBytes == 0 || !CertStrToNameW(X509_ASN_ENCODING, commonName.c_str(), CERT_X500_NAME_STR, nullptr, nameBuffer.data(), &nameBytes, nullptr)) {
        CryptReleaseContext(hProv, 0);
        error = L"cannot build the certificate subject";
        return nullptr;
    }
    subject.cbData = nameBytes;
    subject.pbData = nameBuffer.data();

    CRYPT_ALGORITHM_IDENTIFIER algorithm{};
    algorithm.pszObjId = const_cast<LPSTR>(szOID_RSA_SHA256RSA);

    SYSTEMTIME start{}, end{};
    GetSystemTime(&start);
    end = start;
    end.wYear = WORD(end.wYear + 10);

    PCCERT_CONTEXT cert = CertCreateSelfSignCertificate(hProv, &subject, 0, &kpi, &algorithm, &start, &end, nullptr);
    DWORD code = cert ? 0 : GetLastError();
    if (!cert) {
        cert = CertCreateSelfSignCertificate(hProv, &subject, 0, &kpi, nullptr, &start, &end, nullptr);
        code = cert ? 0 : GetLastError();
    }
    CryptReleaseContext(hProv, 0);
    if (!cert) {
        error = L"CertCreateSelfSignCertificate failed (" + std::to_wstring(code) + L")";
        return nullptr;
    }

    if (cert->cbCertEncoded > 0) {
        HANDLE out = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (out != INVALID_HANDLE_VALUE) {
            DWORD written = 0;
            WriteFile(out, cert->pbCertEncoded, cert->cbCertEncoded, &written, nullptr);
            CloseHandle(out);
        }
    }
    return cert;
}

bool SendRaw(SOCKET s, const char* data, size_t len)
{
    size_t sent = 0;
    while (sent < len) {
        const int n = send(s, data + sent, int((std::min)(len - sent, size_t(16384))), 0);
        if (n <= 0)
            return false;
        sent += size_t(n);
    }
    return true;
}

// > 0 bytes read, 0 peer closed, -1 error or timeout.
int RecvRaw(SOCKET s, char* buffer, int capacity)
{
    const int n = recv(s, buffer, capacity, 0);
    return n > 0 ? n : (n == 0 ? 0 : -1);
}

struct TlsSession {
    CredHandle* cred = nullptr;
    CtxtHandle ctx{};
    bool ctxValid = false;
    SecPkgContext_StreamSizes sizes{};
    std::vector<char> pending; // bytes read but not yet decrypted
    ~TlsSession()
    {
        if (ctxValid)
            DeleteSecurityContext(&ctx);
    }
};

bool TlsHandshake(SOCKET s, TlsSession& t, std::atomic_bool& stop)
{
    for (;;) {
        if (stop)
            return false;
        SecBuffer in[2] = {{0, SECBUFFER_EMPTY, nullptr}, {0, SECBUFFER_EMPTY, nullptr}};
        if (!t.pending.empty()) {
            in[0].BufferType = SECBUFFER_TOKEN;
            in[0].pvBuffer = t.pending.data();
            in[0].cbBuffer = static_cast<unsigned long>(t.pending.size());
        }
        SecBuffer out{0, SECBUFFER_TOKEN, nullptr};
        SecBufferDesc inDesc{SECBUFFER_VERSION, 2, in};
        SecBufferDesc outDesc{SECBUFFER_VERSION, 1, &out};
        DWORD outFlags = 0;
        TimeStamp expiry{};
        const SECURITY_STATUS status =
            AcceptSecurityContext(t.cred, t.ctxValid ? &t.ctx : nullptr, &inDesc, ASC_REQ_STREAM | ASC_REQ_ALLOCATE_MEMORY | ASC_REQ_EXTENDED_ERROR,
                                  SECURITY_NATIVE_DREP, &t.ctx, &outDesc, &outFlags, &expiry);
        t.ctxValid = status == SEC_E_OK || status == SEC_I_CONTINUE_NEEDED;
        if (out.cbBuffer > 0 && out.pvBuffer) {
            const bool sent = SendRaw(s, static_cast<const char*>(out.pvBuffer), out.cbBuffer);
            FreeContextBuffer(out.pvBuffer);
            if (!sent)
                return false;
        } else if (out.pvBuffer) {
            FreeContextBuffer(out.pvBuffer);
        }
        size_t extra = 0;
        if (in[1].BufferType == SECBUFFER_EXTRA)
            extra = (std::min)(size_t(in[1].cbBuffer), t.pending.size());
        if (extra > 0)
            t.pending.erase(t.pending.begin(), t.pending.begin() + std::ptrdiff_t(t.pending.size() - extra));
        else
            t.pending.clear();

        if (status == SEC_E_OK) {
            t.ctxValid = true;
            return QueryContextAttributesW(&t.ctx, SECPKG_ATTR_STREAM_SIZES, &t.sizes) == SEC_E_OK;
        }
        if (status != SEC_I_CONTINUE_NEEDED && status != SEC_E_INCOMPLETE_MESSAGE)
            return false;
        if (t.pending.empty()) {
            char buffer[8192];
            const int n = RecvRaw(s, buffer, int(sizeof(buffer)));
            if (n <= 0)
                return false;
            t.pending.assign(buffer, buffer + n);
        }
    }
}

// 1: plain grew, 0: peer closed, -1: error.
int TlsRead(SOCKET s, TlsSession& t, std::string& plain, std::atomic_bool& stop)
{
    for (;;) {
        if (stop)
            return -1;
        if (!t.pending.empty()) {
            std::vector<char> copy = t.pending;
            SecBuffer parts[4] = {{static_cast<unsigned long>(copy.size()), SECBUFFER_DATA, copy.data()},
                                  {0, SECBUFFER_EMPTY, nullptr},
                                  {0, SECBUFFER_EMPTY, nullptr},
                                  {0, SECBUFFER_EMPTY, nullptr}};
            SecBufferDesc desc{SECBUFFER_VERSION, 4, parts};
            const SECURITY_STATUS status = DecryptMessage(&t.ctx, &desc, 0, nullptr);
            if (status == SEC_E_OK || status == SEC_I_RENEGOTIATE) {
                const size_t before = plain.size();
                for (const SecBuffer& part : parts)
                    if (part.BufferType == SECBUFFER_DATA && part.cbBuffer > 0 && part.pvBuffer)
                        plain.append(static_cast<const char*>(part.pvBuffer), part.cbBuffer);
                size_t extra = 0;
                for (const SecBuffer& part : parts)
                    if (part.BufferType == SECBUFFER_EXTRA)
                        extra += part.cbBuffer;
                extra = (std::min)(extra, t.pending.size());
                if (extra > 0)
                    t.pending.erase(t.pending.begin(), t.pending.begin() + std::ptrdiff_t(t.pending.size() - extra));
                else
                    t.pending.clear();
                if (status == SEC_I_RENEGOTIATE && !TlsHandshake(s, t, stop))
                    return -1;
                if (plain.size() > before)
                    return 1;
                continue;
            }
            if (status == SEC_I_CONTEXT_EXPIRED)
                return 0;
            if (status != SEC_E_INCOMPLETE_MESSAGE)
                return -1;
        }
        char buffer[8192];
        const int n = RecvRaw(s, buffer, int(sizeof(buffer)));
        if (n <= 0)
            return n;
        t.pending.insert(t.pending.end(), buffer, buffer + n);
        if (t.pending.size() > 256 * 1024)
            return -1;
    }
}

bool TlsWrite(SOCKET s, TlsSession& t, const char* data, size_t len)
{
    size_t offset = 0;
    while (offset < len) {
        const size_t chunk = (std::min)(len - offset, size_t(t.sizes.cbMaximumMessage));
        std::vector<char> out(size_t(t.sizes.cbHeader) + chunk + size_t(t.sizes.cbTrailer));
        std::memcpy(out.data() + t.sizes.cbHeader, data + offset, chunk);
        SecBuffer parts[4] = {{t.sizes.cbHeader, SECBUFFER_STREAM_HEADER, out.data()},
                              {static_cast<unsigned long>(chunk), SECBUFFER_DATA, out.data() + t.sizes.cbHeader},
                              {t.sizes.cbTrailer, SECBUFFER_STREAM_TRAILER, out.data() + t.sizes.cbHeader + chunk},
                              {0, SECBUFFER_EMPTY, nullptr}};
        SecBufferDesc desc{SECBUFFER_VERSION, 4, parts};
        if (EncryptMessage(&t.ctx, 0, &desc, 0) != SEC_E_OK)
            return false;
        for (const SecBuffer& part : parts) {
            const size_t size = part.cbBuffer;
            if (part.BufferType == SECBUFFER_EMPTY || size == 0 || !part.pvBuffer)
                continue;
            if (!SendRaw(s, static_cast<const char*>(part.pvBuffer), size))
                return false;
        }
        offset += chunk;
    }
    return true;
}

std::string ToLowerAscii(std::string text)
{
    for (char& ch : text)
        if (ch >= 'A' && ch <= 'Z')
            ch = char(ch - 'A' + 'a');
    return text;
}

const char* StatusText(int status)
{
    switch (status) {
    case 200: return "OK";
    case 204: return "No Content";
    case 400: return "Bad Request";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 413: return "Payload Too Large";
    case 500: return "Internal Server Error";
    case 501: return "Not Implemented";
    default: return "OK";
    }
}

std::string BuildResponse(const QuickDropReply& reply)
{
    std::string out = "HTTP/1.1 " + std::to_string(reply.status) + " " + StatusText(reply.status) + "\r\n";
    out += "Content-Type: " + reply.contentType + "\r\n";
    out += "Content-Length: " + std::to_string(reply.body.size()) + "\r\n";
    out += "Connection: close\r\n\r\n";
    out += reply.body;
    return out;
}

// Hands the request body to the handler as it arrives, so an upload never lands in memory whole.
struct BodyStream {
    SOCKET socket = INVALID_SOCKET;
    TlsSession* tls = nullptr;
    std::atomic_bool* stop = nullptr;
    std::string plain;
    bool chunked = false;
    bool chunkDone = false;
    uint64_t chunkRemaining = 0;

    int EnsureMore()
    {
        return TlsRead(socket, *tls, plain, *stop);
    }

    int Read(char* out, size_t capacity)
    {
        if (capacity == 0)
            return 0;
        if (!chunked) {
            for (;;) {
                if (!plain.empty()) {
                    const size_t take = (std::min)(capacity, plain.size());
                    std::memcpy(out, plain.data(), take);
                    plain.erase(0, take);
                    return int(take);
                }
                const int got = EnsureMore();
                if (got <= 0)
                    return got;
            }
        }
        if (chunkDone)
            return 0;
        for (;;) {
            if (chunkRemaining == 0) {
                const size_t eol = plain.find("\r\n");
                if (eol == std::string::npos) {
                    if (plain.size() > 1024)
                        return -1;
                    const int got = EnsureMore();
                    if (got <= 0)
                        return got < 0 ? -1 : 0;
                    continue;
                }
                const std::string line = plain.substr(0, eol);
                plain.erase(0, eol + 2);
                const size_t semi = line.find(';');
                const std::string hexPart = semi == std::string::npos ? line : line.substr(0, semi);
                if (hexPart.empty())
                    return -1;
                chunkRemaining = _strtoui64(hexPart.c_str(), nullptr, 16);
                if (chunkRemaining == 0) {
                    chunkDone = true;
                    // Consume trailing CRLF after 0-length chunk cleanly if already buffered.
                    while (plain.size() < 2) {
                        if (EnsureMore() <= 0)
                            break;
                    }
                    if (plain.rfind("\r\n", 0) == 0)
                        plain.erase(0, 2);
                    return 0;
                }
            }
            if (!plain.empty()) {
                const size_t take = (std::min)(capacity, size_t((std::min)(chunkRemaining, uint64_t(SIZE_MAX))));
                const size_t avail = (std::min)(take, plain.size());
                std::memcpy(out, plain.data(), avail);
                plain.erase(0, avail);
                chunkRemaining -= avail;
                if (chunkRemaining == 0) {
                    while (plain.size() < 2) {
                        if (EnsureMore() <= 0)
                            return -1;
                    }
                    if (plain.rfind("\r\n", 0) != 0)
                        return -1;
                    plain.erase(0, 2);
                }
                return int(avail);
            }
            const int got = EnsureMore();
            if (got <= 0)
                return -1;
        }
    }
};

bool ReadRequest(SOCKET s, TlsSession& t, std::string& buffer, QuickDropRequest& request, BodyStream& body, bool& expectContinue,
                 std::atomic_bool& stop)
{
    expectContinue = false;
    size_t headEnd = buffer.find("\r\n\r\n");
    while (headEnd == std::string::npos) {
        if (TlsRead(s, t, buffer, stop) != 1)
            return false;
        if (buffer.size() > 64 * 1024)
            return false;
        headEnd = buffer.find("\r\n\r\n");
    }

    const size_t lineEnd = buffer.find("\r\n");
    if (lineEnd == std::string::npos)
        return false;
    const std::string head = buffer.substr(0, headEnd);
    const std::string requestLine = buffer.substr(0, lineEnd);
    const size_t firstSpace = requestLine.find(' ');
    const size_t lastSpace = requestLine.rfind(' ');
    if (firstSpace == std::string::npos || lastSpace == std::string::npos || firstSpace >= lastSpace)
        return false;
    request.method = requestLine.substr(0, firstSpace);
    const std::string target = requestLine.substr(firstSpace + 1, lastSpace - firstSpace - 1);
    const size_t question = target.find('?');
    request.path = question == std::string::npos ? target : target.substr(0, question);
    request.query = question == std::string::npos ? std::string() : target.substr(question + 1);

    uint64_t contentLength = 0;
    bool chunked = false;
    size_t cursor = lineEnd + 2;
    while (cursor < head.size()) {
        const size_t end = head.find("\r\n", cursor);
        const std::string line = end == std::string::npos ? head.substr(cursor) : head.substr(cursor, end - cursor);
        const size_t colon = line.find(':');
        if (colon != std::string::npos) {
            const std::string name = ToLowerAscii(line.substr(0, colon));
            const std::string value = line.substr(colon + 1);
            if (name == "content-length") {
                contentLength = _strtoui64(value.c_str(), nullptr, 10);
            } else if (name == "transfer-encoding" && ToLowerAscii(value).find("chunked") != std::string::npos) {
                chunked = true;
            } else if (name == "expect" && ToLowerAscii(value).find("100-continue") != std::string::npos) {
                expectContinue = true;
            }
        }
        if (end == std::string::npos)
            break;
        cursor = end + 2;
    }
    const size_t bodyStart = headEnd + 4;
    request.contentLength = contentLength;
    body.socket = s;
    body.tls = &t;
    body.stop = &stop;
    body.chunked = chunked;
    if (bodyStart < buffer.size())
        body.plain = buffer.substr(bodyStart);
    request.read = [&body](char* out, size_t capacity) { return body.Read(out, capacity); };
    return true;
}

} // namespace

struct QuickDropHttpServer::Impl {
    PCCERT_CONTEXT cert = nullptr;
    CredHandle cred{};
    bool hasCred = false;
    std::string fingerprint;
    QuickDropHandler handler;
    SOCKET listener = INVALID_SOCKET;
    unsigned short port = 0;
    std::atomic_bool stop{false};
    std::thread acceptor;
    std::mutex connMutex;
    std::set<SOCKET> connections;
    std::atomic_int active{0};

    ~Impl()
    {
        if (hasCred) {
            FreeCredentialsHandle(&cred);
            hasCred = false;
        }
        if (cert) {
            CertFreeCertificateContext(cert);
            cert = nullptr;
        }
    }

    void AcceptLoop(std::shared_ptr<Impl> keep);
    void Serve(SOCKET socket, std::shared_ptr<Impl> keep);
};

void QuickDropHttpServer::Impl::AcceptLoop(std::shared_ptr<Impl> keep)
{
    while (!stop) {
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(listener, &readable);
        timeval wait{0, 80 * 1000};
        const int ready = select(0, &readable, nullptr, nullptr, &wait);
        if (ready <= 0)
            continue;
        const SOCKET client = accept(listener, nullptr, nullptr);
        if (client == INVALID_SOCKET)
            continue;
        if (active.load() >= 8) {
            closesocket(client);
            continue;
        }
        active.fetch_add(1);
        {
            std::lock_guard<std::mutex> lock(connMutex);
            connections.insert(client);
        }
        DWORD timeout = 10000;
        setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
        setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
        std::thread([keep, client] { keep->Serve(client, keep); }).detach();
    }
}

void QuickDropHttpServer::Impl::Serve(SOCKET socket, std::shared_ptr<Impl> keep)
{
    QuickDropHandler callback;
    {
        std::lock_guard<std::mutex> lock(connMutex);
        callback = handler;
    }

    TlsSession tls;
    tls.cred = &cred;
    QuickDropRequest request;
    {
        sockaddr_in peer{};
        int peerLen = int(sizeof(peer));
        if (getpeername(socket, reinterpret_cast<sockaddr*>(&peer), &peerLen) == 0) {
            char text[INET_ADDRSTRLEN]{};
            if (inet_ntop(AF_INET, &peer.sin_addr, text, int(sizeof(text))))
                request.remote = text;
        }
    }
    QuickDropReply reply;
    reply.status = 400;
    bool ok = false;
    BodyStream body;
    bool expectContinue = false;
    if (TlsHandshake(socket, tls, stop)) {
        std::string buffer;
        if (ReadRequest(socket, tls, buffer, request, body, expectContinue, stop) && !stop) {
            // Allow slower mobile networks or multi-gigabyte uploads once headers are validated.
            const DWORD ioTimeout = 60000;
            setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&ioTimeout), sizeof(ioTimeout));
            setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&ioTimeout), sizeof(ioTimeout));
            bool preflightOk = true;
            if (expectContinue) {
                static const char kContinue[] = "HTTP/1.1 100 Continue\r\n\r\n";
                preflightOk = TlsWrite(socket, tls, kContinue, sizeof(kContinue) - 1);
            }
            if (preflightOk && !stop) {
                if (callback)
                    reply = callback(request);
                else {
                    reply.status = 501;
                    reply.body = "{}";
                }
                ok = true;
            }
        }
    }

    if (ok) {
        const std::string response = BuildResponse(reply);
        TlsWrite(socket, tls, response.data(), response.size());
    }
    shutdown(socket, SD_BOTH);
    closesocket(socket);
    {
        std::lock_guard<std::mutex> lock(keep->connMutex);
        keep->connections.erase(socket);
    }
    keep->active.fetch_sub(1);
}

QuickDropHttpServer::QuickDropHttpServer(std::shared_ptr<Impl> impl) : impl_(std::move(impl)) {}

QuickDropHttpServer::~QuickDropHttpServer() { Stop(); }

std::shared_ptr<QuickDropHttpServer> QuickDropHttpServer::Create(std::wstring& error)
{
    std::wstring reason;
    PCCERT_CONTEXT cert = LoadOrCreateCertificate(reason);
    if (!cert) {
        error = reason.empty() ? L"QuickDrop certificate unavailable" : reason;
        return nullptr;
    }

    auto impl = std::make_shared<Impl>();
    impl->cert = cert;
    impl->fingerprint = FingerprintOf(cert);

    SCHANNEL_CRED credentials{};
    credentials.dwVersion = SCHANNEL_CRED_VERSION;
    credentials.dwFlags = SCH_USE_STRONG_CRYPTO;
    credentials.grbitEnabledProtocols = SP_PROT_TLS1_2_SERVER;
    credentials.cCreds = 1;
    credentials.paCred = &impl->cert;
    TimeStamp expiry{};
    const SECURITY_STATUS status =
        AcquireCredentialsHandleW(nullptr, const_cast<LPWSTR>(UNISP_NAME_W), SECPKG_CRED_INBOUND, nullptr, &credentials, nullptr, nullptr,
                                  &impl->cred, &expiry);
    if (status != SEC_E_OK) {
        error = L"Schannel could not take the QuickDrop certificate";
        return nullptr;
    }
    impl->hasCred = true;
    return std::shared_ptr<QuickDropHttpServer>(new QuickDropHttpServer(std::move(impl)));
}

bool QuickDropHttpServer::Start(unsigned short port, QuickDropHandler handler, std::wstring& error)
{
    if (!impl_)
        return false;
    Stop();
    EnsureWsa();

    impl_->handler = std::move(handler);
    impl_->stop = false;

    SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener == INVALID_SOCKET) {
        error = L"cannot create the QuickDrop listening socket";
        return false;
    }
    // Refuse to share the port: two Atrium instances would otherwise split the traffic.
    BOOL exclusive = TRUE;
    setsockopt(listener, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof(exclusive));

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == SOCKET_ERROR || listen(listener, 16) == SOCKET_ERROR) {
        closesocket(listener);
        error = L"port " + std::to_wstring(port) + L" is already in use";
        return false;
    }

    impl_->listener = listener;
    impl_->port = port;
    std::shared_ptr<Impl> keep = impl_;
    impl_->acceptor = std::thread([keep] { keep->AcceptLoop(keep); });
    return true;
}

void QuickDropHttpServer::Stop()
{
    if (!impl_)
        return;
    impl_->stop = true;
    {
        std::lock_guard<std::mutex> lock(impl_->connMutex);
        for (SOCKET socket : impl_->connections)
            shutdown(socket, SD_BOTH);
    }
    if (impl_->acceptor.joinable())
        impl_->acceptor.join();
    if (impl_->listener != INVALID_SOCKET) {
        closesocket(impl_->listener);
        impl_->listener = INVALID_SOCKET;
    }
    for (int waited = 0; waited < 5000 && impl_->active.load() > 0; waited += 20)
        Sleep(20);
}

bool QuickDropHttpServer::Running() const { return impl_ && impl_->listener != INVALID_SOCKET; }

unsigned short QuickDropHttpServer::Port() const { return impl_ ? impl_->port : 0; }

std::string QuickDropHttpServer::Fingerprint() const { return impl_ ? impl_->fingerprint : std::string(); }

} // namespace atrium
