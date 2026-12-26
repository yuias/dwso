#ifndef DWSO_MODEL_CONFIG_FILE_H_
#define DWSO_MODEL_CONFIG_FILE_H_

#include <expected>
#include <string>
#include <string_view>

#include "base/error.h"
#include "model/config.h"

namespace dwso {

// Reads and validates the text of config.toml. Keys that are absent get their defaults, with `default_directory` as
// that of the key of the same name. `source` names the text in error messages.
std::expected<Config, Error> decodeConfig(std::string_view text, std::string_view source,
                                          std::string_view default_directory);

}  // namespace dwso

#endif  // DWSO_MODEL_CONFIG_FILE_H_
