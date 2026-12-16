#include "shell/ime_caret_tracker.h"

#include "posted.h"
#include "shell/ime_rules.h"
#include "win32_path.h"

#include <oleacc.h>
#include <uiautomation.h>
#include <winrt/base.h>

#include <algorithm>
#include <filesystem>
#include <sstream>

namespace atrium {

namespace {

namespace fs = std::filesystem;

ImeCaretTracker* g_caretTracker = nullptr;

std::vector<std::wstring> SplitChain(const std::wstring& text)
{
    std::vector<std::wstring> out;
    std::wstringstream ss(text);
    std::wstring tok;
    while (std::getline(ss, tok, L'>')) {
        if (!tok.empty())
            out.push_back(tok);
    }
    return out;
}

std::vector<POINT> ParseOffsetChain(const std::wstring& text)
{
    std::vector<POINT> out;
    std::wstringstream ss(text);
    std::wstring tok;
    while (std::getline(ss, tok, L'>')) {
        POINT pt{};
        const size_t slash = tok.find(L'/');
        if (slash != std::wstring::npos) {
            pt.x = _wtoi(tok.substr(0, slash).c_str());
            pt.y = _wtoi(tok.substr(slash + 1).c_str());
        }
        out.push_back(pt);
    }
    return out;
}

bool LooksLikeJavaWindow(const WindowContext& ctx)
{
    if (ctx.windowClass.starts_with(L"SunAwt") || ctx.controlClass.starts_with(L"SunAwt"))
        return true;
    const std::wstring p = FoldCase(ctx.process);
    return p.find(L"idea") != std::wstring::npos || p.find(L"pycharm") != std::wstring::npos ||
           p.find(L"clion") != std::wstring::npos || p.find(L"webstorm") != std::wstring::npos ||
           p.find(L"goland") != std::wstring::npos || p.find(L"rider") != std::wstring::npos ||
           p.find(L"datagrip") != std::wstring::npos || p.find(L"studio64") != std::wstring::npos ||
           p.find(L"java") != std::wstring::npos;
}

bool RectLooksReasonable(const RECT& r)
{
    if (r.left == 0 && r.top == 0 && r.right == 0 && r.bottom == 0)
        return false;
    const int w = r.right - r.left;
    const int h = r.bottom - r.top;
    return w >= 0 && w <= 80 && h >= 4 && h <= 400;
}

class JabBridge {
public:
    ~JabBridge()
    {
        if (dll_) {
            FreeLibrary(dll_);
            dll_ = nullptr;
        }
    }

    bool TryGetCaret(HWND fg, const std::wstring& fgProcessPath, RECT& outRect)
    {
        if (!EnsureLoaded(fgProcessPath))
            return false;
        if (!isJavaWindow_ || !getContextFocus_ || !getCaretLocation_)
            return false;
        if (!isJavaWindow_(fg))
            return false;
        long vmId = 0;
        int64_t ac = 0;
        if (!getContextFocus_(fg, &vmId, &ac) || ac == 0)
            return false;
        struct JabCaretLocation {
            int x;
            int y;
            int width;
            int height;
        } loc{};
        if (!getCaretLocation_(vmId, ac, &loc, 0))
            return false;
        if (loc.x == 0 && loc.y == 0)
            return false;
        outRect = RECT{loc.x, loc.y, loc.x + (std::max)(1, loc.width), loc.y + (std::max)(16, loc.height)};
        return true;
    }

private:
    using FnVoid = void(__cdecl*)();
    using FnIsJavaWindow = BOOL(__cdecl*)(HWND);
    using FnGetFocus = BOOL(__cdecl*)(HWND, long*, int64_t*);
    using FnGetCaret = BOOL(__cdecl*)(long, int64_t, void*, int);

