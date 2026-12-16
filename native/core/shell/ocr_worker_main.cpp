// Standalone CPU RapidOCR (PP-OCRv5 + ONNX Runtime) worker process with idle auto-unload.
#include <windows.h>

#pragma warning(push)
#pragma warning(disable : 4100 4127 4244 4267 4458)
#include <onnxruntime_cxx_api.h>
#pragma warning(pop)

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <queue>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

namespace {

constexpr ULONGLONG kIdleExitMs = 45000;
constexpr int kMaxImageDim = 16384;

struct ImageBgr {
    int w = 0;
    int h = 0;
    std::vector<uint8_t> data; // 3 bytes per pixel (BGR)
};

struct OcrDetLine {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
    float score = 0.f;
    std::string text;
};

fs::path WorkerDir()
{
    wchar_t buf[MAX_PATH]{};
    const DWORD len = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (len == 0 || len >= MAX_PATH)
        return {};
    return fs::path(buf).parent_path();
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

bool WaitForRequestOrIdle(HANDLE hIn, HANDLE hParent)
{
    const ULONGLONG deadline = GetTickCount64() + kIdleExitMs;
    for (;;) {
        if (hParent && WaitForSingleObject(hParent, 0) == WAIT_OBJECT_0)
            return false;

        DWORD avail = 0;
        if (!PeekNamedPipe(hIn, nullptr, 0, nullptr, &avail, nullptr)) {
            const DWORD err = GetLastError();
            // Non-pipe stdin (e.g. file redirect in CLI debug): proceed directly to ReadExact.
            if (err == ERROR_INVALID_HANDLE || err == ERROR_INVALID_FUNCTION)
                return true;
            return false;
        }
        if (avail >= 8)
            return true;
        if (GetTickCount64() >= deadline)
            return false;
        Sleep(80);
    }
}

ImageBgr BgraToBgr(const uint8_t* bgra, int w, int h)
{
    ImageBgr out;
    out.w = w;
    out.h = h;
    out.data.resize(size_t(w) * size_t(h) * 3);
    const size_t total = size_t(w) * size_t(h);
    for (size_t i = 0; i < total; ++i) {
        out.data[i * 3 + 0] = bgra[i * 4 + 0];
        out.data[i * 3 + 1] = bgra[i * 4 + 1];
        out.data[i * 3 + 2] = bgra[i * 4 + 2];
    }
    return out;
}

ImageBgr ResizeBilinear(const ImageBgr& src, int dstW, int dstH)
{
    ImageBgr dst;
    dst.w = std::max(1, dstW);
    dst.h = std::max(1, dstH);
    dst.data.resize(size_t(dst.w) * size_t(dst.h) * 3);
    const float sx = float(src.w) / float(dst.w);
    const float sy = float(src.h) / float(dst.h);
    for (int y = 0; y < dst.h; ++y) {
        const float fy = (float(y) + 0.5f) * sy - 0.5f;
        const int y0 = std::clamp(int(std::floor(fy)), 0, src.h - 1);
        const int y1 = std::min(y0 + 1, src.h - 1);
        const float wy = std::clamp(fy - float(y0), 0.0f, 1.0f);
        for (int x = 0; x < dst.w; ++x) {
            const float fx = (float(x) + 0.5f) * sx - 0.5f;
            const int x0 = std::clamp(int(std::floor(fx)), 0, src.w - 1);
            const int x1 = std::min(x0 + 1, src.w - 1);
            const float wx = std::clamp(fx - float(x0), 0.0f, 1.0f);
            const uint8_t* p00 = &src.data[(size_t(y0) * size_t(src.w) + size_t(x0)) * 3];
            const uint8_t* p10 = &src.data[(size_t(y0) * size_t(src.w) + size_t(x1)) * 3];
            const uint8_t* p01 = &src.data[(size_t(y1) * size_t(src.w) + size_t(x0)) * 3];
            const uint8_t* p11 = &src.data[(size_t(y1) * size_t(src.w) + size_t(x1)) * 3];
            uint8_t* d = &dst.data[(size_t(y) * size_t(dst.w) + size_t(x)) * 3];
            for (int c = 0; c < 3; ++c) {
                const float top = float(p00[c]) * (1.f - wx) + float(p10[c]) * wx;
                const float bot = float(p01[c]) * (1.f - wx) + float(p11[c]) * wx;
                d[c] = static_cast<uint8_t>(std::clamp(std::lround(top * (1.f - wy) + bot * wy), 0L, 255L));
            }
        }
    }
    return dst;
}

ImageBgr CropRegion(const ImageBgr& src, int x0, int y0, int x1, int y1)
{
    ImageBgr crop;
    crop.w = std::max(1, x1 - x0);
    crop.h = std::max(1, y1 - y0);
    crop.data.resize(size_t(crop.w) * size_t(crop.h) * 3);
    for (int y = 0; y < crop.h; ++y) {
        const uint8_t* rowSrc = &src.data[(size_t(y0 + y) * size_t(src.w) + size_t(x0)) * 3];
        std::memcpy(&crop.data[size_t(y) * size_t(crop.w) * 3], rowSrc, size_t(crop.w) * 3);
    }
    return crop;
}

void Rotate180InPlace(ImageBgr& img)
{
    const size_t n = size_t(img.w) * size_t(img.h);
    for (size_t i = 0; i < n / 2; ++i) {
        const size_t j = n - 1 - i;
        for (int c = 0; c < 3; ++c)
            std::swap(img.data[i * 3 + size_t(c)], img.data[j * 3 + size_t(c)]);
    }
}

struct DetBox {
    int x0 = 0;
    int y0 = 0;
    int x1 = 0;
    int y1 = 0;
    float score = 0.f;
};

std::vector<DetBox> FindDetBoxes(const float* prob, int w, int h, int srcW, int srcH, float thresh, float boxThresh, float unclipRatio)
{
    std::vector<uint8_t> bin(size_t(w) * size_t(h), 0);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            if (prob[size_t(y) * size_t(w) + size_t(x)] > thresh) {
                bin[size_t(y) * size_t(w) + size_t(x)] = 1;
                if (x + 1 < w)
                    bin[size_t(y) * size_t(w) + size_t(x + 1)] = 1;
                if (y + 1 < h)
                    bin[size_t(y + 1) * size_t(w) + size_t(x)] = 1;
                if (x + 1 < w && y + 1 < h)
                    bin[size_t(y + 1) * size_t(w) + size_t(x + 1)] = 1;
            }
        }
    }

