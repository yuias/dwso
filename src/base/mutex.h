#ifndef DWSO_BASE_MUTEX_H_
#define DWSO_BASE_MUTEX_H_

#include <mutex>

// A mutex that clang knows as one. The standard library of MSVC does not mark its own, so with std::mutex
// -Wthread-safety could not check which data is reached without the lock.

#define DWSO_GUARDED_BY(mutex) __attribute__((guarded_by(mutex)))
#define DWSO_REQUIRES(mutex) __attribute__((requires_capability(mutex)))

namespace dwso {

class __attribute__((capability("mutex"))) Mutex {
public:
    void lock() __attribute__((acquire_capability())) { mutex_.lock(); }
    void unlock() __attribute__((release_capability())) { mutex_.unlock(); }

private:
    std::mutex mutex_;
};

// Holds the mutex for as long as it lives.
class __attribute__((scoped_lockable)) MutexLock {
public:
    explicit MutexLock(Mutex& mutex) __attribute__((acquire_capability(mutex))) : mutex_(mutex) { mutex_.lock(); }
    ~MutexLock() __attribute__((release_capability())) { mutex_.unlock(); }
    MutexLock(const MutexLock&) = delete;
    MutexLock& operator=(const MutexLock&) = delete;

private:
    Mutex& mutex_;
};

}  // namespace dwso

#endif  // DWSO_BASE_MUTEX_H_