    bool EnsureLoaded(const std::wstring& fgProcessPath)
    {
        if (initialized_)
            return dll_ != nullptr;
        initialized_ = true;

        std::vector<std::wstring> candidates = {L"WindowsAccessBridge-64.dll"};
        wchar_t javaHome[MAX_PATH * 2]{};
        if (GetEnvironmentVariableW(L"JAVA_HOME", javaHome, DWORD(sizeof(javaHome) / sizeof(javaHome[0]))) > 0)
            candidates.push_back((fs::path(javaHome) / L"bin" / L"WindowsAccessBridge-64.dll").wstring());
        if (!fgProcessPath.empty()) {
            const fs::path exeDir = fs::path(fgProcessPath).parent_path();
            candidates.push_back((exeDir / L"WindowsAccessBridge-64.dll").wstring());
            candidates.push_back((exeDir.parent_path() / L"jbr" / L"bin" / L"WindowsAccessBridge-64.dll").wstring());
        }

        for (const auto& c : candidates) {
            dll_ = LoadLibraryW(c.c_str());
            if (dll_)
                break;
        }
        if (!dll_)
            return false;

        auto runFn = reinterpret_cast<FnVoid>(GetProcAddress(dll_, "Windows_run"));
        isJavaWindow_ = reinterpret_cast<FnIsJavaWindow>(GetProcAddress(dll_, "isJavaWindow"));
        getContextFocus_ = reinterpret_cast<FnGetFocus>(GetProcAddress(dll_, "getAccessibleContextWithFocus"));
        getCaretLocation_ = reinterpret_cast<FnGetCaret>(GetProcAddress(dll_, "getCaretLocation"));
        if (!runFn || !isJavaWindow_ || !getContextFocus_ || !getCaretLocation_) {
            FreeLibrary(dll_);
            dll_ = nullptr;
            return false;
        }
        runFn();
        return true;
    }

