#pragma once

#include "music.h"
#include <windows.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Data.Json.h>
#include <filesystem>
#include <string>
#include <optional>

namespace atrium::wallpaper {
namespace fs = std::filesystem;
namespace json = winrt::Windows::Data::Json;

struct Project {
    fs::path source;
    fs::path entry;
    std::wstring properties = L"{}";
    std::wstring origin;
    std::wstring PageUrl() const { return origin + L"page.html"; }
    bool muted = false;
    bool audio = false;
    bool standalone = false;
    MusicConfig music;
};
std::wstring ReadText(const fs::path& path);
void SaveText(const fs::path& path, std::wstring_view data, bool durable = true);
std::wstring MakeSelection(const fs::path& path, const std::wstring& values, bool spectrum, bool muted, const std::wstring& musicJson = L"");
Project LoadSelection(const std::wstring& selection);
std::optional<fs::path> ResourcePath(const Project& project, std::wstring relative);
std::wstring ContentType(const fs::path& file);
Project LoadProject(const fs::path& source, const std::wstring& values = L"{}");
} // namespace atrium::wallpaper
