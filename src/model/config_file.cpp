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
#include <filesystem>
#include <format>
#include <initializer_list>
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
#include "base/file.h"
#include "base/utf.h"
#include "base/uuid.h"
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

// A font size from any kind of number or from a text. A value that does not fit does not fail the load: a negative
// number gives 0, one that is too large the largest, and a text that is no number the default.
uint32_t sizeFrom(int64_t value) { return static_cast<uint32_t>(std::clamp<int64_t>(value, 0, UINT32_MAX)); }

uint32_t sizeFrom(double value) {
    if (!(value > 0)) return 0;  // also NaN
    return value >= static_cast<double>(UINT32_MAX) ? UINT32_MAX : static_cast<uint32_t>(value);
}

uint32_t sizeFrom(std::string_view text, uint32_t fallback) {
    text = trimWhiteSpace(text);
    if (text.starts_with('+')) text.remove_prefix(1);
    uint32_t value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    return error == std::errc() && end == text.data() + text.size() ? value : fallback;
}

constexpr std::array<std::pair<std::string_view, ReferrerPolicy>, 5> kPolicies{{
        {"none", ReferrerPolicy::None},
        {"same_as_url", ReferrerPolicy::SameAsUrl},
        {"url_path", ReferrerPolicy::UrlPath},
        {"url_origin", ReferrerPolicy::UrlOrigin},
        {"custom", ReferrerPolicy::Custom},
}};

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
        look(table, "drawing", gui.drawing);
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

// A basic string where it needs no escape, else a literal string where that can hold the text, else a basic string
// with escapes.
std::string quotedToml(std::string_view text) {
    const auto is_control = [](char c) {
        const auto byte = static_cast<unsigned char>(c);
        return (byte < 0x20 && c != '\t') || byte == 0x7F;
    };
    const bool control = std::ranges::any_of(text, is_control);
    if (!control && text.find_first_of("\"\\") != std::string_view::npos && !text.contains('\'')) {
        return std::format("'{}'", text);
    }

    std::string result = "\"";
    for (const char c : text) {
        switch (c) {
            case '\b': result += "\\b"; break;
            case '\t': result += "\\t"; break;
            case '\n': result += "\\n"; break;
            case '\f': result += "\\f"; break;
            case '\r': result += "\\r"; break;
            case '"': result += "\\\""; break;
            case '\\': result += "\\\\"; break;
            default:
                if (is_control(c)) {
                    std::format_to(std::back_inserter(result), "\\u{:04X}", static_cast<unsigned char>(c));
                } else {
                    result += c;
                }
        }
    }
    result += '"';
    return result;
}

std::string tomlKey(std::string_view key) {
    const auto is_bare = [](char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
    };
    if (!key.empty() && std::ranges::all_of(key, is_bare)) return std::string(key);
    return quotedToml(key);
}

// Builds the text of a document: in each table the plain values come first, then the tables.
class Writer {
public:
    void header(std::initializer_list<std::string_view> names) {
        if (!text_.empty()) text_ += '\n';
        char separator = '[';
        for (const std::string_view name : names) {
            text_ += separator;
            text_ += tomlKey(name);
            separator = '.';
        }
        text_ += "]\n";
    }

    void value(std::string_view key, std::string_view text) { line(key, quotedToml(text)); }
    // Without this a string literal would be taken for a bool.
    void value(std::string_view key, const char* text) { value(key, std::string_view(text)); }
    void value(std::string_view key, bool boolean) { line(key, boolean ? "true" : "false"); }
    void value(std::string_view key, uint64_t number) {
        // toml++ and TOML itself have 64 bits with a sign, so a larger number could not be read again.
        if (number > static_cast<uint64_t>(INT64_MAX) && !error_) {
            error_ = Error{std::format("encode config: {} = {} is too large", key, number)};
        }
        line(key, std::to_string(number));
    }
    // With `.0` for a whole number, so that it stays a float.
    void value(std::string_view key, double number) {
        if (!std::isfinite(number) && !error_) {
            error_ = Error{std::format("encode config: {} is not a finite number", key)};
        }
        std::string text = floatText(number);
        if (!text.contains('.')) text += ".0";
        line(key, text);
    }
    void value(std::string_view key, const std::vector<std::string>& texts) {
        std::string array = "[";
        for (const std::string& text : texts) {
            if (array.size() > 1) array += ", ";
            array += quotedToml(text);
        }
        line(key, array + "]");
    }
    template <class T>
    void value(std::string_view key, const std::optional<T>& optional) {
        if (optional) value(key, *optional);
    }
    void value(std::string_view key, uint32_t number) { value(key, uint64_t{number}); }

