#include "bgm_player.h"

#include <shlwapi.h>
#include <winrt/Windows.Foundation.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cwchar>

namespace atrium::wallpaper {
namespace {

constexpr wchar_t kBgmOrigin[] = L"https://bgm.atrium.invalid/";
constexpr wchar_t kBgmPageUrl[] = L"https://bgm.atrium.invalid/player.html";
constexpr wchar_t kBgmWindowClass[] = L"Atrium.Wallpaper.Bgm.1";

constexpr char kPlayerHtml[] = R"HTML(<!DOCTYPE html>
<html>
<head><meta charset="utf-8"></head>
<body>
<audio id="a" preload="metadata"></audio>
<script>
(() => {
  'use strict';
  const audio = document.getElementById('a');
  let list = [];
  let index = 0;
  let loopMode = 'list';
  let volume = 0.65;
  let allowed = false;
  let pausedByUser = false;
  let pendingSeek = 0;
  let errorSkips = 0;
  let lastPostMs = 0;

  function postState(errMsg) {
    if (!window.chrome || !window.chrome.webview) return;
    window.chrome.webview.postMessage(JSON.stringify({
      playing: !audio.paused && !audio.ended,
      pausedByUser,
      index: list.length ? index : -1,
      currentTime: Number.isFinite(audio.currentTime) ? audio.currentTime : 0,
      duration: Number.isFinite(audio.duration) ? audio.duration : 0,
      error: errMsg || ''
    }));
  }

  function applyVolume() {
    const v = Math.max(0, Math.min(1, volume));
    audio.volume = v;
    audio.muted = !allowed || v <= 0.001;
  }

  function pickShuffleIndex() {
    if (list.length <= 1) return 0;
    let next = index;
    for (let i = 0; i < 6 && next === index; i++) {
      next = Math.floor(Math.random() * list.length);
    }
    return next === index ? (index + 1) % list.length : next;
  }

  function loadIndex(i, startTime, autoplay) {
    if (!list.length) {
      audio.pause();
      audio.removeAttribute('src');
      audio.load();
      postState('');
      return;
    }
    index = ((i % list.length) + list.length) % list.length;
    pendingSeek = Number.isFinite(startTime) && startTime > 0 ? startTime : 0;
    audio.src = list[index].url;
    applyVolume();
    if (autoplay && allowed && !pausedByUser) {
      audio.play().catch(err => postState(err ? String(err.name || err) : 'play-failed'));
    } else {
      postState('');
    }
  }

  audio.addEventListener('loadedmetadata', () => {
    if (pendingSeek > 0 && Number.isFinite(audio.duration) && audio.duration > 1.5) {
      audio.currentTime = Math.min(pendingSeek, audio.duration - 1.0);
    }
    pendingSeek = 0;
    postState('');
  });

  audio.addEventListener('play', () => {
    errorSkips = 0;
    lastPostMs = performance.now();
    postState('');
  });

  audio.addEventListener('pause', () => postState(''));

  audio.addEventListener('timeupdate', () => {
    const now = performance.now();
    if (now - lastPostMs >= 950) {
      lastPostMs = now;
      postState('');
    }
  });

  audio.addEventListener('ended', () => {
    if (!list.length) return;
    if (loopMode === 'one') {
      audio.currentTime = 0;
      if (allowed && !pausedByUser) {
        audio.play().catch(() => {});
      }
      return;
    }
    const nextIdx = loopMode === 'shuffle' ? pickShuffleIndex() : (index + 1) % list.length;
    loadIndex(nextIdx, 0, true);
  });

  audio.addEventListener('error', () => {
    errorSkips++;
    if (list.length > 1 && errorSkips < list.length) {
      setTimeout(() => loadIndex((index + 1) % list.length, 0, true), 250);
    } else {
      postState('decode-error');
    }
  });

  window.__atriumBgm = {
    loadList(tracks, startIdx, startTime, vol, mode, isAllowed, isUserPaused) {
      list = Array.isArray(tracks) ? tracks : [];
      volume = typeof vol === 'number' ? vol : 0.65;
      loopMode = mode || 'list';
      allowed = !!isAllowed;
      pausedByUser = !!isUserPaused;
      errorSkips = 0;
      loadIndex(typeof startIdx === 'number' ? startIdx : 0, startTime || 0, true);
    },
    setAllowed(on) {
      allowed = !!on;
      applyVolume();
      if (!allowed) {
        audio.pause();
      } else if (!pausedByUser && list.length && audio.paused) {
        if (!audio.getAttribute('src')) {
          loadIndex(index, 0, true);
        } else {
          audio.play().catch(err => postState(err ? String(err.name || err) : 'play-failed'));
        }
      }
      postState('');
    },
    command(op, val) {
      if (op === 'volume') {
        volume = typeof val === 'number' ? val : volume;
        applyVolume();
        postState('');
        return;
      }
      if (op === 'loop') {
        if (val === 'list' || val === 'one' || val === 'shuffle') loopMode = val;
        postState('');
        return;
      }
      if (!list.length) return;
      if (op === 'pause') {
        pausedByUser = true;
        audio.pause();
        postState('');
      } else if (op === 'play') {
        pausedByUser = false;
        if (allowed) {
          audio.play().catch(() => {});
        }
        postState('');
      } else if (op === 'toggle') {
        pausedByUser = !pausedByUser;
        if (pausedByUser) {
          audio.pause();
        } else if (allowed) {
          audio.play().catch(() => {});
        }
        postState('');
      } else if (op === 'next') {
        pausedByUser = false;
        const nextIdx = loopMode === 'shuffle' ? pickShuffleIndex() : (index + 1) % list.length;
        loadIndex(nextIdx, 0, true);
      } else if (op === 'prev') {
        pausedByUser = false;
        const prevIdx = loopMode === 'shuffle' ? pickShuffleIndex() : (index - 1 + list.length) % list.length;
        loadIndex(prevIdx, 0, true);
      } else if (op === 'select') {
        pausedByUser = false;
        const target = typeof val === 'number' ? Math.floor(val) : 0;
        loadIndex(target, 0, true);
      } else if (op === 'seek') {
        if (Number.isFinite(val) && Number.isFinite(audio.duration) && audio.duration > 0) {
          audio.currentTime = Math.max(0, Math.min(val, audio.duration));
          postState('');
        }
      }
    }
  };
})();
</script>
</body>
</html>)HTML";

// Serves a bounded slice [start, end] of an underlying read-only file stream so Chromium
// range requests (206 Partial Content) can seek cleanly inside large .flac / .ogg files.
class SubRangeStream final : public IStream {
public:
    SubRangeStream(ComPtr<IStream> inner, ULONGLONG offset, ULONGLONG length)
        : inner_(std::move(inner)), baseOffset_(offset), length_(length)
    {
        LARGE_INTEGER pos{};
        pos.QuadPart = static_cast<LONGLONG>(baseOffset_);
        if (inner_)
            inner_->Seek(pos, STREAM_SEEK_SET, nullptr);
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv)
            return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_ISequentialStream || riid == IID_IStream) {
            *ppv = static_cast<IStream*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_; }

    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG n = --ref_;
        if (n == 0)
            delete this;
        return n;
    }

    HRESULT STDMETHODCALLTYPE Read(void* pv, ULONG cb, ULONG* pcbRead) override
    {
        if (pcbRead)
            *pcbRead = 0;
        if (!inner_ || !pv)
            return E_POINTER;
        if (cursor_ >= length_)
            return S_FALSE;
        const ULONG want = static_cast<ULONG>(std::min<ULONGLONG>(cb, length_ - cursor_));
        ULONG got = 0;
        const HRESULT hr = inner_->Read(pv, want, &got);
        cursor_ += got;
        if (pcbRead)
            *pcbRead = got;
        return hr;
    }

    HRESULT STDMETHODCALLTYPE Write(const void*, ULONG, ULONG*) override { return STG_E_ACCESSDENIED; }

    HRESULT STDMETHODCALLTYPE Seek(LARGE_INTEGER dlibMove, DWORD dwOrigin, ULARGE_INTEGER* plibNewPosition) override
    {
        if (!inner_)
            return E_FAIL;
        LONGLONG next = 0;
        if (dwOrigin == STREAM_SEEK_SET)
            next = dlibMove.QuadPart;
        else if (dwOrigin == STREAM_SEEK_CUR)
            next = static_cast<LONGLONG>(cursor_) + dlibMove.QuadPart;
        else if (dwOrigin == STREAM_SEEK_END)
            next = static_cast<LONGLONG>(length_) + dlibMove.QuadPart;
        else
            return STG_E_INVALIDFUNCTION;
        if (next < 0)
            return STG_E_INVALIDFUNCTION;
        cursor_ = std::min<ULONGLONG>(static_cast<ULONGLONG>(next), length_);
        LARGE_INTEGER absPos{};
        absPos.QuadPart = static_cast<LONGLONG>(baseOffset_ + cursor_);
        const HRESULT hr = inner_->Seek(absPos, STREAM_SEEK_SET, nullptr);
        if (SUCCEEDED(hr) && plibNewPosition)
            plibNewPosition->QuadPart = cursor_;
        return hr;
    }

    HRESULT STDMETHODCALLTYPE SetSize(ULARGE_INTEGER) override { return STG_E_ACCESSDENIED; }
    HRESULT STDMETHODCALLTYPE CopyTo(IStream*, ULARGE_INTEGER, ULARGE_INTEGER*, ULARGE_INTEGER*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Commit(DWORD) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE Revert() override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE LockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return STG_E_INVALIDFUNCTION; }
    HRESULT STDMETHODCALLTYPE UnlockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return STG_E_INVALIDFUNCTION; }

    HRESULT STDMETHODCALLTYPE Stat(STATSTG* pstatstg, DWORD grfStatFlag) override
    {
        if (!pstatstg || !inner_)
            return E_POINTER;
        const HRESULT hr = inner_->Stat(pstatstg, grfStatFlag);
        if (SUCCEEDED(hr))
            pstatstg->cbSize.QuadPart = length_;
        return hr;
    }

    HRESULT STDMETHODCALLTYPE Clone(IStream**) override { return E_NOTIMPL; }