    std::vector<uint8_t> vis(bin.size(), 0);
    std::vector<DetBox> out;
    std::queue<int> q;
    constexpr int kDx[8] = {-1, 0, 1, -1, 1, -1, 0, 1};
    constexpr int kDy[8] = {-1, -1, -1, 0, 0, 1, 1, 1};

    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const int start = y * w + x;
            if (!bin[size_t(start)] || vis[size_t(start)])
                continue;
            vis[size_t(start)] = 1;
            q.push(start);
            int minx = x, maxx = x, miny = y, maxy = y;
            while (!q.empty()) {
                const int cur = q.front();
                q.pop();
                const int cy = cur / w, cx = cur % w;
                minx = std::min(minx, cx);
                maxx = std::max(maxx, cx);
                miny = std::min(miny, cy);
                maxy = std::max(maxy, cy);
                for (int k = 0; k < 8; ++k) {
                    const int nx = cx + kDx[k], ny = cy + kDy[k];
                    if (nx < 0 || ny < 0 || nx >= w || ny >= h)
                        continue;
                    const int ni = ny * w + nx;
                    if (bin[size_t(ni)] && !vis[size_t(ni)]) {
                        vis[size_t(ni)] = 1;
                        q.push(ni);
                    }
                }
            }

            const int bw = maxx - minx + 1, bh = maxy - miny + 1;
            if (std::min(bw, bh) < 3)
                continue;

            double meanProb = 0.0;
            int totalPx = 0;
            for (int py = miny; py <= maxy; ++py) {
                for (int px = minx; px <= maxx; ++px) {
                    meanProb += prob[size_t(py) * size_t(w) + size_t(px)];
                    ++totalPx;
                }
            }
            const float score = totalPx > 0 ? float(meanProb / double(totalPx)) : 0.f;
            if (score < boxThresh)
                continue;

            const float area = float(bw) * float(bh);
            const float perim = 2.0f * (float(bw) + float(bh));
            const float dist = perim > 0.f ? (area * unclipRatio / perim) : 0.f;
            const float ux0 = std::max(0.f, float(minx) - dist);
            const float uy0 = std::max(0.f, float(miny) - dist);
            const float ux1 = std::min(float(w - 1), float(maxx) + dist);
            const float uy1 = std::min(float(h - 1), float(maxy) + dist);

