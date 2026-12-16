#include "ui/screenshot_overlay.h"

#include "shell/window_enhance_config.h"

#include "desktop_helpers.h"
#include "localization.h"
#include "posted.h"
#include "shell/ocr_engine.h"
#include "ui/popup_theme.h"

#include <dwmapi.h>
#include <shlobj.h>
#include <wincodec.h>
#include <windowsx.h>
#include <winrt/base.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <thread>

namespace atrium {

namespace {

constexpr wchar_t kOverlayClass[] = L"Atrium.ScreenshotOverlay";
constexpr wchar_t kOcrClass[] = L"Atrium.OcrPopup";
constexpr UINT WM_OCR_DONE = WM_APP + 0x65;

constexpr int kIdOcrCopy = 401;
constexpr int kIdOcrTranslate = 402;
constexpr int kIdOcrClose = 403;

struct OcrAsyncResult {
    bool ok = false;
    std::wstring text;
    std::wstring error;
};

bool IsSystemLight()
{
    DWORD v = 1, size = sizeof(v);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &v,
                 &size);
    return v != 0;
}

std::wstring GetEditText(HWND edit)
{
    if (!edit)
        return {};
    const int len = GetWindowTextLengthW(edit);
    if (len <= 0)
        return {};
    std::wstring buf(size_t(len) + 1, L'\0');
    const int got = GetWindowTextW(edit, buf.data(), len + 1);
    buf.resize(got > 0 ? size_t(got) : 0);
    return buf;
}

bool WriteTextClip(HWND owner, const std::wstring& text)
{
    if (!OpenClipboard(owner))
        return false;
    EmptyClipboard();
    const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (mem) {
        if (void* p = GlobalLock(mem)) {
            std::memcpy(p, text.data(), text.size() * sizeof(wchar_t));
            static_cast<wchar_t*>(p)[text.size()] = L'\0';
            GlobalUnlock(mem);
        }
        SetClipboardData(CF_UNICODETEXT, mem);
    }
    CloseClipboard();
    return mem != nullptr;
}

bool WriteBgraClip(HWND owner, const std::vector<uint8_t>& bgra, int w, int h)
{
    if (bgra.empty() || w <= 0 || h <= 0 || !OpenClipboard(owner))
        return false;
    EmptyClipboard();
    const size_t stride = size_t(w) * 4;
    const size_t pixelBytes = stride * size_t(h);
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, sizeof(BITMAPINFOHEADER) + pixelBytes);
    bool ok = false;
    if (mem) {
        if (void* raw = GlobalLock(mem)) {
            auto* hdr = static_cast<BITMAPINFOHEADER*>(raw);
            std::memset(hdr, 0, sizeof(BITMAPINFOHEADER));
            hdr->biSize = sizeof(BITMAPINFOHEADER);
            hdr->biWidth = w;
            hdr->biHeight = h;
            hdr->biPlanes = 1;
            hdr->biBitCount = 32;
            hdr->biCompression = BI_RGB;
            hdr->biSizeImage = DWORD(pixelBytes);
            auto* dst = static_cast<uint8_t*>(raw) + sizeof(BITMAPINFOHEADER);
            for (int row = 0; row < h; ++row)
                std::memcpy(dst + size_t(row) * stride, bgra.data() + size_t(h - 1 - row) * stride, stride);
            GlobalUnlock(mem);
            ok = SetClipboardData(CF_DIB, mem) != nullptr;
        }
        if (!ok)
            GlobalFree(mem);
    }
    CloseClipboard();
    return ok;
}

bool SaveBgraAsPng(const std::vector<uint8_t>& bgra, int w, int h, const std::wstring& path)
{
    winrt::com_ptr<IWICImagingFactory> factory;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(factory.put()))))
        return false;
    winrt::com_ptr<IWICStream> stream;
    if (FAILED(factory->CreateStream(stream.put())))
        return false;
    if (FAILED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)))
        return false;
    winrt::com_ptr<IWICBitmapEncoder> enc;
    if (FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, enc.put())) || FAILED(enc->Initialize(stream.get(), WICBitmapEncoderNoCache)))
        return false;
    winrt::com_ptr<IWICBitmapFrameEncode> frame;
    if (FAILED(enc->CreateNewFrame(frame.put(), nullptr)) || FAILED(frame->Initialize(nullptr)) || FAILED(frame->SetSize(UINT(w), UINT(h))))
        return false;
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGR;
    frame->SetPixelFormat(&fmt);
    if (FAILED(frame->WritePixels(UINT(h), UINT(w) * 4, UINT(bgra.size()), const_cast<BYTE*>(bgra.data()))))
        return false;
    return SUCCEEDED(frame->Commit()) && SUCCEEDED(enc->Commit());
}

RECT NormalizeRect(POINT a, POINT b, int maxW, int maxH)
{
    return {
        std::clamp(int(std::min(a.x, b.x)), 0, maxW),
        std::clamp(int(std::min(a.y, b.y)), 0, maxH),
        std::clamp(int(std::max(a.x, b.x)), 0, maxW),
        std::clamp(int(std::max(a.y, b.y)), 0, maxH),
    };
}

void ApplyMosaicBlock(uint8_t* pixels, int imgW, int imgH, int cx, int cy)
{
    constexpr int kRadius = 12;
    constexpr int kCell = 8;
    const int x0 = std::max(0, cx - kRadius);
    const int y0 = std::max(0, cy - kRadius);
    const int x1 = std::min(imgW, cx + kRadius);
    const int y1 = std::min(imgH, cy + kRadius);
    for (int by = (y0 / kCell) * kCell; by < y1; by += kCell) {
        for (int bx = (x0 / kCell) * kCell; bx < x1; bx += kCell) {
            const int ex = std::min(imgW, bx + kCell);
            const int ey = std::min(imgH, by + kCell);
            uint32_t sumB = 0, sumG = 0, sumR = 0, count = 0;
            for (int py = by; py < ey; ++py) {
                for (int px = bx; px < ex; ++px) {
                    const uint8_t* p = pixels + (size_t(py) * size_t(imgW) + size_t(px)) * 4;
                    sumB += p[0];
                    sumG += p[1];
                    sumR += p[2];
                    ++count;
                }
            }
            if (count == 0)
                continue;
            const uint8_t avgB = uint8_t(sumB / count), avgG = uint8_t(sumG / count), avgR = uint8_t(sumR / count);
            for (int py = by; py < ey; ++py) {
                for (int px = bx; px < ex; ++px) {
                    uint8_t* p = pixels + (size_t(py) * size_t(imgW) + size_t(px)) * 4;
                    p[0] = avgB;
                    p[1] = avgG;
                    p[2] = avgR;
                }
            }
        }
    }
}

