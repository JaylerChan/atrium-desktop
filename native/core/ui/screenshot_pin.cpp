#include "ui/screenshot_pin.h"

#include "localization.h"
#include "posted.h"
#include "shell/ocr_engine.h"

#include <dwmapi.h>
#include <windowsx.h>
#include <winrt/base.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <thread>
#include <vector>

namespace atrium {

namespace {

constexpr wchar_t kPinClass[] = L"Atrium.PinWindow";
constexpr UINT WM_PIN_OCR_DONE = WM_APP + 0x64;
constexpr UINT WM_PIN_STRUCT_OCR_DONE = WM_APP + 0x66;
constexpr UINT WM_PIN_TRANS_UPDATE = WM_APP + 0x67;
constexpr UINT_PTR kTimerHideNotice = 1;

enum MenuCmd {
    kCmdCopy = 1001,
    kCmdOcr = 1002,
    kCmdAlpha100 = 1003,
    kCmdAlpha80 = 1004,
    kCmdAlpha60 = 1005,
    kCmdClose = 1006,
    kCmdCloseAll = 1007,
    kCmdTranslateOverlay = 1008,
    kCmdToggleView = 1009,
    kCmdCopyTrans = 1010,
    kCmdCopyOrigText = 1011,
    kCmdSendToTranslatePopup = 1012,
};

struct PinOcrDone {
    bool ok = false;
    std::wstring text;
    std::wstring error;
};

struct PinStructOcrDone {
    OcrDocumentResult doc;
};

struct PinTransUpdate {
    uint64_t seq = 0;
    std::wstring text;
    std::wstring error;
    bool done = false;
    bool ok = false;
};

struct TranslatedBlock {
    RECT box{};
    float avgLineHeight = 14.f;
    COLORREF bgColor = RGB(30, 32, 38);
    COLORREF fgColor = RGB(246, 248, 252);
    std::wstring original;
    std::wstring translated;
};

bool WriteTopDownBgraToClipboard(HWND owner, const std::vector<uint8_t>& bgra, int width, int height)
{
    if (bgra.empty() || width <= 0 || height <= 0 || !OpenClipboard(owner))
        return false;
    EmptyClipboard();
    const size_t stride = size_t(width) * 4;
    const size_t pixelBytes = stride * size_t(height);
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, sizeof(BITMAPINFOHEADER) + pixelBytes);
    bool ok = false;
    if (mem) {
        if (void* raw = GlobalLock(mem)) {
            auto* hdr = static_cast<BITMAPINFOHEADER*>(raw);
            std::memset(hdr, 0, sizeof(BITMAPINFOHEADER));
            hdr->biSize = sizeof(BITMAPINFOHEADER);
            hdr->biWidth = width;
            hdr->biHeight = height; // bottom-up DIB
            hdr->biPlanes = 1;
            hdr->biBitCount = 32;
            hdr->biCompression = BI_RGB;
            hdr->biSizeImage = DWORD(pixelBytes);
            auto* dst = static_cast<uint8_t*>(raw) + sizeof(BITMAPINFOHEADER);
            for (int row = 0; row < height; ++row) {
                const uint8_t* src = bgra.data() + size_t(height - 1 - row) * stride;
                std::memcpy(dst + size_t(row) * stride, src, stride);
            }
            GlobalUnlock(mem);
            ok = SetClipboardData(CF_DIB, mem) != nullptr;
        }
        if (!ok)
            GlobalFree(mem);
    }
    CloseClipboard();
    return ok;
}

bool WriteTextToClipboard(HWND owner, const std::wstring& text)
{
    if (text.empty() || !OpenClipboard(owner))
        return false;
    EmptyClipboard();
    const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    bool ok = false;
    if (mem) {
        if (void* p = GlobalLock(mem)) {
            std::memcpy(p, text.data(), text.size() * sizeof(wchar_t));
            static_cast<wchar_t*>(p)[text.size()] = L'\0';
            GlobalUnlock(mem);
        }
        ok = SetClipboardData(CF_UNICODETEXT, mem) != nullptr;
        if (!ok)
            GlobalFree(mem);
    }
    CloseClipboard();
    return ok;
}

bool ContainsCjkWide(const std::wstring& s)
{
    for (wchar_t ch : s) {
        if ((ch >= 0x4E00 && ch <= 0x9FFF) || (ch >= 0x3400 && ch <= 0x4DBF))
            return true;
    }
    return false;
}

std::wstring TrimWide(const std::wstring& s)
{
    size_t b = 0;
    while (b < s.size() && (s[b] == L' ' || s[b] == L'\t' || s[b] == L'\r' || s[b] == L'\n'))
        ++b;
    size_t e = s.size();
    while (e > b && (s[e - 1] == L' ' || s[e - 1] == L'\t' || s[e - 1] == L'\r' || s[e - 1] == L'\n'))
        --e;
    return s.substr(b, e - b);
}

std::wstring BuildBlockTranslatePrompt(const std::vector<TranslatedBlock>& blocks, const std::wstring& targetLang)
{
    std::wstring allText;
    for (const auto& blk : blocks) {
        allText += blk.original;
        allText += L"\n";
    }
    std::wstring targetDesc;
    if (targetLang == L"zh-CN")
        targetDesc = L"Simplified Chinese";
    else if (targetLang == L"en")
        targetDesc = L"natural English";
    else
        targetDesc = ContainsCjkWide(allText) ? L"natural English" : L"natural Simplified Chinese";

    std::wstring p =
        L"Translate each numbered text block [n] below into " + targetDesc +
        L".\nRules:\n"
        L"1. Keep every [n] prefix at the start of its translated block in exact numerical order [1]..[" +
        std::to_wstring(blocks.size()) +
        L"].\n"
        L"2. Keep translations natural and concise so they fit cleanly into the original screenshot layout.\n"
        L"3. If a block is purely a number, shortcut, code identifier, or URL, repeat it after [n] unchanged.\n"
        L"4. Output ONLY the [n] blocks without commentary or markdown code fences. Do not run tools or read files.\n\n";
    for (size_t i = 0; i < blocks.size(); ++i)
        p += L"[" + std::to_wstring(i + 1) + L"] " + blocks[i].original + L"\n";
    return p;
}

std::vector<std::wstring> ParseNumberedBlocks(const std::wstring& raw, size_t count, bool isFinal)
{
    std::vector<std::wstring> out(count);
    if (count == 0 || raw.empty())
        return out;

    auto tryParseMarker = [&](const std::wstring& line, size_t& outIdx, std::wstring& outRest) -> bool {
        const std::wstring t = TrimWide(line);
        if (t.size() < 3 || t[0] != L'[')
            return false;
        size_t pos = 1;
        size_t num = 0;
        bool hasDigit = false;
        while (pos < t.size() && t[pos] >= L'0' && t[pos] <= L'9') {
            hasDigit = true;
            num = num * 10 + size_t(t[pos] - L'0');
            if (num > count)
                return false;
            ++pos;
        }
        if (!hasDigit || pos >= t.size() || t[pos] != L']' || num == 0 || num > count)
            return false;
        ++pos;
        while (pos < t.size() && (t[pos] == L' ' || t[pos] == L'\t'))
            ++pos;
        outIdx = num - 1;
        outRest = t.substr(pos);
        return true;
    };

    size_t activeIdx = size_t(-1);
    std::wstring curLine;
    bool anyMarker = false;
    auto flushLine = [&](const std::wstring& line, bool lineComplete) {
        if (line.empty() && activeIdx == size_t(-1))
            return;
        const std::wstring t = TrimWide(line);
        if (t.starts_with(L"```"))
            return;
        size_t mIdx = 0;
        std::wstring mRest;
        if (tryParseMarker(line, mIdx, mRest)) {
            anyMarker = true;
            activeIdx = mIdx;
            if (!mRest.empty()) {
                if (!out[activeIdx].empty())
                    out[activeIdx] += L"\n";
                out[activeIdx] += mRest;
            }
        } else if (activeIdx < count && !t.empty()) {
            // While still streaming the trailing incomplete line, avoid committing half-formed marker tags like "[2".
            if (!lineComplete && t[0] == L'[')
                return;
            if (!out[activeIdx].empty())
                out[activeIdx] += L"\n";
            out[activeIdx] += t;
        }
    };

    size_t start = 0;
    while (start < raw.size()) {
        const size_t nl = raw.find(L'\n', start);
        if (nl == std::wstring::npos) {
            flushLine(raw.substr(start), isFinal);
            break;
        }
        flushLine(raw.substr(start, nl - start), true);
        start = nl + 1;
    }

    if (isFinal && !anyMarker && count == 1) {
        std::wstring clean = TrimWide(raw);
        if (clean.starts_with(L"```")) {
            const size_t nl = clean.find(L'\n');
            if (nl != std::wstring::npos)
                clean = TrimWide(clean.substr(nl + 1));
        }
        if (clean.ends_with(L"```") && clean.size() >= 3)
            clean = TrimWide(clean.substr(0, clean.size() - 3));
        out[0] = clean;
    }
    return out;
}

void DrawRoundedFilledRect(HDC hdc, const RECT& r, COLORREF fill, COLORREF stroke, int radius)
{
    HBRUSH br = CreateSolidBrush(fill);
    HPEN pen = CreatePen(PS_SOLID, 1, stroke);
    HGDIOBJ oldB = SelectObject(hdc, br);
    HGDIOBJ oldP = SelectObject(hdc, pen);
    RoundRect(hdc, r.left, r.top, r.right, r.bottom, radius, radius);
    SelectObject(hdc, oldP);
    SelectObject(hdc, oldB);
    DeleteObject(pen);
    DeleteObject(br);
}

int FitFontAndMeasure(HDC hdc, const std::wstring& text, int maxW, int maxH, int startPt, HFONT& outFont)
{
    if (outFont)
        DeleteObject(outFont), outFont = nullptr;
    const int minPt = 8;
    const int hi = std::clamp(startPt, minPt, 48);
    for (int pt = hi; pt >= minPt; --pt) {
        HFONT f = CreateFontW(-pt, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                              CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
        if (!f)
            continue;
        HGDIOBJ old = SelectObject(hdc, f);
        RECT rc{0, 0, std::max(8, maxW), std::max(8, maxH)};
        DrawTextW(hdc, text.c_str(), int(text.size()), &rc, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
        SelectObject(hdc, old);
        if ((rc.bottom - rc.top) <= maxH + 2 && (rc.right - rc.left) <= maxW + 2) {
            outFont = f;
            return pt;
        }
        if (pt == minPt) {
            outFont = f;
            return pt;
        }
        DeleteObject(f);
    }
    return minPt;
}

} // namespace

struct PinManager::PinWindow {
    struct PillHit {
        RECT rc{};
        int id = 0; // 1=toggle-view, 2=copy-trans, 3=close
    };

    PinManager* manager = nullptr;
    HWND hwnd = nullptr;
    std::vector<uint8_t> pixels; // top-down BGRA
    int imgW = 0;
    int imgH = 0;
    float zoom = 1.f;
    BYTE alpha = 255;

    bool hasTranslationOverlay = false;
    bool showTranslated = true;
    bool translating = false;
    bool hovered = false;
    bool trackingMouse = false;
    uint64_t transSeq = 0;
    std::wstring statusText;
    std::wstring layoutOriginalText;
    std::vector<TranslatedBlock> blocks;
    std::vector<PillHit> pillHits;
    int hoverPillId = 0;

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT m, WPARAM w, LPARAM l)
    {
        auto* self = reinterpret_cast<PinWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (m == WM_NCCREATE) {
            self = static_cast<PinWindow*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);
            if (self)
                self->hwnd = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        if (self)
            return self->Handle(m, w, l);
        return DefWindowProcW(hwnd, m, w, l);
    }

    void ApplyZoom(float nextZoom)
    {
        zoom = std::clamp(nextZoom, 0.25f, 3.0f);
        const int nw = std::max(36, int(std::lround(float(imgW) * zoom)));
        const int nh = std::max(36, int(std::lround(float(imgH) * zoom)));
        SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, nw, nh, SWP_NOMOVE | SWP_NOACTIVATE);
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    std::wstring CombinedTranslatedText() const
    {
        std::wstring out;
        for (const auto& b : blocks) {
            const std::wstring& part = !b.translated.empty() ? b.translated : b.original;
            if (part.empty())
                continue;
            if (!out.empty())
                out += L"\r\n";
            out += part;
        }
        return out;
    }

    void UpdatePillLayout(int clientW)
    {
        pillHits.clear();
        if (!hasTranslationOverlay || (!hovered && showTranslated && !translating))
            return;
        // Top-right mini action strip: [原图/译文] [复制] [×]
        const int y0 = 6;
        const int y1 = 28;
        int rx = clientW - 6;
        if (rx < 110)
            return;
        const RECT rClose{rx - 24, y0, rx, y1};
        pillHits.push_back({rClose, 3});
        rx -= 28;
        if (!blocks.empty()) {
            const RECT rCopy{rx - 44, y0, rx, y1};
            pillHits.push_back({rCopy, 2});
            rx -= 48;
            const RECT rToggle{rx - 46, y0, rx, y1};
            pillHits.push_back({rToggle, 1});
        }
    }

    int HitPillAt(POINT pt) const
    {
        for (const auto& h : pillHits) {
            if (PtInRect(&h.rc, pt))
                return h.id;
        }
        return 0;
    }

    void ShowMenu(POINT screenPt)
    {
        HMENU menu = CreatePopupMenu();
        if (!blocks.empty()) {
            AppendMenuW(menu, showTranslated ? (MF_STRING | MF_CHECKED) : MF_STRING, kCmdToggleView, Tr(L"Show translated overlay"));
            AppendMenuW(menu, MF_STRING, kCmdCopyTrans, Tr(L"Copy translation"));
            AppendMenuW(menu, MF_STRING, kCmdCopyOrigText, Tr(L"Copy original text"));
            AppendMenuW(menu, MF_STRING, kCmdSendToTranslatePopup, Tr(L"Open in translate popup"));
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        }
        AppendMenuW(menu, MF_STRING, kCmdTranslateOverlay, Tr(L"Translate overlay"));
        AppendMenuW(menu, MF_STRING, kCmdOcr, Tr(L"OCR text"));
        AppendMenuW(menu, MF_STRING, kCmdCopy, Tr(L"Copy image"));
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, alpha == 255 ? (MF_STRING | MF_CHECKED) : MF_STRING, kCmdAlpha100, L"100%");
        AppendMenuW(menu, alpha == 204 ? (MF_STRING | MF_CHECKED) : MF_STRING, kCmdAlpha80, L"80%");
        AppendMenuW(menu, alpha == 153 ? (MF_STRING | MF_CHECKED) : MF_STRING, kCmdAlpha60, L"60%");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, kCmdClose, Tr(L"Close pin"));
        AppendMenuW(menu, MF_STRING, kCmdCloseAll, Tr(L"Close all pins"));

