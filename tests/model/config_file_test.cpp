#include "model/config_file.h"

#include <windows.h>
#include <share.h>
#include <stdio.h>

#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <filesystem>
#include <format>
#include <iterator>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "base/file.h"
#include "base/uuid.h"
#include "model/config.h"
#include "support/temp_dir.h"

namespace dwso {
namespace {

constexpr std::string_view kDownloads = "downloads";

constexpr std::string_view kDefaultText = R"([general]
language = "en"
theme = "classic"
skip_download_preview = true

[download]
default_directory = "downloads"
max_concurrent = 3
retry_count = 3
retry_delay_secs = 5
user_agent = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/120.0.0.0 Safari/537.36"
claim_wait_ms = 2000

[download.referrer]
policy = "none"

[network]
connect_timeout_secs = 30
request_timeout_secs = 300

[scripts]
enabled = true
directory = "scripts"
timeout_secs = 30

[scripts.files]

[gui]
theme = "system"
density = "comfortable"
on_close = "exit"
font_family = ""
font_size = 13
log_font_family = ""
log_font_size = 12

[keybindings]

[folders]
)";

constexpr std::string_view kFullText = R"([general]
language = "ja"
theme = "modern"
skip_download_preview = false

[download]
default_directory = '\\server\share\保存'
max_concurrent = 10
max_concurrent_per_folder = 5
parallel_folder_count = 2
retry_count = 4294967295
retry_delay_secs = 9223372036854775807
user_agent = "Test/1.0"
claim_wait_ms = 0

[download.referrer]
policy = "custom"
custom = "https://ref.example/"

[network]
connect_timeout_secs = 11
request_timeout_secs = 0

[scripts]
enabled = true
directory = "my_scripts"
timeout_secs = 60
heap_limit_factor = 3.0

[scripts.files]
"a.js" = false
b = true

[gui]
theme = "light"
density = "compact"
drawing = "gpu"
on_close = "ask"
font_family = "Segoe UI"
font_size = 15
log_font_family = "Consolas"
log_font_size = 9

[keybindings]
move_down = ["j", "Down"]
"quit now" = ['"', '\']
undo = []

[folders.a]
name = "default"
save_path = "downloads"
auto_date_directory = false
auto_start_downloads = false
prevent_duplicate_url = false

[folders."b.c"]
name = "videos"
save_path = "videos"
auto_date_directory = true
auto_start_downloads = true
prevent_duplicate_url = true
scripts_enabled = false
max_concurrent = 2
user_agent = "Folder/2.0"

[folders."b.c".script_files]
"a.js" = true

[folders."b.c".referrer]
policy = "url_origin"

[folders."b.c".default_headers]
Cookie = "a=b"

[folders."日本"]
name = "same_as_url"
save_path = "x"
auto_date_directory = false
auto_start_downloads = false
prevent_duplicate_url = false

[folders."日本".script_files]

[folders."日本".referrer]
policy = "same_as_url"

[folders."日本2"]
name = "url_path"
save_path = "y"
auto_date_directory = false
auto_start_downloads = false
prevent_duplicate_url = false

[folders."日本2".referrer]
policy = "url_path"
)";

Config fullConfig() {
    Config config = defaultConfig(R"(\\server\share\保存)");
    config.general = {.language = "ja", .theme = "modern", .skip_download_preview = false};
    config.download = {.default_directory = config.download.default_directory,
                       .max_concurrent = 10,
                       .max_concurrent_per_folder = 5,
                       .parallel_folder_count = 2,
                       .retry_count = UINT32_MAX,
                       .retry_delay_secs = INT64_MAX,
                       .user_agent = "Test/1.0",
                       .referrer = {.policy = ReferrerPolicy::Custom, .custom = "https://ref.example/"},
                       .claim_wait_ms = 0};
    config.network = {.connect_timeout_secs = 11, .request_timeout_secs = 0};
    config.scripts = {.enabled = true,
                      .directory = "my_scripts",
                      .timeout_secs = 60,
                      .heap_limit_factor = 3.0,
                      .files = {{"b", true}, {"a.js", false}}};
    config.gui = {.theme = "light",
                  .density = "compact",
                  .drawing = "gpu",
                  .on_close = "ask",
                  .font_family = "Segoe UI",
                  .font_size = 15,
                  .log_font_family = "Consolas",
                  .log_font_size = 9};
    config.keybindings = {{"move_down", {"j", "Down"}}, {"undo", {}}, {"quit now", {"\"", "\\"}}};
    config.folders["a"] = {.name = "default", .save_path = "downloads"};
    config.folders["b.c"] = {.name = "videos",
                             .save_path = "videos",
                             .auto_date_directory = true,
                             .auto_start_downloads = true,
                             .prevent_duplicate_url = true,
                             .scripts_enabled = false,
                             .script_files = std::map<std::string, bool>{{"a.js", true}},
                             .max_concurrent = 2,
                             .user_agent = "Folder/2.0",
                             .referrer = Referrer{.policy = ReferrerPolicy::UrlOrigin},
                             .default_headers = {{"Cookie", "a=b"}}};
    config.folders["日本"] = {.name = "same_as_url",
                              .save_path = "x",
                              .script_files = std::map<std::string, bool>{},
                              .referrer = Referrer{.policy = ReferrerPolicy::SameAsUrl}};
    config.folders["日本2"] = {
            .name = "url_path", .save_path = "y", .referrer = Referrer{.policy = ReferrerPolicy::UrlPath}};
    return config;
}

std::string encoded(const Config& config) {
    const auto text = encodeConfig(config);
    INFO((text ? std::string() : text.error().message));
    REQUIRE(text);
    return *text;
}

Config decoded(std::string_view text) {
    const auto config = decodeConfig(text, "test", kDownloads);
    INFO(text);
    INFO((config ? std::string() : config.error().message));
    REQUIRE(config);
    return *config;
}

auto entryCount(const std::filesystem::path& directory) {
    return std::distance(std::filesystem::directory_iterator(directory), std::filesystem::directory_iterator());
}

// The key of the only folder, which is named `default`.
std::string defaultFolderKey(const Config& config) {
    REQUIRE(config.folders.size() == 1);
    CHECK(config.folders.begin()->second.name == "default");
    CHECK(config.folders.begin()->second.save_path == config.download.default_directory);
    CHECK(Uuid::parse(config.folders.begin()->first));
    return config.folders.begin()->first;
}

// A configuration that differs from the one that a failed load gives.
Config changedConfig() {
    Config config = defaultConfig(std::string(kDownloads));
    config.download.retry_count = 4;
    return config;
}

TEST_CASE("The default configuration is written in the order of the keys") {
    CHECK(encoded(defaultConfig(std::string(kDownloads))) == kDefaultText);
}

TEST_CASE("Every key is written when it is set") {
    CHECK(encoded(fullConfig()) == kFullText);
    CHECK(decoded(kFullText) == fullConfig());
}

TEST_CASE("A text is quoted as a basic string, a literal string or with escapes") {
    const struct {
        std::string_view text;
        std::string_view written;
    } cases[] = {
            {"", R"("")"},
            {"plain 日本 'quoted'", R"("plain 日本 'quoted'")"},
            {"a\tb", R"("a\tb")"},
            {R"(a\b)", R"('a\b')"},
            {R"(a"b)", R"('a"b')"},
            {"a\t\"b", "'a\t\"b'"},
            {R"(a"b'c)", R"("a\"b'c")"},
            {R"(a\b'c)", R"("a\\b'c")"},
            {"a\nb", R"("a\nb")"},
            {"a\r\b\f\tb", R"("a\r\b\f\tb")"},
            {"\x01\x1F\x7F", R"("\u0001\u001F\u007F")"},
            {"\"\\\n", R"("\"\\\n")"},
    };
    for (const auto& [text, written] : cases) {
        INFO(written);
        Config config = defaultConfig(std::string(kDownloads));
        config.general.language = text;
        const std::string file = encoded(config);
        CHECK(file.contains("\nlanguage = " + std::string(written) + "\ntheme"));
        CHECK(decoded(file) == config);
    }
    Config config = defaultConfig(std::string(kDownloads));
    config.general.language = std::string("a\0b", 3);
    CHECK(encoded(config).contains(R"(language = "a\u0000b")"));
    CHECK(decoded(encoded(config)) == config);
}

TEST_CASE("Texts with any character are read again, as values and as keys") {
    const std::vector<std::string> texts{R"(a\b)",
                                         R"(a"b)",
                                         "a'b",
                                         "a\tb",
                                         "a\nb",
                                         "a\r\nb",
                                         "a\x01"
                                         "b",
                                         "a\x7F"
                                         "b",
                                         "日本語",
                                         "a b",
                                         "a.b",
                                         "[a]",
                                         "#",
                                         "a=b",
                                         "-_",
                                         "\"\"\"",
                                         "'''",
                                         "a\"b'c\\d\ne",
                                         " padded ",
                                         "\xF0\x9F\x98\x80",
                                         std::string("a\0b", 3)};
    for (const std::string& text : texts) {
        INFO(text);
        Config config = defaultConfig(text);
        config.general = {.language = text, .theme = text};
        config.download.user_agent = text;
        config.download.referrer.custom = text;
        config.scripts.directory = text;
        config.scripts.files = {{text, true}};
        config.gui.theme = text;
        config.gui.font_family = text;
        config.keybindings = {{text, {text, text}}};
        config.folders[text] = {.name = text,
                                .save_path = text,
                                .script_files = std::map<std::string, bool>{{text, false}},
                                .user_agent = text,
                                .referrer = Referrer{.policy = ReferrerPolicy::Custom, .custom = text},
                                .default_headers = {{text, text}}};
        const std::string file = encoded(config);
        CHECK(decoded(file) == config);
        CHECK(encoded(decoded(file)) == file);
    }
    // An empty key, which a folder without a name gets as its name too.
    Config config = defaultConfig(std::string(kDownloads));
    config.keybindings = {{"", {""}}};
    config.folders[""] = {.save_path = "x"};
    CHECK(encoded(config).contains("\n[folders.\"\"]\n"));
    CHECK(decoded(encoded(config)) == config);
}

TEST_CASE("The heap limit factor is written as a float") {
    for (const auto& [value, text] : {std::pair(2.0, "2.0"), std::pair(2.5, "2.5"), std::pair(8.0, "8.0"),
                                      std::pair(2.345, "2.345"), std::pair(1.1, "1.1")}) {
        Config config = defaultConfig(std::string(kDownloads));
        config.scripts.heap_limit_factor = value;
        CHECK(encoded(config).contains(std::format("\nheap_limit_factor = {}\n", text)));
        CHECK(decoded(encoded(config)) == config);
    }
    Config config = defaultConfig(std::string(kDownloads));
    config.scripts.heap_limit_factor = std::numeric_limits<double>::infinity();
    CHECK_FALSE(encodeConfig(config));
}

TEST_CASE("A number that cannot be read again is not written") {
    const uint64_t too_large = uint64_t{INT64_MAX} + 1;
    for (const auto change : {+[](Config& c, uint64_t v) { c.download.retry_delay_secs = v; },
                              +[](Config& c, uint64_t v) { c.download.claim_wait_ms = v; },
                              +[](Config& c, uint64_t v) { c.network.connect_timeout_secs = v; },
                              +[](Config& c, uint64_t v) { c.network.request_timeout_secs = v; },
                              +[](Config& c, uint64_t v) { c.scripts.timeout_secs = v; }}) {
        Config config = defaultConfig(std::string(kDownloads));
        change(config, too_large);
        const auto text = encodeConfig(config);
        REQUIRE_FALSE(text);
        CHECK(text.error().message.ends_with(" = 9223372036854775808 is too large"));
    }
}

TEST_CASE("A text that is not UTF-8 is not written") {
    Config config = defaultConfig(std::string(kDownloads));
    config.general.language = "\xFF";
    CHECK_FALSE(encodeConfig(config));
}

TEST_CASE("A missing file gives the defaults and a default folder, which keeps its key") {
    const testing::TempDir temp;
    const std::filesystem::path path = temp.file(u8"config.toml");

    ConfigFile file(path, std::string(kDownloads));
    const Config first = file.load();
    CHECK_FALSE(file.error());
    CHECK_FALSE(file.saveError());
    const std::string key = defaultFolderKey(first);
    Config expected = defaultConfig(std::string(kDownloads));
    expected.folders = first.folders;
    CHECK(first == expected);
    CHECK(testing::readFile(path) == encoded(first));

    const std::string written = testing::readFile(path);
    CHECK(file.load() == first);
    ConfigFile again(path, std::string(kDownloads));
    CHECK(defaultFolderKey(again.load()) == key);
    CHECK(testing::readFile(path) == written);
    CHECK(entryCount(temp.path()) == 1);

    REQUIRE(file.save(first));
    CHECK(testing::readFile(path) == written);
}

TEST_CASE("A file without a default folder gets one and is saved") {
    const testing::TempDir temp;
    const std::filesystem::path path = temp.file(u8"config.toml");
    REQUIRE(writeAtomic(path, "# a comment\n[folders.a]\nname = \"other\"\n"));
    ConfigFile file(path, std::string(kDownloads));
    const Config config = file.load();
    CHECK_FALSE(file.error());
    CHECK_FALSE(file.saveError());
    CHECK(config.folders.size() == 2);
    CHECK(testing::readFile(path) == encoded(config));
    CHECK(file.load() == config);
}

TEST_CASE("A file with a default folder under any key is not rewritten") {
    const testing::TempDir temp;
    const std::filesystem::path path = temp.file(u8"config.toml");
    constexpr std::string_view kContent = "# a comment\n[folders.custom-key]\nname = \"default\"\n";
    REQUIRE(writeAtomic(path, kContent));
    ConfigFile file(path, std::string(kDownloads));
    CHECK(file.load().folders.size() == 1);
    CHECK_FALSE(file.error());
    CHECK(testing::readFile(path) == kContent);
}

TEST_CASE("A failed save of the default folder is not an error of the load") {
    const testing::TempDir temp;
    const std::filesystem::path path = temp.file(u8"config.toml");
    constexpr std::string_view kContent = "[download]\nretry_count = 9\n";
    REQUIRE(writeAtomic(path, kContent));

    // Others may read the file meanwhile, but not replace it.
    const HANDLE holder = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                      FILE_ATTRIBUTE_NORMAL, nullptr);
    REQUIRE(holder != INVALID_HANDLE_VALUE);
    ConfigFile file(path, std::string(kDownloads));
    const Config config = file.load();
    CloseHandle(holder);

