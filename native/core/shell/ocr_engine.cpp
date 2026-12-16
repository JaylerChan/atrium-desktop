#include "shell/ocr_engine.h"

#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Globalization.h>
#include <winrt/Windows.Graphics.Imaging.h>
#include <winrt/Windows.Media.Ocr.h>
#include <winrt/Windows.Storage.Streams.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <sstream>
#include <vector>

namespace atrium {

namespace fs = std::filesystem;
namespace json = winrt::Windows::Data::Json;

namespace {

std::wstring Utf8ToWide(const std::string& s)
{
    if (s.empty())
        return {};
    const int needed = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    if (needed <= 0)
        return {};
    std::wstring out(size_t(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), out.data(), needed);
    return out;
}

bool WriteExact(HANDLE h, const void* src, size_t bytes)
{
    const auto* p = static_cast<const uint8_t*>(src);
    size_t done = 0;
    while (done < bytes) {
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(bytes - done, 1u << 20));
        DWORD put = 0;
        if (!WriteFile(h, p + done, chunk, &put, nullptr) || put == 0)
            return false;
        done += put;
    }
    return true;
}

bool ReadExact(HANDLE h, void* dst, size_t bytes)
{
    auto* p = static_cast<uint8_t*>(dst);
    size_t done = 0;
    while (done < bytes) {
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(bytes - done, 1u << 20));
        DWORD got = 0;
        if (!ReadFile(h, p + done, chunk, &got, nullptr) || got == 0)
            return false;
        done += got;
    }
    return true;
}

fs::path ResolveOcrWorkerDir()
{
    wchar_t exe[MAX_PATH]{};
    const DWORD len = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (len == 0 || len >= MAX_PATH)
        return {};
    fs::path dir = fs::path(exe).parent_path();
    for (int i = 0; i < 6 && !dir.empty(); ++i) {
        std::error_code ec;
        const fs::path candidate = dir / L"ocr";
        if (fs::is_regular_file(candidate / L"Atrium.OcrWorker.exe", ec) &&
            fs::is_regular_file(candidate / L"onnxruntime.dll", ec) &&
            fs::is_regular_file(candidate / L"models" / L"ch_PP-OCRv5_det_mobile.onnx", ec)) {
            return candidate;
        }
        dir = dir.parent_path();
    }
    return {};
}

class OcrWorkerClient {
public:
    static OcrWorkerClient& Instance()
    {
        static OcrWorkerClient inst;
        return inst;
    }

    bool Run(const uint8_t* bgra, int width, int height, std::vector<OcrLine>& linesOut, std::wstring& errorOut)
    {
        std::lock_guard lk(mu_);
        if (shutdown_) {
            errorOut = L"OCR worker shutting down";
            return false;
        }
        if (TryQueryOnce(bgra, width, height, linesOut, errorOut))
            return true;
        // Worker may have exited cleanly due to 45s idle timeout; respawn once transparently.
        CloseHandles();
        return TryQueryOnce(bgra, width, height, linesOut, errorOut);
    }

