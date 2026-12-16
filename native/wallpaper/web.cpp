#include "web.h"
#include "bridge.h"
#include <objidl.h>
#include <gdiplus.h>

namespace atrium::wallpaper {
namespace {
template<class Draw> bool WithSnapshot(IStream* stream, Draw draw)
{
    if (!stream || FAILED(stream->Seek({}, STREAM_SEEK_SET, nullptr)))
        return false;
    Gdiplus::Bitmap frame(stream);
    if (frame.GetLastStatus() != Gdiplus::Ok || !frame.GetWidth() || !frame.GetHeight())
        return false;
    draw(frame);
    return true;
}
} // namespace

ULONGLONG WebScreen::SnapshotBytes() const
{
    STATSTG stat{};
    return still_ && SUCCEEDED(still_->Stat(&stat, STATFLAG_NONAME)) ? stat.cbSize.QuadPart : 0;
}

WebScreen::WebScreen(HWND control, Screen display, std::shared_ptr<const Project> project) : screen(display), control_(control), project_(std::move(project)) {}

WebScreen::~WebScreen()
{
    ReleaseRenderer();
    if (IsWindow(window_))
        DestroyWindow(window_);
}

void WebScreen::ReleaseRenderer()
{
    ++transition_;
    ready = suspended = false;
    web_.Reset();
    if (controller_)
        controller_->Close();
    controller_.Reset();
    environment_.Reset();
    diagnostics.clear();
}

void WebScreen::Signal() const { PostMessageW(control_, NotifyState, 0, 0); }
void WebScreen::Error(HRESULT hr) const { PostMessageW(control_, NotifyError, static_cast<WPARAM>(hr), 0); }

LRESULT CALLBACK WebScreen::WindowProc(HWND hwnd, UINT msg, WPARAM w, LPARAM l)
{
    if (msg == WM_NCCREATE)
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams));
    auto* self = reinterpret_cast<WebScreen*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCHITTEST)
        return HTTRANSPARENT;
    if (msg == WM_MOUSEACTIVATE)
        return MA_NOACTIVATE;
    if (msg == WM_ERASEBKGND)
        return 1;
    if (msg == WM_PAINT && self) {
        PAINTSTRUCT ps{};
        HDC dc = BeginPaint(hwnd, &ps);
        if (self->still_) {
            WithSnapshot(self->still_.Get(), [dc, hwnd](Gdiplus::Bitmap& frame) {
                Gdiplus::Graphics g(dc);
                RECT r{};
                GetClientRect(hwnd, &r);
                g.DrawImage(&frame, 0, 0, static_cast<INT>(r.right), static_cast<INT>(r.bottom));
            });
        }
        EndPaint(hwnd, &ps);
        return 0;
    }
    if (msg == WM_NCDESTROY && self) {
        self->window_ = nullptr;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
    }
    return DefWindowProcW(hwnd, msg, w, l);
}

HRESULT WebScreen::Start(const Desktop& desktop, ICoreWebView2Environment* environment)
{
    // On wake the original window continues to paint its last frame during navigation.
    if (!window_)
        window_ = desktop.Attach(screen.bounds, WindowProc, this);
    firstNavigation_ = true;
    propertiesDirty_ = false;
    plan = {};
    if (!window_) {
        const DWORD error = GetLastError();
        return HRESULT_FROM_WIN32(error ? error : ERROR_INVALID_WINDOW_HANDLE);
    }
    environment_ = environment;
    return environment->CreateCoreWebView2Controller(
        window_, Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>([weak = weak_from_this()](HRESULT hr,
                                                                                                               ICoreWebView2Controller* controller) -> HRESULT {
                     if (const auto self = weak.lock()) {
                         try {
                             winrt::check_hresult(hr);
                             if (!controller)
                                 winrt::throw_hresult(E_FAIL);
                             winrt::check_hresult(self->Initialize(controller));
                         } catch (...) {
                             self->Error(winrt::to_hresult());
                         }
                     } else if (controller)
                         controller->Close();
                     return S_OK;
                 }).Get());
}