    CHECK_FALSE(file.error());
    REQUIRE(file.saveError());
    CHECK(file.saveError()->starts_with("write " + pathText(path) + ": "));
    CHECK(config.download.retry_count == 9);
    CHECK(config.folders.size() == 1);
    CHECK(testing::readFile(path) == kContent);

    file.load();
    CHECK_FALSE(file.saveError());
}

TEST_CASE("A missing directory is not created, and the load says that the folder was not saved") {
    const testing::TempDir temp;
    const std::filesystem::path path = temp.file(u8"missing") / "config.toml";
    ConfigFile file(path, std::string(kDownloads));
    defaultFolderKey(file.load());
    CHECK_FALSE(file.error());
    CHECK(file.saveError());
    CHECK_FALSE(std::filesystem::exists(temp.file(u8"missing")));
}

// Checks what a load gave for a file that it could not use, and that nothing replaces the file.
void checkRefusal(ConfigFile& file, const Config& config, std::string_view cause) {
    REQUIRE(file.error());
    INFO(*file.error());
    CHECK(file.error()->starts_with(cause));
    Config expected = defaultConfig(std::string(kDownloads));
    expected.folders = config.folders;
    CHECK(config == expected);
    defaultFolderKey(config);

    for (const Config& other : {config, changedConfig()}) {
        const auto saved = file.save(other);
        REQUIRE_FALSE(saved);
        CHECK(saved.error().message == "config.toml failed to load; fix it and reload before saving: " + *file.error());
    }
}