void DrawHighlightStamp(uint8_t* pixels, int imgW, int imgH, POINT p0, POINT p1, COLORREF col)
{
    const int dx = p1.x - p0.x, dy = p1.y - p0.y;
    const int steps = std::max(1, int(std::hypot(double(dx), double(dy)) / 2.0));
    const uint8_t cr = GetRValue(col), cg = GetGValue(col), cb = GetBValue(col);
    constexpr int kHalf = 8;
    for (int s = 0; s <= steps; ++s) {
        const int cx = p0.x + (dx * s) / steps;
        const int cy = p0.y + (dy * s) / steps;
        for (int py = std::max(0, cy - kHalf); py < std::min(imgH, cy + kHalf); ++py) {
            for (int px = std::max(0, cx - kHalf); px < std::min(imgW, cx + kHalf); ++px) {
                uint8_t* p = pixels + (size_t(py) * size_t(imgW) + size_t(px)) * 4;
                p[0] = uint8_t((int(p[0]) * 7 + int(cb) * 3) / 10);
                p[1] = uint8_t((int(p[1]) * 7 + int(cg) * 3) / 10);
                p[2] = uint8_t((int(p[2]) * 7 + int(cr) * 3) / 10);
            }
        }
    }
}

void DrawArrowOnDc(HDC hdc, POINT p0, POINT p1, COLORREF col)
{
    HPEN pen = CreatePen(PS_SOLID, 3, col);
    HBRUSH br = CreateSolidBrush(col);
    HGDIOBJ oldP = SelectObject(hdc, pen);
    HGDIOBJ oldB = SelectObject(hdc, br);
    MoveToEx(hdc, p0.x, p0.y, nullptr);
    LineTo(hdc, p1.x, p1.y);

    const double ang = std::atan2(double(p1.y - p0.y), double(p1.x - p0.x));
    constexpr double kHeadLen = 14.0;
    constexpr double kSpread = 0.45;
    POINT tri[3] = {
        p1,
        {LONG(std::lround(p1.x - kHeadLen * std::cos(ang - kSpread))), LONG(std::lround(p1.y - kHeadLen * std::sin(ang - kSpread)))},
        {LONG(std::lround(p1.x - kHeadLen * std::cos(ang + kSpread))), LONG(std::lround(p1.y - kHeadLen * std::sin(ang + kSpread)))},
    };
    Polygon(hdc, tri, 3);
    SelectObject(hdc, oldP);
    SelectObject(hdc, oldB);
    DeleteObject(pen);
    DeleteObject(br);
}

void PaintGdiStroke(HDC hdc, const POINT& off, const POINT& a, const POINT& b, int toolType, COLORREF col, const std::vector<POINT>& pts)
{
    if (toolType == 1 && pts.size() >= 2) {
        HPEN pen = CreatePen(PS_SOLID, 3, col);
        HGDIOBJ oldP = SelectObject(hdc, pen);
        HGDIOBJ oldB = SelectObject(hdc, GetStockObject(NULL_BRUSH));
        const RECT r{std::min(a.x, b.x) - off.x, std::min(a.y, b.y) - off.y, std::max(a.x, b.x) - off.x, std::max(a.y, b.y) - off.y};
        Rectangle(hdc, r.left, r.top, r.right, r.bottom);
        SelectObject(hdc, oldP);
        SelectObject(hdc, oldB);
        DeleteObject(pen);
    } else if (toolType == 2 && pts.size() >= 2) {
        DrawArrowOnDc(hdc, POINT{a.x - off.x, a.y - off.y}, POINT{b.x - off.x, b.y - off.y}, col);
    } else if (toolType == 3 && pts.size() >= 2) {
        HPEN pen = CreatePen(PS_SOLID, 3, col);
        HGDIOBJ oldP = SelectObject(hdc, pen);
        MoveToEx(hdc, pts[0].x - off.x, pts[0].y - off.y, nullptr);
        for (size_t i = 1; i < pts.size(); ++i)
            LineTo(hdc, pts[i].x - off.x, pts[i].y - off.y);
        SelectObject(hdc, oldP);
        DeleteObject(pen);
    }
}

void DrawRoundRectBox(HDC hdc, const RECT& r, COLORREF fill, COLORREF border, int radius)
{
    HBRUSH br = CreateSolidBrush(fill);
    HPEN pen = CreatePen(PS_SOLID, 1, border);
    HGDIOBJ oldB = SelectObject(hdc, br);
    HGDIOBJ oldP = SelectObject(hdc, pen);
    RoundRect(hdc, r.left, r.top, r.right, r.bottom, radius, radius);
    SelectObject(hdc, oldB);
    SelectObject(hdc, oldP);
    DeleteObject(br);
    DeleteObject(pen);
}

} // namespace

ScreenshotOverlay::ScreenshotOverlay(HINSTANCE instance, HWND hostHwnd, PinManager* pins)
    : instance_(instance), hostHwnd_(hostHwnd), pins_(pins)
{
}

ScreenshotOverlay::~ScreenshotOverlay() { Shutdown(); }

