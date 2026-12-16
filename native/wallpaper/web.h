#pragma once

#include "desktop.h"
#include "policy.h"
#include <ole2.h>
#include <WebView2.h>
#include <wrl.h>
#include <objidl.h>
#include <gdiplus.h>
#include "project.h"
#include <memory>

namespace Gdiplus {
class Bitmap;
}

namespace atrium::wallpaper {
using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;
constexpr UINT NotifyState = WM_APP + 610;
constexpr UINT NotifyError = WM_APP + 611;
constexpr UINT Rebuild = WM_APP + 612;

class WebScreen : public std::enable_shared_from_this<WebScreen> {
public:
    WebScreen(HWND control, Screen display, std::shared_ptr<const Project> project);
    ~WebScreen();
    HRESULT Start(const Desktop& desktop, ICoreWebView2Environment* environment);
    void ReleaseRenderer();
    bool Released() const { return frozen && !web_; }
    ULONGLONG SnapshotBytes() const;
    void ScheduleFrame(bool ac, bool pause, const std::vector<RECT>& windows);
    void SendAudio(const std::wstring& script);
    void SendInput(const wchar_t* kind, POINT position, int delta = 0);
    void CheckPage();
    void UpdateProject(std::shared_ptr<const Project> project);
    void WritePreview(const fs::path& target);
    bool Interactive() const { return ready && !plan.suspended && plan.mode == Mode::Immersive; }
    bool Alive() const { return IsWindow(window_); }
    const Screen screen;
    bool ready = false, frozen = false, suspended = false;
    int coverage = 0;
    Schedule plan{};
    std::wstring diagnostics;
    HWND Window() const { return window_; }

private:
    static LRESULT CALLBACK WindowProc(HWND hwnd, UINT msg, WPARAM w, LPARAM l);
    HRESULT Initialize(ICoreWebView2Controller* controller);
    void InstallPolicy();
    HRESULT ProvideLocalResource(ICoreWebView2WebResourceRequestedEventArgs* args);
    void OnLoaded();
    void Freeze();
    void CommitFreeze();
    void ApplyPolicy();
    void Error(HRESULT hr) const;
    void Signal() const;
    HWND control_, window_{};
    std::shared_ptr<const Project> project_;
    Policy policy_;
    ComPtr<ICoreWebView2Environment> environment_;
    ComPtr<ICoreWebView2Controller> controller_;
    ComPtr<ICoreWebView2_22> web_;
    // Retain only the compressed CapturePreview stream between WM_PAINT calls.
    ComPtr<IStream> still_;
    unsigned transition_ = 0;
    bool firstNavigation_ = true;
    bool propertiesDirty_ = false;
    unsigned freezeAttempts_ = 0;
    ULONGLONG retryAt_ = 0;
};
} // namespace atrium::wallpaper
