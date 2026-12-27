#ifndef DWSO_CLI_BRIDGE_COMMAND_H_
#define DWSO_CLI_BRIDGE_COMMAND_H_

#include <filesystem>
#include <optional>

#include "cli/arguments.h"
#include "cli/streams.h"
#include "platform/windows/registry.h"

// `bridge install`, `uninstall` and `status`: the host manifest of the bridge and its registration for Chrome. They
// need neither the configuration nor the queue.

namespace dwso {

struct BridgeContext {
    // Where the manifest is, `dwso` in the local application data. Nothing when Windows cannot tell that directory.
    std::optional<std::filesystem::path> manifest_dir;
    // This program, beside which the bridge is looked for.
    std::optional<std::filesystem::path> program;
    BridgeRegistry registry;
};

// Of a command whose handlerOf is Bridge.
CommandResult runBridgeCommand(const Command& command, const BridgeContext& context);

}  // namespace dwso

#endif  // DWSO_CLI_BRIDGE_COMMAND_H_
