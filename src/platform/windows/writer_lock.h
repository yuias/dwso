#ifndef DWSO_PLATFORM_WINDOWS_WRITER_LOCK_H_
#define DWSO_PLATFORM_WINDOWS_WRITER_LOCK_H_

#include <windows.h>

#include <chrono>
#include <expected>
#include <memory>
#include <optional>

#include "base/error.h"
#include "base/paths.h"

namespace dwso {

// Held by a dwso that changes config.toml or queue.json without serving the control pipe of the directory, so that no
// two do so at the same time. A named mutex of Windows: the thread that took it has to destroy the object, and Windows
// releases it when the process ends.
class WriterLock {
public:
    // Waits at most `wait`. Nothing: another holds it.
    static std::expected<std::optional<WriterLock>, Error> tryTake(const ConfigDir& dir,
                                                                   std::chrono::milliseconds wait);

private:
    struct Release {
        void operator()(HANDLE mutex) const {
            ReleaseMutex(mutex);
            CloseHandle(mutex);
        }
    };

    explicit WriterLock(HANDLE mutex) : mutex_(mutex) {}

    std::unique_ptr<void, Release> mutex_;
};

}  // namespace dwso

#endif  // DWSO_PLATFORM_WINDOWS_WRITER_LOCK_H_