private:
    std::atomic<ULONG> ref_{1};
    ComPtr<IStream> inner_;
    ULONGLONG baseOffset_ = 0;
    ULONGLONG length_ = 0;
    ULONGLONG cursor_ = 0;
};

bool ParseByteRange(std::wstring_view header, ULONGLONG totalSize, ULONGLONG& outStart, ULONGLONG& outEnd, bool& outUnsatisfiable)
{
    outUnsatisfiable = false;
    if (!header.starts_with(L"bytes=") || totalSize == 0)
        return false;
    const std::wstring_view spec = header.substr(6);
    const size_t comma = spec.find(L',');
    const std::wstring_view first = comma == std::wstring_view::npos ? spec : spec.substr(0, comma);
    const size_t dash = first.find(L'-');
    if (dash == std::wstring_view::npos)
        return false;

    const std::wstring left(first.substr(0, dash));
    const std::wstring right(first.substr(dash + 1));

    if (left.empty()) {
        if (right.empty())
            return false;
        wchar_t* endPtr = nullptr;
        const ULONGLONG suffix = std::wcstoull(right.c_str(), &endPtr, 10);
        if (!endPtr || *endPtr != L'\0' || suffix == 0) {
            outUnsatisfiable = true;
            return false;
        }
        outStart = suffix >= totalSize ? 0 : (totalSize - suffix);
        outEnd = totalSize - 1;
        return true;
    }

    wchar_t* endL = nullptr;
    const ULONGLONG start = std::wcstoull(left.c_str(), &endL, 10);
    if (!endL || *endL != L'\0')
        return false;
    if (start >= totalSize) {
        outUnsatisfiable = true;
        return false;
    }

    ULONGLONG end = totalSize - 1;
    if (!right.empty()) {
        wchar_t* endR = nullptr;
        end = std::wcstoull(right.c_str(), &endR, 10);
        if (!endR || *endR != L'\0' || end < start) {
            outUnsatisfiable = true;
            return false;
        }
        end = std::min(end, totalSize - 1);
    }

    outStart = start;
    outEnd = end;
    return true;
}