            const int sx0 = std::clamp(int(std::lround(ux0 / float(w) * float(srcW))), 0, srcW - 1);
            const int sy0 = std::clamp(int(std::lround(uy0 / float(h) * float(srcH))), 0, srcH - 1);
            const int sx1 = std::clamp(int(std::lround(ux1 / float(w) * float(srcW))), 0, srcW);
            const int sy1 = std::clamp(int(std::lround(uy1 / float(h) * float(srcH))), 0, srcH);
            if (sx1 - sx0 >= 4 && sy1 - sy0 >= 4)
                out.push_back({sx0, sy0, sx1, sy1, score});
        }
    }
    return out;
}

std::string JsonEscape(const std::string& s)
{
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) {
                char buf[8]{};
                snprintf(buf, sizeof(buf), "\\u%04x", unsigned(c));
                out += buf;
            } else {
                out.push_back(static_cast<char>(c));
            }
            break;
        }
    }
    return out;
}

class RapidOcrRunner {
public:
    explicit RapidOcrRunner(const fs::path& modelDir)
        : env_(ORT_LOGGING_LEVEL_WARNING, "atrium_ocr"),
          memInfo_(Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault))
    {
        Ort::SessionOptions opts;
        const unsigned hw = std::thread::hardware_concurrency();
        const int threads = std::clamp(int(hw / 2), 2, 6);
        opts.SetIntraOpNumThreads(threads);
        opts.SetInterOpNumThreads(1);
        opts.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
        opts.DisableCpuMemArena();

        detSess_ = std::make_unique<Ort::Session>(env_, (modelDir / L"ch_PP-OCRv5_det_mobile.onnx").c_str(), opts);
        clsSess_ = std::make_unique<Ort::Session>(env_, (modelDir / L"ch_PP-LCNet_x0_25_textline_ori_cls_mobile.onnx").c_str(), opts);
        recSess_ = std::make_unique<Ort::Session>(env_, (modelDir / L"ch_PP-OCRv5_rec_mobile.onnx").c_str(), opts);

        Ort::AllocatorWithDefaultOptions alloc;
        auto charMeta = recSess_->GetModelMetadata().LookupCustomMetadataMapAllocated("character", alloc);
        dict_.clear();
        dict_.emplace_back(""); // blank = 0
        if (charMeta) {
            std::istringstream iss(charMeta.get());
            std::string line;
            while (std::getline(iss, line)) {
                if (!line.empty() && line.back() == '\r')
                    line.pop_back();
                dict_.push_back(std::move(line));
            }
        }
        dict_.emplace_back(" ");
    }

    std::vector<OcrDetLine> Run(const ImageBgr& img)
    {
        std::vector<OcrDetLine> results;
        if (img.w <= 0 || img.h <= 0 || img.data.empty())
            return results;

        // 1. Det resize & normalize (ImageNet BGR direct, matching PaddleOCR v5 Det)
        float ratio = 1.0f;
        const int minSide = std::min(img.w, img.h);
        const int maxSide = std::max(img.w, img.h);
        if (minSide < 736)
            ratio = 736.0f / float(minSide);
        if (float(maxSide) * ratio > 1600.0f)
            ratio = 1600.0f / float(maxSide);
        const int dw = std::max(32, int(std::lround(float(img.w) * ratio / 32.0f)) * 32);
        const int dh = std::max(32, int(std::lround(float(img.h) * ratio / 32.0f)) * 32);

        const ImageBgr detImg = (dw == img.w && dh == img.h) ? img : ResizeBilinear(img, dw, dh);
        constexpr float kDetMean[3] = {0.485f, 0.456f, 0.406f};
        constexpr float kDetStd[3] = {0.229f, 0.224f, 0.225f};

        std::vector<float> detTensor(size_t(3) * size_t(dh) * size_t(dw));
        const size_t plane = size_t(dh) * size_t(dw);
        for (int y = 0; y < dh; ++y) {
            for (int x = 0; x < dw; ++x) {
                const size_t pix = size_t(y) * size_t(dw) + size_t(x);
                const uint8_t* px = &detImg.data[pix * 3];
                for (int c = 0; c < 3; ++c)
                    detTensor[size_t(c) * plane + pix] = (float(px[c]) / 255.0f - kDetMean[c]) / kDetStd[c];
            }
        }

        const char* inNames[] = {"x"};
        const char* outNames[] = {"fetch_name_0"};
        const int64_t detShape[4] = {1, 3, dh, dw};
        auto detIn = Ort::Value::CreateTensor<float>(memInfo_, detTensor.data(), detTensor.size(), detShape, 4);
        auto detOut = detSess_->Run(Ort::RunOptions{nullptr}, inNames, &detIn, 1, outNames, 1);
        const float* prob = detOut[0].GetTensorData<float>();

        std::vector<DetBox> boxes = FindDetBoxes(prob, dw, dh, img.w, img.h, 0.3f, 0.5f, 1.6f);
        if (boxes.empty())
            return results;

        std::stable_sort(boxes.begin(), boxes.end(), [](const DetBox& a, const DetBox& b) {
            const int thresh = std::max(10, std::min(a.y1 - a.y0, b.y1 - b.y0) / 2);
            if (std::abs(a.y0 - b.y0) > thresh)
                return a.y0 < b.y0;
            return a.x0 < b.x0;
        });

        // 2. Cls + Rec for each detected line
        std::vector<float> clsTensor(3 * 80 * 160);
        for (const auto& b : boxes) {
            const int cw = b.x1 - b.x0;
            const int ch = b.y1 - b.y0;
            if (cw <= 2 || ch <= 2)
                continue;
            ImageBgr crop = CropRegion(img, b.x0, b.y0, b.x1, b.y1);

            // Textline orientation classifier (PP-OCRv5 shape [1, 3, 80, 160])
            {
                const int clsW = std::min(160, std::max(1, int(std::ceil(80.0f * float(cw) / float(ch)))));
                const ImageBgr clsImg = ResizeBilinear(crop, clsW, 80);
                std::fill(clsTensor.begin(), clsTensor.end(), 0.0f);
                const size_t clsPlane = 80u * 160u;
                for (int y = 0; y < 80; ++y) {
                    for (int x = 0; x < clsW; ++x) {
                        const uint8_t* px = &clsImg.data[(size_t(y) * size_t(clsW) + size_t(x)) * 3];
                        for (int c = 0; c < 3; ++c)
                            clsTensor[size_t(c) * clsPlane + size_t(y) * 160u + size_t(x)] = (float(px[c]) / 255.0f - 0.5f) / 0.5f;
                    }
                }
                const int64_t clsShape[4] = {1, 3, 80, 160};
                auto clsIn = Ort::Value::CreateTensor<float>(memInfo_, clsTensor.data(), clsTensor.size(), clsShape, 4);
                auto clsOut = clsSess_->Run(Ort::RunOptions{nullptr}, inNames, &clsIn, 1, outNames, 1);
                const float* clsLogits = clsOut[0].GetTensorData<float>();
                // clsLogits may be probabilities or logits; compare softmax safely.
                const float m = std::max(clsLogits[0], clsLogits[1]);
                const float e0 = std::exp(clsLogits[0] - m);
                const float e1 = std::exp(clsLogits[1] - m);
                const float p180 = e1 / (e0 + e1);
                if (p180 > 0.90f)
                    Rotate180InPlace(crop);
            }

            // Rec resize & normalize (shape [1, 3, 48, rw])
            const int rw = std::clamp(int(std::ceil(48.0f * float(cw) / float(ch))), 16, 2048);
            const ImageBgr recImg = ResizeBilinear(crop, rw, 48);
            const size_t recPlane = size_t(48) * size_t(rw);
            std::vector<float> recTensor(size_t(3) * recPlane);
            for (int y = 0; y < 48; ++y) {
                for (int x = 0; x < rw; ++x) {
                    const size_t pix = size_t(y) * size_t(rw) + size_t(x);
                    const uint8_t* px = &recImg.data[pix * 3];
                    for (int c = 0; c < 3; ++c)
                        recTensor[size_t(c) * recPlane + pix] = (float(px[c]) / 255.0f - 0.5f) / 0.5f;
                }
            }

            const int64_t recShape[4] = {1, 3, 48, rw};
            auto recIn = Ort::Value::CreateTensor<float>(memInfo_, recTensor.data(), recTensor.size(), recShape, 4);
            auto recOut = recSess_->Run(Ort::RunOptions{nullptr}, inNames, &recIn, 1, outNames, 1);
            const auto rShape = recOut[0].GetTensorTypeAndShapeInfo().GetShape();
            if (rShape.size() < 3 || rShape[1] <= 0 || rShape[2] <= 0)
                continue;
            const int steps = int(rShape[1]);
            const int classes = int(rShape[2]);
            const float* probs = recOut[0].GetTensorData<float>();

            std::string txt;
            int prev = -1;
            double confSum = 0.0;
            int confCnt = 0;
            for (int t = 0; t < steps; ++t) {
                const float* row = probs + size_t(t) * size_t(classes);
                int best = 0;
                float bestVal = row[0];
                for (int c = 1; c < classes; ++c) {
                    if (row[c] > bestVal) {
                        bestVal = row[c];
                        best = c;
                    }
                }
                if (best != 0 && best != prev && best < int(dict_.size())) {
                    txt += dict_[size_t(best)];
                    confSum += bestVal;
                    ++confCnt;
                }
                prev = best;
            }

            while (!txt.empty() && (txt.back() == ' ' || txt.back() == '\t'))
                txt.pop_back();
            size_t lead = 0;
            while (lead < txt.size() && (txt[lead] == ' ' || txt[lead] == '\t'))
                ++lead;
            if (lead > 0)
                txt.erase(0, lead);

            const float avgConf = confCnt > 0 ? float(confSum / double(confCnt)) : 0.f;
            if (!txt.empty() && avgConf >= 0.50f)
                results.push_back({b.x0, b.y0, cw, ch, avgConf, std::move(txt)});
        }
        return results;
    }