    void Shutdown()
    {
        std::lock_guard lk(mu_);
        shutdown_ = true;
        if (stdinWrite_ && proc_) {
            const int32_t sentinel[2]{-1, -1};
            WriteExact(stdinWrite_, sentinel, sizeof(sentinel));
        }
        CloseHandles();
    }

private:
    bool EnsureStarted(std::wstring& errorOut)
    {
        if (proc_ && WaitForSingleObject(proc_, 0) == WAIT_TIMEOUT)
            return true;
        CloseHandles();

        const fs::path ocrDir = ResolveOcrWorkerDir();
        if (ocrDir.empty()) {
            errorOut = L"RapidOCR worker bundle not found";
            return false;
        }

        SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
        HANDLE inRead = nullptr, inWrite = nullptr, outRead = nullptr, outWrite = nullptr;
        if (!CreatePipe(&inRead, &inWrite, &sa, 0) || !CreatePipe(&outRead, &outWrite, &sa, 0)) {
            if (inRead) CloseHandle(inRead);
            if (inWrite) CloseHandle(inWrite);
            if (outRead) CloseHandle(outRead);
            if (outWrite) CloseHandle(outWrite);
            errorOut = L"Failed to create OCR pipes";
            return false;
        }
        SetHandleInformation(inWrite, HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(outRead, HANDLE_FLAG_INHERIT, 0);

        STARTUPINFOW si{sizeof(si)};
        si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        si.hStdInput = inRead;
        si.hStdOutput = outWrite;
        si.hStdError = GetStdHandle(STD_ERROR_HANDLE);

        const fs::path exePath = ocrDir / L"Atrium.OcrWorker.exe";
        std::wstring cmd = L"\"" + exePath.wstring() + L"\" --parent-pid " + std::to_wstring(GetCurrentProcessId());
        PROCESS_INFORMATION pi{};
        const BOOL ok = CreateProcessW(exePath.c_str(), cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, ocrDir.c_str(), &si, &pi);

        CloseHandle(inRead);
        CloseHandle(outWrite);
        if (!ok) {
            CloseHandle(inWrite);
            CloseHandle(outRead);
            errorOut = L"Failed to start Atrium.OcrWorker.exe";
            return false;
        }

        CloseHandle(pi.hThread);
        proc_ = pi.hProcess;
        stdinWrite_ = inWrite;
        stdoutRead_ = outRead;
        return true;
    }

    bool TryQueryOnce(const uint8_t* bgra, int width, int height, std::vector<OcrLine>& linesOut, std::wstring& errorOut)
    {
        if (!EnsureStarted(errorOut))
            return false;

        const int32_t dims[2]{width, height};
        const size_t bgraBytes = size_t(width) * size_t(height) * 4;
        if (!WriteExact(stdinWrite_, dims, sizeof(dims)) || !WriteExact(stdinWrite_, bgra, bgraBytes)) {
            errorOut = L"Failed to send image to OCR worker";
            return false;
        }

        uint32_t len = 0;
        if (!ReadExact(stdoutRead_, &len, sizeof(len)) || len == 0 || len > (8u << 20)) {
            errorOut = L"Failed to read OCR worker response";
            return false;
        }
        std::string payload(len, '\0');
        if (!ReadExact(stdoutRead_, payload.data(), len)) {
            errorOut = L"Truncated OCR worker response";
            return false;
        }

        json::JsonObject obj{nullptr};
        if (!json::JsonObject::TryParse(Utf8ToWide(payload), obj) || !obj) {
            errorOut = L"Invalid OCR worker JSON";
            return false;
        }
        if (!obj.GetNamedBoolean(L"ok", false)) {
            errorOut = obj.HasKey(L"error") ? std::wstring(obj.GetNamedString(L"error", L"")) : L"OCR worker failed";
            return false;
        }

        linesOut.clear();
        if (obj.HasKey(L"lines")) {
            const auto arr = obj.GetNamedArray(L"lines");
            for (const auto& v : arr) {
                if (v.ValueType() != json::JsonValueType::Object)
                    continue;
                const auto lo = v.GetObject();
                const int x = static_cast<int>(std::lround(lo.GetNamedNumber(L"x", 0.0)));
                const int y = static_cast<int>(std::lround(lo.GetNamedNumber(L"y", 0.0)));
                const int w = static_cast<int>(std::lround(lo.GetNamedNumber(L"w", 0.0)));
                const int h = static_cast<int>(std::lround(lo.GetNamedNumber(L"h", 0.0)));
                const float score = static_cast<float>(lo.GetNamedNumber(L"score", 0.0));
                std::wstring txt(lo.GetNamedString(L"text", L""));
                if (!txt.empty() && w > 0 && h > 0)
                    linesOut.push_back({RECT{x, y, x + w, y + h}, score, std::move(txt)});
            }
        }
        return true;
    }

    void CloseHandles()
    {
        if (stdinWrite_) {
            CloseHandle(stdinWrite_);
            stdinWrite_ = nullptr;
        }
        if (stdoutRead_) {
            CloseHandle(stdoutRead_);
            stdoutRead_ = nullptr;
        }
        if (proc_) {
            WaitForSingleObject(proc_, 300);
            CloseHandle(proc_);
            proc_ = nullptr;
        }
    }

    std::mutex mu_;
    bool shutdown_ = false;
    HANDLE proc_ = nullptr;
    HANDLE stdinWrite_ = nullptr;
    HANDLE stdoutRead_ = nullptr;
};

bool RunWindowsFallbackOcr(const uint8_t* bgra, int width, int height, std::vector<OcrLine>& linesOut, std::wstring& errorOut)
{
    linesOut.clear();
    try {
        using namespace winrt::Windows::Graphics::Imaging;
        using namespace winrt::Windows::Media::Ocr;
        using namespace winrt::Windows::Storage::Streams;

        OcrEngine engine = OcrEngine::TryCreateFromUserProfileLanguages();
        if (!engine) {
            const auto langs = OcrEngine::AvailableRecognizerLanguages();
            if (langs.Size() > 0)
                engine = OcrEngine::TryCreateFromLanguage(langs.GetAt(0));
        }
        if (!engine) {
            errorOut = L"No Windows OCR language pack available";
            return false;
        }

        const size_t byteCount = size_t(width) * size_t(height) * 4;
        DataWriter writer;
        writer.WriteBytes(winrt::array_view<const uint8_t>(bgra, bgra + byteCount));
        const IBuffer buf = writer.DetachBuffer();
        const SoftwareBitmap bmp = SoftwareBitmap::CreateCopyFromBuffer(buf, BitmapPixelFormat::Bgra8, width, height, BitmapAlphaMode::Ignore);

        const OcrResult res = engine.RecognizeAsync(bmp).get();
        if (!res) {
            errorOut = L"OCR recognition returned null";
            return false;
        }
        for (const auto& line : res.Lines()) {
            const std::wstring lineTxt(line.Text());
            if (lineTxt.empty())
                continue;
            RECT box{INT_MAX, INT_MAX, 0, 0};
            bool hasRect = false;
            for (const auto& word : line.Words()) {
                const auto r = word.BoundingRect();
                box.left = std::min(box.left, LONG(std::floor(r.X)));
                box.top = std::min(box.top, LONG(std::floor(r.Y)));
                box.right = std::max(box.right, LONG(std::ceil(r.X + r.Width)));
                box.bottom = std::max(box.bottom, LONG(std::ceil(r.Y + r.Height)));
                hasRect = true;
            }
            if (!hasRect)
                box = RECT{0, 0, width, height};
            box.left = std::clamp(box.left, 0L, LONG(width - 1));
            box.top = std::clamp(box.top, 0L, LONG(height - 1));
            box.right = std::clamp(box.right, box.left + 1L, LONG(width));
            box.bottom = std::clamp(box.bottom, box.top + 1L, LONG(height));
            linesOut.push_back({box, 0.85f, lineTxt});
        }
        return true;
    } catch (const winrt::hresult_error& ex) {
        errorOut = std::wstring(ex.message());
        return false;
    } catch (...) {
        errorOut = L"OCR failed";
        return false;
    }
}

void SampleBlockColors(const RECT& box, const uint8_t* bgra, int width, int height, COLORREF& outBg, COLORREF& outFg)
{
    if (!bgra || width <= 0 || height <= 0) {
        outBg = RGB(28, 31, 38);
        outFg = RGB(246, 248, 252);
        return;
    }

    std::vector<uint8_t> rs, gs, bs;
    auto pushPx = [&](int x, int y) {
        if (x < 0 || y < 0 || x >= width || y >= height)
            return;
        const size_t idx = (size_t(y) * size_t(width) + size_t(x)) * 4;
        bs.push_back(bgra[idx + 0]);
        gs.push_back(bgra[idx + 1]);
        rs.push_back(bgra[idx + 2]);
    };

    const int pad = 2;
    const int x0 = std::clamp(int(box.left) - pad, 0, width - 1);
    const int x1 = std::clamp(int(box.right) + pad, 0, width - 1);
    const int y0 = std::clamp(int(box.top) - pad, 0, height - 1);
    const int y1 = std::clamp(int(box.bottom) + pad, 0, height - 1);
    const int stepX = std::max(1, (x1 - x0) / 32);
    const int stepY = std::max(1, (y1 - y0) / 16);

    for (int x = x0; x <= x1; x += stepX) {
        pushPx(x, y0);
        pushPx(x, y1);
    }
    for (int y = y0; y <= y1; y += stepY) {
        pushPx(x0, y);
        pushPx(x1, y);
    }

    if (rs.empty()) {
        outBg = RGB(28, 31, 38);
        outFg = RGB(246, 248, 252);
        return;
    }
    const size_t mid = rs.size() / 2;
    std::nth_element(rs.begin(), rs.begin() + mid, rs.end());
    std::nth_element(gs.begin(), gs.begin() + mid, gs.end());
    std::nth_element(bs.begin(), bs.begin() + mid, bs.end());
    const uint8_t r = rs[mid], g = gs[mid], b = bs[mid];
    outBg = RGB(r, g, b);

    const double lum = (0.299 * r + 0.587 * g + 0.114 * b) / 255.0;
    outFg = lum > 0.54 ? RGB(20, 22, 28) : RGB(246, 248, 252);
}

bool NeedsWordSpace(wchar_t a, wchar_t b)
{
    auto isAsciiGraph = [](wchar_t ch) {
        return ch >= 0x21 && ch <= 0x7E;
    };
    return isAsciiGraph(a) && isAsciiGraph(b);
}

std::wstring SmartJoinText(const std::wstring& a, const std::wstring& b)
{
    if (a.empty())
        return b;
    if (b.empty())
        return a;
    if (NeedsWordSpace(a.back(), b.front()))
        return a + L" " + b;
    return a + b;
}

bool SameVisualRow(const RECT& a, const RECT& b)
{
    const float hA = float(std::max<LONG>(1, a.bottom - a.top));
    const float hB = float(std::max<LONG>(1, b.bottom - b.top));
    const float cyA = 0.5f * float(a.top + a.bottom);
    const float cyB = 0.5f * float(b.top + b.bottom);
    return std::fabs(cyA - cyB) <= 0.45f * std::min(hA, hB);
}

} // namespace

