#ifndef DWSO_PLATFORM_WINDOWS_PIPE_OWNER_H_
#define DWSO_PLATFORM_WINDOWS_PIPE_OWNER_H_

#include <windows.h>

#include <expected>

#include "base/error.h"

// The check of who serves a control pipe. The name of the pipe is derived from the config directory and can be
// guessed, so another user can create it first and would then receive what a client sends, such as cookies. Windows
// sets the owner of a pipe from the token of the process that creates it, and a process without special privileges
// cannot name a user there that is not in its token.

namespace dwso {

enum class OwnerVerdict {
    Trusted,         // the user or the default owner of the own token
    ElevatedServer,  // Administrators: the server runs elevated and this process does not
    OtherOwner,      // anything else, also no owner
};

// `pipe_owner` may be null. `own_user` and `own_default_owner` are the TokenUser and TokenOwner SIDs of this process.
// An elevated process has Administrators as its default owner.
OwnerVerdict decideOwner(PSID pipe_owner, PSID own_user, PSID own_default_owner);

// Succeeds only when the owner of `pipe` is trusted; any doubt is a failure, with a message for the user. `pipe` needs
// READ_CONTROL access, which GENERIC_READ includes. Call it before anything is written to the pipe.
std::expected<void, Error> checkPipeOwner(HANDLE pipe);

}  // namespace dwso

#endif  // DWSO_PLATFORM_WINDOWS_PIPE_OWNER_H_
