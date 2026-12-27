#include "model/config_changes.h"

#include <map>
#include <optional>
#include <string>
#include <utility>

#include "model/config.h"

namespace dwso {
namespace {

template <class T>
void keep(const T& changed, const T& base, T& current) {
    if (changed != base) current = changed;
}

using Switches = std::map<std::string, bool>;

bool switchedOn(const Switches& switches, const std::string& file) {
    const auto found = switches.find(file);
    return found == switches.end() || found->second;
}

std::optional<bool> switchOf(const Switches& switches, const std::string& file) {
    const auto found = switches.find(file);
    return found == switches.end() ? std::nullopt : std::optional(found->second);
}

void mergeFolder(const Folder& changed, const Folder& base, Folder& current) {
    keep(changed.name, base.name, current.name);
    keep(changed.save_path, base.save_path, current.save_path);
    keep(changed.auto_date_directory, base.auto_date_directory, current.auto_date_directory);
    keep(changed.auto_start_downloads, base.auto_start_downloads, current.auto_start_downloads);
    keep(changed.prevent_duplicate_url, base.prevent_duplicate_url, current.prevent_duplicate_url);
    keep(changed.scripts_enabled, base.scripts_enabled, current.scripts_enabled);
    keep(changed.max_concurrent, base.max_concurrent, current.max_concurrent);
    keep(changed.user_agent, base.user_agent, current.user_agent);
    keep(changed.referrer, base.referrer, current.referrer);

    // Switch by switch. Here a file that is not listed has the switch of the application, so it is not the same as one
    // that is on.
    const Switches mine = changed.script_files.value_or(Switches{});
    const Switches before = base.script_files.value_or(Switches{});
    Switches files = current.script_files.value_or(Switches{});
    for (const Switches* listed : {&mine, &before}) {
        for (const auto& [file, on] : *listed) {
            const std::optional<bool> value = switchOf(mine, file);
            if (value == switchOf(before, file)) continue;
            if (value) {
                files.insert_or_assign(file, *value);
            } else {
                files.erase(file);
            }
        }
    }
    current.script_files = files.empty() ? std::nullopt : std::optional(std::move(files));
}

Config withoutNoise(Config config) {
    std::erase_if(config.scripts.files, [](const auto& entry) { return entry.second; });
    for (auto& [id, folder] : config.folders) {
        if (folder.script_files && folder.script_files->empty()) folder.script_files.reset();
    }
    return config;
}

}  // namespace

Config mergeChanges(const Config& changed, const Config& base, Config current) {
    keep(changed.general.language, base.general.language, current.general.language);
    keep(changed.general.skip_download_preview, base.general.skip_download_preview,
         current.general.skip_download_preview);
    keep(changed.download.default_directory, base.download.default_directory, current.download.default_directory);
    keep(changed.download.max_concurrent, base.download.max_concurrent, current.download.max_concurrent);
    keep(changed.download.max_concurrent_per_folder, base.download.max_concurrent_per_folder,
         current.download.max_concurrent_per_folder);
    keep(changed.download.parallel_folder_count, base.download.parallel_folder_count,
         current.download.parallel_folder_count);
    keep(changed.download.retry_count, base.download.retry_count, current.download.retry_count);
    keep(changed.download.user_agent, base.download.user_agent, current.download.user_agent);
    // The policy and the text are two settings, although the configuration has them as one value: a policy that was
    // changed elsewhere is not undone by an edit of the text.
    keep(changed.download.referrer.policy, base.download.referrer.policy, current.download.referrer.policy);
    keep(changed.download.referrer.custom, base.download.referrer.custom, current.download.referrer.custom);
    keep(changed.scripts.enabled, base.scripts.enabled, current.scripts.enabled);
    keep(changed.gui.theme, base.gui.theme, current.gui.theme);
    keep(changed.gui.density, base.gui.density, current.gui.density);
    keep(changed.gui.drawing, base.gui.drawing, current.gui.drawing);
    keep(changed.gui.on_close, base.gui.on_close, current.gui.on_close);
    keep(changed.gui.font_family, base.gui.font_family, current.gui.font_family);
    keep(changed.gui.font_size, base.gui.font_size, current.gui.font_size);
    keep(changed.gui.log_font_family, base.gui.log_font_family, current.gui.log_font_family);
    keep(changed.gui.log_font_size, base.gui.log_font_size, current.gui.log_font_size);

    for (const auto* listed : {&changed.scripts.files, &base.scripts.files}) {
        for (const auto& [file, on] : *listed) {
            const bool value = switchedOn(changed.scripts.files, file);
            if (value != switchedOn(base.scripts.files, file)) current.scripts.files.insert_or_assign(file, value);
        }
    }

    for (auto& [id, folder] : current.folders) {
        const auto mine = changed.folders.find(id);
        const auto before = base.folders.find(id);
        if (mine == changed.folders.end() || before == base.folders.end()) continue;
        mergeFolder(mine->second, before->second, folder);
    }
    return current;
}

bool sameSettings(const Config& a, const Config& b) { return a == b || withoutNoise(a) == withoutNoise(b); }

}  // namespace dwso