bool SamePathInsensitive(const fs::path& a, const fs::path& b)
{
    return !a.empty() && !b.empty() && _wcsicmp(a.c_str(), b.c_str()) == 0;
}

} // namespace

BgmPlayer::BgmPlayer(HWND control) : control_(control) {}

BgmPlayer::~BgmPlayer()
{
    ReleaseRenderer();
    if (IsWindow(window_))
        DestroyWindow(window_);
}

LRESULT CALLBACK BgmPlayer::WindowProc(HWND hwnd, UINT msg, WPARAM w, LPARAM l)
{
    if (msg == WM_NCDESTROY)
        return DefWindowProcW(hwnd, msg, w, l);
    return DefWindowProcW(hwnd, msg, w, l);
}

std::wstring BgmPlayer::EscapeJsString(std::wstring_view text)
{
    std::wstring out;
    out.reserve(text.size() + 8);
    out.push_back(L'"');
    for (wchar_t ch : text) {
        if (ch == L'\\')
            out += L"\\\\";
        else if (ch == L'"')
            out += L"\\\"";
        else if (ch == L'\n')
            out += L"\\n";
        else if (ch == L'\r')
            out += L"\\r";
        else if (ch < 0x20)
            continue;
        else
            out.push_back(ch);
    }
    out.push_back(L'"');
    return out;
}