    bool initialized_ = false;
    HMODULE dll_ = nullptr;
    FnIsJavaWindow isJavaWindow_ = nullptr;
    FnGetFocus getContextFocus_ = nullptr;
    FnGetCaret getCaretLocation_ = nullptr;
};

bool TryMsaaCaret(HWND target, RECT& outRect)
{
    if (!target || !IsWindow(target))
        return false;
    winrt::com_ptr<IAccessible> acc;
    if (FAILED(AccessibleObjectFromWindow(target, DWORD(OBJID_CARET), IID_IAccessible, reinterpret_cast<void**>(acc.put()))) || !acc)
        return false;
    long x = 0, y = 0, w = 0, h = 0;
    VARIANT varChild{};
    varChild.vt = VT_I4;
    varChild.lVal = CHILDID_SELF;
    if (FAILED(acc->accLocation(&x, &y, &w, &h, varChild)))
        return false;
    const RECT rc{x, y, x + w, y + h};
    if (!RectLooksReasonable(rc))
        return false;
    outRect = rc;
    return true;
}

bool TryUiaCaret(IUIAutomation* uia, RECT& outRect)
{
    if (!uia)
        return false;
    winrt::com_ptr<IUIAutomationCacheRequest> cache;
    if (FAILED(uia->CreateCacheRequest(cache.put())) || !cache)
        return false;
    cache->AddPattern(UIA_TextPatternId);
    cache->AddPattern(UIA_TextPattern2Id);

    winrt::com_ptr<IUIAutomationElement> focused;
    if (FAILED(uia->GetFocusedElementBuildCache(cache.get(), focused.put())) || !focused)
        return false;

    winrt::com_ptr<IUIAutomationTextRange> range;
    winrt::com_ptr<IUIAutomationTextPattern2> tp2;
    if (SUCCEEDED(focused->GetCachedPatternAs(UIA_TextPattern2Id, IID_PPV_ARGS(tp2.put()))) && tp2) {
        BOOL active = FALSE;
        tp2->GetCaretRange(&active, range.put());
    }
    if (!range) {
        winrt::com_ptr<IUIAutomationTextPattern> tp;
        if (SUCCEEDED(focused->GetCachedPatternAs(UIA_TextPatternId, IID_PPV_ARGS(tp.put()))) && tp) {
            winrt::com_ptr<IUIAutomationTextRangeArray> sel;
            int len = 0;
            if (SUCCEEDED(tp->GetSelection(sel.put())) && sel && SUCCEEDED(sel->get_Length(&len)) && len > 0) {
                if (SUCCEEDED(sel->GetElement(len - 1, range.put())) && range)
                    range->MoveEndpointByRange(TextPatternRangeEndpoint_Start, range.get(), TextPatternRangeEndpoint_End);
            }
        }
    }
    if (!range)
        return false;

    SAFEARRAY* psa = nullptr;
    auto readRectFromArray = [&](bool rightEdge) -> bool {
        if (!psa)
            return false;
        LONG lBound = 0, uBound = -1;
        SafeArrayGetLBound(psa, 1, &lBound);
        SafeArrayGetUBound(psa, 1, &uBound);
        bool ok = false;
        if (uBound - lBound >= 3) {
            double* data = nullptr;
            if (SUCCEEDED(SafeArrayAccessData(psa, reinterpret_cast<void**>(&data))) && data) {
                const int left = int(std::lround(rightEdge ? (data[0] + data[2]) : data[0]));
                const int top = int(std::lround(data[1]));
                const int h = (std::max)(12, int(std::lround(data[3])));
                const RECT rc{left, top, left, top + h};
                if (RectLooksReasonable(rc)) {
                    outRect = rc;
                    ok = true;
                }
                SafeArrayUnaccessData(psa);
            }
        }
        SafeArrayDestroy(psa);
        psa = nullptr;
        return ok;
    };

    if (SUCCEEDED(range->ExpandToEnclosingUnit(TextUnit_Character)) && SUCCEEDED(range->GetBoundingRectangles(&psa)) &&
        readRectFromArray(false)) {
        return true;
    }
    if (psa) {
        SafeArrayDestroy(psa);
        psa = nullptr;
    }
    if (SUCCEEDED(range->ExpandToEnclosingUnit(TextUnit_Line)) && SUCCEEDED(range->GetBoundingRectangles(&psa)) && readRectFromArray(true)) {
        return true;
    }
    if (psa)
        SafeArrayDestroy(psa);
    return false;
}

bool TryWpfCaret(IUIAutomation* uia, RECT& outRect)
{
    if (!uia)
        return false;
    winrt::com_ptr<IUIAutomationElement> focused;
    if (FAILED(uia->GetFocusedElement(focused.put())) || !focused)
        return false;
    winrt::com_ptr<IUIAutomationCacheRequest> cache;
    winrt::com_ptr<IUIAutomationCondition> rawCond;
    if (FAILED(uia->CreateCacheRequest(cache.put())) || !cache || FAILED(uia->get_RawViewCondition(rawCond.put())) || !rawCond)
        return false;
    cache->put_TreeFilter(rawCond.get());
    cache->AddProperty(UIA_BoundingRectanglePropertyId);

    VARIANT var{};
    var.vt = VT_BSTR;
    var.bstrVal = SysAllocString(L"WpfCaret");
    winrt::com_ptr<IUIAutomationCondition> cond;
    const HRESULT hrCond = uia->CreatePropertyCondition(UIA_ClassNamePropertyId, var, cond.put());
    VariantClear(&var);
    if (FAILED(hrCond) || !cond)
        return false;

    winrt::com_ptr<IUIAutomationElement> caretEle;
    if (FAILED(focused->FindFirstBuildCache(TreeScope_Descendants, cond.get(), cache.get(), caretEle.put())) || !caretEle)
        return false;
    RECT rc{};
    if (FAILED(caretEle->get_CachedBoundingRectangle(&rc)) || !RectLooksReasonable(rc))
        return false;
    outRect = rc;
    return true;
}

} // namespace

ResolvedCaretChain ResolveCaretChainForWindow(const WindowContext& ctx, const ImeSymbolConfig& cfg)
{
    ResolvedCaretChain out;
    for (const auto& rule : cfg.captureRules) {
        if (!rule.process.empty() && SafeRegexMatch(ctx.process, rule.process)) {
            out.engines = SplitChain(rule.chain);
            out.engineOffsets = ParseOffsetChain(rule.chainOffsets);
            break;
        }
    }
    if (out.engines.empty()) {
        if (ctx.controlClass.starts_with(L"Windows.UI.") || ctx.controlClass.starts_with(L"Microsoft.UI.") ||
            ctx.windowClass.starts_with(L"Windows.UI.") || ctx.windowClass.starts_with(L"Microsoft.UI.")) {
            out.engines = {L"UIA", L"GUI", L"MSAA"};
        } else {
            out.engines = {L"GUI", L"UIA", L"MSAA"};
        }
    }
    if (cfg.jabEnabled && LooksLikeJavaWindow(ctx)) {
        if (std::find(out.engines.begin(), out.engines.end(), L"JAB") == out.engines.end())
            out.engines.insert(out.engines.begin(), L"JAB");
    }
    return out;
}

bool ImeCaretTracker::TryGuiCaret(HWND focus, RECT& outRect)
{
    const DWORD tid = focus ? GetWindowThreadProcessId(focus, nullptr) : 0;
    GUITHREADINFO info{sizeof(info)};
    if (!GetGUIThreadInfo(tid, &info))
        return false;
    if (!info.hwndCaret || IsRectEmpty(&info.rcCaret))
        return false;
    RECT rc = info.rcCaret;
    MapWindowPoints(info.hwndCaret, nullptr, reinterpret_cast<POINT*>(&rc), 2);
    if (!RectLooksReasonable(rc))
        return false;
    outRect = rc;
    return true;
}

ImeCaretTracker::ImeCaretTracker(HWND notifyWindow, UINT notifyMessage) : notifyWindow_(notifyWindow), notifyMessage_(notifyMessage)
{
    g_caretTracker = this;
    worker_ = std::thread([this] { WorkerLoop(); });
}

ImeCaretTracker::~ImeCaretTracker() { Shutdown(); }

void ImeCaretTracker::Shutdown()
{
    SetActive(false);
    stop_ = true;
    cv_.notify_all();
    if (worker_.joinable())
        worker_.join();
    if (g_caretTracker == this)
        g_caretTracker = nullptr;
}

void ImeCaretTracker::SetActive(bool active)
{
    const bool prev = active_.exchange(active);
    if (active && !prev) {
        if (!caretEventHook_) {
            caretEventHook_ =
                SetWinEventHook(EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE, nullptr, &OnCaretWinEvent, 0, 0, WINEVENT_OUTOFCONTEXT);
        }
    } else if (!active && prev) {
        if (caretEventHook_) {
            UnhookWinEvent(caretEventHook_);
            caretEventHook_ = nullptr;
        }
    }
}

void CALLBACK ImeCaretTracker::OnCaretWinEvent(HWINEVENTHOOK, DWORD event, HWND, LONG idObject, LONG, DWORD, DWORD)
{
    if (!g_caretTracker || !g_caretTracker->active_.load())
        return;
    if (event != EVENT_OBJECT_LOCATIONCHANGE || idObject != OBJID_CARET)
        return;
    std::lock_guard g(g_caretTracker->mutex_);
    if (g_caretTracker->lastRequest_.ctx.hwnd) {
        g_caretTracker->pending_ = g_caretTracker->lastRequest_;
        g_caretTracker->pending_.seq = ++g_caretTracker->seqCounter_;
        g_caretTracker->hasPending_ = true;
        g_caretTracker->cv_.notify_one();
    }
}

void ImeCaretTracker::RequestProbe(const WindowContext& ctx, const ImeSymbolConfig& cfg)
{
    if (!active_.load() || !ctx.hwnd)
        return;
    ProbeRequest req;
    req.ctx = ctx;
    req.chain = ResolveCaretChainForWindow(ctx, cfg);
    req.jabEnabled = cfg.jabEnabled;
    {
        std::lock_guard g(mutex_);
        req.seq = ++seqCounter_;
        lastRequest_ = req;
        pending_ = std::move(req);
        hasPending_ = true;
    }
    cv_.notify_one();
}

void ImeCaretTracker::WorkerLoop()
{
    SetThreadDescription(GetCurrentThread(), L"Atrium IME Caret");
    const HRESULT coHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    winrt::com_ptr<IUIAutomation> uia;
    if (SUCCEEDED(coHr) || coHr == RPC_E_CHANGED_MODE)
        CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(uia.put()));