void ScreenshotOverlay::Shutdown()
{
    if (shutdown_)
        return;
    shutdown_ = true;
    UnregisterHotkey();
    Cancel();
    if (ocrHwnd_) {
        DestroyWindow(ocrHwnd_);
        ocrHwnd_ = nullptr;
    }
    if (ocrTitleFont_)
        DeleteObject(ocrTitleFont_), ocrTitleFont_ = nullptr;
    if (ocrUiFont_)
        DeleteObject(ocrUiFont_), ocrUiFont_ = nullptr;
    if (ocrBgBrush_)
        DeleteObject(ocrBgBrush_), ocrBgBrush_ = nullptr;
    if (ocrEditBrush_)
        DeleteObject(ocrEditBrush_), ocrEditBrush_ = nullptr;
}

void ScreenshotOverlay::Apply(const Settings& s)
{
    enabled_ = (s.islandEnabled || s.cwEnabled) && s.islandScreenshotEnabled;
    cwHotkeysEnabled_ = s.cwEnabled;
    hkAnnotateStr_ = s.cwScreenshotHotkey;
    hkQuickPinStr_ = s.cwQuickPinHotkey;
    hkQuickOcrStr_ = s.cwQuickOcrHotkey;
    hkQuickTranslateStr_ = s.cwQuickTranslateHotkey;
    autoTranslateAfterOcr_ = s.cwQuickOcrAutoTranslate;
    UnregisterHotkey();
    SyncHotkey();
    if (pins_)
        pins_->Apply(s);
    if (!enabled_)
        Cancel();
}

void ScreenshotOverlay::SyncHotkey()
{
    if (!enabled_ || !hostHwnd_) {
        UnregisterHotkey();
        return;
    }
    auto regOne = [&](int id, const std::wstring& str, bool allow, bool& flag) {
        if (!allow || str.empty() || flag)
            return;
        const ParsedHotkey hk = ParseHotkeyString(str);
        if (hk.valid)
            flag = RegisterHotKey(hostHwnd_, id, hk.modifiers | MOD_NOREPEAT, hk.vk) != FALSE;
    };
    regOne(kHotkeyScreenshot, hkAnnotateStr_, true, hkAnnotateReg_);
    regOne(kHotkeyQuickPin, hkQuickPinStr_, cwHotkeysEnabled_, hkQuickPinReg_);
    regOne(kHotkeyQuickOcr, hkQuickOcrStr_, cwHotkeysEnabled_, hkQuickOcrReg_);
    regOne(kHotkeyQuickTranslate, hkQuickTranslateStr_, cwHotkeysEnabled_, hkQuickTranslateReg_);
}

void ScreenshotOverlay::UnregisterHotkey()
{
    if (!hostHwnd_)
        return;
    if (hkAnnotateReg_) {
        UnregisterHotKey(hostHwnd_, kHotkeyScreenshot);
        hkAnnotateReg_ = false;
    }
    if (hkQuickPinReg_) {
        UnregisterHotKey(hostHwnd_, kHotkeyQuickPin);
        hkQuickPinReg_ = false;
    }
    if (hkQuickOcrReg_) {
        UnregisterHotKey(hostHwnd_, kHotkeyQuickOcr);
        hkQuickOcrReg_ = false;
    }
    if (hkQuickTranslateReg_) {
        UnregisterHotKey(hostHwnd_, kHotkeyQuickTranslate);
        hkQuickTranslateReg_ = false;
    }
}

bool ScreenshotOverlay::HandleHotkey(WPARAM hotkeyId)
{
    if (!enabled_)
        return false;
    if (hotkeyId == WPARAM(kHotkeyScreenshot)) {
        StartCapture(CaptureMode::Annotate);
        return true;
    }
    if (hotkeyId == WPARAM(kHotkeyQuickPin) && cwHotkeysEnabled_) {
        StartCapture(CaptureMode::QuickPin);
        return true;
    }
    if (hotkeyId == WPARAM(kHotkeyQuickOcr) && cwHotkeysEnabled_) {
        StartCapture(CaptureMode::QuickOcr);
        return true;
    }
    if (hotkeyId == WPARAM(kHotkeyQuickTranslate) && cwHotkeysEnabled_) {
        StartCapture(CaptureMode::QuickTranslate);
        return true;
    }
    return false;
}

void ScreenshotOverlay::ReloadLanguage()
{
    if (ocrHwnd_)
        SetWindowTextW(ocrTitleLbl_, Tr(L"Offline OCR result"));
}

void ScreenshotOverlay::FreeCaptureBitmaps()
{
    if (brightBmp_)
        DeleteObject(brightBmp_), brightBmp_ = nullptr;
    if (dimBmp_)
        DeleteObject(dimBmp_), dimBmp_ = nullptr;
    origPixels_.clear();
}

bool ScreenshotOverlay::CaptureVirtualDesktop()
{
    FreeCaptureBitmaps();
    virtX_ = GetSystemMetrics(SM_XVIRTUALSCREEN);
    virtY_ = GetSystemMetrics(SM_YVIRTUALSCREEN);
    virtW_ = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    virtH_ = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (virtW_ <= 0 || virtH_ <= 0)
        return false;

    HDC scr = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(scr);

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = virtW_;
    bmi.bmiHeader.biHeight = -virtH_; // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* brightPtr = nullptr;
    brightBmp_ = CreateDIBSection(scr, &bmi, DIB_RGB_COLORS, &brightPtr, nullptr, 0);
    void* dimPtr = nullptr;
    dimBmp_ = CreateDIBSection(scr, &bmi, DIB_RGB_COLORS, &dimPtr, nullptr, 0);

    if (!brightBmp_ || !dimBmp_ || !brightPtr || !dimPtr) {
        DeleteDC(mem);
        ReleaseDC(nullptr, scr);
        FreeCaptureBitmaps();
        return false;
    }

    HGDIOBJ old = SelectObject(mem, brightBmp_);
    BitBlt(mem, 0, 0, virtW_, virtH_, scr, virtX_, virtY_, SRCCOPY | CAPTUREBLT);
    SelectObject(mem, old);
    DeleteDC(mem);
    ReleaseDC(nullptr, scr);

    const size_t bytes = size_t(virtW_) * size_t(virtH_) * 4;
    origPixels_.resize(bytes);
    std::memcpy(origPixels_.data(), brightPtr, bytes);

    // Precompute dimmed overlay frame (~50% brightness) in CPU (~2 ms) for zero-lag panning.
    const auto* src = static_cast<const uint8_t*>(brightPtr);
    auto* dst = static_cast<uint8_t*>(dimPtr);
    for (size_t i = 0; i < bytes; i += 4) {
        dst[i] = uint8_t(src[i] >> 1);
        dst[i + 1] = uint8_t(src[i + 1] >> 1);
        dst[i + 2] = uint8_t(src[i + 2] >> 1);
        dst[i + 3] = 255;
    }
    return true;
}

