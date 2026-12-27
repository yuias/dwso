#include "model/config.h"

#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "model/config_file.h"
#include "model/config_keys.h"
#include "support/temp_dir.h"

namespace dwso {
namespace {

constexpr std::string_view kDownloads = "downloads";
constexpr std::string_view kFixtureFolder = "3f2b8a52-8f6c-4d41-9b7e-5c1d2a6e9f10";

std::string dataFile(std::string_view name) {
    std::string text = testing::readFile(std::filesystem::path(DWSO_TEST_DATA_DIR) / name);
    REQUIRE_FALSE(text.empty());
    return text;
}

std::string exampleConfig() {
    std::string text = testing::readFile(std::filesystem::path(DWSO_EXAMPLES_DIR) / "config.example.toml");
    REQUIRE_FALSE(text.empty());
    return text;
}

// The keys that the lines of a file set, as `table.key`, those of commented lines included.
std::set<std::string> namedKeys(const std::string& text) {
    std::set<std::string> keys;
    std::string table;
    std::istringstream lines(text);
    for (std::string line; std::getline(lines, line);) {
        std::string_view rest = line;
        if (rest.starts_with("# ")) rest.remove_prefix(2);
        if (rest.starts_with('[')) {
            table = rest.substr(1, rest.find(']') - 1);
        } else if (const size_t equals = rest.find(" = "); equals != std::string_view::npos) {
            keys.insert(table + '.' + std::string(rest.substr(0, equals)));
        }
    }
    return keys;
}

Config decoded(std::string_view text) {
    const auto config = decodeConfig(text, "test", kDownloads);
    INFO(text);
    INFO((config ? std::string() : config.error().message));
    REQUIRE(config);
    return *config;
}

std::string errorOf(std::string_view text) {
    const auto config = decodeConfig(text, "config.toml", kDownloads);
    INFO(text);
    REQUIRE_FALSE(config);
    return config.error().message;
}

TEST_CASE("Every value of a file with all keys is read") {
    const auto config = decodeConfig(dataFile("config_all_keys.toml"), "config_all_keys.toml", kDownloads);
    REQUIRE(config);

    CHECK(config->general == General{.language = "ja", .theme = "midnight", .skip_download_preview = false});
    CHECK(config->download ==
          Download{.default_directory = "/data/downloads",
                   .max_concurrent = 8,
                   .max_concurrent_per_folder = 2,
                   .parallel_folder_count = 4,
                   .retry_count = 5,
                   .retry_delay_secs = 7,
                   .user_agent = "ExampleAgent/2.0",
                   .referrer = {.policy = ReferrerPolicy::Custom, .custom = "https://example.com/start"},
                   .claim_wait_ms = 750});
    CHECK(config->network == Network{.connect_timeout_secs = 12, .request_timeout_secs = 0});
    CHECK(config->scripts == Scripts{.enabled = false,
                                     .directory = "my_scripts",
                                     .timeout_secs = 0,
                                     .files = {{"pixiv.js", false}, {"keep.js", true}}});
    CHECK(config->keybindings ==
          std::map<std::string, std::vector<std::string>>{{"move_up", {"k", "Up"}}, {"quit", {}}});
    CHECK(config->gui == Gui{.theme = "dark",
                             .density = "compact",
                             .on_close = "tray",
                             .font_family = "Segoe UI",
                             .font_size = 14,
                             .log_font_family = "Cascadia Mono",
                             .log_font_size = 10});
    CHECK(config->gui.themeChoice() == ThemeChoice::Dark);
    CHECK(config->gui.densityChoice() == Density::Compact);
    CHECK(config->gui.onCloseChoice() == OnClose::Tray);
    CHECK(config->gui.fontSize() == 14);
    CHECK(config->gui.logFontSize() == 10);
    CHECK(lookProblems(config->gui).empty());

    REQUIRE(config->folders.size() == 1);
    CHECK(config->folders.at(std::string(kFixtureFolder)) ==
          Folder{.name = "Images",
                 .save_path = "/downloads/images",
                 .auto_date_directory = true,
                 .auto_start_downloads = true,
                 .prevent_duplicate_url = true,
                 .scripts_enabled = false,
                 .script_files = std::map<std::string, bool>{{"filename_cleanup.js", false}},
                 .max_concurrent = 2,
                 .user_agent = "ExampleAgent/1.0",
                 .referrer = Referrer{.policy = ReferrerPolicy::UrlOrigin},
                 .default_headers = {{"Accept-Language", "en"}}});
}

TEST_CASE("The example configuration has the values of the defaults") {
    const std::string example = exampleConfig();
    // It leaves this key out, so that the default of the system applies.
    CHECK(example.contains("# default_directory = "));
    CHECK(decoded(example) == defaultConfig(std::string(kDownloads)));
}

TEST_CASE("The example configuration names every key of `config set`, commented or not") {
    const std::set<std::string> named = namedKeys(exampleConfig());
    for (const std::string_view key : kConfigKeys) {
        INFO(key);
        CHECK(named.contains(std::string(key)));
    }
}

TEST_CASE("Every key has its default") {
    const Config config = decoded("");
    CHECK(config == defaultConfig(std::string(kDownloads)));
    CHECK(config.general.language == "en");
    CHECK(config.general.theme == "classic");
    CHECK(config.general.skip_download_preview);
    CHECK(config.download.default_directory == kDownloads);
    CHECK(config.download.max_concurrent == 3);
    CHECK_FALSE(config.download.max_concurrent_per_folder);
    CHECK_FALSE(config.download.parallel_folder_count);
    CHECK(config.download.retry_count == 3);
    CHECK(config.download.retry_delay_secs == 5);
    CHECK(config.download.user_agent ==
          "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/120.0.0.0 "
          "Safari/537.36");
    CHECK(config.download.claim_wait_ms == 2000);
    CHECK(config.download.referrer.policy == ReferrerPolicy::None);
    CHECK(config.download.referrer.custom.empty());
    CHECK(config.network.connect_timeout_secs == 30);
    CHECK(config.network.request_timeout_secs == 300);
    CHECK(config.scripts.enabled);
    CHECK(config.scripts.directory == "scripts");
    CHECK(config.scripts.timeout_secs == 30);
    CHECK_FALSE(config.scripts.heap_limit_factor);
    CHECK(config.scripts.files.empty());
    CHECK(config.gui.theme == "system");
    CHECK(config.gui.density == "comfortable");
    CHECK(config.gui.on_close == "exit");
    CHECK(config.gui.font_family.empty());
    CHECK(config.gui.font_size == 13);
    CHECK(config.gui.log_font_family.empty());
    CHECK(config.gui.log_font_size == 12);
    CHECK(config.keybindings.empty());
    CHECK(config.folders.empty());

    const Config folder = decoded("[folders.a]\n");
    CHECK(folder.folders.at("a") == Folder{.name = "a", .save_path = std::string(kDownloads)});
}

TEST_CASE("Unknown keys and tables are ignored") {
    const Config config =
            decoded("added = 1979-05-27\n[download]\nretry_count = 9\nnot_a_key = true\nreferrer = { other = 1 }\n"
                    "[future_section]\nx = 1\n[[future_list]]\ny = []\n[folders.a]\nadded = { b = 2 }\n");
    CHECK(config.download.retry_count == 9);
    CHECK(config.download.max_concurrent == 3);
    CHECK(config.folders.at("a").name == "a");
}

TEST_CASE("Tables may be written inline, with dotted keys and after a byte order mark") {
    const Config config =
            decoded("\xEF\xBB\xBF"
                    "download.retry_count = 4\nscripts = { files = { \"a.js\" = false } }\n"
                    "keybindings = {\n  quit = [\n    \"q\",\n  ],\n}\n");
    CHECK(config.download.retry_count == 4);
    CHECK(config.scripts.files == std::map<std::string, bool>{{"a.js", false}});
    CHECK(config.keybindings.at("quit") == std::vector<std::string>{"q"});
}

TEST_CASE("A folder without name and path gets its key and the default directory") {
    const Config config =
            decoded("[download]\ndefault_directory = \"/data/dl\"\n\n[folders.abc]\nauto_start_downloads = true\n"
                    "[folders.def]\nname = \"\"\nsave_path = \"\"\n");
    CHECK(config.folders.at("abc").name == "abc");
    CHECK(config.folders.at("abc").save_path == "/data/dl");
    CHECK(config.folders.at("def").name == "def");
    CHECK(config.folders.at("def").save_path == "/data/dl");
}

TEST_CASE("A look setting that does not fit does not fail the load") {
    const Config config =
            decoded("[gui]\ntheme = \"blue\"\ndensity = 3\non_close = true\nfont_size = 99\nlog_font_size = -4\n");
    CHECK(config.gui.theme == "blue");
    CHECK(config.gui.density == "3");
    CHECK(config.gui.on_close == "true");
    CHECK(config.gui.font_size == 99);
    CHECK(config.gui.log_font_size == 0);
    CHECK(config.gui.themeChoice() == ThemeChoice::System);
    CHECK(config.gui.densityChoice() == Density::Comfortable);
    CHECK(config.gui.onCloseChoice() == OnClose::Exit);
    CHECK(config.gui.fontSize() == 32);
    CHECK(config.gui.logFontSize() == 8);
    CHECK(lookProblems(config.gui) ==
          std::vector<std::string>{R"(gui.theme = "blue" is unknown; the default is used)",
                                   R"(gui.density = "3" is unknown; the default is used)",
                                   R"(gui.on_close = "true" is unknown; the default is used)",
                                   "gui.font_size = 99 is outside 8 to 32; the nearest size is used",
                                   "gui.log_font_size = 0 is outside 8 to 32; the nearest size is used"});

    const Gui sizes = decoded("[gui]\nfont_size = \"big\"\nlog_font_size = true\n").gui;
    CHECK(sizes.font_size == 13);
    CHECK(sizes.log_font_size == 12);

    const Gui quoted = decoded("[gui]\ntheme = \"a\\\"b\\\\c\\n\\u0001\"\n").gui;
    CHECK(lookProblems(quoted).at(0) == R"(gui.theme = "a\"b\\c\n\u{1}" is unknown; the default is used)");
}

TEST_CASE("The way of drawing is read from the file") {
    CHECK(decoded("[gui]\ndrawing = \"gpu\"\n").gui.drawingChoice() == Drawing::Gpu);
}

TEST_CASE("An unknown way of drawing is named and counts as software") {
    const Gui gui = decoded("[gui]\ndrawing = \"opengl\"\n").gui;
    CHECK(gui.drawingChoice() == Drawing::Software);
    CHECK(lookProblems(gui) == std::vector<std::string>{R"(gui.drawing = "opengl" is unknown; the default is used)"});
}

TEST_CASE("Every name of a look setting is known") {
    for (const char* name : {"system", "light", "dark"}) CHECK(lookProblems(Gui{.theme = name}).empty());
    for (const char* name : {"compact", "comfortable"}) CHECK(lookProblems(Gui{.density = name}).empty());
    for (const char* name : {"software", "gpu"}) CHECK(lookProblems(Gui{.drawing = name}).empty());
    for (const char* name : {"exit", "ask", "tray"}) CHECK(lookProblems(Gui{.on_close = name}).empty());
    CHECK(Gui{.theme = "light"}.themeChoice() == ThemeChoice::Light);
    CHECK(Gui{.on_close = "ask"}.onCloseChoice() == OnClose::Ask);
}

TEST_CASE("A number or a boolean for a text of gui becomes a text") {
    const struct {
        std::string_view value;
        std::string_view text;
    } cases[] = {
            {"-7", "-7"},
            {"0x10", "16"},
            {"1.5", "1.5"},
            {"3.0", "3"},
            {"-0.0", "-0"},
            {"0.001", "0.001"},
            {"1.25e-7", "0.000000125"},
            {"1e6", "1000000"},
            {"1e23", "100000000000000000000000"},
            {"-123.456e2", "-12345.6"},
            {"inf", "inf"},
            {"-inf", "-inf"},
            {"nan", "NaN"},
            {"-nan", "NaN"},
            {"false", "false"},
    };
    for (const auto& [value, text] : cases) {
        CHECK(decoded("[gui]\nfont_family = " + std::string(value) + "\n").gui.font_family == text);
    }
}

TEST_CASE("A size of gui is read from any number and from a text") {
    const struct {
        std::string_view value;
        uint32_t size;
    } cases[] = {
            {"-1", 0},
            {"4294967295", UINT32_MAX},
            {"4294967296", UINT32_MAX},
            {"15.9", 15},
            {"-2.5", 0},
            {"1e20", UINT32_MAX},
            {"nan", 0},
            {"inf", UINT32_MAX},
            {"\"15\"", 15},
            {"\" 15\\t\"", 15},
            {"\"\\u3000\\u00a015\\u2003\"", 15},
            {"\"+15\"", 15},
            {"\"++15\"", 13},
            {"\"+\"", 13},
            {"\"-0\"", 13},
            {"\"15.0\"", 13},
            {"\"1 5\"", 13},
            {"\"\"", 13},
            {"\"4294967296\"", 13},
            {"false", 13},
    };
    for (const auto& [value, size] : cases) {
        INFO(value);
        CHECK(decoded("[gui]\nfont_size = " + std::string(value) + "\n").gui.font_size == size);
    }
}

TEST_CASE("An array, a table or a date for a setting of gui is an error") {
    for (const std::string_view key :
         {"theme", "density", "on_close", "font_family", "font_size", "log_font_family", "log_font_size"}) {
        for (const std::string_view value : {"[]", "{}", "1979-05-27", "07:32:00", "1979-05-27T07:32:00Z"}) {
            const std::string text = "[gui]\n" + std::string(key) + " = " + std::string(value) + "\n";
            CHECK(errorOf(text).starts_with("parse config.toml:2:"));
        }
    }
}

TEST_CASE("A value of the wrong kind or out of range fails the whole file") {
    for (const std::string_view text : {
                 "[download]\nmax_concurrent = \"many\"\n",
                 "[download]\nretry_count = -1\n",
                 "[download.referrer]\npolicy = \"sometimes\"\n",
                 "[download.referrer]\npolicy = { none = {} }\n",
                 "[download.referrer]\npolicy = 1\n",
                 "[download.referrer]\ncustom = 1\n",
                 "[download]\nreferrer = \"none\"\n",
                 "[download]\nmax_concurrent = 3.0\n",
                 "[download]\nmax_concurrent = true\n",
                 "[download]\nmax_concurrent = 4294967296\n",
                 "[download]\nmax_concurrent_per_folder = -1\n",
                 "[download]\nparallel_folder_count = \"1\"\n",
                 "[download]\nretry_delay_secs = 1e3\n",
                 "[download]\nclaim_wait_ms = 18446744073709551615\n",
                 "[download]\ndefault_directory = 1\n",
                 "[download]\nuser_agent = 1979-05-27\n",
                 "[network]\nconnect_timeout_secs = -1\n",
                 "[general]\nskip_download_preview = 1\n",
                 "[general]\nskip_download_preview = \"true\"\n",
                 "[general]\nlanguage = 1\n",
                 "general = 1\n",
                 "[[general]]\n",
                 "download = []\n",
                 "network = \"\"\n",
                 "scripts = true\n",
                 "gui = 1\n",
                 "keybindings = []\n",
                 "folders = 1\n",
                 "[folders]\na = 1\n",
                 "[[folders]]\n",
                 "[scripts]\nenabled = \"yes\"\n",
                 "[scripts]\ndirectory = []\n",
                 "[scripts]\ntimeout_secs = -1\n",
                 "[scripts]\nheap_limit_factor = \"2\"\n",
                 "[scripts]\nfiles = []\n",
                 "[scripts.files]\n\"a.js\" = 0\n",
                 "[keybindings]\nquit = \"q\"\n",
                 "[keybindings]\nquit = [1]\n",
                 "[keybindings]\nquit = [\"q\", [\"r\"]]\n",
                 "[keybindings.quit]\n",
                 "[folders.a]\nname = 1\n",
                 "[folders.a]\nsave_path = false\n",
                 "[folders.a]\nauto_date_directory = 0\n",
                 "[folders.a]\nscripts_enabled = \"no\"\n",
                 "[folders.a]\nmax_concurrent = -1\n",
                 "[folders.a]\nuser_agent = 0\n",
                 "[folders.a]\nreferrer = 0\n",
                 "[folders.a]\nscript_files = 0\n",
                 "[folders.a.script_files]\nx = \"on\"\n",
                 "[folders.a.default_headers]\nAccept = 1\n",
         }) {
        INFO(text);
        CHECK(errorOf(text).starts_with("parse config.toml:"));
    }
}

TEST_CASE("An error names the line of the value") {
    CHECK(errorOf("[general]\nlanguage = \"en\"\n\n[keybindings]\nquit = \"q\"\n") ==
          "parse config.toml:5:8: expected an array");
    CHECK(errorOf("[download]\nmax_concurrent = 3\nretry_count = -1\n") ==
          "parse config.toml:3:15: -1 is out of range");
    CHECK(errorOf("[folders.a]\n\nname = 1\n").starts_with("parse config.toml:3:8: "));
}

TEST_CASE("A syntax error names the line and the column") {
    CHECK(errorOf("[download]\nmax_concurrent = 3\nretry_count = = 1\n").starts_with("parse config.toml:3:15: "));
    CHECK(errorOf("[a]\nb = 1\nb = 2\n").starts_with("parse config.toml:3:"));
    CHECK(errorOf("[a]\n\n[a]\n").starts_with("parse config.toml:3:"));
    CHECK(errorOf("a = 1\r\nb = = 2\r\n").starts_with("parse config.toml:2:5: "));
    CHECK(errorOf("not toml [[[").starts_with("parse config.toml:1:"));
}

TEST_CASE("A text that is not UTF-8 is not read") {
    CHECK(errorOf("# \xFF\n") == "parse config.toml: the text is not UTF-8");
    CHECK(errorOf("[general]\nlanguage = \"\xC0\xAF\"\n") == "parse config.toml: the text is not UTF-8");
}

constexpr std::string_view kConcurrency =
        "concurrent download constraint violated: (max per folder: 6 x max active folders: 2) = 12 > max concurrent "
        "downloads: 10";

TEST_CASE("Validation gives every problem in the order of the folders") {
    Config config = defaultConfig("downloads");
    config.download.max_concurrent = 10;
    config.download.max_concurrent_per_folder = 6;
    config.download.parallel_folder_count = 2;
    config.scripts.enabled = false;
    config.scripts.heap_limit_factor = 9.0;
    config.folders["b"] = {.name = "b", .scripts_enabled = true};
    config.folders["a\"\\"] = {.name = "a", .scripts_enabled = true, .max_concurrent = 11};
    const std::vector<std::string> expected{
            std::string(kConcurrency),
            "scripts.heap_limit_factor must be greater than 1.0 and at most 8.0",
            R"(folder "a\"\\": cannot enable scripts when application-level scripts are disabled)",
            R"(folder "a\"\\": folder max concurrent downloads exceed the application limit (11 > 10))",
            R"(folder "b": cannot enable scripts when application-level scripts are disabled)",
    };
    CHECK(validateConfig(config) == expected);
}

