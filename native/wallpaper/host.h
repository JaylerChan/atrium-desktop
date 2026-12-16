#pragma once
#include "bgm_player.h"
#include "input.h"
#include "spectrum.h"

namespace atrium::wallpaper {
class Host {
public:
    explicit Host(fs::path profile) : profile_(std::move(profile)) {}
    int Run(const std::wstring& selection);

private:
    static LRESULT CALLBACK Dispatch(HWND window, UINT msg, WPARAM w, LPARAM l);
    LRESULT Handle(UINT msg, WPARAM w, LPARAM l);
    void BeginEnvironment();
    void Recreate(bool wake = false);
    void Tick();
    void SaveState(const wchar_t* state, HRESULT hr = S_OK);
    void Change(const std::wstring& selection);
    void Unload();
    void ConfigureAudio(bool visible);
    void DeliverAudio();
    void SyncBgm();
    void HandleMusicCommand();
    bool BgmAllowed() const;
    void Stop(int code);
    const wchar_t* phase_ = L"start";
    HWND control_{};
    fs::path profile_;
    unsigned shellRestart_{};
    Desktop desktop_{};
    ReleaseDelay release_;
    ReleaseDelay bgmRelease_;
    bool creating_ = false;
    DesktopInput input_;
    std::unique_ptr<PlaybackSpectrum> audio_;
    std::shared_ptr<BgmPlayer> bgm_;
    std::vector<MusicTrack> resolvedTracks_;
    ComPtr<ICoreWebView2Environment> environment_;
    std::vector<std::shared_ptr<WebScreen>> views_;
    std::shared_ptr<Project> project_;
    std::wstring selection_, lastStatus_;
    bool manual_ = false, locked_ = false, off_ = false, active_ = false, closing_ = false;
    ULONGLONG started_{}, allowPauseAfter_{};
    HPOWERNOTIFY displayNotification_{};
};
} // namespace atrium::wallpaper
