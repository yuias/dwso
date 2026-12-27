#include "model/config_changes.h"

#include <catch2/catch_test_macros.hpp>

#include <map>
#include <string>

#include "model/config.h"

namespace dwso {
namespace {

Config baseConfig() {
    Config config = defaultConfig("downloads");
    config.folders["a"] = {.name = "default", .save_path = "downloads"};
    config.folders["b"] = {.name = "videos", .save_path = "videos"};
    return config;
}

TEST_CASE("Every setting that was changed is laid over the current configuration") {
    const Config base = baseConfig();
    Config changed = base;
    changed.general.language = "ja";
    changed.general.skip_download_preview = false;
    changed.download.default_directory = "new";
    changed.download.max_concurrent = 8;
    changed.download.max_concurrent_per_folder = 2;
    changed.download.parallel_folder_count = 3;
    changed.download.retry_count = 5;
    changed.download.user_agent = "Test/1.0";
    changed.download.referrer = {.policy = ReferrerPolicy::Custom, .custom = "https://example.com/"};
    changed.scripts.enabled = false;
    changed.gui = {.theme = "dark",
                   .density = "compact",
                   .drawing = "gpu",
                   .on_close = "tray",
                   .font_family = "Segoe UI",
                   .font_size = 15,
                   .log_font_family = "Consolas",
                   .log_font_size = 9};
    // What the settings screen does not edit stays as it is now.
    Config current = base;
    current.general.theme = "midnight";
    current.scripts.directory = "other";
    current.keybindings = {{"quit", {"q"}}};

    Config expected = changed;
    expected.general.theme = current.general.theme;
    expected.scripts.directory = current.scripts.directory;
    expected.keybindings = current.keybindings;
    CHECK(mergeChanges(changed, base, current) == expected);
}

TEST_CASE("A setting that was not changed keeps what it became meanwhile") {
    const Config base = baseConfig();
    Config changed = base;
    changed.gui.theme = "dark";
    Config current = base;
    current.download.max_concurrent = 9;
    current.folders["b"].auto_date_directory = true;

    const Config merged = mergeChanges(changed, base, current);

    CHECK(merged.download.max_concurrent == 9);
    CHECK(merged.folders.at("b").auto_date_directory);
    CHECK(merged.gui.theme == "dark");
}

TEST_CASE("The policy and the text of the referrer are two settings") {
    const Config base = baseConfig();
    Config changed = base;
    changed.download.referrer.custom = "https://example.com/";
    Config current = base;
    current.download.referrer.policy = ReferrerPolicy::UrlOrigin;

    CHECK(mergeChanges(changed, base, current).download.referrer ==
          Referrer{.policy = ReferrerPolicy::UrlOrigin, .custom = "https://example.com/"});
}

TEST_CASE("The changes of a folder are laid over that folder") {
    const Config base = baseConfig();
    Config changed = base;
    changed.folders["b"] = {.name = "films",
                            .save_path = "films",
                            .auto_date_directory = true,
                            .auto_start_downloads = true,
                            .prevent_duplicate_url = true,
                            .scripts_enabled = false,
                            .max_concurrent = 2,
                            .user_agent = "Folder/2.0",
                            .referrer = Referrer{.policy = ReferrerPolicy::SameAsUrl}};
    Config current = base;
    current.folders["b"].default_headers = {{"Accept", "*/*"}};

    Config expected = changed;
    expected.folders["b"].default_headers = current.folders["b"].default_headers;
    CHECK(mergeChanges(changed, base, current) == expected);
}

TEST_CASE("A folder that is gone meanwhile is not brought back") {
    const Config base = baseConfig();
    Config changed = base;
    changed.folders["b"].name = "films";
    Config current = base;
    current.folders.erase("b");

    CHECK(mergeChanges(changed, base, current) == current);
}

TEST_CASE("The switches of the script files of the application are taken file by file") {
    Config base = baseConfig();
    base.scripts.files = {{"a.js", false}};
    Config changed = base;
    changed.scripts.files = {{"b.js", false}};  // a.js is on again, because it is not listed
    Config current = base;
    current.scripts.files["c.js"] = false;

    CHECK(mergeChanges(changed, base, current).scripts.files ==
          std::map<std::string, bool>{{"a.js", true}, {"b.js", false}, {"c.js", false}});
}

TEST_CASE("The switches of the script files of a folder are taken file by file") {
    Config base = baseConfig();
    base.folders["b"].script_files = std::map<std::string, bool>{{"a.js", false}};
    Config changed = base;
    changed.folders["b"].script_files = std::map<std::string, bool>{{"b.js", true}};  // a.js is inherited again
    Config current = base;
    current.folders["b"].script_files = std::map<std::string, bool>{{"a.js", false}, {"c.js", false}};

    CHECK(mergeChanges(changed, base, current).folders.at("b").script_files ==
          std::map<std::string, bool>{{"b.js", true}, {"c.js", false}});
}

TEST_CASE("A script that is listed as on and an empty list of a folder make no difference") {
    const Config base = baseConfig();
    Config listed = base;
    listed.scripts.files = {{"a.js", true}};
    listed.folders["b"].script_files.emplace();

    CHECK(sameSettings(base, listed));
}

TEST_CASE("A script that is switched off makes a difference") {
    const Config base = baseConfig();
    Config off = base;
    off.scripts.files = {{"a.js", false}};

    CHECK_FALSE(sameSettings(base, off));
}

}  // namespace
}  // namespace dwso