void BgmPlayer::Signal() const
{
    if (IsWindow(control_))
        PostMessageW(control_, NotifyMusicState, 0, 0);
}

void BgmPlayer::Configure(const MusicConfig& cfg, std::vector<MusicTrack> tracks, bool allowed)
{
    fs::path anchorPath = savedTrackPath_;
    double anchorTime = savedTime_;
    if (currentIndex_ >= 0 && currentIndex_ < static_cast<int>(tracks_.size())) {
        anchorPath = tracks_[currentIndex_].path;
        anchorTime = currentTime_;
    }

    const bool listChanged = tracks != tracks_ || config_.source != cfg.source || config_.globalPlaylistId != cfg.globalPlaylistId;
    const bool volumeChanged = std::abs(config_.volume - cfg.volume) > 0.001;
    const bool loopChanged = config_.loopMode != cfg.loopMode;
    config_ = cfg;
    allowed_ = allowed;

    if (listChanged) {
        tracks_ = std::move(tracks);
        ++generation_;
        int preserved = 0;
        bool matched = false;
        for (int i = 0; i < static_cast<int>(tracks_.size()); ++i) {
            if (SamePathInsensitive(tracks_[i].path, anchorPath)) {
                preserved = i;
                matched = true;
                break;
            }
        }
        currentIndex_ = tracks_.empty() ? -1 : preserved;
        currentTime_ = matched ? anchorTime : 0.0;
        duration_ = matched ? tracks_[preserved].durationSec : 0.0;
        savedTrackPath_ = matched ? tracks_[preserved].path : fs::path{};
        savedTime_ = currentTime_;
        if (tracks_.empty())
            playing_ = false;
        if (ready_)
            PushPlaylistToPage();
        else
            Signal();
        return;
    }

    if (ready_) {
        if (volumeChanged)
            SendJsCommand(L"volume", std::to_wstring(config_.volume));
        if (loopChanged)
            SendJsCommand(L"loop", EscapeJsString(FormatLoopMode(config_.loopMode)));
        ApplyAllowedToPage();
    }
    Signal();
}

HRESULT BgmPlayer::Start(ICoreWebView2Environment* environment)
{
    if (!environment)
        return E_INVALIDARG;
    if (controller_ || starting_)
        return S_OK;
    if (!window_) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = WindowProc;
        wc.lpszClassName = kBgmWindowClass;
        wc.hInstance = GetModuleHandleW(nullptr);
        RegisterClassW(&wc);
        window_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, kBgmWindowClass, L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, wc.hInstance, nullptr);
        if (!window_) {
            const DWORD err = GetLastError();
            return HRESULT_FROM_WIN32(err ? err : ERROR_INVALID_WINDOW_HANDLE);
        }
    }
    environment_ = environment;
    starting_ = true;
    const HRESULT hr = environment->CreateCoreWebView2Controller(
        window_,
        Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
            [weak = weak_from_this()](HRESULT result, ICoreWebView2Controller* controller) -> HRESULT {
                if (const auto self = weak.lock()) {
                    self->starting_ = false;
                    if (FAILED(result) || !controller)
                        return S_OK;
                    self->Initialize(controller);
                } else if (controller) {
                    controller->Close();
                }
                return S_OK;
            })
            .Get());
    if (FAILED(hr))
        starting_ = false;
    return hr;
}

