#ifndef DWSO_MODEL_CONFIG_CHANGES_H_
#define DWSO_MODEL_CONFIG_CHANGES_H_

#include "model/config.h"

// What the settings screen changes of a configuration.

namespace dwso {

// `current` with every setting of the settings screen for which `changed` has another value than `base`: what was
// changed from `base` to `changed`, laid over the configuration that is current now. A folder that `current` does not
// have is not brought back.
Config mergeChanges(const Config& changed, const Config& base, Config current);

// Whether the two configure the same: a script that is not listed is on, and a folder with an empty list of script
// switches has none.
bool sameSettings(const Config& a, const Config& b);

}  // namespace dwso

#endif  // DWSO_MODEL_CONFIG_CHANGES_H_
