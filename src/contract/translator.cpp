#include "contract/translator.h"

#include <cstddef>
#include <expected>
#include <format>
#include <initializer_list>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>

// As in model/config_file.cpp, so that there is one build of the library in a program.
#define TOML_ENABLE_WINDOWS_COMPAT 0
#define TOML_EXCEPTIONS 0
#include <toml++/toml.hpp>

#include "base/utf.h"

namespace dwso {
namespace {

// clang calls #embed an extension of C++, also where C++26 has it.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wc23-extensions"
constexpr unsigned char kEnglish[] = {
#embed "../../locales/en.toml"
};
constexpr unsigned char kJapanese[] = {
#embed "../../locales/ja.toml"
};
// What the two files do not have: a table `[en]` and a table `[ja]`.
constexpr unsigned char kWindow[] = {
#embed "../../locales/window.toml"
};
#pragma clang diagnostic pop

template <size_t N>
std::string_view textOf(const unsigned char (&bytes)[N]) {
    return {reinterpret_cast<const char*>(bytes), N};
}

std::expected<toml::table, std::string> parsed(std::string_view text) {
    toml::parse_result document = toml::parse(text);
    if (!document) {
        const toml::parse_error& error = document.error();
        return std::unexpected(std::format("line {}: {}", error.source().begin.line, error.description()));
    }
    return std::move(document).table();
}

// Adds the messages of the table, or none when one of its values is no text.
template <class Messages>
std::expected<void, std::string> addTable(const toml::table& table, Messages& into) {
    for (const auto& [id, value] : table) {
        if (!value.is_string()) return std::unexpected(std::format("`{}` is not a text", id.str()));
    }
    for (const auto& [id, value] : table) into.insert_or_assign(std::string(id.str()), value.as_string()->get());
    return {};
}

std::string filled(std::string_view message, std::initializer_list<Translator::Argument> arguments) {
    std::string out;
    size_t copied = 0;
    for (size_t open = message.find("{{."); open != std::string_view::npos; open = message.find("{{.", copied)) {
        const size_t close = message.find("}}", open + 3);
        if (close == std::string_view::npos) break;
        out += message.substr(copied, open - copied);
        const std::string_view name = message.substr(open + 3, close - open - 3);
        std::string_view value = message.substr(open, close + 2 - open);
        for (const auto& [each, with] : arguments) {
            if (each == name) value = with;
        }
        out += value;
        copied = close + 2;
    }
    out += message.substr(copied);
    return out;
}

}  // namespace

Translator::Translator(std::string_view language, const LocaleOverrides& overrides) {
    std::string wanted(trimWhiteSpace(language));
    for (char& c : wanted) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    const bool japanese = wanted == "ja";
    if (!japanese && wanted != "en")
        problems_.push_back(std::format("unsupported language '{}', using English", wanted));

    // The embedded files are part of the program; value() ends it when one cannot be read.
    addTable(parsed(textOf(kEnglish)).value(), english_).value();
    if (japanese) addTable(parsed(textOf(kJapanese)).value(), primary_).value();
    const toml::table window = parsed(textOf(kWindow)).value();
    addTable(*window["en"].as_table(), english_).value();
    if (japanese) addTable(*window["ja"].as_table(), primary_).value();

    // After the embedded ones, so that each override wins.
    addOverride("en.toml", overrides.en, english_);
    if (japanese) addOverride("ja.toml", overrides.ja, primary_);
}

void Translator::addOverride(std::string_view file, std::string_view text, Messages& into) {
    const auto table = parsed(text);
    const auto added = table ? addTable(*table, into) : std::unexpected(table.error());
    if (!added) problems_.push_back(std::format("ignoring locale override {}: {}", file, added.error()));
}

std::string Translator::text(std::string_view id, std::initializer_list<Argument> arguments) const {
    auto found = primary_.find(id);
    if (found == primary_.end()) {
        found = english_.find(id);
        if (found == english_.end()) return std::format("[missing: {}]", id);
    }
    return filled(found->second, arguments);
}

}  // namespace dwso