HRESULT BgmPlayer::Initialize(ICoreWebView2Controller* controller)
{
    controller_ = controller;
    controller_->put_Bounds(RECT{0, 0, 1, 1});
    controller_->put_IsVisible(TRUE);
    ComPtr<ICoreWebView2> view;
    if (FAILED(controller_->get_CoreWebView2(&view)) || !view)
        return E_FAIL;
    if (FAILED(view.As(&web_)) || !web_)
        return E_NOINTERFACE;
    web_->put_IsMuted(FALSE);
    InstallPolicy();

    EventRegistrationToken token{};
    web_->add_NavigationCompleted(
        Callback<ICoreWebView2NavigationCompletedEventHandler>(
            [weak = weak_from_this()](ICoreWebView2*, ICoreWebView2NavigationCompletedEventArgs* args) -> HRESULT {
                if (const auto self = weak.lock()) {
                    BOOL ok = FALSE;
                    if (args)
                        args->get_IsSuccess(&ok);
                    if (ok && !self->ready_)
                        self->OnLoaded();
                }
                return S_OK;
            })
            .Get(),
        &token);
    web_->add_ProcessFailed(
        Callback<ICoreWebView2ProcessFailedEventHandler>(
            [weak = weak_from_this()](ICoreWebView2*, ICoreWebView2ProcessFailedEventArgs*) -> HRESULT {
                if (const auto self = weak.lock())
                    self->ReleaseRenderer();
                return S_OK;
            })
            .Get(),
        &token);
    return web_->Navigate(kBgmPageUrl);
}

void BgmPlayer::InstallPolicy()
{
    ComPtr<ICoreWebView2Settings> settings;
    if (SUCCEEDED(web_->get_Settings(&settings)) && settings) {
        settings->put_AreHostObjectsAllowed(FALSE);
        settings->put_IsWebMessageEnabled(TRUE);
        settings->put_AreDefaultContextMenusEnabled(FALSE);
        settings->put_AreDefaultScriptDialogsEnabled(FALSE);
        settings->put_AreDevToolsEnabled(FALSE);
        settings->put_IsZoomControlEnabled(FALSE);
    }

    EventRegistrationToken token{};
    web_->AddWebResourceRequestedFilterWithRequestSourceKinds(L"*", COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL,
                                                              COREWEBVIEW2_WEB_RESOURCE_REQUEST_SOURCE_KINDS_ALL);
    web_->add_WebResourceRequested(
        Callback<ICoreWebView2WebResourceRequestedEventHandler>(
            [weak = weak_from_this()](ICoreWebView2*, ICoreWebView2WebResourceRequestedEventArgs* args) -> HRESULT {
                if (const auto self = weak.lock())
                    return self->ProvideResource(args);
                return E_ABORT;
            })
            .Get(),
        &token);
    web_->add_NavigationStarting(
        Callback<ICoreWebView2NavigationStartingEventHandler>(
            [](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* args) -> HRESULT {
                LPWSTR uri = nullptr;
                const bool allow = args && SUCCEEDED(args->get_Uri(&uri)) && uri && wcscmp(uri, kBgmPageUrl) == 0;
                CoTaskMemFree(uri);
                return args ? args->put_Cancel(!allow) : S_OK;
            })
            .Get(),
        &token);
    web_->add_FrameNavigationStarting(
        Callback<ICoreWebView2NavigationStartingEventHandler>(
            [](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* args) -> HRESULT {
                return args ? args->put_Cancel(TRUE) : S_OK;
            })
            .Get(),
        &token);
    web_->add_NewWindowRequested(
        Callback<ICoreWebView2NewWindowRequestedEventHandler>(
            [](ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs* args) -> HRESULT {
                return args ? args->put_Handled(TRUE) : S_OK;
            })
            .Get(),
        &token);
    web_->add_DownloadStarting(
        Callback<ICoreWebView2DownloadStartingEventHandler>(
            [](ICoreWebView2*, ICoreWebView2DownloadStartingEventArgs* args) -> HRESULT {
                return args ? args->put_Cancel(TRUE) : S_OK;
            })
            .Get(),
        &token);
    web_->add_LaunchingExternalUriScheme(
        Callback<ICoreWebView2LaunchingExternalUriSchemeEventHandler>(
            [](ICoreWebView2*, ICoreWebView2LaunchingExternalUriSchemeEventArgs* args) -> HRESULT {
                return args ? args->put_Cancel(TRUE) : S_OK;
            })
            .Get(),
        &token);
    web_->add_PermissionRequested(
        Callback<ICoreWebView2PermissionRequestedEventHandler>(
            [](ICoreWebView2*, ICoreWebView2PermissionRequestedEventArgs* args) -> HRESULT {
                return args ? args->put_State(COREWEBVIEW2_PERMISSION_STATE_DENY) : S_OK;
            })
            .Get(),
        &token);
    web_->add_WebMessageReceived(
        Callback<ICoreWebView2WebMessageReceivedEventHandler>(
            [weak = weak_from_this()](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                const auto self = weak.lock();
                if (!self || !args)
                    return S_OK;
                LPWSTR msg = nullptr;
                if (SUCCEEDED(args->TryGetWebMessageAsString(&msg)) && msg)
                    self->OnWebMessage(msg);
                CoTaskMemFree(msg);
                return S_OK;
            })
            .Get(),
        &token);
}

