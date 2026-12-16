// Borderless always-on-top scalable desktop pin windows (贴图) for cropped screenshots,
// OCR text extraction, and in-place layout-preserving translated overlays.
#pragma once

#include "settings.h"

#include <windows.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

namespace atrium {

class PinManager {
public:
    using TranslateProgressFn = std::function<void(const std::wstring& accumulated, bool done, bool ok, const std::wstring& err)>;
    using TranslateRequestFn = std::function<void(const std::wstring& prompt, TranslateProgressFn onProgress)>;

    explicit PinManager(HINSTANCE instance);
    ~PinManager();
    PinManager(const PinManager&) = delete;
    PinManager& operator=(const PinManager&) = delete;

    std::function<void(const std::wstring& ocrText, const std::wstring& err)> onOcrReady;
    std::function<void(const std::wstring& text)> onSendToTranslate;
    TranslateRequestFn onTranslatePrompt;

    void Apply(const Settings& s);
    void CreatePin(std::vector<uint8_t> topDownBgra, int width, int height, POINT screenPos);
    void CreateTranslatePin(std::vector<uint8_t> topDownBgra, int width, int height, POINT screenPos);
    void SetWheelOpacity(bool enabled) { wheelOpacity_ = enabled; }
    void CloseAll();
    void Shutdown();

    template <class T>
    void PostOwnedIfAlive(HWND target, UINT msg, std::unique_ptr<T> payload)
    {
        if (!target || !payload)
            return;
        std::lock_guard lk(liveMu_);
        if (!liveHwnds_.contains(target))
            return;
        if (PostMessageW(target, msg, 0, reinterpret_cast<LPARAM>(payload.get())))
            (void)payload.release();
    }

private:
    struct PinWindow;
    void DestroyPin(PinWindow* pin);
    void UnregisterLiveHwnd(HWND hwnd);

    HINSTANCE instance_ = nullptr;
    bool shutdown_ = false;
    bool wheelOpacity_ = true;
    std::wstring targetLang_ = L"auto";
    std::vector<std::unique_ptr<PinWindow>> pins_;
    std::mutex liveMu_;
    std::unordered_set<HWND> liveHwnds_;
};

} // namespace atrium
