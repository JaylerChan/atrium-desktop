#include "shell/ole_drag.h"

#include "settings.h"

#include <objidl.h>
#include <ole2.h>
#include <shlobj.h>
#include <winrt/base.h>

#include <algorithm>
#include <cstring>
#include <filesystem>

namespace atrium {

namespace {

HGLOBAL MakeUnicodeGlobal(const std::wstring& text)
{
    const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!mem)
        return nullptr;
    if (void* p = GlobalLock(mem)) {
        memcpy(p, text.data(), text.size() * sizeof(wchar_t));
        static_cast<wchar_t*>(p)[text.size()] = L'\0';
        GlobalUnlock(mem);
    }
    return mem;
}

HGLOBAL MakeHdropGlobal(const std::vector<std::wstring>& paths)
{
    std::vector<std::wstring> valid;
    valid.reserve(paths.size());
    size_t chars = 1; // trailing double-NUL
    for (const auto& p : paths) {
        if (p.empty())
            continue;
        valid.push_back(p);
        chars += p.size() + 1;
    }
    if (valid.empty())
        return nullptr;

    const size_t bytes = sizeof(DROPFILES) + chars * sizeof(wchar_t);
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes);
    if (!mem)
        return nullptr;
    if (void* raw = GlobalLock(mem)) {
        auto* df = static_cast<DROPFILES*>(raw);
        df->pFiles = sizeof(DROPFILES);
        df->fWide = TRUE;
        auto* dst = reinterpret_cast<wchar_t*>(static_cast<uint8_t*>(raw) + sizeof(DROPFILES));
        for (const auto& p : valid) {
            memcpy(dst, p.data(), p.size() * sizeof(wchar_t));
            dst += p.size();
            *dst++ = L'\0';
        }
        *dst = L'\0';
        GlobalUnlock(mem);
    }
    return mem;
}

struct FormatEnum : winrt::implements<FormatEnum, IEnumFORMATETC> {
    std::vector<FORMATETC> formats;
    size_t index = 0;

    FormatEnum(std::vector<FORMATETC> f, size_t i = 0) : formats(std::move(f)), index(i) {}

    HRESULT __stdcall Next(ULONG celt, FORMATETC* rgelt, ULONG* fetched) override
    {
        if (!rgelt)
            return E_POINTER;
        ULONG count = 0;
        while (count < celt && index < formats.size()) {
            rgelt[count] = formats[index];
            ++count;
            ++index;
        }
        if (fetched)
            *fetched = count;
        return count == celt ? S_OK : S_FALSE;
    }

    HRESULT __stdcall Skip(ULONG celt) override
    {
        index = std::min(formats.size(), index + size_t(celt));
        return index < formats.size() ? S_OK : S_FALSE;
    }

    HRESULT __stdcall Reset() override
    {
        index = 0;
        return S_OK;
    }

    HRESULT __stdcall Clone(IEnumFORMATETC** out) override
    {
        if (!out)
            return E_POINTER;
        *out = winrt::make<FormatEnum>(formats, index).detach();
        return S_OK;
    }
};

struct DragDropSource : winrt::implements<DragDropSource, IDropSource> {
    HRESULT __stdcall QueryContinueDrag(BOOL escapePressed, DWORD keyState) override
    {
        if (escapePressed)
            return DRAGDROP_S_CANCEL;
        if ((keyState & MK_LBUTTON) == 0)
            return DRAGDROP_S_DROP;
        return S_OK;
    }

    HRESULT __stdcall GiveFeedback(DWORD) override { return DRAGDROP_S_USEDEFAULTCURSORS; }
};

struct PayloadDataObject : winrt::implements<PayloadDataObject, IDataObject> {
    enum class Mode { Text, Files };
    Mode mode = Mode::Text;
    std::wstring text;
    std::vector<std::wstring> paths;