    template <class T>
    void entries(const std::map<std::string, T>& values) {
        for (const auto& [key, entry] : values) value(key, entry);
    }

    std::expected<std::string, Error> finish() && {
        if (error_) return std::unexpected(*error_);
        // toml++ would refuse the file.
        if (!isUtf8(text_)) return std::unexpected(Error{"encode config: a text is not UTF-8"});
        return std::move(text_);
    }

private:
    void line(std::string_view key, std::string_view value) {
        text_ += tomlKey(key);
        text_ += " = ";
        text_ += value;
        text_ += '\n';
    }

    std::string text_;
    std::optional<Error> error_;
};

void writeReferrer(Writer& writer, const Referrer& referrer) {
    writer.value("policy", referrerPolicyName(referrer.policy));
    if (!referrer.custom.empty()) writer.value("custom", referrer.custom);
}

void addDefaultFolder(Config& config) {
    const auto is_default = [](const auto& entry) { return entry.second.name == kDefaultFolderName; };
    if (std::ranges::any_of(config.folders, is_default)) return;
    config.folders.emplace(Uuid::random().text(), Folder{.name = std::string(kDefaultFolderName),
                                                         .save_path = config.download.default_directory});
}

std::string joined(const std::vector<std::string>& lines) {
    std::string text;
    for (const std::string& line : lines) {
        if (!text.empty()) text += '\n';
        text += line;
    }
    return text;
}

// The text to save.
std::expected<std::string, Error> validText(const Config& config) {
    const std::vector<std::string> problems = validateConfig(config);
    if (!problems.empty()) {
        return std::unexpected(Error{std::format("cannot save invalid config: {}", joined(problems))});
    }
    return encodeConfig(config);
}

}  // namespace

std::string_view referrerPolicyName(ReferrerPolicy policy) {
    for (const auto& [name, value] : kPolicies) {
        if (value == policy) return name;
    }
    return kPolicies.front().first;
}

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

std::expected<std::string, Error> encodeConfig(const Config& config) {
    Writer writer;

    writer.header({"general"});
    writer.value("language", config.general.language);
    writer.value("theme", config.general.theme);
    writer.value("skip_download_preview", config.general.skip_download_preview);

    const Download& download = config.download;
    writer.header({"download"});
    writer.value("default_directory", download.default_directory);
    writer.value("max_concurrent", download.max_concurrent);
    writer.value("max_concurrent_per_folder", download.max_concurrent_per_folder);
    writer.value("parallel_folder_count", download.parallel_folder_count);
    writer.value("retry_count", download.retry_count);
    writer.value("retry_delay_secs", download.retry_delay_secs);
    writer.value("user_agent", download.user_agent);
    writer.value("claim_wait_ms", download.claim_wait_ms);
    writer.header({"download", "referrer"});
    writeReferrer(writer, download.referrer);

    writer.header({"network"});
    writer.value("connect_timeout_secs", config.network.connect_timeout_secs);
    writer.value("request_timeout_secs", config.network.request_timeout_secs);

    const Scripts& scripts = config.scripts;
    writer.header({"scripts"});
    writer.value("enabled", scripts.enabled);
    writer.value("directory", scripts.directory);
    writer.value("timeout_secs", scripts.timeout_secs);
    writer.value("heap_limit_factor", scripts.heap_limit_factor);
    writer.header({"scripts", "files"});
    writer.entries(scripts.files);

    const Gui& gui = config.gui;
    writer.header({"gui"});
    writer.value("theme", gui.theme);
    writer.value("density", gui.density);
    // Left out at its default, so that a file without this setting stays as it was.
    if (gui.drawing != Gui{}.drawing) writer.value("drawing", gui.drawing);
    writer.value("on_close", gui.on_close);
    writer.value("font_family", gui.font_family);
    writer.value("font_size", gui.font_size);
    writer.value("log_font_family", gui.log_font_family);
    writer.value("log_font_size", gui.log_font_size);

    writer.header({"keybindings"});
    writer.entries(config.keybindings);

    // With a folder, the headers of the folders imply `[folders]`.
    if (config.folders.empty()) writer.header({"folders"});
    for (const auto& [id, folder] : config.folders) {
        writer.header({"folders", id});
        writer.value("name", folder.name);
        writer.value("save_path", folder.save_path);
        writer.value("auto_date_directory", folder.auto_date_directory);
        writer.value("auto_start_downloads", folder.auto_start_downloads);
        writer.value("prevent_duplicate_url", folder.prevent_duplicate_url);
        writer.value("scripts_enabled", folder.scripts_enabled);
        writer.value("max_concurrent", folder.max_concurrent);
        writer.value("user_agent", folder.user_agent);
        if (folder.script_files) {
            writer.header({"folders", id, "script_files"});
            writer.entries(*folder.script_files);
        }
        if (folder.referrer) {
            writer.header({"folders", id, "referrer"});
            writeReferrer(writer, *folder.referrer);
        }
        if (!folder.default_headers.empty()) {
            writer.header({"folders", id, "default_headers"});
            writer.entries(folder.default_headers);
        }
    }
    return std::move(writer).finish();
}