void ScreenshotOverlay::StartCapture(CaptureMode mode)
{
    if (!enabled_ || overlayHwnd_)
        return;
    mode_ = mode;
    if (!CaptureVirtualDesktop())
        return;

    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.style = CS_DBLCLKS;
        wc.hInstance = instance_;
        wc.lpfnWndProc = OverlayProc;
        wc.lpszClassName = kOverlayClass;
        wc.hCursor = LoadCursorW(nullptr, IDC_CROSS);
        RegisterClassExW(&wc);
        registered = true;
    }

    selecting_ = false;
    hasSelection_ = false;
    drawing_ = false;
    tool_ = Tool::None;
    strokes_.clear();
    hoverId_.clear();

    overlayHwnd_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, kOverlayClass, L"Atrium Capture", WS_POPUP, virtX_, virtY_, virtW_, virtH_,
                                   nullptr, nullptr, instance_, this);
    if (!overlayHwnd_) {
        FreeCaptureBitmaps();
        return;
    }
    ActivateTopmostPopup(overlayHwnd_);
}

void ScreenshotOverlay::Cancel()
{
    if (overlayHwnd_) {
        DestroyWindow(overlayHwnd_);
        overlayHwnd_ = nullptr;
    }
    selecting_ = false;
    hasSelection_ = false;
    drawing_ = false;
    strokes_.clear();
    FreeCaptureBitmaps();
}

std::vector<uint8_t> ScreenshotOverlay::RenderAnnotatedRegion(const RECT& r, int& outW, int& outH) const
{
    outW = std::max(0, int(r.right - r.left));
    outH = std::max(0, int(r.bottom - r.top));
    if (outW <= 0 || outH <= 0 || origPixels_.empty())
        return {};

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = outW;
    bmi.bmiHeader.biHeight = -outH;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    HDC scr = GetDC(nullptr);
    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(scr, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, scr);
    if (!dib || !bits) {
        if (dib)
            DeleteObject(dib);
        return {};
    }

    auto* dst = static_cast<uint8_t*>(bits);
    const size_t srcStride = size_t(virtW_) * 4;
    const size_t dstStride = size_t(outW) * 4;
    for (int y = 0; y < outH; ++y) {
        const uint8_t* srcRow = origPixels_.data() + size_t(r.top + y) * srcStride + size_t(r.left) * 4;
        std::memcpy(dst + size_t(y) * dstStride, srcRow, dstStride);
    }

    // Apply pixel strokes (Mosaic / Highlight) directly on buffer
    const POINT off{r.left, r.top};
    for (const auto& s : strokes_) {
        if (s.tool == Tool::Mosaic) {
            for (const POINT& p : s.pts)
                ApplyMosaicBlock(dst, outW, outH, p.x - off.x, p.y - off.y);
        } else if (s.tool == Tool::Highlight && s.pts.size() >= 2) {
            for (size_t i = 1; i < s.pts.size(); ++i)
                DrawHighlightStamp(dst, outW, outH, POINT{s.pts[i - 1].x - off.x, s.pts[i - 1].y - off.y},
                                   POINT{s.pts[i].x - off.x, s.pts[i].y - off.y}, s.color);
        }
    }

    // Draw vector strokes via GDI onto DIB
    HDC mem = CreateCompatibleDC(nullptr);
    HGDIOBJ old = SelectObject(mem, dib);
    for (const auto& s : strokes_) {
        if ((s.tool == Tool::Rect || s.tool == Tool::Arrow || s.tool == Tool::Pen) && s.pts.size() >= 2)
            PaintGdiStroke(mem, off, s.pts.front(), s.pts.back(), int(s.tool), s.color, s.pts);
    }
    SelectObject(mem, old);
    DeleteDC(mem);

    std::vector<uint8_t> result(dstStride * size_t(outH));
    std::memcpy(result.data(), bits, result.size());
    DeleteObject(dib);
    return result;
}

void ScreenshotOverlay::FinishCopy()
{
    int w = 0, h = 0;
    const auto px = RenderAnnotatedRegion(selRect_, w, h);
    const HWND clipOwner = hostHwnd_;
    Cancel();
    if (!px.empty())
        WriteBgraClip(clipOwner, px, w, h);
}

void ScreenshotOverlay::FinishPin()
{
    const RECT r = selRect_;
    int w = 0, h = 0;
    auto px = RenderAnnotatedRegion(r, w, h);
    const POINT scrPos{virtX_ + r.left, virtY_ + r.top};
    Cancel();
    if (!px.empty() && pins_)
        pins_->CreatePin(std::move(px), w, h, scrPos);
}

void ScreenshotOverlay::FinishSave()
{
    int w = 0, h = 0;
    const auto px = RenderAnnotatedRegion(selRect_, w, h);
    const HWND clipOwner = hostHwnd_;
    Cancel();
    if (px.empty())
        return;

    PWSTR pic = nullptr;
    std::wstring dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Pictures, 0, nullptr, &pic)) && pic) {
        dir = std::wstring(pic) + L"\\Atrium Screenshots";
        CoTaskMemFree(pic);
    }
    if (dir.empty())
        return;
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);

    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t name[64]{};
    swprintf_s(name, L"Screenshot_%04d%02d%02d_%02d%02d%02d.png", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    const std::wstring full = dir + L"\\" + name;
    if (SaveBgraAsPng(px, w, h, full))
        WriteBgraClip(clipOwner, px, w, h);
}

