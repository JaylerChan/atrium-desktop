#include "wallpaper/controller.h"
#include "wallpaper/control.h"
#include "app_launch.h"
#include "log.h"
#include "settings.h"
#include "shell/shell_launch.h"

#include <fstream>
#include <winrt/base.h>

namespace atrium::wallpaper {

void RestoreIfEnabled()
{
    const auto dir = DataDirectory();
    if (dir.empty() || Controller(dir) || GetFileAttributesW((dir + L"\\Wallpaper\\enabled").c_str()) == INVALID_FILE_ATTRIBUTES)
        return;
    LaunchRequest request;
    request.target = ExeDir() + L"\\Atrium.Wallpaper.exe";
    request.parameters = L"--restore" + DataDirectoryArgs();
    request.privilege = LaunchPrivilege::RequireMedium;
    request.show = SW_HIDE;
    ShellLaunchAsync(std::move(request));
}

void StopForExit()
{
    if (const auto window = Controller(DataDirectory()))
        PostMessageW(window, Shutdown, 0, 0);
}

bool ExecuteFromSettings(
    const std::wstring& action,
    const std::wstring& sourcePath,
    const std::wstring& valuesJson,
    bool muted,
    bool spectrum,
    std::wstring& errorOut,
    const std::wstring& musicFilePath)
{
    std::wstring parameters;
    if (!BuildSettingsLaunchParameters(action, sourcePath, valuesJson, muted, spectrum, musicFilePath, DataDirectoryArgs(), parameters, errorOut))
        return false;

    const std::wstring target = ExeDir() + L"\\Atrium.Wallpaper.exe";
    const DWORD attrs = GetFileAttributesW(target.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        errorOut = L"Could not start wallpaper host.";
        return false;
    }

    LaunchRequest request;
    request.target = target;
    request.workingDirectory = ExeDir();
    request.parameters = std::move(parameters);
    request.kind = LaunchTargetKind::Executable;
    request.privilege = LaunchPrivilege::RequireMedium;
    request.show = SW_HIDE;
    request.captureProcess = true;

    const LaunchResult launch = ShellLaunch(request, 3500);
    if (launch.outcome != LaunchOutcome::Succeeded) {
        if (launch.process)
            CloseHandle(launch.process);
        if (launch.error == ERROR_ELEVATION_REQUIRED || launch.error == ERROR_ACCESS_DENIED) {
            errorOut = L"Please check the file and run Settings without administrator privileges.";
        } else {
            errorOut = L"Could not start wallpaper host.";
        }
        Log(L"wallpaper: settings launch failed for %s (err=%lu)", action.c_str(), launch.error);
        return false;
    }

    if (launch.process) {
        const DWORD wait = WaitForSingleObject(launch.process, 650);
        DWORD exitCode = 0;
        const bool exited = wait == WAIT_OBJECT_0 && GetExitCodeProcess(launch.process, &exitCode);
        CloseHandle(launch.process);
        if (exited && exitCode != 0) {
            Log(L"wallpaper: host %s exited with code %lu", action.c_str(), exitCode);
            if (exitCode == 5)
                errorOut = L"Please check the file and run Settings without administrator privileges.";
            else if (exitCode == 2 || exitCode == 6)
                errorOut = L"The wallpaper could not be loaded.";
            else
                errorOut = L"Could not start wallpaper host.";
            return false;
        }
    }
    Log(L"wallpaper: settings exec %s ok", action.c_str());
    return true;
}

bool ExecuteMusicCommand(const std::wstring& cmdJson, std::wstring& errorOut)
{
    if (PostMusicCommandToRunningHost(cmdJson))
        return true;
    return ExecuteFromSettings(L"--music-cmd", L"", cmdJson, false, false, errorOut);
}

bool PostMusicCommandToRunningHost(const std::wstring& cmdJson)
{
    const std::wstring dir = DataDirectory();
    if (dir.empty())
        return false;
    const HWND window = Controller(dir);
    if (!window)
        return false;
    const std::wstring profile = dir + L"\\Wallpaper";
    CreateDirectoryW(profile.c_str(), nullptr);
    const std::wstring cmdPath = profile + L"\\music_cmd.json";
    const std::wstring tmpPath = cmdPath + L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
    {
        std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
        if (!out)
            return false;
        out << winrt::to_string(cmdJson);
        out.close();
        if (!out || !MoveFileExW(tmpPath.c_str(), cmdPath.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            DeleteFileW(tmpPath.c_str());
            return false;
        }
    }
    return PostMessageW(window, MusicAction, 0, 0) != FALSE;
}
} // namespace atrium::wallpaper