HRESULT WebScreen::Initialize(ICoreWebView2Controller* controller)
{
    controller_ = controller;
    RECT bounds{};
    GetClientRect(window_, &bounds);
    winrt::check_hresult(controller_->put_Bounds(bounds));
    winrt::check_hresult(controller_->put_IsVisible(!frozen));
    ComPtr<ICoreWebView2> view;
    winrt::check_hresult(controller_->get_CoreWebView2(&view));
    winrt::check_hresult(view.As(&web_));
    // Mute before navigation, including the first frame of an autoplaying page.
    winrt::check_hresult(web_->put_IsMuted(TRUE));
    InstallPolicy();
    EventRegistrationToken token{};
    winrt::check_hresult(web_->add_ProcessFailed(
        Callback<ICoreWebView2ProcessFailedEventHandler>([weak = weak_from_this()](ICoreWebView2*, ICoreWebView2ProcessFailedEventArgs*) -> HRESULT {
            if (const auto self = weak.lock(); self && self->web_)
                self->Error(E_ABORT);
            return S_OK;
        }).Get(),
        &token));
    winrt::check_hresult(web_->add_NavigationCompleted(
        Callback<ICoreWebView2NavigationCompletedEventHandler>([weak = weak_from_this()](ICoreWebView2*,
                                                                                         ICoreWebView2NavigationCompletedEventArgs* args) -> HRESULT {
            if (const auto self = weak.lock()) {
                BOOL ok = FALSE;
                args->get_IsSuccess(&ok);
                if (self->ready)
                    return S_OK;
                if (!ok)
                    self->Error(E_FAIL);
                else
                    self->OnLoaded();
            }
            return S_OK;
        }).Get(),
        &token));
    return web_->AddScriptToExecuteOnDocumentCreated(
        kBridge, Callback<ICoreWebView2AddScriptToExecuteOnDocumentCreatedCompletedHandler>([weak = weak_from_this()](HRESULT hr, LPCWSTR) -> HRESULT {
                     if (const auto self = weak.lock()) {
                         if (SUCCEEDED(hr))
                             hr = self->web_->Navigate(self->project_->PageUrl().c_str());
                         if (FAILED(hr))
                             self->Error(hr);
                     }
                     return S_OK;
                 }).Get());
}

void WebScreen::OnLoaded()
{
    const auto props = L"(()=>{window.__atriumWall.props(" + project_->properties + L");return true})()";
    const auto hr = web_->ExecuteScript(
        props.c_str(), Callback<ICoreWebView2ExecuteScriptCompletedHandler>([weak = weak_from_this()](HRESULT result, LPCWSTR jsonResult) -> HRESULT {
                           if (const auto self = weak.lock()) {
                               if (FAILED(result) || !jsonResult || wcscmp(jsonResult, L"true")) {
                                   self->Error(E_FAIL);
                                   return S_OK;
                               }
                               SetWindowPos(self->window_, nullptr, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOMOVE | SWP_NOACTIVATE | SWP_NOZORDER | SWP_SHOWWINDOW);
                               self->ready = true;
                               self->CheckPage();
                               self->Signal();
                           }
                           return S_OK;
                       }).Get());
    if (FAILED(hr))
        Error(hr);
}

namespace {
// Only the local wallpaper surface is sampled. No desktop, windows or icons are captured.
void WritePoster(Gdiplus::Bitmap& bmp, const fs::path& path)
{
    if (!bmp.GetWidth() || !bmp.GetHeight())
        return;
    const INT w = std::min<INT>(960, static_cast<INT>(bmp.GetWidth()));
    const INT h = MulDiv(w, static_cast<INT>(bmp.GetHeight()), static_cast<INT>(bmp.GetWidth()));
    Gdiplus::Bitmap scaled(w, h, PixelFormat24bppRGB);
    {
        Gdiplus::Graphics g(&scaled);
        g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
        if (g.DrawImage(&bmp, 0, 0, w, h) != Gdiplus::Ok)
            return;
    }
    constexpr CLSID jpeg{0x557cf401, 0x1a04, 0x11d3, {0x9a, 0x73, 0x00, 0x00, 0xf8, 0x1e, 0xf3, 0x2e}};
    const auto temp = path.wstring() + L".tmp";
    if (scaled.Save(temp.c_str(), &jpeg, nullptr) == Gdiplus::Ok)
        MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
}
} // namespace

void WebScreen::WritePreview(const fs::path& target)
{
    if (still_) {
        WithSnapshot(still_.Get(), [&](Gdiplus::Bitmap& frame) { WritePoster(frame, target); });
        return;
    }
    ComPtr<IStream> stream;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream)))
        return;
    web_->CapturePreview(COREWEBVIEW2_CAPTURE_PREVIEW_IMAGE_FORMAT_JPEG, stream.Get(),
                         Callback<ICoreWebView2CapturePreviewCompletedHandler>([stream, target](HRESULT hr) -> HRESULT {
                             if (SUCCEEDED(hr))
                                 WithSnapshot(stream.Get(), [&](Gdiplus::Bitmap& frame) { WritePoster(frame, target); });
                             return S_OK;
                         }).Get());
}

void WebScreen::CheckPage()
{
    if (!ready || suspended || frozen)
        return;
    web_->ExecuteScript(L"window.__atriumWall.stats()",
                        Callback<ICoreWebView2ExecuteScriptCompletedHandler>([weak = weak_from_this()](HRESULT hr, LPCWSTR data) -> HRESULT {
                            if (auto self = weak.lock(); self && SUCCEEDED(hr) && data && wcslen(data) < 512) {
                                self->diagnostics = data;
                                self->Signal();
                            }
                            return S_OK;
                        }).Get());
}

