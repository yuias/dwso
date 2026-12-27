#ifndef DWSO_BASE_THREAD_CHECK_H_
#define DWSO_BASE_THREAD_CHECK_H_

#ifdef DWSO_THREAD_CHECKS
#include <cstdio>
#include <cstdlib>
#include <thread>
#endif

namespace dwso {

// The thread that an object belongs to. check() ends the program on any other thread, so that a use from a wrong thread
// is found at its first call rather than by what a race breaks later. Without DWSO_THREAD_CHECKS, which the build
// defines for all of its targets or for none, it holds nothing and does nothing.
class ThreadCheck {
public:
#ifdef DWSO_THREAD_CHECKS
    ThreadCheck() : owner_(std::this_thread::get_id()) {}

    // Gives the object to the calling thread, for one that is made on another thread than the one that uses it.
    void bind() { owner_ = std::this_thread::get_id(); }

    void check() const {
        if (std::this_thread::get_id() == owner_) return;
        std::fputs("an object was used on a thread that it does not belong to\n", stderr);
        std::fflush(stderr);
        std::abort();
    }

private:
    std::thread::id owner_;
#else
    void bind() {}
    void check() const {}
#endif
};

}  // namespace dwso

#endif  // DWSO_BASE_THREAD_CHECK_H_