std::vector<OcrBlock> BuildOcrBlocksFromLines(const std::vector<OcrLine>& lines, const uint8_t* bgra, int width, int height)
{
    std::vector<OcrLine> sorted = lines;
    std::stable_sort(sorted.begin(), sorted.end(), [](const OcrLine& a, const OcrLine& b) {
        if (!SameVisualRow(a.box, b.box))
            return (a.box.top + a.box.bottom) < (b.box.top + b.box.bottom);
        return a.box.left < b.box.left;
    });

    std::vector<OcrBlock> blocks;
    for (const auto& l : sorted) {
        if (l.text.empty())
            continue;
        const float lh = float(std::max<LONG>(1, l.box.bottom - l.box.top));
        int mergeIdx = -1;
        float bestGap = 1e9f;

        for (int i = int(blocks.size()) - 1; i >= 0; --i) {
            const auto& blk = blocks[size_t(i)];
            const float bh = blk.avgLineHeight;
            const float hRatio = lh / std::max(1.0f, bh);
            if (hRatio < 0.62f || hRatio > 1.60f)
                continue;

            const float vGap = float(l.box.top - blk.box.bottom);
            if (vGap < -0.25f * bh || vGap > 0.42f * bh)
                continue;

            // Require clear same-column alignment & horizontal overlap to avoid merging across columns.
            const LONG overlap = std::min(l.box.right, blk.box.right) - std::max(l.box.left, blk.box.left);
            const float leftDiff = std::fabs(float(l.box.left - blk.box.left));
            const float midA = 0.5f * float(l.box.left + l.box.right);
            const float midB = 0.5f * float(blk.box.left + blk.box.right);
            const float midDiff = std::fabs(midA - midB);
            if (overlap <= 0 && leftDiff > bh * 2.5f)
                continue;
            if (leftDiff > bh * 3.0f && midDiff > bh * 2.5f)
                continue;

            if (vGap < bestGap) {
                bestGap = vGap;
                mergeIdx = i;
            }
        }

        if (mergeIdx >= 0) {
            auto& blk = blocks[size_t(mergeIdx)];
            blk.box.left = std::min(blk.box.left, l.box.left);
            blk.box.top = std::min(blk.box.top, l.box.top);
            blk.box.right = std::max(blk.box.right, l.box.right);
            blk.box.bottom = std::max(blk.box.bottom, l.box.bottom);
            const size_t n = blk.lines.size();
            blk.avgLineHeight = (blk.avgLineHeight * float(n) + lh) / float(n + 1);
            blk.text = SmartJoinText(blk.text, l.text);
            blk.lines.push_back(l);
        } else {
            OcrBlock blk;
            blk.box = l.box;
            blk.avgLineHeight = lh;
            blk.text = l.text;
            blk.lines.push_back(l);
            blocks.push_back(std::move(blk));
        }
    }

    for (auto& blk : blocks)
        SampleBlockColors(blk.box, bgra, width, height, blk.bgColor, blk.fgColor);
    return blocks;
}