    JabBridge jab;

    while (!stop_) {
        ProbeRequest req;
        {
            std::unique_lock lk(mutex_);
            cv_.wait(lk, [&] { return stop_ || hasPending_; });
            if (stop_)
                break;
            req = std::move(pending_);
            hasPending_ = false;
        }
        if (!active_.load() || !req.ctx.hwnd || !IsWindow(req.ctx.hwnd))
            continue;

        auto sample = std::make_unique<CaretSample>();
        sample->foreground = req.ctx.hwnd;
        sample->focus = req.ctx.focusHwnd ? req.ctx.focusHwnd : req.ctx.hwnd;

        for (size_t i = 0; i < req.chain.engines.size(); ++i) {
            const std::wstring& eng = req.chain.engines[i];
            RECT rc{};
            bool ok = false;
            if (eng == L"GUI")
                ok = TryGuiCaret(sample->focus, rc) || TryGuiCaret(sample->foreground, rc);
            else if (eng == L"UIA")
                ok = TryUiaCaret(uia.get(), rc);
            else if (eng == L"WPF")
                ok = TryWpfCaret(uia.get(), rc);
            else if (eng == L"MSAA" || eng == L"ACC")
                ok = TryMsaaCaret(sample->focus, rc) || TryMsaaCaret(sample->foreground, rc);
            else if (eng == L"JAB" && req.jabEnabled)
                ok = jab.TryGetCaret(sample->foreground, req.ctx.processPath, rc);

            if (ok) {
                sample->rect = rc;
                sample->engine = eng;
                sample->valid = true;
                break;
            }
        }

        if (notifyWindow_ && !stop_)
            PostOwned(notifyWindow_, notifyMessage_, WPARAM(req.seq), std::move(sample));
    }

    uia = nullptr;
    if (SUCCEEDED(coHr))
        CoUninitialize();
}

} // namespace atrium
