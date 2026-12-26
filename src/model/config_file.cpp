#include "model/config_file.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <expected>
#include <format>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Only UTF-8 is given to toml++, so it needs nothing from the Windows headers. An error is a value here.
#define TOML_ENABLE_WINDOWS_COMPAT 0
#define TOML_EXCEPTIONS 0
#include <toml++/toml.hpp>

#include "base/error.h"
#include "base/utf.h"
#include "model/config.h"

namespace dwso {
namespace {

// The shortest digits that read back, padded with zeros and never with an exponent.
std::string floatText(double value) {
    if (std::isnan(value)) return "NaN";
    if (std::isinf(value)) return value < 0 ? "-inf" : "inf";
    std::array<char, 32> buffer{};
    const auto end =
            std::to_chars(buffer.data(), buffer.data() + buffer.size(), value, std::chars_format::scientific).ptr;
    std::string_view scientific(buffer.data(), end);  // as -d.ddde+XX

    std::string sign;
    if (scientific.starts_with('-')) {
        sign = "-";
        scientific.remove_prefix(1);
    }
    const size_t e = scientific.find('e');
    std::string digits(scientific.substr(0, e));
    std::erase(digits, '.');
    const int exponent = std::atoi(std::string(scientific.substr(e + 1)).c_str());

    if (exponent < 0) return sign + "0." + std::string(static_cast<size_t>(-exponent - 1), '0') + digits;
    const auto whole = static_cast<size_t>(exponent) + 1;
    if (digits.size() <= whole) return sign + digits + std::string(whole - digits.size(), '0');
    digits.insert(whole, ".");
    return sign + digits;
}

// The characters with the Unicode property White_Space.
bool isWhiteSpace(char32_t c) {
    return (c >= 0x09 && c <= 0x0D) || c == 0x20 || c == 0x85 || c == 0xA0 || c == 0x1680 ||
           (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000;
}

std::string_view trim(std::string_view text) {
    size_t start = text.size();
    size_t end = 0;
    for (size_t pos = 0; pos < text.size();) {
        const size_t before = pos;
        if (isWhiteSpace(decodeUtf8(text, pos))) continue;
        start = std::min(start, before);
        end = pos;
    }
    return start < end ? text.substr(start, end - start) : std::string_view();
}

// A font size from any kind of number or from a text. A value that does not fit does not fail the load: a negative
// number gives 0, one that is too large the largest, and a text that is no number the default.
uint32_t sizeFrom(int64_t value) { return static_cast<uint32_t>(std::clamp<int64_t>(value, 0, UINT32_MAX)); }

uint32_t sizeFrom(double value) {
    if (!(value > 0)) return 0;  // also NaN
    return value >= static_cast<double>(UINT32_MAX) ? UINT32_MAX : static_cast<uint32_t>(value);
}

uint32_t sizeFrom(std::string_view text, uint32_t fallback) {
    text = trim(text);
    if (text.starts_with('+')) text.remove_prefix(1);
    uint32_t value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    return error == std::errc() && end == text.data() + text.size() ? value : fallback;
}

// Takes the values out of a parsed document. The first value that does not fit is kept as the error, and the members
// keep their values for what is absent. Every value is checked for its kind: the conversions of toml++ would take a
// wrong kind for an absent key or change the value.
class Reader {
public:
    explicit Reader(std::string_view source) : source_(source) {}

    const std::optional<Error>& error() const { return error_; }

    void read(const toml::table& root, Config& config) {
        if (const toml::table* table = child(root, "general")) general(*table, config.general);
        if (const toml::table* table = child(root, "download")) download(*table, config.download);
        if (const toml::table* table = child(root, "network")) {
            get(*table, "connect_timeout_secs", config.network.connect_timeout_secs);
            get(*table, "request_timeout_secs", config.network.request_timeout_secs);
        }
        if (const toml::table* table = child(root, "scripts")) scripts(*table, config.scripts);
        if (const toml::table* table = child(root, "gui")) gui(*table, config.gui);
        if (const toml::table* table = child(root, "keybindings")) entries(*table, config.keybindings);
        if (const toml::table* table = child(root, "folders")) {
            for (const auto& [key, node] : *table) {
                if (const toml::table* entry = asTable(node)) folder(*entry, config.folders[std::string(key.str())]);
            }
        }
    }

private:
    void fail(const toml::node& node, std::string_view message) {
        if (error_) return;
        const toml::source_position at = node.source().begin;
        error_ = Error{std::format("parse {}:{}:{}: {}", source_, at.line, at.column, message)};
    }

    const toml::table* asTable(const toml::node& node) {
        const toml::table* table = node.as_table();
        if (table == nullptr) fail(node, "expected a table");
        return table;
    }

    const toml::table* child(const toml::table& table, std::string_view key) {
        const toml::node* node = table.get(key);
        return node == nullptr ? nullptr : asTable(*node);
    }

    void assign(const toml::node& node, std::string& value) {
        if (const auto* text = node.as_string()) {
            value = text->get();
        } else {
            fail(node, "expected a string");
        }
    }

    void assign(const toml::node& node, bool& value) {
        if (const auto* boolean = node.as_boolean()) {
            value = boolean->get();
        } else {
            fail(node, "expected a boolean");
        }
    }

    // The unsigned integers of the settings. toml++ refuses what does not fit in 64 bits with a sign.
    template <class T>
        requires std::same_as<T, uint32_t> || std::same_as<T, uint64_t>
    void assign(const toml::node& node, T& value) {
        const auto* integer = node.as_integer();
        if (integer == nullptr) {
            fail(node, "expected an integer");
        } else if (integer->get() < 0 || static_cast<uint64_t>(integer->get()) > std::numeric_limits<T>::max()) {
            fail(node, std::format("{} is out of range", integer->get()));
        } else {
            value = static_cast<T>(integer->get());
        }
    }

    void assign(const toml::node& node, double& value) {
        if (const auto* number = node.as_floating_point()) {
            value = number->get();
        } else if (const auto* integer = node.as_integer()) {
            value = static_cast<double>(integer->get());
        } else {
            fail(node, "expected a number");
        }
    }

    void assign(const toml::node& node, std::vector<std::string>& values) {
        const toml::array* array = node.as_array();
        if (array == nullptr) return fail(node, "expected an array");
        for (const toml::node& element : *array) assign(element, values.emplace_back());
    }

    void assign(const toml::node& node, ReferrerPolicy& value) {
        static constexpr std::array<std::pair<std::string_view, ReferrerPolicy>, 5> kPolicies{{
                {"none", ReferrerPolicy::None},
                {"same_as_url", ReferrerPolicy::SameAsUrl},
                {"url_path", ReferrerPolicy::UrlPath},
                {"url_origin", ReferrerPolicy::UrlOrigin},
                {"custom", ReferrerPolicy::Custom},
        }};
        std::string text;
        assign(node, text);
        if (error_) return;
        const auto found = std::ranges::find(kPolicies, text, &std::pair<std::string_view, ReferrerPolicy>::first);
        if (found == kPolicies.end()) {
            fail(node, "unknown referrer policy; expected none, same_as_url, url_path, url_origin or custom");
        } else {
            value = found->second;
        }
    }

    // Leaves `value` as it is when the key is absent.
    template <class T>
    void get(const toml::table& table, std::string_view key, T& value) {
        if (const toml::node* node = table.get(key)) assign(*node, value);
    }

    template <class T>
    void get(const toml::table& table, std::string_view key, std::optional<T>& value) {
        if (const toml::node* node = table.get(key)) assign(*node, value.emplace());
    }

    // A table whose keys are names that the user chooses.
    template <class T>
    void entries(const toml::table& table, std::map<std::string, T>& values) {
        for (const auto& [key, node] : table) assign(node, values[std::string(key.str())]);
    }

    void general(const toml::table& table, General& general) {
        get(table, "language", general.language);
        get(table, "theme", general.theme);
        get(table, "skip_download_preview", general.skip_download_preview);
    }

    void download(const toml::table& table, Download& download) {
        get(table, "default_directory", download.default_directory);
        get(table, "max_concurrent", download.max_concurrent);
        get(table, "max_concurrent_per_folder", download.max_concurrent_per_folder);
        get(table, "parallel_folder_count", download.parallel_folder_count);
        get(table, "retry_count", download.retry_count);
        get(table, "retry_delay_secs", download.retry_delay_secs);
        get(table, "user_agent", download.user_agent);
        if (const toml::table* entry = child(table, "referrer")) referrer(*entry, download.referrer);
        get(table, "claim_wait_ms", download.claim_wait_ms);
    }

    void referrer(const toml::table& table, Referrer& referrer) {
        get(table, "policy", referrer.policy);
        get(table, "custom", referrer.custom);
    }

    void scripts(const toml::table& table, Scripts& scripts) {
        get(table, "enabled", scripts.enabled);
        get(table, "directory", scripts.directory);
        get(table, "timeout_secs", scripts.timeout_secs);
        get(table, "heap_limit_factor", scripts.heap_limit_factor);
        if (const toml::table* files = child(table, "files")) entries(*files, scripts.files);
    }

    // A text setting of `gui` also takes a number or a boolean, so that a typo does not stop the start.
    void look(const toml::table& table, std::string_view key, std::string& value) {
        const toml::node* node = table.get(key);
        if (node == nullptr) return;
        if (const auto* text = node->as_string()) {
            value = text->get();
        } else if (const auto* integer = node->as_integer()) {
            value = std::to_string(integer->get());
        } else if (const auto* number = node->as_floating_point()) {
            value = floatText(number->get());
        } else if (const auto* boolean = node->as_boolean()) {
            value = boolean->get() ? "true" : "false";
        } else {
            fail(*node, "expected a text, a number or a boolean");
        }
    }

    // A size keeps its default for a boolean and for a text that is no number.
    void look(const toml::table& table, std::string_view key, uint32_t& size) {
        const toml::node* node = table.get(key);
        if (node == nullptr) return;
        if (const auto* integer = node->as_integer()) {
            size = sizeFrom(integer->get());
        } else if (const auto* number = node->as_floating_point()) {
            size = sizeFrom(number->get());
        } else if (const auto* text = node->as_string()) {
            size = sizeFrom(text->get(), size);
        } else if (!node->is_boolean()) {
            fail(*node, "expected a whole number");
        }
    }

    void gui(const toml::table& table, Gui& gui) {
        look(table, "theme", gui.theme);
        look(table, "density", gui.density);
        look(table, "on_close", gui.on_close);
        look(table, "font_family", gui.font_family);
        look(table, "font_size", gui.font_size);
        look(table, "log_font_family", gui.log_font_family);
        look(table, "log_font_size", gui.log_font_size);
    }

    void folder(const toml::table& table, Folder& folder) {
        get(table, "name", folder.name);
        get(table, "save_path", folder.save_path);
        get(table, "auto_date_directory", folder.auto_date_directory);
        get(table, "auto_start_downloads", folder.auto_start_downloads);
        get(table, "prevent_duplicate_url", folder.prevent_duplicate_url);
        get(table, "scripts_enabled", folder.scripts_enabled);
        if (const toml::table* files = child(table, "script_files")) entries(*files, folder.script_files.emplace());
        get(table, "max_concurrent", folder.max_concurrent);
        get(table, "user_agent", folder.user_agent);
        if (const toml::table* entry = child(table, "referrer")) referrer(*entry, folder.referrer.emplace());
        if (const toml::table* headers = child(table, "default_headers")) entries(*headers, folder.default_headers);
    }

    std::string_view source_;
    std::optional<Error> error_;
};

std::string joined(const std::vector<std::string>& lines) {
    std::string text;
    for (const std::string& line : lines) {
        if (!text.empty()) text += '\n';
        text += line;
    }
    return text;
}

}  // namespace

std::expected<Config, Error> decodeConfig(std::string_view text, std::string_view source,
                                          std::string_view default_directory) {
    if (!isUtf8(text)) return std::unexpected(Error{std::format("parse {}: the text is not UTF-8", source)});
    const toml::parse_result document = toml::parse(text);
    if (!document) {
        const toml::parse_error& error = document.error();
        return std::unexpected(Error{std::format("parse {}:{}:{}: {}", source, error.source().begin.line,
                                                 error.source().begin.column, error.description())});
    }

    Config config = defaultConfig(std::string(default_directory));
    Reader reader(source);
    reader.read(document.table(), config);
    if (reader.error()) return std::unexpected(*reader.error());

    for (auto& [id, folder] : config.folders) {
        if (folder.name.empty()) folder.name = id;
        if (folder.save_path.empty()) folder.save_path = config.download.default_directory;
    }
    const std::vector<std::string> problems = validateConfig(config);
    if (!problems.empty()) {
        return std::unexpected(Error{std::format("invalid configuration in {}: {}", source, joined(problems))});
    }
    return config;
}

}  // namespace dwso