std::wstring FormatOcrLayoutText(const std::vector<OcrLine>& lines)
{
    if (lines.empty())
        return {};
    std::vector<OcrLine> sorted = lines;
    std::stable_sort(sorted.begin(), sorted.end(), [](const OcrLine& a, const OcrLine& b) {
        if (!SameVisualRow(a.box, b.box))
            return (a.box.top + a.box.bottom) < (b.box.top + b.box.bottom);
        return a.box.left < b.box.left;
    });

    std::vector<std::vector<OcrLine>> rows;
    for (const auto& l : sorted) {
        if (l.text.empty())
            continue;
        if (!rows.empty() && SameVisualRow(rows.back().front().box, l.box)) {
            rows.back().push_back(l);
        } else {
            rows.push_back({l});
        }
    }
    if (rows.empty())
        return {};

    LONG minLeft = LONG_MAX;
    for (const auto& row : rows) {
        for (const auto& item : row)
            minLeft = std::min(minLeft, item.box.left);
    }

    std::wstring out;
    for (size_t r = 0; r < rows.size(); ++r) {
        auto& row = rows[r];
        std::stable_sort(row.begin(), row.end(), [](const OcrLine& a, const OcrLine& b) { return a.box.left < b.box.left; });

        if (r > 0) {
            const LONG prevBot = rows[r - 1].front().box.bottom;
            const LONG prevH = std::max<LONG>(1, rows[r - 1].front().box.bottom - rows[r - 1].front().box.top);
            out += L"\r\n";
            if (row.front().box.top - prevBot > prevH)
                out += L"\r\n";
        }

        const float charW = std::max(6.0f, float(row.front().box.bottom - row.front().box.top) * 0.55f);
        const int indentSpaces = std::clamp(int(std::lround(float(row.front().box.left - minLeft) / charW)), 0, 24);
        if (indentSpaces >= 2)
            out.append(size_t(indentSpaces), L' ');

        for (size_t c = 0; c < row.size(); ++c) {
            if (c > 0) {
                const LONG gapPx = std::max<LONG>(0, row[c].box.left - row[c - 1].box.right);
                const int spaces = std::clamp(int(std::lround(float(gapPx) / charW)), 2, 16);
                out.append(size_t(spaces), L' ');
            }
            out += row[c].text;
        }
    }
    return out;
}

