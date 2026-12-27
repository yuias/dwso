// generate_look <tokens.css> <gallery.html> <output directory>: writes look_tokens.h and look_icons.h. Run by the
// build. Nothing is written when an input cannot be turned into its header.

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <print>
#include <string>
#include <string_view>

#include "css.h"
#include "svg.h"

namespace {

std::optional<std::string> readInput(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) return std::nullopt;
    std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    if (file.bad()) return std::nullopt;
    return text;
}

bool writeHeader(const std::filesystem::path& path, std::string_view text) {
    std::ofstream file(path, std::ios::binary);
    file << text;
    file.close();
    if (!file) std::println(stderr, "generate_look: cannot write {}", path.string());
    return static_cast<bool>(file);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 4) {
        std::println(stderr, "usage: generate_look <tokens.css> <gallery.html> <output directory>");
        return 2;
    }
    const auto css = readInput(argv[1]);
    const auto page = readInput(argv[2]);
    if (!css || !page) {
        std::println(stderr, "generate_look: cannot read {}", css ? argv[2] : argv[1]);
        return 1;
    }
    const auto tokens = dwso::look::parseTokens(*css, argv[1]);
    if (!tokens) {
        std::println(stderr, "{}", tokens.error().text());
        return 1;
    }
    const auto icons = dwso::look::parseSprite(*page, argv[2]);
    if (!icons) {
        std::println(stderr, "{}", icons.error().text());
        return 1;
    }
    const std::filesystem::path directory = argv[3];
    std::filesystem::create_directories(directory);
    const bool written = writeHeader(directory / "look_tokens.h", dwso::look::tokensHeader(*tokens)) &&
                         writeHeader(directory / "look_icons.h", dwso::look::iconsHeader(*icons));
    return written ? 0 : 1;
}