TEST_CASE("An unusable file stays unchanged and blocks saving") {
    const struct {
        std::string_view content;
        std::string_view cause;  // how the error begins; "" for the path of the file after "parse "
    } cases[] = {
            {"not toml [[[", "parse "},
            {"[download]\nretry_count = = 1\n", "parse "},
            {"[download]\nmax_concurrent = \"many\"\n", "parse "},
            {"[download]\nretry_count = -1\n", "parse "},
            {"[download.referrer]\npolicy = \"sometimes\"\n", "parse "},
            {"[keybindings]\nquit = \"q\"\n", "parse "},
            {"# \xFF\n", "parse "},
            {"[download]\nmax_concurrent = 3\nmax_concurrent_per_folder = 3\nparallel_folder_count = 2\n",
             "invalid configuration in "},
    };
    for (const auto& [content, cause] : cases) {
        INFO(content);
        const testing::TempDir temp;
        const std::filesystem::path path = temp.file(u8"config.toml");
        REQUIRE(writeAtomic(path, content));
        ConfigFile file(path, std::string(kDownloads));
        const Config config = file.load();
        checkRefusal(file, config, std::string(cause) + pathText(path));
        CHECK_FALSE(file.saveError());
        CHECK(testing::readFile(path) == content);
        CHECK(entryCount(temp.path()) == 1);

        // A load that succeeds ends the refusal.
        REQUIRE(writeAtomic(path, "[download]\nretry_count = 2\n"));
        CHECK(file.load().download.retry_count == 2);
        CHECK_FALSE(file.error());
        CHECK(file.save(changedConfig()));
        CHECK(testing::readFile(path) == encoded(changedConfig()));
    }
}

