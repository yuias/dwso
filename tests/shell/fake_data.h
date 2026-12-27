#ifndef DWSO_TESTS_SHELL_FAKE_DATA_H_
#define DWSO_TESTS_SHELL_FAKE_DATA_H_

#include <windows.h>

#include <ole2.h>
#include <shlobj_core.h>

#include <algorithm>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// What stands for the data of a drag: the formats that a test gives, without a clipboard or another program.

namespace dwso::testing {

struct Offer {
    CLIPFORMAT format = 0;
    std::string bytes{};
    DWORD medium = TYMED_HGLOBAL;
};

inline CLIPFORMAT registeredFormat(const wchar_t* name) {
    return static_cast<CLIPFORMAT>(::RegisterClipboardFormatW(name));
}

// The bytes of a text in UTF-16LE, without a terminator.
inline std::string utf16Bytes(std::u16string_view text) {
    return {reinterpret_cast<const char*>(text.data()), text.size() * sizeof(char16_t)};
}

// A CF_HDROP block of names that are given as the bytes of their form, each without its terminator.
inline std::string dropBlock(const std::vector<std::string>& names, bool wide) {
    DROPFILES header{};
    header.pFiles = sizeof(header);
    header.fWide = wide ? TRUE : FALSE;
    std::string block(reinterpret_cast<const char*>(&header), sizeof(header));
    const std::string end(wide ? sizeof(char16_t) : sizeof(char), '\0');
    for (const std::string& name : names) block += name + end;
    return block + end;
}

// Lives on the stack of the test, which outlives every call that is made to it.
// NOLINTBEGIN(readability-identifier-naming)
class FakeData final : public IDataObject {
public:
    explicit FakeData(std::vector<Offer> offers) : offers_(std::move(offers)) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** object) override {
        *object = id == IID_IUnknown || id == IID_IDataObject ? static_cast<IDataObject*>(this) : nullptr;
        return *object != nullptr ? S_OK : E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 2; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }

    HRESULT STDMETHODCALLTYPE GetData(FORMATETC* wanted, STGMEDIUM* medium) override {
        const auto found = std::ranges::find(offers_, wanted->cfFormat, &Offer::format);
        if (found == offers_.end()) return DV_E_FORMATETC;
        const HGLOBAL memory = ::GlobalAlloc(GMEM_MOVEABLE, found->bytes.size());
        if (memory == nullptr) return E_OUTOFMEMORY;
        std::memcpy(::GlobalLock(memory), found->bytes.data(), found->bytes.size());
        ::GlobalUnlock(memory);
        *medium = {};
        medium->tymed = found->medium;
        if (found->medium != TYMED_ISTREAM) {
            medium->hGlobal = memory;
            return S_OK;
        }
        const HRESULT made = ::CreateStreamOnHGlobal(memory, TRUE, &medium->pstm);
        // Left at its end, as a source that has just written it may leave it.
        if (SUCCEEDED(made)) medium->pstm->Seek({}, STREAM_SEEK_END, nullptr);
        return made;
    }
    HRESULT STDMETHODCALLTYPE EnumFormatEtc(DWORD /*direction*/, IEnumFORMATETC** list) override {
        std::vector<FORMATETC> formats;
        for (const Offer& offer : offers_) {
            formats.push_back({.cfFormat = offer.format,
                               .ptd = nullptr,
                               .dwAspect = DVASPECT_CONTENT,
                               .lindex = -1,
                               .tymed = offer.medium});
        }
        return ::SHCreateStdEnumFmtEtc(static_cast<UINT>(formats.size()), formats.data(), list);
    }
    HRESULT STDMETHODCALLTYPE GetDataHere(FORMATETC* /*wanted*/, STGMEDIUM* /*medium*/) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE QueryGetData(FORMATETC* /*wanted*/) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetCanonicalFormatEtc(FORMATETC* /*in*/, FORMATETC* /*out*/) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE SetData(FORMATETC* /*format*/, STGMEDIUM* /*medium*/, BOOL /*release*/) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE DAdvise(FORMATETC* /*format*/, DWORD /*flags*/, IAdviseSink* /*sink*/,
                                      DWORD* /*connection*/) override {
        return OLE_E_ADVISENOTSUPPORTED;
    }
    HRESULT STDMETHODCALLTYPE DUnadvise(DWORD /*connection*/) override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE EnumDAdvise(IEnumSTATDATA** /*list*/) override { return OLE_E_ADVISENOTSUPPORTED; }

private:
    std::vector<Offer> offers_;
};
// NOLINTEND(readability-identifier-naming)

}  // namespace dwso::testing

#endif  // DWSO_TESTS_SHELL_FAKE_DATA_H_
