// Shared OLE DoDragDrop helpers (text, file lists, image files) and data directory path helper.
#pragma once

#include <windows.h>

#include <string>
#include <vector>

namespace atrium {

// Parent directory of settings.json (e.g. %LOCALAPPDATA%\Atrium or portable data dir).
std::wstring AtriumDataDir();

// Starts a synchronous OLE drag-drop operation from the UI thread (calls ReleaseCapture if needed).
// Returns true if Drop occurred or DoDragDrop completed cleanly.
bool StartTextDrag(HWND owner, const std::wstring& text);
bool StartFilesDrag(HWND owner, const std::vector<std::wstring>& paths);
bool StartImageFileDrag(HWND owner, const std::wstring& pngPath);

} // namespace atrium
