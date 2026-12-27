#include "shell/windows/drop_target.h"

#include <atomic>
#include <exception>
#include <utility>

#include "shell/windows/drop_data.h"

namespace dwso {
namespace {

DWORD effectOf(DWORD allowed) {
    if ((allowed & DROPEFFECT_COPY) != 0) return DROPEFFECT_COPY;
    if ((allowed & DROPEFFECT_LINK) != 0) return DROPEFFECT_LINK;
    return DROPEFFECT_NONE;
}

// NOLINTBEGIN(readability-identifier-naming)
class Target final : public IDropTarget {
public:
    Target(DropHooks hooks, UINT code_page) : hooks_(std::move(hooks)), code_page_(code_page) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** object) override {
        if (object == nullptr) return E_POINTER;
        if (id != IID_IUnknown && id != IID_IDropTarget) {
            *object = nullptr;
            return E_NOINTERFACE;
        }
        *object = static_cast<IDropTarget*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG left = --references_;
        if (left == 0) delete this;
        return left;
    }

    // `effect` holds what the source allows, and gets what the drop would do.
    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* data, DWORD /*keys*/, POINTL at, DWORD* effect) override {
        return guard(effect, [&] {
            // Of a drag that its source did not end.
            leave();
            supported_ = data != nullptr && offersDrop(*data);
            *effect = over(at, *effect);
        });
    }

    HRESULT STDMETHODCALLTYPE DragOver(DWORD /*keys*/, POINTL at, DWORD* effect) override {
        return guard(effect, [&] { *effect = over(at, *effect); });
    }

    HRESULT STDMETHODCALLTYPE DragLeave() override {
        DWORD none = DROPEFFECT_NONE;
        return guard(&none, [&] {
            supported_ = false;
            leave();
        });
    }

    HRESULT STDMETHODCALLTYPE Drop(IDataObject* data, DWORD /*keys*/, POINTL at, DWORD* effect) override {
        return guard(effect, [&] {
            // The formats at the time of the drop are those that count.
            supported_ = data != nullptr && offersDrop(*data);
            const DWORD taken = effectFor(*effect);
            supported_ = false;
            if (taken == DROPEFFECT_NONE) {
                leave();
            } else {
                shown_ = false;
                hooks_.drop({.x = at.x, .y = at.y}, readDrop(*data, code_page_));
            }
            *effect = taken;
        });
    }

private:
    ~Target() = default;

    template <class F>
    HRESULT guard(DWORD* effect, F call) {
        if (effect == nullptr) return E_INVALIDARG;
        try {
            call();
            return S_OK;
        } catch (const std::exception& error) {
            hooks_.failed(error.what());
        } catch (...) {
            hooks_.failed("an exception of an unknown type");
        }
        *effect = DROPEFFECT_NONE;
        return E_UNEXPECTED;
    }

    DWORD effectFor(DWORD allowed) { return supported_ && hooks_.accepts() ? effectOf(allowed) : DROPEFFECT_NONE; }

    DWORD over(POINTL at, DWORD allowed) {
        const DWORD effect = effectFor(allowed);
        if (effect == DROPEFFECT_NONE) {
            leave();
        } else {
            shown_ = true;
            hooks_.over({.x = at.x, .y = at.y});
        }
        return effect;
    }

    void leave() {
        if (std::exchange(shown_, false)) hooks_.leave();
    }

    DropHooks hooks_;
    UINT code_page_;
    std::atomic<ULONG> references_ = 1;
    bool supported_ = false;  // the drag offers a format that is read
    bool shown_ = false;      // the window was told of the drag, and not that it left
};
// NOLINTEND(readability-identifier-naming)

}  // namespace

wil::com_ptr<IDropTarget> makeDropTarget(DropHooks hooks, UINT code_page) {
    wil::com_ptr<IDropTarget> target;
    target.attach(new Target(std::move(hooks), code_page));
    return target;
}

}  // namespace dwso