TEST_CASE("A file that has not been loaded is not overwritten") {
    const testing::TempDir temp;
    const std::filesystem::path path = temp.file(u8"config.toml");
    REQUIRE(writeAtomic(path, "[general]\n"));
    ConfigFile file(path, std::string(kDownloads));
    CHECK_FALSE(file.save(changedConfig()));
    CHECK(testing::readFile(path) == "[general]\n");
}

TEST_CASE("A file that cannot be read stays unchanged and blocks saving") {
    const testing::TempDir temp;
    const std::filesystem::path path = temp.file(u8"config.toml");
    constexpr std::string_view kContent = "[download]\nretry_count = 9\n";
    REQUIRE(writeAtomic(path, kContent));

    FILE* holder = _wfsopen(path.c_str(), L"rb", _SH_DENYRW);
    REQUIRE(holder != nullptr);
    ConfigFile file(path, std::string(kDownloads));
    const Config config = file.load();
    fclose(holder);

    checkRefusal(file, config, "read " + pathText(path) + ": ");
    CHECK(testing::readFile(path) == kContent);
}

TEST_CASE("A directory in the place of the file blocks saving") {
    const testing::TempDir temp;
    const std::filesystem::path path = temp.file(u8"config.toml");
    std::filesystem::create_directory(path);
    ConfigFile file(path, std::string(kDownloads));
    const Config config = file.load();
    checkRefusal(file, config, "read " + pathText(path) + ": ");
    CHECK(std::filesystem::is_directory(path));
}

