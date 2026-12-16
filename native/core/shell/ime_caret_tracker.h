// Non-invasive multi-engine caret locator (GUI / UIA / WPF / MSAA / ACC / optional JAB).
// Strictly zero remote-thread shellcode injection. Event-driven wake via OBJID_CARET WinEvent + on-demand probe.
#pragma once

#include "shell/ime_assistant_config.h"
#include "shell/ime_rules.h"

#include <windows.h>

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace atrium {

struct CaretSample {
    HWND foreground = nullptr;
    HWND focus = nullptr;
    RECT rect{};
    std::wstring engine; // "GUI" | "UIA" | "WPF" | "MSAA" | "ACC" | "JAB"
    bool valid = false;
};

struct ResolvedCaretChain {
    std::vector<std::wstring> engines;
    std::vector<POINT> engineOffsets;
};

ResolvedCaretChain ResolveCaretChainForWindow(const WindowContext& ctx, const ImeSymbolConfig& cfg);

class ImeCaretTracker {
public:
    ImeCaretTracker(HWND notifyWindow, UINT notifyMessage);
    ~ImeCaretTracker();

    ImeCaretTracker(const ImeCaretTracker&) = delete;
    ImeCaretTracker& operator=(const ImeCaretTracker&) = delete;

    void SetActive(bool active);
    void RequestProbe(const WindowContext& ctx, const ImeSymbolConfig& cfg);
    void Shutdown();

    // Fast synchronous Win32 GUI caret check (usable on any thread without COM).
    static bool TryGuiCaret(HWND focus, RECT& outRect);

private:
    struct ProbeRequest {
        WindowContext ctx;
        ResolvedCaretChain chain;
        bool jabEnabled = false;
        uint64_t seq = 0;
    };

    static void CALLBACK OnCaretWinEvent(HWINEVENTHOOK hook, DWORD event, HWND hwnd, LONG idObject, LONG idChild, DWORD thread, DWORD time);
    void WorkerLoop();

    HWND notifyWindow_ = nullptr;
    UINT notifyMessage_ = 0;

    std::atomic<bool> active_{false};
    std::atomic<bool> stop_{false};
    std::mutex mutex_;
    std::condition_variable cv_;
    bool hasPending_ = false;
    ProbeRequest pending_{};
    ProbeRequest lastRequest_{};
    uint64_t seqCounter_ = 0;

    HWINEVENTHOOK caretEventHook_ = nullptr;
    std::thread worker_;
};

} // namespace atrium
