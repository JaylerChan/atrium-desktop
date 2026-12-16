#include "host.h"
#include "wallpaper/control.h"
#include <shellapi.h>
#include <shlobj.h>

namespace atrium::wallpaper {
namespace {
bool Elevated()
{
    HANDLE raw{};
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw))
        return true;
    winrt::handle token(raw);
    TOKEN_ELEVATION elevation{};
    DWORD size = 0;
    return !GetTokenInformation(token.get(), TokenElevation, &elevation, sizeof(elevation), &size) || elevation.TokenIsElevated;
}

bool SameHost(HWND window)
{
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    winrt::handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    wchar_t remote[2048]{}, local[2048]{};
    DWORD n = static_cast<DWORD>(std::size(remote));
    return process && QueryFullProcessImageNameW(process.get(), 0, remote, &n) && GetModuleFileNameW(nullptr, local, static_cast<DWORD>(std::size(local))) &&
           !_wcsicmp(remote, local);
}

int CommandLine()
{
    int count = 0;
    auto argv = CommandLineToArgvW(GetCommandLineW(), &count);
    if (!argv)
        return 2;
    std::vector<std::wstring> args(argv, argv + count);
    LocalFree(argv);
    if (args.size() < 2)
        return 2;
    fs::path data;
    std::wstring values = L"{}";
    std::wstring musicFile;
    std::wstring musicCmdJson;
    bool spectrum = false, muted = false;
    const auto& action = args[1];
    const bool apply = action == L"--apply";
    const bool musicCmd = action == L"--music-cmd";
    if ((apply || musicCmd) && args.size() < 3)
        return 2;
    if (musicCmd)
        musicCmdJson = args[2];
    for (size_t i = (apply || musicCmd) ? 3 : 2; i < args.size(); ++i) {
        if (args[i] == L"--development")
            continue;
        if (apply && args[i] == L"--mute") {
            muted = true;
            continue;
        }
        if (apply && args[i] == L"--spectrum") {
            spectrum = true;
            continue;
        }
        if (apply && args[i] == L"--music-file" && i + 1 < args.size())
            musicFile = args[++i];
        else if (args[i] == L"--data-dir" && i + 1 < args.size())
            data = args[++i];
        else if (apply && args[i] == L"--values" && i + 1 < args.size())
            values = args[++i];
        else
            return 2;
    }
    if (data.empty()) {
        PWSTR base = nullptr;
        winrt::check_hresult(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &base));
        data = fs::path(base) / L"Atrium";
        CoTaskMemFree(base);
    }
    if (!data.is_absolute() || data.native().starts_with(L"\\\\"))
        return 2;
    data = data.lexically_normal();
    const auto profile = data / L"Wallpaper";
    const std::wstring mutexName = L"Local\\" + ChannelName(data.native());
    winrt::handle owner(CreateMutexW(nullptr, FALSE, mutexName.c_str()));
    const bool existing = GetLastError() == ERROR_ALREADY_EXISTS;
    if (!owner)
        return 5;
    auto window = Controller(data.native());
    if (existing && !window) {
        for (int i = 0; i < 30 && !window; ++i) {
            Sleep(50);
            window = Controller(data.native());
        }
        if (!window)
            return 4;
    }
    if (window && !SameHost(window))
        return 6;
    auto send = [&](Command message) {
        DWORD_PTR response = 0;
        return window && SendMessageTimeoutW(window, message, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 3000, &response) && response ? 0 : 3;
    };
    if (action == L"--stop") {
        if (!window) {
            DeleteFileW((profile / L"enabled").c_str());
            return 0;
        }
        return send(Disable);
    }
    if (action == L"--pause")
        return send(Pause);
    if (action == L"--resume" && window)
        return send(Resume);
    if (action == L"--status")
        return send(Report);
    if (action == L"--preview")
        return send(Preview);
    if (action == L"--shutdown")
        return window ? send(Shutdown) : 0;
    if (musicCmd) {
        json::JsonObject cmdObj{nullptr};
        if (!json::JsonObject::TryParse(musicCmdJson, cmdObj))
            return 2;
        if (!window)
            return cmdObj.GetNamedString(L"op", L"") == L"reload-library" ? 0 : 3;
        fs::create_directories(profile);
        SaveText(profile / L"music_cmd.json", std::wstring(cmdObj.Stringify()), false);
        return send(MusicAction);
    }
    if (!apply && action != L"--restore" && action != L"--resume")
        return 2;
    if (action == L"--restore" && (window || !fs::exists(profile / L"enabled")))
        return 0;
    if (Elevated())
        return 5;
    std::wstring musicJson;
    if (apply && !musicFile.empty()) {
        fs::path mf = fs::path(musicFile).lexically_normal();
        if (!mf.is_absolute() || mf.native().starts_with(L"\\\\") || !fs::is_regular_file(mf) ||
            (GetFileAttributesW(mf.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
            return 2;
        json::JsonObject mfObj{nullptr};
        if (json::JsonObject::TryParse(ReadText(mf), mfObj)) {
            if (mfObj.HasKey(L"music") && mfObj.GetNamedValue(L"music").ValueType() == json::JsonValueType::Object)
                musicJson = std::wstring(mfObj.GetNamedObject(L"music").Stringify());
            else if (mfObj.HasKey(L"source"))
                musicJson = std::wstring(mfObj.Stringify());
        }
    }
    // The same serialized request is used for first launch, hot updates and restore.
    const auto selection = apply ? MakeSelection(args[2], values, spectrum, muted, musicJson) : ReadText(profile / L"selection.json");
    if (window) {
        SaveText(profile / L"request.json", selection);
        return send(Reload);
    }
    fs::create_directories(profile);
    Host host(profile);
    return host.Run(selection);
}
} // namespace
} // namespace atrium::wallpaper

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    winrt::init_apartment(winrt::apartment_type::single_threaded);
    Gdiplus::GdiplusStartupInput options;
    ULONG_PTR gdiplus = 0;
    if (Gdiplus::GdiplusStartup(&gdiplus, &options, nullptr) != Gdiplus::Ok)
        return 1;
    int result = 2;
    try {
        result = atrium::wallpaper::CommandLine();
    } catch (...) {
        OutputDebugStringW(L"Atrium Wallpaper: invalid configuration or local file\n");
    }
    Gdiplus::GdiplusShutdown(gdiplus);
    winrt::uninit_apartment();
    return result;
}