        SetForegroundWindow(hwnd);
        const UINT cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screenPt.x, screenPt.y, 0, hwnd, nullptr);
        DestroyMenu(menu);

        switch (cmd) {
        case kCmdToggleView:
            if (!blocks.empty()) {
                showTranslated = !showTranslated;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            break;
        case kCmdCopyTrans: WriteTextToClipboard(hwnd, CombinedTranslatedText()); break;
        case kCmdCopyOrigText: WriteTextToClipboard(hwnd, layoutOriginalText); break;
        case kCmdSendToTranslatePopup:
            if (manager && manager->onSendToTranslate && !layoutOriginalText.empty())
                manager->onSendToTranslate(layoutOriginalText);
            break;
        case kCmdTranslateOverlay: StartTranslateOverlay(); break;
        case kCmdCopy: WriteTopDownBgraToClipboard(hwnd, pixels, imgW, imgH); break;
        case kCmdOcr: StartOcr(); break;
        case kCmdAlpha100: alpha = 255; SetLayeredWindowAttributes(hwnd, 0, alpha, LWA_ALPHA); break;
        case kCmdAlpha80: alpha = 204; SetLayeredWindowAttributes(hwnd, 0, alpha, LWA_ALPHA); break;
        case kCmdAlpha60: alpha = 153; SetLayeredWindowAttributes(hwnd, 0, alpha, LWA_ALPHA); break;
        case kCmdClose:
            if (manager)
                manager->DestroyPin(this);
            break;
        case kCmdCloseAll:
            if (manager)
                manager->CloseAll();
            break;
        default: break;
        }
    }

    void StartOcr()
    {
        if (!manager)
            return;
        const HWND target = hwnd;
        PinManager* mgr = manager;
        std::vector<uint8_t> copy = pixels;
        const int w = imgW, h = imgH;
        std::thread([mgr, target, buf = std::move(copy), w, h] {
            winrt::init_apartment(winrt::apartment_type::multi_threaded);
            auto res = std::make_unique<PinOcrDone>();
            res->ok = RunOfflineOcrBgra(buf.data(), w, h, res->text, res->error);
            mgr->PostOwnedIfAlive(target, WM_PIN_OCR_DONE, std::move(res));
        }).detach();
    }

    void StartTranslateOverlay()
    {
        if (!manager)
            return;
        KillTimer(hwnd, kTimerHideNotice);
        hasTranslationOverlay = true;
        showTranslated = true;
        translating = true;
        ++transSeq;
        blocks.clear();
        layoutOriginalText.clear();
        statusText = Tr(L"Recognizing text");
        InvalidateRect(hwnd, nullptr, FALSE);

        const HWND target = hwnd;
        PinManager* mgr = manager;
        std::vector<uint8_t> copy = pixels;
        const int w = imgW, h = imgH;
        std::thread([mgr, target, buf = std::move(copy), w, h] {
            winrt::init_apartment(winrt::apartment_type::multi_threaded);
            auto payload = std::make_unique<PinStructOcrDone>();
            payload->doc = RunStructuredOcrBgra(buf.data(), w, h);
            mgr->PostOwnedIfAlive(target, WM_PIN_STRUCT_OCR_DONE, std::move(payload));
        }).detach();
    }

    void OnStructOcrDone(PinStructOcrDone* done)
    {
        if (!done)
            return;
        if (!done->doc.ok || done->doc.blocks.empty()) {
            translating = false;
            statusText = !done->doc.error.empty() ? done->doc.error : Tr(L"No text recognized");
            SetTimer(hwnd, kTimerHideNotice, 2600, nullptr);
            InvalidateRect(hwnd, nullptr, FALSE);
            return;
        }

        layoutOriginalText = done->doc.layoutText;
        blocks.clear();
        blocks.reserve(done->doc.blocks.size());
        for (const auto& b : done->doc.blocks) {
            TranslatedBlock tb;
            tb.box = b.box;
            tb.avgLineHeight = b.avgLineHeight;
            tb.bgColor = b.bgColor;
            tb.fgColor = b.fgColor;
            tb.original = b.text;
            blocks.push_back(std::move(tb));
        }

        if (!manager || !manager->onTranslatePrompt) {
            translating = false;
            statusText = Tr(L"Translator unavailable");
            SetTimer(hwnd, kTimerHideNotice, 2600, nullptr);
            InvalidateRect(hwnd, nullptr, FALSE);
            return;
        }

        statusText = TrFormat(L"Translating %d block(s)", int(blocks.size()));
        InvalidateRect(hwnd, nullptr, FALSE);

        const uint64_t seq = transSeq;
        const HWND target = hwnd;
        PinManager* mgr = manager;
        const std::wstring prompt = BuildBlockTranslatePrompt(blocks, manager->targetLang_);
        manager->onTranslatePrompt(prompt, [mgr, target, seq](const std::wstring& acc, bool isDone, bool ok, const std::wstring& err) {
            auto upd = std::make_unique<PinTransUpdate>();
            upd->seq = seq;
            upd->text = acc;
            upd->done = isDone;
            upd->ok = ok;
            upd->error = err;
            mgr->PostOwnedIfAlive(target, WM_PIN_TRANS_UPDATE, std::move(upd));
        });
    }

    void OnTranslateUpdate(const PinTransUpdate& upd)
    {
        if (upd.seq != transSeq)
            return;
        if (!upd.text.empty()) {
            const auto parsed = ParseNumberedBlocks(upd.text, blocks.size(), upd.done);
            for (size_t i = 0; i < blocks.size() && i < parsed.size(); ++i) {
                if (!parsed[i].empty())
                    blocks[i].translated = parsed[i];
            }
        }
        if (upd.done) {
            translating = false;
            if (upd.ok) {
                statusText.clear();
            } else {
                statusText = !upd.error.empty() ? upd.error : Tr(L"Translation failed");
                SetTimer(hwnd, kTimerHideNotice, 3000, nullptr);
            }
        }
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    void Paint(HDC hdc)
    {
        RECT rc{};
        GetClientRect(hwnd, &rc);
        const int cw = std::max<int>(1, rc.right);
        const int ch = std::max<int>(1, rc.bottom);

        HDC mem = CreateCompatibleDC(hdc);
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = cw;
        bmi.bmiHeader.biHeight = -ch;
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        HBITMAP backBmp = CreateDIBSection(hdc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!backBmp) {
            DeleteDC(mem);
            return;
        }
        HGDIOBJ oldBmp = SelectObject(mem, backBmp);

        BITMAPINFO srcBmi{};
        srcBmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        srcBmi.bmiHeader.biWidth = imgW;
        srcBmi.bmiHeader.biHeight = -imgH;
        srcBmi.bmiHeader.biPlanes = 1;
        srcBmi.bmiHeader.biBitCount = 32;
        srcBmi.bmiHeader.biCompression = BI_RGB;
        SetStretchBltMode(mem, HALFTONE);
        StretchDIBits(mem, 0, 0, cw, ch, 0, 0, imgW, imgH, pixels.data(), &srcBmi, DIB_RGB_COLORS, SRCCOPY);

        // Draw translated layout overlay blocks on top of original text boxes.
        if (hasTranslationOverlay && showTranslated && !blocks.empty()) {
            SetBkMode(mem, TRANSPARENT);
            for (const auto& blk : blocks) {
                if (blk.translated.empty())
                    continue;
                int x0 = std::clamp(int(std::lround(float(blk.box.left) * zoom)) - 2, 2, cw - 6);
                int y0 = std::clamp(int(std::lround(float(blk.box.top) * zoom)) - 2, 2, ch - 6);
                int x1 = std::clamp(int(std::lround(float(blk.box.right) * zoom)) + 2, x0 + 8, cw - 2);
                int y1 = std::clamp(int(std::lround(float(blk.box.bottom) * zoom)) + 2, y0 + 8, ch - 2);

                const RECT boxRc{x0, y0, x1, y1};
                DrawRoundedFilledRect(mem, boxRc, blk.bgColor, blk.bgColor, 6);

                RECT textRc{x0 + 2, y0 + 1, x1 - 2, y1 - 1};
                const int boxW = std::max(8, int(textRc.right - textRc.left));
                const int boxH = std::max(8, int(textRc.bottom - textRc.top));
                const int startPt = std::clamp(int(std::lround(blk.avgLineHeight * zoom * 0.90f)), 10, 44);

                HFONT fitted = nullptr;
                FitFontAndMeasure(mem, blk.translated, boxW, boxH, startPt, fitted);
                if (fitted) {
                    HGDIOBJ oldF = SelectObject(mem, fitted);
                    SetTextColor(mem, blk.fgColor);
                    DrawTextW(mem, blk.translated.c_str(), int(blk.translated.size()), &textRc, DT_LEFT | DT_WORDBREAK | DT_END_ELLIPSIS | DT_NOPREFIX);
                    SelectObject(mem, oldF);
                    DeleteObject(fitted);
                }
            }
        }

        // Top-left live status badge while OCR / translating or showing temporary error
        if (!statusText.empty()) {
            HFONT sf = CreateFontW(-12, 0, 0, 0, FW_MEDIUM, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                   CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
            HGDIOBJ oldF = SelectObject(mem, sf);
            SIZE sz{};
            GetTextExtentPoint32W(mem, statusText.c_str(), int(statusText.size()), &sz);
            const int bw = std::min(cw - 16, int(sz.cx) + 20);
            const RECT sRc{6, 6, 6 + bw, 28};
            DrawRoundedFilledRect(mem, sRc, RGB(17, 24, 39), RGB(56, 189, 248), 10);
            SetBkMode(mem, TRANSPARENT);
            SetTextColor(mem, RGB(240, 249, 255));
            RECT txtRc = sRc;
            DrawTextW(mem, statusText.c_str(), int(statusText.size()), &txtRc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            SelectObject(mem, oldF);
            DeleteObject(sf);
        }

        // Top-right mini action pill on hover or original-preview mode
        UpdatePillLayout(cw);
        if (!pillHits.empty()) {
            HFONT pf = CreateFontW(-11, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                   CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
            HGDIOBJ oldF = SelectObject(mem, pf);
            SetBkMode(mem, TRANSPARENT);
            for (const auto& h : pillHits) {
                const bool hot = hoverPillId == h.id;
                COLORREF bg = RGB(24, 28, 36);
                COLORREF border = RGB(71, 85, 105);
                std::wstring lbl;
                if (h.id == 1) {
                    lbl = showTranslated ? Tr(L"Original") : Tr(L"Translated");
                    bg = hot ? RGB(37, 99, 235) : (showTranslated ? RGB(30, 41, 59) : RGB(16, 185, 129));
                } else if (h.id == 2) {
                    lbl = Tr(L"Copy");
                    bg = hot ? RGB(37, 99, 235) : RGB(30, 41, 59);
                } else {
                    lbl = L"×";
                    bg = hot ? RGB(220, 38, 38) : RGB(30, 41, 59);
                }
                DrawRoundedFilledRect(mem, h.rc, bg, border, 8);
                SetTextColor(mem, RGB(248, 250, 252));
                RECT tr = h.rc;
                DrawTextW(mem, lbl.c_str(), int(lbl.size()), &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            }
            SelectObject(mem, oldF);
            DeleteObject(pf);
        }

        // Subtle accent border frame
        const COLORREF frameCol = (hasTranslationOverlay && translating) ? RGB(245, 158, 11) : RGB(56, 189, 248);
        HPEN pen = CreatePen(PS_SOLID, 2, frameCol);
        HGDIOBJ oldP = SelectObject(mem, pen);
        HGDIOBJ oldB = SelectObject(mem, GetStockObject(NULL_BRUSH));
        Rectangle(mem, 0, 0, cw, ch);
        SelectObject(mem, oldP);
        SelectObject(mem, oldB);
        DeleteObject(pen);

        BitBlt(hdc, 0, 0, cw, ch, mem, 0, 0, SRCCOPY);
        SelectObject(mem, oldBmp);
        DeleteObject(backBmp);
        DeleteDC(mem);
    }

    LRESULT Handle(UINT m, WPARAM w, LPARAM l)
    {
        switch (m) {
        case WM_NCHITTEST: {
            POINT pt{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
            ScreenToClient(hwnd, &pt);
            RECT rc{};
            GetClientRect(hwnd, &rc);
            UpdatePillLayout(rc.right);
            if (HitPillAt(pt) > 0)
                return HTCLIENT;
            return HTCAPTION;
        }
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC hdc = BeginPaint(hwnd, &ps);
            Paint(hdc);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_NCMOUSEMOVE:
        case WM_MOUSEMOVE: {
            if (!hovered) {
                hovered = true;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            if (!trackingMouse) {
                TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE | (m == WM_NCMOUSEMOVE ? TME_NONCLIENT : 0u), hwnd, 0};
                trackingMouse = TrackMouseEvent(&tme) != FALSE;
            }
            if (m == WM_MOUSEMOVE) {
                const POINT pt{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
                const int hit = HitPillAt(pt);
                if (hit != hoverPillId) {
                    hoverPillId = hit;
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
            } else if (hoverPillId != 0) {
                hoverPillId = 0;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        case WM_NCMOUSELEAVE:
        case WM_MOUSELEAVE: {
            trackingMouse = false;
            POINT cur{};
            GetCursorPos(&cur);
            RECT wr{};
            GetWindowRect(hwnd, &wr);
            if (!PtInRect(&wr, cur)) {
                hovered = false;
                hoverPillId = 0;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        case WM_LBUTTONUP: {
            const POINT pt{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
            const int hit = HitPillAt(pt);
            if (hit == 1 && !blocks.empty()) {
                showTranslated = !showTranslated;
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (hit == 2 && !blocks.empty()) {
                WriteTextToClipboard(hwnd, CombinedTranslatedText());
                return 0;
            }
            if (hit == 3 && manager) {
                manager->DestroyPin(this);
                return 0;
            }
            break;
        }
        case WM_MBUTTONUP:
        case WM_NCMBUTTONUP:
            if (!blocks.empty()) {
                showTranslated = !showTranslated;
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            break;
        case WM_MOUSEWHEEL: {
            const int delta = GET_WHEEL_DELTA_WPARAM(w);
            if (manager && manager->wheelOpacity_ && (GetKeyState(VK_CONTROL) & 0x8000) == 0) {
                const int nextAlpha = std::clamp(int(alpha) + (delta > 0 ? 18 : -18), 64, 255);
                alpha = static_cast<BYTE>(nextAlpha);
                SetLayeredWindowAttributes(hwnd, 0, alpha, LWA_ALPHA);
            } else {
                ApplyZoom(zoom + (delta > 0 ? 0.1f : -0.1f));
            }
            return 0;
        }
        case WM_NCLBUTTONDBLCLK:
        case WM_LBUTTONDBLCLK:
            if (manager)
                manager->DestroyPin(this);
            return 0;
        case WM_NCRBUTTONUP:
        case WM_RBUTTONUP:
            ShowMenu(POINT{GET_X_LPARAM(l), GET_Y_LPARAM(l)});
            return 0;
        case WM_KEYDOWN:
            if (w == VK_ESCAPE && manager) {
                manager->DestroyPin(this);
                return 0;
            }
            if (w == VK_SPACE && !blocks.empty()) {
                showTranslated = !showTranslated;
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (w == 'C' && (GetKeyState(VK_CONTROL) & 0x8000)) {
                if (!blocks.empty() && showTranslated)
                    WriteTextToClipboard(hwnd, CombinedTranslatedText());
                else
                    WriteTopDownBgraToClipboard(hwnd, pixels, imgW, imgH);
                return 0;
            }
            break;
        case WM_TIMER:
            if (w == kTimerHideNotice) {
                KillTimer(hwnd, kTimerHideNotice);
                statusText.clear();
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            break;
        case WM_PIN_OCR_DONE:
            if (auto res = TakePosted<PinOcrDone>(l); res && manager && manager->onOcrReady)
                manager->onOcrReady(res->text, res->error);
            return 0;
        case WM_PIN_STRUCT_OCR_DONE:
            if (auto done = TakePosted<PinStructOcrDone>(l))
                OnStructOcrDone(done.get());
            return 0;
        case WM_PIN_TRANS_UPDATE:
            if (auto upd = TakePosted<PinTransUpdate>(l))
                OnTranslateUpdate(*upd);
            return 0;
        case WM_DESTROY:
            if (manager)
                manager->UnregisterLiveHwnd(hwnd);
            break;
        default: break;
        }
        return DefWindowProcW(hwnd, m, w, l);
    }
};

PinManager::PinManager(HINSTANCE instance) : instance_(instance) {}
PinManager::~PinManager() { Shutdown(); }

void PinManager::Apply(const Settings& s)
{
    wheelOpacity_ = s.cwEnabled ? s.cwPinWheelOpacity : false;
    targetLang_ = s.islandTranslateTarget;
}

void PinManager::UnregisterLiveHwnd(HWND hwnd)
{
    std::lock_guard lk(liveMu_);
    liveHwnds_.erase(hwnd);
}

void PinManager::Shutdown()
{
    if (shutdown_)
        return;
    shutdown_ = true;
    CloseAll();
}

void PinManager::CloseAll()
{
    auto old = std::move(pins_);
    pins_.clear();
    for (auto& p : old) {
        if (p && p->hwnd) {
            UnregisterLiveHwnd(p->hwnd);
            DestroyWindow(p->hwnd);
            p->hwnd = nullptr;
        }
    }
}

void PinManager::DestroyPin(PinWindow* pin)
{
    for (auto it = pins_.begin(); it != pins_.end(); ++it) {
        if (it->get() == pin) {
            auto owned = std::move(*it);
            pins_.erase(it);
            if (owned->hwnd) {
                UnregisterLiveHwnd(owned->hwnd);
                DestroyWindow(owned->hwnd);
                owned->hwnd = nullptr;
            }
            break;
        }
    }
}

void PinManager::CreatePin(std::vector<uint8_t> topDownBgra, int width, int height, POINT screenPos)
{
    if (shutdown_ || topDownBgra.empty() || width <= 0 || height <= 0)
        return;
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.style = CS_DBLCLKS;
        wc.hInstance = instance_;
        wc.lpfnWndProc = PinWindow::WndProc;
        wc.lpszClassName = kPinClass;
        wc.hCursor = LoadCursorW(nullptr, IDC_SIZEALL);
        RegisterClassExW(&wc);
        registered = true;
    }

    auto pin = std::make_unique<PinWindow>();
    pin->manager = this;
    pin->pixels = std::move(topDownBgra);
    pin->imgW = width;
    pin->imgH = height;
    pin->hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED, kPinClass, L"Atrium Pin", WS_POPUP, screenPos.x, screenPos.y,
                                width, height, nullptr, nullptr, instance_, pin.get());
    if (!pin->hwnd)
        return;
    {
        std::lock_guard lk(liveMu_);
        liveHwnds_.insert(pin->hwnd);
    }
    SetLayeredWindowAttributes(pin->hwnd, 0, pin->alpha, LWA_ALPHA);
    const DWM_WINDOW_CORNER_PREFERENCE corner = DWMWCP_ROUND;
    DwmSetWindowAttribute(pin->hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));
    ShowWindow(pin->hwnd, SW_SHOWNA);
    pins_.push_back(std::move(pin));
}

void PinManager::CreateTranslatePin(std::vector<uint8_t> topDownBgra, int width, int height, POINT screenPos)
{
    CreatePin(std::move(topDownBgra), width, height, screenPos);
    if (!pins_.empty() && pins_.back())
        pins_.back()->StartTranslateOverlay();
}

} // namespace atrium