void ScreenshotOverlay::FinishTranslate()
{
    const RECT r = selRect_;
    int w = 0, h = 0;
    auto px = RenderAnnotatedRegion(r, w, h);
    const POINT scrPos{virtX_ + r.left, virtY_ + r.top};
    Cancel();
    if (!px.empty() && pins_)
        pins_->CreateTranslatePin(std::move(px), w, h, scrPos);
}

void ScreenshotOverlay::FinishOcr()
{
    if (autoTranslateAfterOcr_) {
        FinishTranslate();
        return;
    }
    int w = 0, h = 0;
    auto px = RenderAnnotatedRegion(selRect_, w, h);
    Cancel();
    if (px.empty())
        return;

    EnsureOcrWindow();
    if (ocrHwnd_) {
        SetWindowTextW(ocrEdit_, Tr(L"Recognizing text"));
        ActivateTopmostPopup(ocrHwnd_);
    }
    const HWND target = ocrHwnd_;
    std::thread([buf = std::move(px), w, h, target] {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        auto res = std::make_unique<OcrAsyncResult>();
        res->ok = RunOfflineOcrBgra(buf.data(), w, h, res->text, res->error);
        if (target)
            PostOwned(target, WM_OCR_DONE, 0, std::move(res));
    }).detach();
}

void ScreenshotOverlay::ShowOcrResult(const std::wstring& text, const std::wstring& error)
{
    EnsureOcrWindow();
    if (!ocrHwnd_)
        return;
    ApplyOcrTheme();
    const std::wstring shown = !text.empty() ? text : (error.empty() ? Tr(L"No text recognized") : error);
    SetWindowTextW(ocrEdit_, shown.c_str());
    if (!text.empty())
        WriteTextClip(ocrHwnd_, text);
    ActivateTopmostPopup(ocrHwnd_);
}