TEST_CASE("Each problem of a configuration says its kind and its folder") {
    using enum ConfigProblem::Kind;
    Config config = defaultConfig("downloads");
    config.download.max_concurrent_per_folder = 3;
    config.download.parallel_folder_count = 2;
    config.scripts.enabled = false;
    config.scripts.heap_limit_factor = 9.0;
    config.folders["a"] = {.name = "a", .scripts_enabled = true};
    config.folders["b"] = {.name = "b", .max_concurrent = 4};

    std::vector<std::pair<ConfigProblem::Kind, std::string>> found;
    for (const ConfigProblem& problem : configProblems(config)) found.emplace_back(problem.kind, problem.folder);

    CHECK(found == std::vector<std::pair<ConfigProblem::Kind, std::string>>{
                           {Concurrency, ""}, {HeapLimit, ""}, {FolderScripts, "a"}, {FolderLimit, "b"}});
}

TEST_CASE("A file that fails validation is an error with all problems") {
    CHECK(errorOf("[download]\nmax_concurrent = 10\nmax_concurrent_per_folder = 6\nparallel_folder_count = 2\n"
                  "[scripts]\nenabled = false\n[folders.a]\nscripts_enabled = true\n") ==
          "invalid configuration in config.toml: " + std::string(kConcurrency) +
                  "\nfolder \"a\": cannot enable scripts when application-level scripts are disabled");
    CHECK(errorOf("[download]\nmax_concurrent = 3\nmax_concurrent_per_folder = 3\nparallel_folder_count = 2\n")
                  .starts_with("invalid configuration in config.toml: concurrent download constraint violated: "));
}

