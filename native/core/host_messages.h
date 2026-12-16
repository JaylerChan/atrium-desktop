// AtriumCoreHost window messages shared by main.cpp and settings_server.h.
#pragma once

#include <windows.h>

#include <string>

namespace atrium {

// The outcome of one outgoing QuickDrop transfer, posted to the host thread so the island can say
// what happened without the transfer thread touching any window.
struct QuickDropSendResult {
    std::wstring alias;
    size_t files = 0;
    std::wstring error;
};

// Effective settings changed; lParam unused, host reads SettingsServer::Current().
constexpr UINT WM_ATRIUM_SETTINGS = WM_APP + 1;
constexpr UINT WM_TRAY = WM_APP + 2;
constexpr UINT WM_OPEN_SETTINGS = WM_APP + 3; // sent by a second Atrium.exe
constexpr UINT WM_CATALOG = WM_APP + 4;       // the app catalog has news
constexpr UINT WM_NOTICE = WM_APP + 5;        // lParam: Notice* from the listener thread
constexpr UINT WM_TRAY_ICONS = WM_APP + 6;    // the tray model has read the icons
constexpr UINT WM_VOLUME = WM_APP + 7;        // the default playback device's volume changed
// Sent by the pipe thread: WidgetKind in wParam, WidgetSize in lParam (scalars).
constexpr UINT WM_ATRIUM_ADD_WIDGET = WM_APP + 9;
constexpr UINT WM_STATUS = WM_APP + 10;       // lParam: SystemStatus*, read off the UI thread
// Background package is validated and ready; also posted cross-process as 0x8000 + 11 by settings/Atrium.Settings/ReleaseInstaller.cs.
constexpr UINT WM_UPDATE_READY = WM_APP + 11;
constexpr UINT WM_WIN_KEY = WM_APP + 12;      // Windows key alone (0, winKeyStart) or Win + 1..9, 0 (1..10, winNumbers)
constexpr UINT WM_USB = WM_APP + 13;          // the device worker has queued removal notices
constexpr UINT WM_IME_STATE = WM_APP + 20;    // the input method may have changed (ImeWatcher)
constexpr UINT WM_BADGES = WM_APP + 21;       // an app's unread badge count changed (WeChatSource)
constexpr UINT WM_ATRIUM_SERVER_READY = WM_APP + 22; // settings server pipe is listening and Ready() is true
constexpr UINT WM_ATRIUM_AGENT_DRAG_OVER = WM_APP + 23;
constexpr UINT WM_ATRIUM_AGENT_DRAG_LEAVE = WM_APP + 24;
constexpr UINT WM_ATRIUM_AGENT_DROP_FILES = WM_APP + 25;
// Posted by the pipe thread (pick-apps): Launchpad chooses apps for the settings app. wParam: the pick's
// id (SettingsServer::FinishPick), lParam: for what (PickPurpose).
constexpr UINT WM_ATRIUM_PICK_APPS = WM_APP + 26;
enum class PickPurpose { MenuBar, Stage };
constexpr UINT WM_LISTENER_ACCESS = WM_APP + 27; // wParam 1: NotificationListener access is Allowed
constexpr UINT WM_ATRIUM_OPEN_TRANSLATE = WM_APP + 28; // Pipe request to open/toggle quick translator
constexpr UINT WM_ATRIUM_OPEN_CLIPBOARD = WM_APP + 29; // Pipe request to open/toggle clipboard popup
constexpr UINT WM_ATRIUM_AGENT_UPDATE = WM_APP + 30;   // Background agent scanner/hook update
constexpr UINT WM_ATRIUM_MAIL_UPDATE = WM_APP + 31;    // Background mail poll update
constexpr UINT WM_ATRIUM_MAIL_NOTICE = WM_APP + 32;    // MailMessage* posted to post a notification card/banner
constexpr UINT WM_ATRIUM_CLIP_CHANGED = WM_APP + 33;   // Clipboard store count changed
constexpr UINT WM_ATRIUM_OPEN_SCREENSHOT = WM_APP + 34; // Pipe request to start Alt+Shift+A screenshot overlay
constexpr UINT WM_ATRIUM_OPEN_WORKSPACE = WM_APP + 35;  // Pipe request to open Todo/Notes/Timers workspace
constexpr UINT WM_ATRIUM_OPEN_MEMCLEAN = WM_APP + 36;   // Pipe request to toggle/open Liquid Glass Memory Cleaner panel
constexpr UINT WM_ATRIUM_MEMCLEAN_RUN = WM_APP + 37;    // Pipe request to trigger Smart/Deep memory clean (wParam: 0=Smart, 1=Deep)
constexpr UINT WM_ATRIUM_MEMCLEAN_DONE = WM_APP + 38;   // Background clean worker finished (lParam = MemoryCleanResult*)
constexpr UINT WM_ATRIUM_IME_CARET = WM_APP + 39;       // Background caret probe result (lParam = CaretSample*)
constexpr UINT WM_ATRIUM_IME_TRIGGER = WM_APP + 40;     // IME assistant rule/RPC trigger action
constexpr UINT WM_ATRIUM_IME_RPC_SYNC = WM_APP + 41;    // Reload & apply IME assistant config on UI thread
constexpr UINT WM_ATRIUM_QUICKDROP_FILES = WM_APP + 42; // QuickDrop received files (lParam = std::vector<std::wstring>*)
constexpr UINT WM_ATRIUM_QUICKDROP_SENT = WM_APP + 43;  // QuickDrop outgoing transfer ended (lParam = QuickDropSendResult*)
constexpr UINT WM_ATRIUM_QUICKDROP_APPROVAL = WM_APP + 44; // QuickDrop incoming transfer waiting for user accept/decline
constexpr UINT WM_ATRIUM_FREEZE_CHANGED = WM_APP + 45;     // ProcessFreezer frozen state changed
inline constexpr int kHotkeyStageFreeze = 0x5460;

} // namespace atrium
