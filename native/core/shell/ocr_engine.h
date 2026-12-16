// Offline OCR engine: prefers standalone on-demand RapidOCR (PP-OCRv5 + ONNX Runtime) worker
// with 45s idle auto-exit, falling back cleanly to Windows.Media.Ocr, plus layout grouping & color sampling.
#pragma once

#include <windows.h>

#include <cstdint>
#include <string>
#include <vector>

namespace atrium {

struct OcrLine {
    RECT box{};
    float score = 0.f;
    std::wstring text;
};

struct OcrBlock {
    RECT box{};
    float avgLineHeight = 14.f;
    COLORREF bgColor = RGB(30, 32, 38);
    COLORREF fgColor = RGB(246, 248, 252);
    std::wstring text;
    std::vector<OcrLine> lines;
};

struct OcrDocumentResult {
    bool ok = false;
    bool usedRapidOcr = false;
    std::wstring error;
    std::vector<OcrLine> lines;
    std::vector<OcrBlock> blocks;
    std::wstring layoutText;
};

// Runs structured OCR returning ordered lines, column/paragraph blocks with sampled overlay colors,
// and column-aligned layout text.
OcrDocumentResult RunStructuredOcrBgra(const uint8_t* bgra, int width, int height);

// Backward-compatible wrapper returning layout-preserved plain text.
bool RunOfflineOcrBgra(const uint8_t* bgra, int width, int height, std::wstring& textOut, std::wstring& errorOut);

// Exposes block grouping / layout formatting helpers for testing and reuse.
std::vector<OcrBlock> BuildOcrBlocksFromLines(const std::vector<OcrLine>& lines, const uint8_t* bgra, int width, int height);
std::wstring FormatOcrLayoutText(const std::vector<OcrLine>& lines);

// Terminates any warm OCR worker cleanly on shutdown.
void ShutdownOcrWorker();

} // namespace atrium