HRESULT BgmPlayer::ProvideResource(ICoreWebView2WebResourceRequestedEventArgs* args)
{
    if (!args || !environment_)
        return E_INVALIDARG;

    ComPtr<ICoreWebView2WebResourceRequest> req;
    if (FAILED(args->get_Request(&req)) || !req)
        return E_FAIL;

    LPWSTR rawUri = nullptr;
    if (FAILED(req->get_Uri(&rawUri)) || !rawUri) {
        CoTaskMemFree(rawUri);
        return E_FAIL;
    }
    const std::wstring url(rawUri);
    CoTaskMemFree(rawUri);

    ComPtr<ICoreWebView2WebResourceResponse> response;
    if (url == kBgmPageUrl) {
        ComPtr<IStream> htmlStream;
        HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, sizeof(kPlayerHtml) - 1);
        if (mem) {
            if (void* ptr = GlobalLock(mem)) {
                memcpy(ptr, kPlayerHtml, sizeof(kPlayerHtml) - 1);
                GlobalUnlock(mem);
            }
            if (FAILED(CreateStreamOnHGlobal(mem, TRUE, &htmlStream)))
                GlobalFree(mem);
        }
        const std::wstring headers = L"Content-Type: text/html; charset=utf-8\r\n"
                                     L"Cache-Control: no-store\r\n"
                                     L"Content-Security-Policy: default-src 'none'; script-src 'unsafe-inline'; media-src 'self'";
        if (SUCCEEDED(environment_->CreateWebResourceResponse(htmlStream.Get(), htmlStream ? 200 : 500, htmlStream ? L"OK" : L"Error", headers.c_str(), &response)))
            return args->put_Response(response.Get());
        return E_FAIL;
    }

    constexpr wchar_t kTrackPrefix[] = L"https://bgm.atrium.invalid/track/";
    if (url.starts_with(kTrackPrefix)) {
        const std::wstring tail = url.substr(std::wcslen(kTrackPrefix));
        const size_t slash = tail.find(L'/');
        if (slash != std::wstring::npos) {
            const uint64_t gen = std::wcstoull(tail.substr(0, slash).c_str(), nullptr, 10);
            const size_t idx = static_cast<size_t>(std::wcstoull(tail.substr(slash + 1).c_str(), nullptr, 10));
            if (gen == generation_ && idx < tracks_.size()) {
                if (const auto validPath = ValidateAudioPath(tracks_[idx].path)) {
                    ComPtr<IStream> fileStream;
                    if (SUCCEEDED(SHCreateStreamOnFileEx(validPath->c_str(), STGM_READ | STGM_SHARE_DENY_WRITE, FILE_ATTRIBUTE_NORMAL, FALSE, nullptr, &fileStream)) &&
                        fileStream) {
                        STATSTG st{};
                        if (SUCCEEDED(fileStream->Stat(&st, STATFLAG_NONAME))) {
                            const ULONGLONG total = st.cbSize.QuadPart;
                            const std::wstring mime = AudioContentType(*validPath);

                            std::wstring rangeHeader;
                            ComPtr<ICoreWebView2HttpRequestHeaders> reqHeaders;
                            if (SUCCEEDED(req->get_Headers(&reqHeaders)) && reqHeaders) {
                                BOOL hasRange = FALSE;
                                if (SUCCEEDED(reqHeaders->Contains(L"Range", &hasRange)) && hasRange) {
                                    LPWSTR val = nullptr;
                                    if (SUCCEEDED(reqHeaders->GetHeader(L"Range", &val)) && val)
                                        rangeHeader.assign(val);
                                    CoTaskMemFree(val);
                                }
                            }

                            if (!rangeHeader.empty()) {
                                ULONGLONG start = 0, end = 0;
                                bool badRange = false;
                                if (ParseByteRange(rangeHeader, total, start, end, badRange)) {
                                    const ULONGLONG sliceLen = (end - start) + 1;
                                    ComPtr<IStream> ranged;
                                    ranged.Attach(new SubRangeStream(fileStream, start, sliceLen));
                                    const std::wstring headers = L"Content-Type: " + mime + L"\r\nAccept-Ranges: bytes\r\nContent-Range: bytes " +
                                                                 std::to_wstring(start) + L"-" + std::to_wstring(end) + L"/" + std::to_wstring(total) +
                                                                 L"\r\nContent-Length: " + std::to_wstring(sliceLen) + L"\r\nCache-Control: no-store";
                                    if (SUCCEEDED(environment_->CreateWebResourceResponse(ranged.Get(), 206, L"Partial Content", headers.c_str(), &response)))
                                        return args->put_Response(response.Get());
                                } else if (badRange) {
                                    const std::wstring headers = L"Content-Range: bytes */" + std::to_wstring(total);
                                    if (SUCCEEDED(environment_->CreateWebResourceResponse(nullptr, 416, L"Range Not Satisfiable", headers.c_str(), &response)))
                                        return args->put_Response(response.Get());
                                }
                            }

                            const std::wstring headers =
                                L"Content-Type: " + mime + L"\r\nAccept-Ranges: bytes\r\nContent-Length: " + std::to_wstring(total) + L"\r\nCache-Control: no-store";
                            if (SUCCEEDED(environment_->CreateWebResourceResponse(fileStream.Get(), 200, L"OK", headers.c_str(), &response)))
                                return args->put_Response(response.Get());
                        }
                    }
                }
            }
        }
    }

    if (SUCCEEDED(environment_->CreateWebResourceResponse(nullptr, 403, L"Forbidden", L"Content-Type: text/plain", &response)))
        return args->put_Response(response.Get());
    return E_FAIL;
}