private:
    Ort::Env env_;
    Ort::MemoryInfo memInfo_;
    std::unique_ptr<Ort::Session> detSess_;
    std::unique_ptr<Ort::Session> clsSess_;
    std::unique_ptr<Ort::Session> recSess_;
    std::vector<std::string> dict_;
};

std::string SerializeLinesJson(const std::vector<OcrDetLine>& lines)
{
    std::ostringstream oss;
    oss << "{\"ok\":true,\"lines\":[";
    for (size_t i = 0; i < lines.size(); ++i) {
        if (i > 0)
            oss << ",";
        const auto& l = lines[i];
        oss << "{\"x\":" << l.x << ",\"y\":" << l.y << ",\"w\":" << l.w << ",\"h\":" << l.h << ",\"score\":" << l.score
            << ",\"text\":\"" << JsonEscape(l.text) << "\"}";
    }
    oss << "]}";
    return oss.str();
}

std::string SerializeErrorJson(const std::string& msg)
{
    return "{\"ok\":false,\"error\":\"" + JsonEscape(msg) + "\"}";
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    DWORD parentPid = 0;
    for (int i = 1; i + 1 < argc; ++i) {
        if (wcscmp(argv[i], L"--parent-pid") == 0)
            parentPid = static_cast<DWORD>(wcstoul(argv[i + 1], nullptr, 10));
    }

    HANDLE hParent = parentPid != 0 ? OpenProcess(SYNCHRONIZE, FALSE, parentPid) : nullptr;
    HANDLE hIn = GetStdHandle(STD_INPUT_HANDLE);
    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);

    std::unique_ptr<RapidOcrRunner> runner;
    const fs::path modelDir = WorkerDir() / L"models";

    while (WaitForRequestOrIdle(hIn, hParent)) {
        int32_t dims[2]{0, 0};
        if (!ReadExact(hIn, dims, sizeof(dims)))
            break;
        const int w = dims[0];
        const int h = dims[1];
        if (w <= 0 || h <= 0 || w > kMaxImageDim || h > kMaxImageDim)
            break;

        const size_t bgraBytes = size_t(w) * size_t(h) * 4;
        std::vector<uint8_t> bgra(bgraBytes);
        if (!ReadExact(hIn, bgra.data(), bgraBytes))
            break;

        std::string reply;
        try {
            if (!runner)
                runner = std::make_unique<RapidOcrRunner>(modelDir);
            const ImageBgr bgr = BgraToBgr(bgra.data(), w, h);
            const std::vector<OcrDetLine> lines = runner->Run(bgr);
            reply = SerializeLinesJson(lines);
        } catch (const Ort::Exception& ex) {
            reply = SerializeErrorJson(ex.what());
        } catch (const std::exception& ex) {
            reply = SerializeErrorJson(ex.what());
        } catch (...) {
            reply = SerializeErrorJson("RapidOCR worker inference error");
        }

        const uint32_t len = static_cast<uint32_t>(reply.size());
        if (!WriteExact(hOut, &len, sizeof(len)) || (len > 0 && !WriteExact(hOut, reply.data(), len)))
            break;
    }

    if (hParent)
        CloseHandle(hParent);
    return 0;
}