OcrDocumentResult RunStructuredOcrBgra(const uint8_t* bgra, int width, int height)
{
    OcrDocumentResult res;
    if (!bgra || width <= 0 || height <= 0) {
        res.error = L"Empty image buffer";
        return res;
    }

    std::wstring workerErr;
    if (OcrWorkerClient::Instance().Run(bgra, width, height, res.lines, workerErr)) {
        res.usedRapidOcr = true;
    } else if (!RunWindowsFallbackOcr(bgra, width, height, res.lines, res.error)) {
        if (!workerErr.empty() && res.error.empty())
            res.error = workerErr;
        return res;
    }

    if (res.lines.empty()) {
        res.error = L"No text recognized";
        return res;
    }
    res.blocks = BuildOcrBlocksFromLines(res.lines, bgra, width, height);
    res.layoutText = FormatOcrLayoutText(res.lines);
    if (res.layoutText.empty()) {
        res.error = L"No text recognized";
        return res;
    }
    res.ok = true;
    return res;
}

bool RunOfflineOcrBgra(const uint8_t* bgra, int width, int height, std::wstring& textOut, std::wstring& errorOut)
{
    textOut.clear();
    errorOut.clear();
    const OcrDocumentResult doc = RunStructuredOcrBgra(bgra, width, height);
    if (!doc.ok) {
        errorOut = doc.error;
        return false;
    }
    textOut = doc.layoutText;
    return true;
}

void ShutdownOcrWorker()
{
    OcrWorkerClient::Instance().Shutdown();
}

} // namespace atrium
