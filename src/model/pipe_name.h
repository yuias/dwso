#ifndef DWSO_MODEL_PIPE_NAME_H_
#define DWSO_MODEL_PIPE_NAME_H_

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>

#include "base/error.h"
#include "base/paths.h"

namespace dwso {

// FNV-1a with 64 bits.
uint64_t fnv1a64(std::string_view data);

// The name of the control pipe, `\\.\pipe\dwso-` and 16 hexadecimal digits that are the same for every spelling of the
// config directory. A non-empty `override_name`, the value of DWSO_PIPE, is used as it is if it is valid. An invalid
// one is an error, so that a typo cannot make a client talk to another dwso.
std::expected<std::string, Error> pipeName(const ConfigDir& dir, std::optional<std::string_view> override_name);

std::expected<void, Error> validatePipeName(std::string_view name);

}  // namespace dwso

#endif  // DWSO_MODEL_PIPE_NAME_H_
