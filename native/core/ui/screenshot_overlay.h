// Alt+Shift+A fullscreen screenshot capture, annotation toolbar (Rect/Arrow/Pen/Mosaic/Highlight),
// Copy / Save PNG / Desktop Pin / Windows Offline OCR + shared OCR result popup.
#pragma once

#include "settings.h"
#include "ui/screenshot_pin.h"

#include <windows.h>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace atrium {

inline constexpr int kHotkeyScreenshot = 0x5303;     // Alt+Shift+A
inline constexpr int kHotkeyQuickPin = 0x5304;       // Alt+Shift+D
inline constexpr int kHotkeyQuickOcr = 0x5305;       // Alt+Shift+O
inline constexpr int kHotkeyQuickTranslate = 0x5306; // Alt+Shift+T

class ScreenshotOverlay {
public:
    ScreenshotOverlay(HINSTANCE instance, HWND hostHwnd, PinManager* pins);
    ~ScreenshotOverlay();
    ScreenshotOverlay(const ScreenshotOverlay&) = delete;
    ScreenshotOverlay& operator=(const ScreenshotOverlay&) = delete;

    std::function<void(const std::wstring& text)> onSendToTranslate;

    void Apply(const Settings& s);
    void Shutdown();
    bool HandleHotkey(WPARAM hotkeyId);
    enum class CaptureMode { Annotate = 0, QuickPin = 1, QuickOcr = 2, QuickTranslate = 3 };
    void StartCapture(CaptureMode mode = CaptureMode::Annotate);
    void ShowOcrResult(const std::wstring& text, const std::wstring& error);
    void ReloadLanguage();

private:
    enum class Tool { None, Rect, Arrow, Pen, Mosaic, Highlight };
    struct Annotation {
        Tool tool = Tool::None;
        COLORREF color = RGB(239, 68, 68);
        std::vector<POINT> pts; // screen-relative within virtual desktop [0..virtW, 0..virtH]
    };
    struct BtnHit {
        RECT rc{};
        std::wstring id;
    };

    void SyncHotkey();
    void UnregisterHotkey();
    bool CaptureVirtualDesktop();
    void FreeCaptureBitmaps();
    std::vector<uint8_t> RenderAnnotatedRegion(const RECT& r, int& outW, int& outH) const;
    void FinishCopy();
    void FinishPin();
    void FinishOcr();
    void FinishTranslate();
    void FinishSave();
    void Cancel();
    void PaintOverlay(HDC hdc);

    // OCR popup helpers
    void EnsureOcrWindow();
    void ApplyOcrTheme();

    static LRESULT CALLBACK OverlayProc(HWND hwnd, UINT m, WPARAM w, LPARAM l);
    static LRESULT CALLBACK OcrProc(HWND hwnd, UINT m, WPARAM w, LPARAM l);
    LRESULT HandleOverlayMsg(UINT m, WPARAM w, LPARAM l);
    LRESULT HandleOcrMsg(UINT m, WPARAM w, LPARAM l);

    HINSTANCE instance_ = nullptr;
    HWND hostHwnd_ = nullptr;
    PinManager* pins_ = nullptr;

    bool enabled_ = true;
    bool cwHotkeysEnabled_ = true;
    bool hkAnnotateReg_ = false;
    bool hkQuickPinReg_ = false;
    bool hkQuickOcrReg_ = false;
    bool hkQuickTranslateReg_ = false;
    bool autoTranslateAfterOcr_ = false;
    CaptureMode mode_ = CaptureMode::Annotate;
    std::wstring hkAnnotateStr_ = L"Alt+Shift+A";
    std::wstring hkQuickPinStr_ = L"Alt+Shift+D";
    std::wstring hkQuickOcrStr_ = L"Alt+Shift+O";
    std::wstring hkQuickTranslateStr_ = L"Alt+Shift+T";
    bool shutdown_ = false;

    HWND overlayHwnd_ = nullptr;
    int virtX_ = 0, virtY_ = 0, virtW_ = 0, virtH_ = 0;
    std::vector<uint8_t> origPixels_;
    HBITMAP brightBmp_ = nullptr;
    HBITMAP dimBmp_ = nullptr;

    bool selecting_ = false;
    bool hasSelection_ = false;
    POINT dragStart_{};
    RECT selRect_{};

    Tool tool_ = Tool::None;
    COLORREF activeColor_ = RGB(239, 68, 68);
    bool drawing_ = false;
    Annotation activeStroke_;
    std::vector<Annotation> strokes_;
    std::vector<BtnHit> hits_;
    std::wstring hoverId_;

    // OCR result window
    HWND ocrHwnd_ = nullptr;
    HWND ocrTitleLbl_ = nullptr;
    HWND ocrEdit_ = nullptr;
    HWND ocrCopyBtn_ = nullptr;
    HWND ocrTransBtn_ = nullptr;
    HWND ocrCloseBtn_ = nullptr;
    HFONT ocrTitleFont_ = nullptr;
    HFONT ocrUiFont_ = nullptr;
    HBRUSH ocrBgBrush_ = nullptr;
    HBRUSH ocrEditBrush_ = nullptr;
    bool ocrDark_ = true;
    float ocrScale_ = 1.f;
};

} // namespace atrium