// A symbolic link to a file that does not exist can be neither opened nor created. Making one needs the developer mode
// of Windows or the rights of an administrator.
TEST_CASE("A file that exists but cannot be found is not replaced") {
    const testing::TempDir temp;
    const std::filesystem::path path = temp.file(u8"config.toml");
    std::error_code code;
    std::filesystem::create_symlink(temp.file(u8"missing"), path, code);
    if (code) SKIP("symbolic links cannot be created here");

    ConfigFile file(path, std::string(kDownloads));
    const Config config = file.load();
    checkRefusal(file, config, "read " + pathText(path) + ": the file exists but cannot be opened");
    CHECK(std::filesystem::is_symlink(path));
    CHECK(entryCount(temp.path()) == 1);
}

TEST_CASE("A file that appears between reading and creating is loaded, not replaced") {
    constexpr std::string_view kContent = "[download]\nretry_count = 7\n[folders.other]\nname = \"default\"\n";
    const testing::TempDir temp;
    const std::filesystem::path path = temp.file(u8"config.toml");
    ConfigFile file(path, std::string(kDownloads));

    const Config config = file.load([&] { REQUIRE(writeAtomic(path, kContent)); });

    CHECK_FALSE(file.error());
    CHECK_FALSE(file.saveError());
    CHECK(config.download.retry_count == 7);
    CHECK(testing::readFile(path) == kContent);
}

TEST_CASE("replace writes after a failed load, and save works after it") {
    const testing::TempDir temp;
    const std::filesystem::path path = temp.file(u8"config.toml");
    REQUIRE(writeAtomic(path, "not toml [[["));
    ConfigFile file(path, std::string(kDownloads));
    file.load();
    REQUIRE(file.error());

    Config invalid = changedConfig();
    invalid.folders["a"] = {.max_concurrent = 100};
    const auto refused = file.replace(invalid);
    REQUIRE_FALSE(refused);
    CHECK(refused.error().message ==
          "cannot save invalid config: folder \"a\": folder max concurrent downloads exceed the application limit "
          "(100 > 3)");
    CHECK(file.error());
    CHECK_FALSE(file.save(changedConfig()));
    CHECK(testing::readFile(path) == "not toml [[[");

    REQUIRE(file.replace(changedConfig()));
    CHECK_FALSE(file.error());
    CHECK(testing::readFile(path) == encoded(changedConfig()));
    Config next = changedConfig();
    next.download.retry_count = 5;
    REQUIRE(file.save(next));
    CHECK(testing::readFile(path) == encoded(next));
}

TEST_CASE("A replace that cannot write keeps the refusal") {
    const testing::TempDir temp;
    const std::filesystem::path path = temp.file(u8"config.toml");
    std::filesystem::create_directory(path);
    ConfigFile file(path, std::string(kDownloads));
    file.load();
    CHECK_FALSE(file.replace(changedConfig()));
    CHECK(file.error());
    CHECK_FALSE(file.save(changedConfig()));
}