    FORMATETC ExpectedFormat() const
    {
        return mode == Mode::Text ? FORMATETC{CF_UNICODETEXT, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL}
                                  : FORMATETC{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    }

    HRESULT __stdcall GetData(FORMATETC* fe, STGMEDIUM* med) override
    {
        if (!fe || !med)
            return E_POINTER;
        const HRESULT q = QueryGetData(fe);
        if (FAILED(q))
            return q;
        HGLOBAL h = mode == Mode::Text ? MakeUnicodeGlobal(text) : MakeHdropGlobal(paths);
        if (!h)
            return E_OUTOFMEMORY;
        med->tymed = TYMED_HGLOBAL;
        med->hGlobal = h;
        med->pUnkForRelease = nullptr;
        return S_OK;
    }

    HRESULT __stdcall GetDataHere(FORMATETC*, STGMEDIUM*) override { return DATA_E_FORMATETC; }

    HRESULT __stdcall QueryGetData(FORMATETC* fe) override
    {
        if (!fe)
            return E_POINTER;
        const FORMATETC ex = ExpectedFormat();
        if (fe->cfFormat != ex.cfFormat || (fe->dwAspect & DVASPECT_CONTENT) == 0 || (fe->tymed & TYMED_HGLOBAL) == 0)
            return DV_E_FORMATETC;
        return S_OK;
    }

    HRESULT __stdcall GetCanonicalFormatEtc(FORMATETC*, FORMATETC* out) override
    {
        if (out)
            out->ptd = nullptr;
        return E_NOTIMPL;
    }

    HRESULT __stdcall SetData(FORMATETC*, STGMEDIUM*, BOOL) override { return E_NOTIMPL; }

    HRESULT __stdcall EnumFormatEtc(DWORD direction, IEnumFORMATETC** out) override
    {
        if (!out)
            return E_POINTER;
        if (direction != DATADIR_GET)
            return E_NOTIMPL;
        *out = winrt::make<FormatEnum>(std::vector<FORMATETC>{ExpectedFormat()}).detach();
        return S_OK;
    }

    HRESULT __stdcall DAdvise(FORMATETC*, DWORD, IAdviseSink*, DWORD*) override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT __stdcall DUnadvise(DWORD) override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT __stdcall EnumDAdvise(IEnumSTATDATA**) override { return OLE_E_ADVISENOTSUPPORTED; }
};

bool RunDrag(HWND owner, const winrt::com_ptr<IDataObject>& data, DWORD allowedEffects)
{
    const HRESULT oleHr = OleInitialize(nullptr);
    if (FAILED(oleHr) && oleHr != RPC_E_CHANGED_MODE)
        return false;
    if (owner && GetCapture() == owner)
        ReleaseCapture();
    const auto src = winrt::make<DragDropSource>();
    DWORD effect = DROPEFFECT_NONE;
    const HRESULT hr = DoDragDrop(data.get(), src.get(), allowedEffects, &effect);
    if (SUCCEEDED(oleHr))
        OleUninitialize();
    return hr == DRAGDROP_S_DROP;
}

} // namespace

std::wstring AtriumDataDir()
{
    const std::filesystem::path p(SettingsPath());
    return p.parent_path().wstring();
}

bool StartTextDrag(HWND owner, const std::wstring& text)
{
    if (text.empty())
        return false;
    auto obj = winrt::make_self<PayloadDataObject>();
    obj->mode = PayloadDataObject::Mode::Text;
    obj->text = text;
    winrt::com_ptr<IDataObject> iface;
    iface.copy_from(obj.get());
    return RunDrag(owner, iface, DROPEFFECT_COPY);
}

bool StartFilesDrag(HWND owner, const std::vector<std::wstring>& paths)
{
    if (paths.empty())
        return false;
    auto obj = winrt::make_self<PayloadDataObject>();
    obj->mode = PayloadDataObject::Mode::Files;
    obj->paths = paths;
    winrt::com_ptr<IDataObject> iface;
    iface.copy_from(obj.get());
    return RunDrag(owner, iface, DROPEFFECT_COPY | DROPEFFECT_LINK);
}

bool StartImageFileDrag(HWND owner, const std::wstring& pngPath)
{
    if (pngPath.empty() || GetFileAttributesW(pngPath.c_str()) == INVALID_FILE_ATTRIBUTES)
        return false;
    return StartFilesDrag(owner, {pngPath});
}

} // namespace atrium
