#include "base/thread.h"

#include <process.h>
#include <windows.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <system_error>
#include <utility>

namespace dwso {
namespace {

unsigned __stdcall runBody(void* argument) noexcept {
    const std::unique_ptr<std::function<void()>> body(static_cast<std::function<void()>*>(argument));
    (*body)();
    return 0;
}

}  // namespace

Thread::Thread(size_t stack_bytes, std::function<void()> body) {
    auto owned = std::make_unique<std::function<void()>>(std::move(body));
    // _beginthreadex and not CreateThread, so that the C runtime frees what it keeps for the thread.
    const uintptr_t handle = _beginthreadex(nullptr, static_cast<unsigned>(stack_bytes), &runBody, owned.get(),
                                            STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    if (handle == 0) throw std::system_error(errno, std::generic_category(), "cannot start a thread");
    static_cast<void>(owned.release());  // the thread has it now
    handle_ = reinterpret_cast<void*>(handle);
}

void Thread::join() {
    if (!handle_) return;
    WaitForSingleObject(handle_, INFINITE);
    CloseHandle(handle_);
    handle_ = nullptr;
}

}  // namespace dwso
