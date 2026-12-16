#pragma once

#include "music.h"

#include <ole2.h>
#include <WebView2.h>
#include <wrl.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Data.Json.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace atrium::wallpaper {

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;
namespace json = winrt::Windows::Data::Json;

constexpr UINT NotifyMusicState = WM_APP + 613;

struct PlaybackSnapshot {
    bool active = false;
    bool playing = false;
    bool pausedByUser = false;
    bool pausedByPolicy = false;
    int trackIndex = -1;
    int trackCount = 0;
    std::wstring title;
    std::wstring artist;
    std::wstring path;
    std::wstring format;
    double currentTime = 0.0;
    double duration = 0.0;
    double volume = 0.65;
    LoopMode loopMode = LoopMode::List;
    bool playWhenCovered = false;
    bool showInIsland = true;
    MusicSource source = MusicSource::Builtin;
};

class BgmPlayer : public std::enable_shared_from_this<BgmPlayer> {
public:
    explicit BgmPlayer(HWND control);
    ~BgmPlayer();

    BgmPlayer(const BgmPlayer&) = delete;
    BgmPlayer& operator=(const BgmPlayer&) = delete;

    void Configure(const MusicConfig& cfg, std::vector<MusicTrack> tracks, bool allowed);
    HRESULT Start(ICoreWebView2Environment* environment);
    void SetPolicyAllowed(bool allowed);
    bool HandleCommand(const json::JsonObject& cmd);
    void ReleaseRenderer();

    bool ActiveController() const { return controller_ != nullptr; }
    bool Starting() const { return starting_; }
    bool PausedByUser() const { return pausedByUser_; }
    bool Playing() const { return playing_; }
    PlaybackSnapshot Snapshot() const;

private:
    static LRESULT CALLBACK WindowProc(HWND hwnd, UINT msg, WPARAM w, LPARAM l);
    HRESULT Initialize(ICoreWebView2Controller* controller);
    void InstallPolicy();
    HRESULT ProvideResource(ICoreWebView2WebResourceRequestedEventArgs* args);
    void OnLoaded();
    void OnWebMessage(std::wstring_view message);
    void PushPlaylistToPage();
    void ApplyAllowedToPage();
    void SendJsCommand(std::wstring_view op, std::wstring_view valueJson = L"null");
    void Signal() const;
    static std::wstring EscapeJsString(std::wstring_view text);

    HWND control_{};
    HWND window_{};
    ComPtr<ICoreWebView2Environment> environment_;
    ComPtr<ICoreWebView2Controller> controller_;
    ComPtr<ICoreWebView2_22> web_;

    MusicConfig config_;
    std::vector<MusicTrack> tracks_;
    uint64_t generation_ = 1;
    bool starting_ = false;
    bool ready_ = false;
    bool allowed_ = false;
    bool pausedByUser_ = false;
    bool playing_ = false;
    int currentIndex_ = 0;
    double currentTime_ = 0.0;
    double duration_ = 0.0;
    fs::path savedTrackPath_;
    double savedTime_ = 0.0;
};

} // namespace atrium::wallpaper
