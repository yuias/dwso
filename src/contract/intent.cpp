#include "contract/intent.h"

#include <array>
#include <string_view>
#include <variant>

namespace dwso {

std::string_view intentName(const Intent& intent) {
    // In the order of Intent.
    static constexpr std::array<std::string_view, std::variant_size_v<Intent>> kNames{
            "select_folder", "focus",
            "add",           "register",
            "preview",       "toggle",
            "retry",         "delete",
            "undo_delete",   "reorder",
            "change_folder", "edit_items",
            "open_folder",   "resume_all",
            "pause_all",     "start_folder",
            "stop_folder",   "delete_folder_tasks",
            "clear_history", "set_max_concurrent",
            "open_settings", "apply_settings",
            "create_folder", "delete_folder",
            "reload_config", "reload_scripts",
            "quit"};
    return kNames[intent.index()];
}

}  // namespace dwso