TEST_CASE("Validation accepts the limits and folders that inherit") {
    Config config = defaultConfig("downloads");
    config.download.max_concurrent = 10;
    config.download.max_concurrent_per_folder = 5;
    config.download.parallel_folder_count = 2;
    config.folders["on"] = {.scripts_enabled = true, .max_concurrent = 10};
    config.folders["off"] = {.scripts_enabled = false};
    CHECK(validateConfig(config).empty());

    config.scripts.enabled = false;
    config.folders["on"].scripts_enabled = std::nullopt;
    CHECK(validateConfig(config).empty());

    // One of the two limits alone is not checked.
    config.download.max_concurrent_per_folder = 100;
    config.download.parallel_folder_count = std::nullopt;
    CHECK(validateConfig(config).empty());
}

TEST_CASE("The product of the limits of folders saturates") {
    Config config = defaultConfig("downloads");
    config.download.max_concurrent_per_folder = UINT32_MAX;
    config.download.parallel_folder_count = UINT32_MAX;
    const std::vector<std::string> problems = validateConfig(config);
    REQUIRE(problems.size() == 1);
    CHECK(problems[0].ends_with("= 4294967295 > max concurrent downloads: 3"));
}

TEST_CASE("The heap limit factor is checked rounded to two decimals and kept as it is") {
    for (const std::string_view value : {"2.5", "8.0", "8", "1.01", "3", "1.005001", "2.345", "8.004"}) {
        INFO(value);
        const Config config = decoded("[scripts]\nheap_limit_factor = " + std::string(value) + "\n");
        CHECK(config.scripts.heap_limit_factor == std::stod(std::string(value)));
    }
    for (const std::string_view value : {"1.0", "0.5", "8.01", "nan", "inf", "-inf", "-2.0", "1.004", "1", "9"}) {
        INFO(value);
        CHECK(errorOf("[scripts]\nheap_limit_factor = " + std::string(value) + "\n") ==
              "invalid configuration in config.toml: scripts.heap_limit_factor must be greater than 1.0 and at most "
              "8.0");
    }
    Config config = defaultConfig("downloads");
    config.scripts.heap_limit_factor = std::numeric_limits<double>::quiet_NaN();
    CHECK(validateConfig(config).size() == 1);
}

}  // namespace
}  // namespace dwso