void BgmPlayer::OnLoaded()
{
    ready_ = true;
    PushPlaylistToPage();
}

void BgmPlayer::PushPlaylistToPage()
{
    if (!ready_ || !web_)
        return;

    std::wstring arr = L"[";
    for (size_t i = 0; i < tracks_.size(); ++i) {
        if (i > 0)
            arr.push_back(L',');
        const std::wstring url = std::wstring(kBgmOrigin) + L"track/" + std::to_wstring(generation_) + L"/" + std::to_wstring(i);
        arr += L"{\"url\":" + EscapeJsString(url) + L",\"title\":" + EscapeJsString(tracks_[i].title) + L"}";
    }
    arr.push_back(L']');

    const int startIdx = (currentIndex_ >= 0 && currentIndex_ < static_cast<int>(tracks_.size())) ? currentIndex_ : 0;
    const std::wstring script = L"window.__atriumBgm.loadList(" + arr + L"," + std::to_wstring(startIdx) + L"," + std::to_wstring(currentTime_) + L"," +
                                std::to_wstring(config_.volume) + L"," + EscapeJsString(FormatLoopMode(config_.loopMode)) + L"," +
                                (allowed_ ? L"true" : L"false") + L"," + (pausedByUser_ ? L"true" : L"false") + L")";
    web_->ExecuteScript(script.c_str(), nullptr);
    Signal();
}

void BgmPlayer::SetPolicyAllowed(bool allowed)
{
    if (allowed_ == allowed)
        return;
    allowed_ = allowed;
    if (!allowed_)
        playing_ = false;
    ApplyAllowedToPage();
    Signal();
}

void BgmPlayer::ApplyAllowedToPage()
{
    if (!ready_ || !web_)
        return;
    const std::wstring script = std::wstring(L"window.__atriumBgm.setAllowed(") + (allowed_ ? L"true" : L"false") + L")";
    web_->ExecuteScript(script.c_str(), nullptr);
}

void BgmPlayer::SendJsCommand(std::wstring_view op, std::wstring_view valueJson)
{
    if (!ready_ || !web_)
        return;
    const std::wstring script = L"window.__atriumBgm.command(" + EscapeJsString(op) + L"," + std::wstring(valueJson) + L")";
    web_->ExecuteScript(script.c_str(), nullptr);
}

