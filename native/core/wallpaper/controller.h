#pragma once
#include <string>
#include <string_view>

namespace atrium::wallpaper {

inline std::wstring QuoteLaunchArg(std::wstring_view arg)
{
    std::wstring out(1, L'"');
    size_t bs = 0;
    for (wchar_t ch : arg) {
        if (ch == L'\\') {
            ++bs;
        } else {
            out.append(ch == L'"' ? bs * 2 + 1 : bs, L'\\');
            out.push_back(ch);
            bs = 0;
        }
    }
    return out.append(bs * 2, L'\\') + L'"';
}

inline bool BuildSettingsLaunchParameters(
    std::wstring_view action,
    std::wstring_view sourcePath,
    std::wstring_view valuesJson,
    bool muted,
    bool spectrum,
    std::wstring_view musicFilePath,
    std::wstring_view dataDirArgs,
    std::wstring& parametersOut,
    std::wstring& errorOut)
{
    parametersOut.clear();
    errorOut.clear();

    const bool isApply = action == L"--apply";
    const bool isMusicCmd = action == L"--music-cmd";
    const bool allowed = isApply || isMusicCmd || action == L"--stop" || action == L"--pause" || action == L"--resume";
    if (!allowed) {
        errorOut = L"Unsupported wallpaper action.";
        return false;
    }

    auto hasControlChars = [](std::wstring_view text) {
        return text.find_first_of(std::wstring_view(L"\0\r\n", 3)) != std::wstring_view::npos;
    };
    if (hasControlChars(sourcePath) || hasControlChars(valuesJson) || hasControlChars(musicFilePath)) {
        errorOut = L"Invalid wallpaper argument.";
        return false;
    }

    std::wstring params(action);
    if (isApply) {
        if (sourcePath.empty() || sourcePath.size() > 4096) {
            errorOut = L"Choose a web project.json or HTML file.";
            return false;
        }
        const std::wstring_view effectiveValues = valuesJson.empty() ? std::wstring_view(L"{}") : valuesJson;
        params.push_back(L' ');
        params += QuoteLaunchArg(sourcePath);
        params += L" --values ";
        params += QuoteLaunchArg(effectiveValues);
        if (muted)
            params += L" --mute";
        if (spectrum)
            params += L" --spectrum";
        if (!musicFilePath.empty()) {
            params += L" --music-file ";
            params += QuoteLaunchArg(musicFilePath);
        }
    } else if (isMusicCmd) {
        if (valuesJson.empty() || valuesJson.size() > 4096) {
            errorOut = L"Invalid wallpaper music command.";
            return false;
        }
        params.push_back(L' ');
        params += QuoteLaunchArg(valuesJson);
    }

    if (!dataDirArgs.empty()) {
        if (dataDirArgs.front() != L' ')
            params.push_back(L' ');
        params += dataDirArgs;
    }

    if (params.size() > 30000) {
        errorOut = L"The wallpaper configuration is too large.";
        return false;
    }

    parametersOut = std::move(params);
    return true;
}

inline bool BuildSettingsLaunchParameters(
    std::wstring_view action,
    std::wstring_view sourcePath,
    std::wstring_view valuesJson,
    bool muted,
    bool spectrum,
    std::wstring_view dataDirArgs,
    std::wstring& parametersOut,
    std::wstring& errorOut)
{
    return BuildSettingsLaunchParameters(action, sourcePath, valuesJson, muted, spectrum, L"", dataDirArgs, parametersOut, errorOut);
}

void RestoreIfEnabled();
void StopForExit();
bool ExecuteFromSettings(
    const std::wstring& action,
    const std::wstring& sourcePath,
    const std::wstring& valuesJson,
    bool muted,
    bool spectrum,
    std::wstring& errorOut,
    const std::wstring& musicFilePath = L"");
bool ExecuteMusicCommand(const std::wstring& cmdJson, std::wstring& errorOut);
bool PostMusicCommandToRunningHost(const std::wstring& cmdJson);
} // namespace atrium::wallpaper