Config ConfigFile::load(const std::function<void()>& before_create) {
    error_.reset();
    save_error_.reset();
    // More than one attempt is made only when the file appears after it was found to be missing.
    constexpr int kAttempts = 3;
    for (int attempt = 0; attempt < kAttempts; ++attempt) {
        const auto content = readFile(path_);
        if (content) {
            auto config = decodeConfig(*content, pathText(path_), default_directory_);
            if (!config) return unusable(config.error().message);
            const size_t folders = config->folders.size();
            addDefaultFolder(*config);
            if (config->folders.size() != folders) {
                const auto saved = save(*config);
                if (!saved) save_error_ = saved.error().message;
            }
            return std::move(*config);
        }
        if (!content.error().not_found) return unusable(content.error().message);

        Config config = defaultConfig(default_directory_);
        addDefaultFolder(config);
        const auto text = validText(config);
        if (before_create) before_create();
        const auto created = text ? createAtomic(path_, *text) : std::unexpected(text.error());
        if (!created) save_error_ = created.error().message;
        // Not created: another program has made the file meanwhile, which is read in the next attempt.
        if (!created || *created) return config;
    }
    return unusable(std::format("read {}: the file exists but cannot be opened", pathText(path_)));
}

std::expected<Config, Error> ConfigFile::reload() {
    save_error_.reset();
    const auto content = readFile(path_);
    if (!content) {
        if (content.error().not_found) {
            error_.reset();
        } else {
            error_ = content.error().message;
        }
        return std::unexpected(Error{content.error().message});
    }
    auto config = decodeConfig(*content, pathText(path_), default_directory_);
    if (!config) {
        error_ = config.error().message;
        return config;
    }
    error_.reset();
    const size_t folders = config->folders.size();
    addDefaultFolder(*config);
    if (config->folders.size() != folders) {
        const auto saved = save(*config);
        if (!saved) save_error_ = saved.error().message;
    }
    return config;
}

std::expected<void, Error> ConfigFile::save(const Config& config) {
    if (error_) {
        return std::unexpected(
                Error{std::format("config.toml failed to load; fix it and reload before saving: {}", *error_)});
    }
    const auto text = validText(config);
    if (!text) return std::unexpected(text.error());
    return writeAtomic(path_, *text);
}

std::expected<void, Error> ConfigFile::replace(const Config& config) {
    const auto text = validText(config);
    if (!text) return std::unexpected(text.error());
    const auto written = writeAtomic(path_, *text);
    if (written) error_.reset();
    return written;
}

Config ConfigFile::unusable(std::string cause) {
    error_ = std::move(cause);
    Config config = defaultConfig(default_directory_);
    addDefaultFolder(config);
    return config;
}

}  // namespace dwso
