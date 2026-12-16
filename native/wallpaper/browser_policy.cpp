#include "web.h"
#include <shlwapi.h>
#include <winrt/Windows.Foundation.h>

namespace atrium::wallpaper {
namespace {
constexpr wchar_t kPolicy[] = L"\r\nCache-Control: no-store\r\nX-Content-Type-Options: nosniff"
                              L"\r\nPermissions-Policy: camera=(), microphone=(), geolocation=(), clipboard-read=(), clipboard-write=(), display-capture=()"
                              L"\r\nContent-Security-Policy: default-src 'none'; script-src 'self' 'unsafe-inline'; style-src 'self' 'unsafe-inline'; "
                              L"img-src 'self' data: blob:; media-src 'self' data: blob:; font-src 'self' data:; connect-src 'self'; "
                              L"frame-src 'none'; object-src 'none'; form-action 'none'; base-uri 'none'; worker-src 'none'\r\n";
} // namespace

HRESULT WebScreen::ProvideLocalResource(ICoreWebView2WebResourceRequestedEventArgs* args)
{
    ComPtr<IStream> stream;
    std::wstring type;
    try {
        ComPtr<ICoreWebView2WebResourceRequest> request;
        winrt::check_hresult(args->get_Request(&request));
        LPWSTR uri = nullptr;
        winrt::check_hresult(request->get_Uri(&uri));
        const std::wstring url(uri);
        CoTaskMemFree(uri);
        if (url.starts_with(project_->origin)) {
            const auto encoded = url.substr(project_->origin.size());
            const auto name = winrt::Windows::Foundation::Uri::UnescapeComponent(encoded.substr(0, encoded.find_first_of(L"?#")));
            const auto relative = name == L"page.html" ? project_->entry.lexically_relative(project_->source.parent_path()) :
                                                         project_->entry.parent_path().lexically_relative(project_->source.parent_path()) / std::wstring(name);
            const auto path = ResourcePath(*project_, relative.lexically_normal().wstring());
            if (path) {
                type = ContentType(*path);
                SHCreateStreamOnFileEx(path->c_str(), STGM_READ | STGM_SHARE_DENY_WRITE, FILE_ATTRIBUTE_NORMAL, FALSE, nullptr, &stream);
            }
        }
    } catch (...) {
        stream.Reset();
    }
    ComPtr<ICoreWebView2WebResourceResponse> response;
    const std::wstring headers = L"Content-Type: " + (stream ? type : L"text/plain") + kPolicy;
    const HRESULT hr = environment_->CreateWebResourceResponse(stream.Get(), stream ? 200 : 403, stream ? L"OK" : L"Forbidden", headers.c_str(), &response);
    if (FAILED(hr)) {
        Error(hr);
        return hr;
    }
    return args->put_Response(response.Get());
}

void WebScreen::InstallPolicy()
{
    ComPtr<ICoreWebView2Settings> settings;
    winrt::check_hresult(web_->get_Settings(&settings));
    winrt::check_hresult(settings->put_AreHostObjectsAllowed(FALSE));
    winrt::check_hresult(settings->put_IsWebMessageEnabled(FALSE));
    winrt::check_hresult(settings->put_AreDefaultContextMenusEnabled(FALSE));
    winrt::check_hresult(settings->put_AreDefaultScriptDialogsEnabled(FALSE));
    winrt::check_hresult(settings->put_AreDevToolsEnabled(FALSE));
    winrt::check_hresult(settings->put_IsZoomControlEnabled(FALSE));
    EventRegistrationToken token{};
    winrt::check_hresult(web_->AddWebResourceRequestedFilterWithRequestSourceKinds(L"*", COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL,
                                                                                   COREWEBVIEW2_WEB_RESOURCE_REQUEST_SOURCE_KINDS_ALL));
    winrt::check_hresult(web_->add_WebResourceRequested(
        Callback<ICoreWebView2WebResourceRequestedEventHandler>([weak = weak_from_this()](ICoreWebView2*,
                                                                                          ICoreWebView2WebResourceRequestedEventArgs* args) -> HRESULT {
            if (const auto self = weak.lock())
                return self->ProvideLocalResource(args);
            return E_ABORT;
        }).Get(),
        &token));
    winrt::check_hresult(web_->add_NavigationStarting(
        Callback<ICoreWebView2NavigationStartingEventHandler>([weak = weak_from_this()](ICoreWebView2*,
                                                                                        ICoreWebView2NavigationStartingEventArgs* args) -> HRESULT {
            LPWSTR url = nullptr;
            const auto self = weak.lock();
            const bool allow = self && self->firstNavigation_ && SUCCEEDED(args->get_Uri(&url)) && url && self->project_->PageUrl() == url;
            CoTaskMemFree(url);
            if (allow)
                self->firstNavigation_ = false;
            return args->put_Cancel(!allow);
        }).Get(),
        &token));
    winrt::check_hresult(web_->add_FrameNavigationStarting(
        Callback<ICoreWebView2NavigationStartingEventHandler>([](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* args) {
            return args->put_Cancel(TRUE);
        }).Get(),
        &token));
    winrt::check_hresult(
        web_->add_NewWindowRequested(Callback<ICoreWebView2NewWindowRequestedEventHandler>([](ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs* args) {
                                         return args->put_Handled(TRUE);
                                     }).Get(),
                                     &token));
    winrt::check_hresult(
        web_->add_DownloadStarting(Callback<ICoreWebView2DownloadStartingEventHandler>([](ICoreWebView2*, ICoreWebView2DownloadStartingEventArgs* args) {
                                       return args->put_Cancel(TRUE);
                                   }).Get(),
                                   &token));
    winrt::check_hresult(web_->add_LaunchingExternalUriScheme(
        Callback<ICoreWebView2LaunchingExternalUriSchemeEventHandler>([](ICoreWebView2*, ICoreWebView2LaunchingExternalUriSchemeEventArgs* args) {
            return args->put_Cancel(TRUE);
        }).Get(),
        &token));
    winrt::check_hresult(web_->add_PermissionRequested(
        Callback<ICoreWebView2PermissionRequestedEventHandler>([](ICoreWebView2*, ICoreWebView2PermissionRequestedEventArgs* args) {
            return args->put_State(COREWEBVIEW2_PERMISSION_STATE_DENY);
        }).Get(),
        &token));
}
} // namespace atrium::wallpaper
