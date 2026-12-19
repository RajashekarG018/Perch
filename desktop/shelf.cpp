#include "shelf.h"
#include <ole2.h>
#include <shellapi.h>
#include <shlobj.h>
#include <commdlg.h>
#include <algorithm>
#include <utility>

namespace shelf {
namespace {
std::vector<std::wstring> files;
std::function<void(Paths)> callback;
HWND hwnd{};
bool oleReady{};
std::wstring localFile(const std::wstring& input) {
    if (input.size() < 3 || input[1] != L':' || (input[2] != L'\\' && input[2] != L'/')) return {};
    DWORD n = GetFullPathNameW(input.c_str(), 0, nullptr, nullptr);
    if (!n) return {};
    std::wstring p(n, L'\0');
    DWORD used = GetFullPathNameW(input.c_str(), n, p.data(), nullptr);
    if (!used || used >= n) return {};
    p.resize(used);
    if (p.size() < 3 || p[1] != L':') return {};
    wchar_t root[] = {p[0], L':', L'\\', 0};
    UINT type = GetDriveTypeW(root);
    if (type != DRIVE_FIXED && type != DRIVE_REMOVABLE && type != DRIVE_CDROM && type != DRIVE_RAMDISK) return {};
    DWORD attrs = GetFileAttributesW(p.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) return {};
    return p;
}
FORMATETC format() { return FORMATETC{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL}; }
struct DropTarget final : IDropTarget {
    ULONG refs = 1;
    bool acceptable = false;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (id == IID_IUnknown || id == IID_IDropTarget) { *out = static_cast<IDropTarget*>(this); AddRef(); return S_OK; }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override { ULONG n = --refs; if (!n) delete this; return n; }
    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* obj, DWORD, POINTL, DWORD* effect) override {
        FORMATETC f = format();
        acceptable = obj && SUCCEEDED(obj->QueryGetData(&f));
        *effect = acceptable ? (*effect & DROPEFFECT_COPY) : DROPEFFECT_NONE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragOver(DWORD, POINTL, DWORD* effect) override {
        *effect = acceptable ? (*effect & DROPEFFECT_COPY) : DROPEFFECT_NONE; return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragLeave() override { acceptable = false; return S_OK; }
    HRESULT STDMETHODCALLTYPE Drop(IDataObject* obj, DWORD, POINTL, DWORD* effect) override {
        DWORD allowed = *effect;
        *effect = DROPEFFECT_NONE;
        acceptable = false;
        FORMATETC f = format();
        STGMEDIUM medium{};
        if (!(allowed & DROPEFFECT_COPY) || !obj || FAILED(obj->GetData(&f, &medium))) return S_OK;
        std::vector<std::wstring> dropped;
        HDROP h = static_cast<HDROP>(medium.hGlobal);
        UINT count = DragQueryFileW(h, 0xFFFFFFFF, nullptr, 0);
        for (UINT i = 0; i < count && dropped.size() < 128; ++i) {
            UINT len = DragQueryFileW(h, i, nullptr, 0);
            std::wstring p(len + 1, L'\0');
            DragQueryFileW(h, i, p.data(), len + 1);
            p.resize(len);
            auto valid = localFile(p);
            if (!valid.empty()) dropped.push_back(std::move(valid));
        }
        ReleaseStgMedium(&medium);
        if (!dropped.empty()) {
            *effect = DROPEFFECT_COPY;
            if (callback) callback(std::move(dropped));
        }
        return S_OK;
    }
};
DropTarget* target{};
struct Data final : IDataObject {
    ULONG refs = 1;
    std::wstring path;
    explicit Data(std::wstring p) : path(std::move(p)) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (id == IID_IUnknown || id == IID_IDataObject) { *out = static_cast<IDataObject*>(this); AddRef(); return S_OK; }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override { ULONG n = --refs; if (!n) delete this; return n; }
    HRESULT STDMETHODCALLTYPE QueryGetData(FORMATETC* f) override {
        return f && f->cfFormat == CF_HDROP && f->dwAspect == DVASPECT_CONTENT && f->lindex == -1 && (f->tymed & TYMED_HGLOBAL) ? S_OK : DV_E_FORMATETC;
    }
    HRESULT STDMETHODCALLTYPE GetData(FORMATETC* f, STGMEDIUM* m) override {
        if (!m) return E_POINTER;
        HRESULT hr = QueryGetData(f); if (FAILED(hr)) return hr;
        SIZE_T bytes = sizeof(DROPFILES) + (path.size() + 2) * sizeof(wchar_t);
        HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes);
        if (!h) return E_OUTOFMEMORY;
        auto d = static_cast<DROPFILES*>(GlobalLock(h));
        if (!d) { GlobalFree(h); return E_OUTOFMEMORY; }
        d->pFiles = sizeof(DROPFILES); d->fWide = TRUE;
        memcpy(reinterpret_cast<BYTE*>(d) + sizeof(DROPFILES), path.c_str(), (path.size() + 1) * sizeof(wchar_t));
        GlobalUnlock(h);
        *m = {}; m->tymed = TYMED_HGLOBAL; m->hGlobal = h;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetDataHere(FORMATETC*, STGMEDIUM*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetCanonicalFormatEtc(FORMATETC*, FORMATETC* out) override { if (out) out->ptd = nullptr; return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetData(FORMATETC*, STGMEDIUM*, BOOL) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE EnumFormatEtc(DWORD dir, IEnumFORMATETC** out) override {
        if (dir != DATADIR_GET) return E_NOTIMPL;
        FORMATETC f = format(); return SHCreateStdEnumFmtEtc(1, &f, out);
    }
    HRESULT STDMETHODCALLTYPE DAdvise(FORMATETC*, DWORD, IAdviseSink*, DWORD*) override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE DUnadvise(DWORD) override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE EnumDAdvise(IEnumSTATDATA**) override { return OLE_E_ADVISENOTSUPPORTED; }
};
struct Source final : IDropSource {
    ULONG refs = 1;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (id == IID_IUnknown || id == IID_IDropSource) { *out = static_cast<IDropSource*>(this); AddRef(); return S_OK; }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override { ULONG n = --refs; if (!n) delete this; return n; }
    HRESULT STDMETHODCALLTYPE QueryContinueDrag(BOOL escape, DWORD keys) override {
        if (escape) return DRAGDROP_S_CANCEL;
        return (keys & MK_LBUTTON) ? S_OK : DRAGDROP_S_DROP;
    }
    HRESULT STDMETHODCALLTYPE GiveFeedback(DWORD) override { return DRAGDROP_S_USEDEFAULTCURSORS; }
};
}
void init(HWND window, std::function<void(Paths)> onDrop) {
    shutdown();
    callback = std::move(onDrop);
    HRESULT hr = OleInitialize(nullptr);
    if (FAILED(hr)) return;
    oleReady = true;
    hwnd = window;
    target = new DropTarget;
    if (FAILED(RegisterDragDrop(hwnd, target))) { target->Release(); target = nullptr; hwnd = nullptr; }
}
void shutdown() {
    if (target) { RevokeDragDrop(hwnd); target->Release(); target = nullptr; }
    hwnd = nullptr; callback = {}; files.clear();
    if (oleReady) { OleUninitialize(); oleReady = false; }
}
Paths pick(HWND owner) {
    wchar_t buffer[32768]{};
    OPENFILENAMEW of{}; of.lStructSize = sizeof(of); of.hwndOwner = owner;
    of.lpstrFile = buffer; of.nMaxFile = 32768;
    of.lpstrFilter = L"All files\0*.*\0\0";
    of.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER | OFN_ALLOWMULTISELECT;
    if (!GetOpenFileNameW(&of)) return {};
    Paths result;
    auto addPath=[&](const std::wstring& path) {
        auto file=localFile(path);
        if(!file.empty()) result.push_back(std::move(file));
    };
    auto name=buffer+wcslen(buffer)+1;
    if(name>=buffer+32768 || !*name) addPath(buffer);
    else for(;*name;name+=wcslen(name)+1) addPath(std::wstring(buffer)+L"\\"+name);
    return result;
}
bool add(const std::wstring& path) {
    auto p = localFile(path);
    if (p.empty() || files.size() >= 5) return false;
    for (const auto& existing : files) if (CompareStringOrdinal(existing.c_str(), -1, p.c_str(), -1, TRUE) == CSTR_EQUAL) return false;
    files.push_back(std::move(p)); return true;
}
const std::vector<std::wstring>& paths() { return files; }
void remove(size_t index) { if (index < files.size()) files.erase(files.begin() + index); }
void drag(size_t index) {
    if (!oleReady || index >= files.size()) return;
    auto p = localFile(files[index]); if (p.empty()) return;
    auto data = new Data(std::move(p)); auto source = new Source;
    DWORD effect = DROPEFFECT_NONE;
    DoDragDrop(data, source, DROPEFFECT_COPY, &effect);
    source->Release(); data->Release();
}
}
