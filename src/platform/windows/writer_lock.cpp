#include "platform/windows/writer_lock.h"

#include <windows.h>

#include <wil/resource.h>

#include <chrono>
#include <expected>
#include <format>
#include <optional>
#include <string>
#include <system_error>

#include "base/error.h"
#include "base/paths.h"
#include "base/utf.h"
#include "model/pipe_name.h"

namespace dwso {

std::expected<std::optional<WriterLock>, Error> WriterLock::tryTake(const ConfigDir& dir,
                                                                    std::chrono::milliseconds wait) {
    // The digits of the pipe name of the directory, without DWSO_PIPE: the lock belongs to the files, whatever the
    // pipe is called.
    const auto pipe = pipeName(dir, std::nullopt);
    if (!pipe) return std::unexpected(pipe.error());
    const std::u16string wide = toUtf16(R"(Global\dwso-writer-)" + pipe->substr(pipe->size() - 16));
    const std::wstring name(wide.begin(), wide.end());
    const auto failure = [] {
        const std::error_code code(static_cast<int>(GetLastError()), std::system_category());
        return std::unexpected(Error{errorText(code)});
    };

    wil::unique_handle mutex(CreateMutexExW(nullptr, name.c_str(), 0, SYNCHRONIZE | MUTEX_MODIFY_STATE));
    if (!mutex) return failure();
    switch (WaitForSingleObject(mutex.get(), static_cast<DWORD>(wait.count()))) {
        case WAIT_OBJECT_0:
        // The holder ended without a release. Both files are replaced in one step, so they are whole.
        case WAIT_ABANDONED: return std::optional(WriterLock(mutex.release()));
        case WAIT_TIMEOUT: return std::nullopt;
        default: return failure();
    }
}

}  // namespace dwso
