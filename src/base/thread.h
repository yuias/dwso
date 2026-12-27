#ifndef DWSO_BASE_THREAD_H_
#define DWSO_BASE_THREAD_H_

#include <cstddef>
#include <functional>

namespace dwso {

// A thread with a chosen size of its stack, which std::thread cannot have. The destructor joins it.
class Thread {
public:
    // `stack_bytes` is only reserved as address space; 0 is the default of the program. `body` does not throw: an
    // exception on the thread ends the program. A thread that cannot be started is a std::system_error, as of
    // std::thread.
    Thread(size_t stack_bytes, std::function<void()> body);
    ~Thread() { join(); }

    Thread(const Thread&) = delete;
    Thread& operator=(const Thread&) = delete;

    // Does nothing when the thread was joined.
    void join();

private:
    void* handle_ = nullptr;
};

}  // namespace dwso

#endif  // DWSO_BASE_THREAD_H_