void ScreenshotOverlay::PaintOverlay(HDC hdc)
{
    HDC mem = CreateCompatibleDC(hdc);
    HBITMAP back = CreateCompatibleBitmap(hdc, virtW_, virtH_);
    HGDIOBJ oldBack = SelectObject(mem, back);

    HDC srcDc = CreateCompatibleDC(hdc);
    HGDIOBJ oldSrc = SelectObject(srcDc, dimBmp_);
    BitBlt(mem, 0, 0, virtW_, virtH_, srcDc, 0, 0, SRCCOPY);

    if ((selecting_ || hasSelection_) && selRect_.right > selRect_.left && selRect_.bottom > selRect_.top) {
        SelectObject(srcDc, brightBmp_);
        const int sw = selRect_.right - selRect_.left;
        const int sh = selRect_.bottom - selRect_.top;
        BitBlt(mem, selRect_.left, selRect_.top, sw, sh, srcDc, selRect_.left, selRect_.top, SRCCOPY);

        // Live preview of strokes inside selection
        std::vector<Annotation> allStrokes = strokes_;
        if (drawing_ && activeStroke_.pts.size() >= 1)
            allStrokes.push_back(activeStroke_);

        for (const auto& s : allStrokes) {
            if (s.tool == Tool::Rect || s.tool == Tool::Arrow || s.tool == Tool::Pen) {
                if (s.pts.size() >= 2)
                    PaintGdiStroke(mem, POINT{0, 0}, s.pts.front(), s.pts.back(), int(s.tool), s.color, s.pts);
            } else if (s.tool == Tool::Highlight && s.pts.size() >= 2) {
                HPEN pen = CreatePen(PS_SOLID, 14, s.color);
                HGDIOBJ op = SelectObject(mem, pen);
                MoveToEx(mem, s.pts[0].x, s.pts[0].y, nullptr);
                for (size_t i = 1; i < s.pts.size(); ++i)
                    LineTo(mem, s.pts[i].x, s.pts[i].y);
                SelectObject(mem, op);
                DeleteObject(pen);
            } else if (s.tool == Tool::Mosaic) {
                HBRUSH mb = CreateSolidBrush(RGB(148, 163, 184));
                HPEN mp = CreatePen(PS_SOLID, 1, RGB(100, 116, 139));
                HGDIOBJ ob = SelectObject(mem, mb), op = SelectObject(mem, mp);
                for (const POINT& p : s.pts)
                    Rectangle(mem, p.x - 10, p.y - 10, p.x + 10, p.y + 10);
                SelectObject(mem, ob);
                SelectObject(mem, op);
                DeleteObject(mb);
                DeleteObject(mp);
            }
        }

        HPEN selPen = CreatePen(PS_SOLID, 2, RGB(56, 189, 248));
        HGDIOBJ oldP = SelectObject(mem, selPen);
        HGDIOBJ oldB = SelectObject(mem, GetStockObject(NULL_BRUSH));
        Rectangle(mem, selRect_.left, selRect_.top, selRect_.right, selRect_.bottom);
        SelectObject(mem, oldP);
        SelectObject(mem, oldB);
        DeleteObject(selPen);

        // Size badge above top-left of selection
        SetBkMode(mem, TRANSPARENT);
        HFONT font = CreateFontW(-13, 0, 0, 0, FW_MEDIUM, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                 CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
        HGDIOBJ oldF = SelectObject(mem, font);
        const std::wstring dimLbl = std::to_wstring(sw) + L" × " + std::to_wstring(sh);
        const RECT badge{selRect_.left, std::max(4, int(selRect_.top - 26)), selRect_.left + 110, std::max(26, int(selRect_.top - 4))};
        DrawRoundRectBox(mem, badge, RGB(17, 19, 26), RGB(56, 189, 248), 8);
        SetTextColor(mem, RGB(240, 244, 248));
        RECT bt = badge;
        DrawTextW(mem, dimLbl.c_str(), -1, &bt, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

        // Floating toolbar when selection finished
        hits_.clear();
        if (hasSelection_ && !selecting_) {
            const struct {
                const wchar_t* id;
                std::wstring label;
                int tool;
            } btns[] = {
                {L"tool-rect", Tr(L"Rect"), int(Tool::Rect)},     {L"tool-arrow", Tr(L"Arrow"), int(Tool::Arrow)},
                {L"tool-pen", Tr(L"Pen"), int(Tool::Pen)},         {L"tool-mosaic", Tr(L"Mosaic"), int(Tool::Mosaic)},
                {L"tool-mark", Tr(L"Mark"), int(Tool::Highlight)}, {L"undo", Tr(L"Undo"), -1},
                {L"pin", Tr(L"Pin"), -1},                          {L"ocr", L"OCR", -1},
                {L"translate", Tr(L"Translate"), -1},              {L"save", Tr(L"Save"), -1},
                {L"copy", Tr(L"Copy"), -1},                        {L"cancel", L"×", -1},
            };
            const COLORREF colors[] = {RGB(239, 68, 68), RGB(245, 158, 11), RGB(16, 185, 129), RGB(59, 130, 246), RGB(255, 255, 255)};

            std::vector<int> btnWidths;
            btnWidths.reserve(std::size(btns));
            int totalBtnW = 0;
            for (const auto& b : btns) {
                SIZE sz{};
                GetTextExtentPoint32W(mem, b.label.c_str(), int(b.label.size()), &sz);
                const int bw = std::max(28, int(sz.cx) + 14);
                btnWidths.push_back(bw);
                totalBtnW += bw + 4;
            }
            const int tbW = 8 + 5 * 20 + 6 + totalBtnW + 4;
            const int tbH = 38;
            int tx = std::clamp(int(selRect_.right) - tbW, 8, std::max(8, virtW_ - tbW - 8));
            int ty = selRect_.bottom + 8 + tbH <= virtH_ ? int(selRect_.bottom) + 8 : std::max(8, int(selRect_.top) - tbH - 8);
            const RECT tb{tx, ty, tx + tbW, ty + tbH};
            DrawRoundRectBox(mem, tb, RGB(20, 22, 29), RGB(72, 79, 96), 12);

            int cx = tx + 8;
            const int cy = ty + 6;
            const int ch = 26;
            for (int cIdx = 0; cIdx < 5; ++cIdx) {
                const RECT cr{cx, cy + 5, cx + 16, cy + 21};
                DrawRoundRectBox(mem, cr, colors[cIdx], activeColor_ == colors[cIdx] ? RGB(255, 255, 255) : RGB(60, 65, 78), 8);
                hits_.push_back({cr, L"color:" + std::to_wstring(cIdx)});
                cx += 20;
            }
            cx += 6;
            for (size_t i = 0; i < std::size(btns); ++i) {
                const auto& b = btns[i];
                const int bw = btnWidths[i];
                const RECT br{cx, cy, cx + bw, cy + ch};
                const bool activeTool = (b.tool >= 0 && int(tool_) == b.tool);
                const bool primary = std::wstring(b.id) == L"copy";
                const bool transBtn = std::wstring(b.id) == L"translate";
                const COLORREF fill = primary    ? RGB(16, 185, 129)
                                      : activeTool ? RGB(59, 130, 246)
                                      : hoverId_ == b.id ? RGB(55, 62, 78)
                                      : transBtn   ? RGB(30, 58, 138)
                                                   : RGB(34, 37, 46);
                DrawRoundRectBox(mem, br, fill, fill, 8);
                SetTextColor(mem, RGB(248, 250, 252));
                RECT tr = br;
                DrawTextW(mem, b.label.c_str(), -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
                hits_.push_back({br, b.id});
                cx += bw + 4;
            }
        }
        SelectObject(mem, oldF);
        DeleteObject(font);
    }

    SelectObject(srcDc, oldSrc);
    DeleteDC(srcDc);

    BitBlt(hdc, 0, 0, virtW_, virtH_, mem, 0, 0, SRCCOPY);
    SelectObject(mem, oldBack);
    DeleteObject(back);
    DeleteDC(mem);
}

LRESULT CALLBACK ScreenshotOverlay::OverlayProc(HWND hwnd, UINT m, WPARAM w, LPARAM l)
{
    auto* self = reinterpret_cast<ScreenshotOverlay*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (m == WM_NCCREATE) {
        self = static_cast<ScreenshotOverlay*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);
        if (self)
            self->overlayHwnd_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    if (self)
        return self->HandleOverlayMsg(m, w, l);
    return DefWindowProcW(hwnd, m, w, l);
}

LRESULT ScreenshotOverlay::HandleOverlayMsg(UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(overlayHwnd_, &ps);
        PaintOverlay(hdc);
        EndPaint(overlayHwnd_, &ps);
        return 0;
    }
    case WM_KEYDOWN:
        if (w == VK_ESCAPE) {
            Cancel();
            return 0;
        }
        if (w == VK_RETURN && hasSelection_) {
            FinishCopy();
            return 0;
        }
        if (w == 'Z' && (GetKeyState(VK_CONTROL) & 0x8000) && !strokes_.empty()) {
            strokes_.pop_back();
            InvalidateRect(overlayHwnd_, nullptr, FALSE);
            return 0;
        }
        break;
    case WM_RBUTTONUP:
        if (hasSelection_) {
            hasSelection_ = false;
            strokes_.clear();
            tool_ = Tool::None;
            InvalidateRect(overlayHwnd_, nullptr, FALSE);
        } else {
            Cancel();
        }
        return 0;
    case WM_LBUTTONDBLCLK:
        if (hasSelection_ && PtInRect(&selRect_, POINT{GET_X_LPARAM(l), GET_Y_LPARAM(l)})) {
            FinishCopy();
            return 0;
        }
        break;
    case WM_LBUTTONDOWN: {
        const POINT pt{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
        if (hasSelection_) {
            for (const auto& h : hits_) {
                if (!PtInRect(&h.rc, pt))
                    continue;
                if (h.id.starts_with(L"color:")) {
                    const COLORREF colors[] = {RGB(239, 68, 68), RGB(245, 158, 11), RGB(16, 185, 129), RGB(59, 130, 246), RGB(255, 255, 255)};
                    const int idx = std::clamp(_wtoi(h.id.substr(6).c_str()), 0, 4);
                    activeColor_ = colors[idx];
                    InvalidateRect(overlayHwnd_, nullptr, FALSE);
                    return 0;
                }
                if (h.id == L"tool-rect")
                    tool_ = Tool::Rect;
                else if (h.id == L"tool-arrow")
                    tool_ = Tool::Arrow;
                else if (h.id == L"tool-pen")
                    tool_ = Tool::Pen;
                else if (h.id == L"tool-mosaic")
                    tool_ = Tool::Mosaic;
                else if (h.id == L"tool-mark")
                    tool_ = Tool::Highlight;
                else if (h.id == L"undo" && !strokes_.empty())
                    strokes_.pop_back();
                else if (h.id == L"pin") {
                    FinishPin();
                    return 0;
                } else if (h.id == L"ocr") {
                    FinishOcr();
                    return 0;
                } else if (h.id == L"translate") {
                    FinishTranslate();
                    return 0;
                } else if (h.id == L"save") {
                    FinishSave();
                    return 0;
                } else if (h.id == L"copy") {
                    FinishCopy();
                    return 0;
                } else if (h.id == L"cancel") {
                    Cancel();
                    return 0;
                }
                InvalidateRect(overlayHwnd_, nullptr, FALSE);
                return 0;
            }
            if (tool_ != Tool::None && PtInRect(&selRect_, pt)) {
                drawing_ = true;
                activeStroke_ = {tool_, activeColor_, {pt}};
                SetCapture(overlayHwnd_);
                return 0;
            }
        }
        // Start new selection
        selecting_ = true;
        hasSelection_ = false;
        strokes_.clear();
        dragStart_ = pt;
        selRect_ = {pt.x, pt.y, pt.x, pt.y};
        SetCapture(overlayHwnd_);
        InvalidateRect(overlayHwnd_, nullptr, FALSE);
        return 0;
    }
    case WM_MOUSEMOVE: {
        const POINT pt{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
        if (selecting_) {
            selRect_ = NormalizeRect(dragStart_, pt, virtW_, virtH_);
            InvalidateRect(overlayHwnd_, nullptr, FALSE);
            return 0;
        }
        if (drawing_) {
            activeStroke_.pts.push_back(pt);
            InvalidateRect(overlayHwnd_, nullptr, FALSE);
            return 0;
        }
        std::wstring newHover;
        for (const auto& h : hits_) {
            if (PtInRect(&h.rc, pt)) {
                newHover = h.id;
                break;
            }
        }
        if (newHover != hoverId_) {
            hoverId_ = newHover;
            InvalidateRect(overlayHwnd_, nullptr, FALSE);
        }
        return 0;
    }
    case WM_LBUTTONUP:
        if (GetCapture() == overlayHwnd_)
            ReleaseCapture();
        if (selecting_) {
            selecting_ = false;
            hasSelection_ = (selRect_.right - selRect_.left) >= 6 && (selRect_.bottom - selRect_.top) >= 6;
            if (hasSelection_ && mode_ == CaptureMode::QuickPin) {
                FinishPin();
                return 0;
            }
            if (hasSelection_ && mode_ == CaptureMode::QuickOcr) {
                FinishOcr();
                return 0;
            }
            if (hasSelection_ && mode_ == CaptureMode::QuickTranslate) {
                FinishTranslate();
                return 0;
            }
            InvalidateRect(overlayHwnd_, nullptr, FALSE);
            return 0;
        }
        if (drawing_) {
            drawing_ = false;
            if (activeStroke_.pts.size() >= 1)
                strokes_.push_back(std::move(activeStroke_));
            activeStroke_ = {};
            InvalidateRect(overlayHwnd_, nullptr, FALSE);
            return 0;
        }
        break;
    default: break;
    }
    return DefWindowProcW(overlayHwnd_, m, w, l);
}

void ScreenshotOverlay::EnsureOcrWindow()
{
    if (ocrHwnd_)
        return;
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.hInstance = instance_;
        wc.lpfnWndProc = OcrProc;
        wc.lpszClassName = kOcrClass;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        RegisterClassExW(&wc);
        registered = true;
    }
    ocrHwnd_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, kOcrClass, L"Atrium OCR", WS_POPUP, 0, 0, 460, 340, nullptr, nullptr, instance_, this);
    if (!ocrHwnd_)
        return;
    const DWM_WINDOW_CORNER_PREFERENCE corner = DWMWCP_ROUND;
    DwmSetWindowAttribute(ocrHwnd_, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));

    ocrTitleLbl_ = CreateWindowExW(0, L"STATIC", Tr(L"Offline OCR result"), WS_CHILD | WS_VISIBLE, 0, 0, 10, 10, ocrHwnd_, nullptr, instance_, nullptr);
    ocrCloseBtn_ = CreateWindowExW(0, L"BUTTON", L"×", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 0, 0, 10, 10, ocrHwnd_,
                                   reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdOcrClose)), instance_, nullptr);
    ocrEdit_ = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_AUTOVSCROLL | WS_VSCROLL | ES_READONLY,
                               0, 0, 10, 10, ocrHwnd_, nullptr, instance_, nullptr);
    ocrCopyBtn_ = CreateWindowExW(0, L"BUTTON", Tr(L"Copy"), WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 0, 0, 10, 10, ocrHwnd_,
                                  reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdOcrCopy)), instance_, nullptr);
    ocrTransBtn_ = CreateWindowExW(0, L"BUTTON", Tr(L"Translate"), WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON, 0, 0, 10, 10, ocrHwnd_,
                                   reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdOcrTranslate)), instance_, nullptr);

    POINT cur{};
    GetCursorPos(&cur);
    const HMONITOR mon = MonitorFromPoint(cur, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(mon, &mi);
    const UINT dpi = GetDpiForWindow(ocrHwnd_);
    ocrScale_ = dpi ? float(dpi) / 96.f : 1.f;
    const int w = int(std::lround(460.f * ocrScale_));
    const int h = int(std::lround(340.f * ocrScale_));
    const int x = mi.rcWork.left + ((mi.rcWork.right - mi.rcWork.left) - w) / 2;
    const int y = mi.rcWork.top + ((mi.rcWork.bottom - mi.rcWork.top) - h) / 2;
    SetWindowPos(ocrHwnd_, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE);

    const int pad = int(std::lround(14.f * ocrScale_));
    const int btnH = int(std::lround(28.f * ocrScale_));
    MoveWindow(ocrTitleLbl_, pad, pad, w - pad * 2 - 40, btnH, TRUE);
    MoveWindow(ocrCloseBtn_, w - pad - int(std::lround(28.f * ocrScale_)), pad - 2, int(std::lround(28.f * ocrScale_)), btnH, TRUE);
    MoveWindow(ocrEdit_, pad, pad + btnH + 8, w - pad * 2, h - pad * 2 - btnH * 2 - 16, TRUE);
    const int actW = int(std::lround(96.f * ocrScale_));
    MoveWindow(ocrTransBtn_, w - pad - actW, h - pad - btnH, actW, btnH, TRUE);
    MoveWindow(ocrCopyBtn_, w - pad - actW * 2 - 8, h - pad - btnH, actW, btnH, TRUE);
    ApplyOcrTheme();
}