TEST_CASE("A broken file at a reload stays unchanged and blocks saving") {
    const testing::TempDir temp;
    const std::filesystem::path path = temp.file(u8"config.toml");
    ConfigFile file(path, std::string(kDownloads));
    file.load();
    REQUIRE(writeAtomic(path, "not toml [[["));

    const auto reloaded = file.reload();

    REQUIRE_FALSE(reloaded);
    CHECK(reloaded.error().message.starts_with("parse " + pathText(path)));
    const auto saved = file.save(changedConfig());
    REQUIRE_FALSE(saved);
    CHECK(saved.error().message ==
          "config.toml failed to load; fix it and reload before saving: " + reloaded.error().message);
    CHECK(testing::readFile(path) == "not toml [[[");
}

TEST_CASE("A reload of a repaired file gives its settings and allows saving again") {
    const testing::TempDir temp;
    const std::filesystem::path path = temp.file(u8"config.toml");
    REQUIRE(writeAtomic(path, "not toml [[["));
    ConfigFile file(path, std::string(kDownloads));
    file.load();
    REQUIRE(writeAtomic(path, "[download]\nretry_count = 2\n[folders.a]\nname = \"default\"\n"));

    const auto reloaded = file.reload();

    REQUIRE(reloaded);
    CHECK(reloaded->download.retry_count == 2);
    CHECK_FALSE(file.error());
    CHECK(file.save(*reloaded));
}

TEST_CASE("A missing file at a reload is an error, is not made and does not block saving") {
    const testing::TempDir temp;
    const std::filesystem::path path = temp.file(u8"config.toml");
    REQUIRE(writeAtomic(path, "not toml [[["));
    ConfigFile file(path, std::string(kDownloads));
    file.load();
    std::filesystem::remove(path);

    CHECK_FALSE(file.reload());

    CHECK_FALSE(std::filesystem::exists(path));
    REQUIRE(file.save(changedConfig()));
    CHECK(testing::readFile(path) == encoded(changedConfig()));
}

TEST_CASE("A file that cannot be read at a reload blocks saving") {
    const testing::TempDir temp;
    const std::filesystem::path path = temp.file(u8"config.toml");
    ConfigFile file(path, std::string(kDownloads));
    file.load();
    std::filesystem::remove(path);
    std::filesystem::create_directory(path);

    CHECK_FALSE(file.reload());

    CHECK(file.error());
}

TEST_CASE("A reload adds a default folder to a file without one and saves it") {
    const testing::TempDir temp;
    const std::filesystem::path path = temp.file(u8"config.toml");
    ConfigFile file(path, std::string(kDownloads));
    file.load();
    REQUIRE(writeAtomic(path, "[folders.a]\nname = \"videos\"\n"));

    const auto reloaded = file.reload();

    REQUIRE(reloaded);
    CHECK(reloaded->folders.size() == 2);
    CHECK(testing::readFile(path) == encoded(*reloaded));
}

TEST_CASE("An invalid configuration is not written") {
    const testing::TempDir temp;
    const std::filesystem::path path = temp.file(u8"config.toml");
    ConfigFile file(path, std::string(kDownloads));
    const Config config = file.load();
    const std::string written = testing::readFile(path);

    Config scripts = config;
    scripts.scripts.enabled = false;
    scripts.folders["f"] = {.name = "f", .scripts_enabled = true};
    Config product = config;
    product.download.max_concurrent = 10;
    product.download.max_concurrent_per_folder = 6;
    product.download.parallel_folder_count = 2;
    Config folder = config;
    folder.folders["f"] = {.name = "f", .max_concurrent = 4};
    Config factor = config;
    factor.scripts.heap_limit_factor = std::numeric_limits<double>::quiet_NaN();
    Config number = config;
    number.download.retry_delay_secs = UINT64_MAX;
    Config text = config;
    text.general.theme = "\xFF";

    const struct {
        const Config& config;
        std::string_view message;
    } cases[] = {
            {scripts, "cannot enable scripts"},
            {product, "constraint violated"},
            {folder, "exceed the application limit"},
            {factor, "heap_limit_factor"},
            {number, "retry_delay_secs"},
            {text, "not UTF-8"},
    };
    for (const auto& [invalid, message] : cases) {
        for (const auto& result : {file.save(invalid), file.replace(invalid)}) {
            REQUIRE_FALSE(result);
            CHECK(result.error().message.contains(message));
        }
    }
    CHECK(testing::readFile(path) == written);
    CHECK(entryCount(temp.path()) == 1);
}

}  // namespace
}  // namespace dwso