void WebScreen::UpdateProject(std::shared_ptr<const Project> project)
{
    propertiesDirty_ = propertiesDirty_ || project->properties != project_->properties;
    project_ = std::move(project);
    if (Interactive())
        web_->put_IsMuted(project_->muted || project_->music.OverridesPageAudio());
    if (!propertiesDirty_ || !ready || plan.suspended)
        return;
    const auto script = L"window.__atriumWall.props(" + project_->properties + L")";
    if (SUCCEEDED(web_->ExecuteScript(script.c_str(), nullptr)))
        propertiesDirty_ = false;
}

void WebScreen::ScheduleFrame(bool ac, bool pause, const std::vector<RECT>& windows)
{
    if (!ready && !Released())
        return;
    if (!pause)
        coverage = CoveredPercent(screen.work, windows);
    const Schedule next = policy_.Update(coverage, ac, pause, GetTickCount64());
    if (Released()) {
        plan = next; // Still track occlusion while no browser exists.
        return;
    }
    if (plan == next) {
        if (plan.suspended && !frozen && freezeAttempts_ < 3 && GetTickCount64() >= retryAt_)
            Freeze();
        return;
    }
    if (Interactive() && next.mode == Mode::Eco)
        SendInput(L"leave", {});
    const bool alreadyPaused = plan.suspended && next.suspended;
    plan = next;
    if (!alreadyPaused)
        ApplyPolicy();
    Signal();
}

void WebScreen::ApplyPolicy()
{
    ++transition_;
    freezeAttempts_ = 0;
    if (!plan.suspended) {
        web_->Resume();
        controller_->put_IsVisible(TRUE);
        suspended = false;
        frozen = false;
        still_.Reset();
        if (propertiesDirty_)
            UpdateProject(project_);
    }
    web_->put_IsMuted(project_->muted || project_->music.OverridesPageAudio() || plan.suspended || plan.mode == Mode::Eco);
    const std::wstring script = L"window.__atriumWall.rate(" + std::to_wstring(plan.fps) + L")";
    web_->ExecuteScript(script.c_str(), nullptr);
    if (plan.suspended) {
        if (still_)
            CommitFreeze();
        else
            Freeze();
    }
}

void WebScreen::Freeze()
{
    // Keep the uncovered part of the desktop visible even when the controller is suspended.
    // A device transition can cancel a capture. Bound retries and ignore any late frame.
    ++transition_;
    ++freezeAttempts_;
    retryAt_ = GetTickCount64() + 3500;
    ComPtr<IStream> stream;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream)))
        return;
    const auto epoch = transition_;
    web_->CapturePreview(COREWEBVIEW2_CAPTURE_PREVIEW_IMAGE_FORMAT_JPEG, stream.Get(),
                         Callback<ICoreWebView2CapturePreviewCompletedHandler>([weak = weak_from_this(), epoch, stream](HRESULT result) -> HRESULT {
                             auto self = weak.lock();
                             if (!self || self->transition_ != epoch || FAILED(result))
                                 return S_OK;
                             // Do not pin a second 4K surface for the duration of the pause.
                             if (WithSnapshot(stream.Get(), [](Gdiplus::Bitmap&) {})) {
                                 self->still_ = stream;
                                 self->CommitFreeze();
                             }
                             return S_OK;
                         }).Get());
}

void WebScreen::CommitFreeze()
{
    const auto epoch = transition_;
    frozen = true;
    controller_->put_IsVisible(FALSE);
    RedrawWindow(window_, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
    Signal();
    web_->TrySuspend(Callback<ICoreWebView2TrySuspendCompletedHandler>([weak = weak_from_this(), epoch](HRESULT hr, BOOL success) -> HRESULT {
                         if (auto self = weak.lock(); self && self->web_) {
                             if (!self->plan.suspended) {
                                 self->web_->Resume();
                                 self->controller_->put_IsVisible(TRUE);
                             } else if (self->transition_ == epoch) {
                                 self->suspended = SUCCEEDED(hr) && success;
                                 self->Signal();
                             }
                         }
                         return S_OK;
                     }).Get());
}

void WebScreen::SendAudio(const std::wstring& script)
{
    if (Interactive())
        web_->ExecuteScript(script.c_str(), nullptr);
}

void WebScreen::SendInput(const wchar_t* kind, POINT pos, int delta)
{
    if (!Interactive())
        return;
    const auto& r = screen.bounds;
    const bool leave = !wcscmp(kind, L"leave");
    const auto x = leave ? 0.0 : static_cast<double>(pos.x - r.left) / (r.right - r.left);
    const auto y = leave ? 0.0 : static_cast<double>(pos.y - r.top) / (r.bottom - r.top);
    const std::wstring script =
        std::wstring(L"window.__atriumWall.input('") + kind + L"'," + std::to_wstring(x) + L"," + std::to_wstring(y) + L"," + std::to_wstring(delta) + L")";
    web_->ExecuteScript(script.c_str(), nullptr);
}
} // namespace atrium::wallpaper