bool BgmPlayer::HandleCommand(const json::JsonObject& cmd)
{
    const std::wstring op(cmd.GetNamedString(L"op", L""));
    if (op == L"toggle") {
        pausedByUser_ = !pausedByUser_;
        if (pausedByUser_)
            playing_ = false;
        SendJsCommand(L"toggle");
        Signal();
        return true;
    }
    if (op == L"play") {
        pausedByUser_ = false;
        SendJsCommand(L"play");
        Signal();
        return true;
    }
    if (op == L"pause") {
        pausedByUser_ = true;
        playing_ = false;
        SendJsCommand(L"pause");
        Signal();
        return true;
    }
    if (op == L"next" || op == L"prev") {
        pausedByUser_ = false;
        if (!tracks_.empty()) {
            const int n = static_cast<int>(tracks_.size());
            currentIndex_ = op == L"next" ? ((currentIndex_ + 1) % n) : ((currentIndex_ - 1 + n) % n);
            currentTime_ = 0.0;
        }
        SendJsCommand(op);
        Signal();
        return true;
    }
    if (op == L"select") {
        pausedByUser_ = false;
        const int idx = static_cast<int>(cmd.GetNamedNumber(L"index", 0));
        if (!tracks_.empty()) {
            const int n = static_cast<int>(tracks_.size());
            currentIndex_ = ((idx % n) + n) % n;
            currentTime_ = 0.0;
        }
        SendJsCommand(L"select", std::to_wstring(idx));
        Signal();
        return true;
    }
    if (op == L"volume") {
        config_.volume = std::clamp(cmd.GetNamedNumber(L"value", config_.volume), 0.0, 1.0);
        SendJsCommand(L"volume", std::to_wstring(config_.volume));
        Signal();
        return true;
    }
    if (op == L"loop") {
        if (cmd.HasKey(L"value") && cmd.GetNamedValue(L"value").ValueType() == json::JsonValueType::String) {
            config_.loopMode = ParseLoopMode(cmd.GetNamedString(L"value"));
        } else {
            config_.loopMode = config_.loopMode == LoopMode::List    ? LoopMode::One
                               : config_.loopMode == LoopMode::One   ? LoopMode::Shuffle
                                                                     : LoopMode::List;
        }
        SendJsCommand(L"loop", EscapeJsString(FormatLoopMode(config_.loopMode)));
        Signal();
        return true;
    }
    if (op == L"seek") {
        const double sec = std::max(0.0, cmd.GetNamedNumber(L"value", 0.0));
        currentTime_ = sec;
        SendJsCommand(L"seek", std::to_wstring(sec));
        Signal();
        return true;
    }
    return false;
}

void BgmPlayer::OnWebMessage(std::wstring_view message)
{
    json::JsonObject obj{nullptr};
    if (!json::JsonObject::TryParse(message, obj))
        return;
    playing_ = obj.GetNamedBoolean(L"playing", false);
    pausedByUser_ = obj.GetNamedBoolean(L"pausedByUser", pausedByUser_);
    const int idx = static_cast<int>(obj.GetNamedNumber(L"index", -1));
    if (idx >= 0 && idx < static_cast<int>(tracks_.size())) {
        currentIndex_ = idx;
        savedTrackPath_ = tracks_[idx].path;
    } else if (tracks_.empty()) {
        currentIndex_ = -1;
        savedTrackPath_.clear();
    }
    currentTime_ = std::max(0.0, obj.GetNamedNumber(L"currentTime", currentTime_));
    duration_ = std::max(0.0, obj.GetNamedNumber(L"duration", duration_));
    savedTime_ = currentTime_;
    Signal();
}

void BgmPlayer::ReleaseRenderer()
{
    if (currentIndex_ >= 0 && currentIndex_ < static_cast<int>(tracks_.size())) {
        savedTrackPath_ = tracks_[currentIndex_].path;
        savedTime_ = currentTime_;
    }
    ready_ = false;
    starting_ = false;
    playing_ = false;
    web_.Reset();
    if (controller_)
        controller_->Close();
    controller_.Reset();
    environment_.Reset();
}

PlaybackSnapshot BgmPlayer::Snapshot() const
{
    PlaybackSnapshot s;
    s.source = config_.source;
    s.active = config_.UsesHostPlayer() && !tracks_.empty();
    s.playing = s.active && playing_;
    s.pausedByUser = pausedByUser_;
    s.pausedByPolicy = s.active && !pausedByUser_ && !allowed_;
    s.trackCount = static_cast<int>(tracks_.size());
    s.trackIndex = (s.active && currentIndex_ >= 0 && currentIndex_ < s.trackCount) ? currentIndex_ : -1;
    s.volume = config_.volume;
    s.loopMode = config_.loopMode;
    s.playWhenCovered = config_.playWhenCovered;
    s.showInIsland = config_.showInIsland;
    if (s.trackIndex >= 0) {
        const MusicTrack& t = tracks_[s.trackIndex];
        s.title = t.title;
        s.artist = t.artist;
        s.path = t.path.native();
        s.format = t.format;
        s.currentTime = currentTime_;
        s.duration = duration_ > 0.0 ? duration_ : t.durationSec;
    }
    return s;
}

} // namespace atrium::wallpaper