void ScreenshotOverlay::ApplyOcrTheme()
{
    if (!ocrHwnd_)
        return;
    ocrDark_ = !IsSystemLight();
    const BOOL darkMode = ocrDark_ ? TRUE : FALSE;
    DwmSetWindowAttribute(ocrHwnd_, DWMWA_USE_IMMERSIVE_DARK_MODE, &darkMode, sizeof(darkMode));
    if (ocrBgBrush_)
        DeleteObject(ocrBgBrush_);
    if (ocrEditBrush_)
        DeleteObject(ocrEditBrush_);
    ocrBgBrush_ = CreateSolidBrush(ocrDark_ ? RGB(26, 28, 34) : RGB(246, 247, 250));
    ocrEditBrush_ = CreateSolidBrush(ocrDark_ ? RGB(36, 39, 48) : RGB(255, 255, 255));
    auto mk = [&](int pt, int wt) {
        return CreateFontW(-int(std::lround(float(pt) * ocrScale_)), 0, 0, 0, wt, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                           CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    };
    if (ocrTitleFont_)
        DeleteObject(ocrTitleFont_);
    if (ocrUiFont_)
        DeleteObject(ocrUiFont_);
    ocrTitleFont_ = mk(14, FW_SEMIBOLD);
    ocrUiFont_ = mk(13, FW_NORMAL);
    SendMessageW(ocrTitleLbl_, WM_SETFONT, WPARAM(ocrTitleFont_), TRUE);
    for (HWND c : {ocrCloseBtn_, ocrEdit_, ocrCopyBtn_, ocrTransBtn_})
        SendMessageW(c, WM_SETFONT, WPARAM(ocrUiFont_), TRUE);
}

LRESULT CALLBACK ScreenshotOverlay::OcrProc(HWND hwnd, UINT m, WPARAM w, LPARAM l)
{
    auto* self = reinterpret_cast<ScreenshotOverlay*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (m == WM_NCCREATE) {
        self = static_cast<ScreenshotOverlay*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);
        if (self)
            self->ocrHwnd_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    if (self)
        return self->HandleOcrMsg(m, w, l);
    return DefWindowProcW(hwnd, m, w, l);
}

LRESULT ScreenshotOverlay::HandleOcrMsg(UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_NCCALCSIZE:
        if (w == TRUE)
            return 0;
        break;
    case WM_NCHITTEST: {
        POINT pt{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
        ScreenToClient(ocrHwnd_, &pt);
        if (pt.y >= 0 && pt.y < int(std::lround(40.f * ocrScale_)))
            return HTCAPTION;
        return HTCLIENT;
    }
    case WM_ERASEBKGND: {
        RECT rc{};
        GetClientRect(ocrHwnd_, &rc);
        FillRect(reinterpret_cast<HDC>(w), &rc, ocrBgBrush_ ? ocrBgBrush_ : GetSysColorBrush(COLOR_WINDOW));
        return 1;
    }
    case WM_CTLCOLORSTATIC: {
        HDC hdc = reinterpret_cast<HDC>(w);
        const HWND ctrl = reinterpret_cast<HWND>(l);
        if (ctrl == ocrEdit_) {
            SetBkColor(hdc, ocrDark_ ? RGB(36, 39, 48) : RGB(255, 255, 255));
            SetTextColor(hdc, ocrDark_ ? RGB(242, 244, 248) : RGB(24, 26, 30));
            return LRESULT(ocrEditBrush_);
        }
        SetBkColor(hdc, ocrDark_ ? RGB(26, 28, 34) : RGB(246, 247, 250));
        SetTextColor(hdc, ocrDark_ ? RGB(242, 244, 248) : RGB(24, 26, 30));
        return LRESULT(ocrBgBrush_);
    }
    case WM_OCR_DONE:
        if (auto res = TakePosted<OcrAsyncResult>(l))
            ShowOcrResult(res->text, res->error);
        return 0;
    case WM_COMMAND:
        if (LOWORD(w) == kIdOcrClose) {
            ShowWindow(ocrHwnd_, SW_HIDE);
            return 0;
        }
        if (LOWORD(w) == kIdOcrCopy) {
            WriteTextClip(ocrHwnd_, GetEditText(ocrEdit_));
            return 0;
        }
        if (LOWORD(w) == kIdOcrTranslate) {
            const std::wstring txt = GetEditText(ocrEdit_);
            ShowWindow(ocrHwnd_, SW_HIDE);
            if (!txt.empty() && onSendToTranslate)
                onSendToTranslate(txt);
            return 0;
        }
        break;
    case WM_KEYDOWN:
        if (w == VK_ESCAPE) {
            ShowWindow(ocrHwnd_, SW_HIDE);
            return 0;
        }
        break;
    case WM_CLOSE: ShowWindow(ocrHwnd_, SW_HIDE); return 0;
    default: break;
    }
    return DefWindowProcW(ocrHwnd_, m, w, l);
}

} // namespace atrium
