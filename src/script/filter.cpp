#include "script/filter.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <re2/re2.h>

#include "base/error.h"
#include "base/utf.h"

namespace dwso {
namespace {

// What \w and \s of a filter match, as the content of a class of RE2. Letters that are neither a letter, a mark nor a
// number by their general category, such as the circled ones, are left out.
constexpr std::string_view kWord = R"(\p{L}\p{M}\p{Nd}\p{Nl}\x{200C}\x{200D}\p{Pc})";
constexpr std::string_view kSpace = R"(\p{Zs}\t-\r\x{85}\p{Zl}\p{Zp})";
// Without Unicode, the \s of RE2 lacks the vertical tab that a filter counts.
constexpr std::string_view kAsciiSpace = R"(\t-\r\x20)";
constexpr std::string_view kNotAsciiSpace = R"(\x00-\x08\x0E-\x1F\x21-\x{10FFFF})";

constexpr uint32_t kMaxRepetition = 1000;  // the limit of RE2; above 100,000,000 it reads the text as it is

bool isAsciiAlnum(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
bool isDigit(char c) { return c >= '0' && c <= '9'; }
bool isRepetitionOperator(char c) { return c == '*' || c == '+' || c == '?'; }

std::optional<uint32_t> hexValue(char c) {
    if (isDigit(c)) return static_cast<uint32_t>(c - '0');
    if (c >= 'a' && c <= 'f') return static_cast<uint32_t>(c - 'a' + 10);
    if (c >= 'A' && c <= 'F') return static_cast<uint32_t>(c - 'A' + 10);
    return std::nullopt;
}

// The flags of a group that change how this translation reads it.
struct Flags {
    bool unicode = true;
    bool fold = false;
};

// One item of a bracketed class.
struct Item {
    std::string text;
    bool is_class = false;  // a set of characters, which cannot be an end of a range
};

// Reads the pattern once from left to right and writes it for RE2.
class Translation {
public:
    explicit Translation(std::string_view pattern) : pattern_(pattern) {}

    std::expected<std::string, Error> run() {
        while (at_ < pattern_.size()) {
            const bool after_flags = std::exchange(after_flags_, false);
            const char c = pattern_[at_];
            if (after_flags && (isRepetitionOperator(c) || c == '{')) return refuse("a repetition of a group of flags");
            std::expected<void, Error> read;
            if (c == '\\') {
                read = escape();
            } else if (c == '[') {
                read = bracketed();
            } else if (c == '(') {
                read = group();
            } else if (c == ')') {
                if (groups_.size() > 1) groups_.pop_back();
                copy(1);
            } else if (isRepetitionOperator(c)) {
                operators();
            } else if (c == '{') {
                read = repetition();
            } else {
                copy(1);  // also the bytes of a character outside ASCII, one after the other
            }
            if (!read) return std::unexpected(read.error());
        }
        return std::move(out_);
    }

private:
    static std::unexpected<Error> refuse(std::string reason) { return std::unexpected(Error{std::move(reason)}); }

    // 0 at the end.
    char peek(size_t ahead = 0) const { return at_ + ahead < pattern_.size() ? pattern_[at_ + ahead] : '\0'; }
    bool next(std::string_view text) const { return pattern_.substr(at_).starts_with(text); }

    void copy(size_t bytes) {
        out_ += pattern_.substr(at_, bytes);
        at_ += bytes;
    }

    bool take(char c) {
        if (at_ >= pattern_.size() || pattern_[at_] != c) return false;
        ++at_;
        return true;
    }

    // White space is allowed around the numbers of a counted repetition.
    void skipSpace() {
        while (at_ < pattern_.size()) {
            size_t end = at_;
            decodeUtf8(pattern_, end);
            if (!trimWhiteSpace(pattern_.substr(at_, end - at_)).empty()) return;
            at_ = end;
        }
    }

    std::string_view digits() {
        const size_t start = at_;
        while (isDigit(peek())) ++at_;
        return pattern_.substr(start, at_ - start);
    }

    // A row of `*`, `+` and `?`, which RE2 refuses, becomes the one operator that matches the same. A `?` after one of
    // them makes it lazy, which changes no answer of whether there is a match.
    void operators() {
        const char first = pattern_[at_++];
        const bool lazy = take('?');
        bool all_plus = first == '+';
        bool all_question = first == '?';
        bool row = false;
        while (isRepetitionOperator(peek())) {
            const char each = pattern_[at_++];
            take('?');
            all_plus = all_plus && each == '+';
            all_question = all_question && each == '?';
            row = true;
        }
        if (!row) {
            out_ += first;
            if (lazy) out_ += '?';
            return;
        }
        out_ += all_plus ? '+' : all_question ? '?' : '*';
    }

    // At a `{`. A filter has it only for a repetition; RE2 reads the text as it is when it cannot.
    std::expected<void, Error> repetition() {
        const auto no_repetition = [] { return refuse(R"('{' that begins no repetition; write '\{' for it)"); };
        const auto count = [](std::string_view text) -> std::expected<std::string, Error> {
            while (text.size() > 1 && text.front() == '0') text.remove_prefix(1);
            uint32_t value = 0;
            for (const char c : text) {
                value = value * 10 + static_cast<uint32_t>(c - '0');
                if (value > kMaxRepetition) return refuse("a repetition of more than 1000");
            }
            return std::string(text);
        };
        ++at_;
        skipSpace();
        const std::string_view minimum = digits();
        skipSpace();
        if (minimum.empty()) return no_repetition();
        const auto low = count(minimum);
        if (!low) return std::unexpected(low.error());
        std::string result = "{" + *low;
        if (take(',')) {
            result += ',';
            if (peek() != '}') {
                skipSpace();
                const std::string_view maximum = digits();
                skipSpace();
                if (maximum.empty()) return no_repetition();
                const auto high = count(maximum);
                if (!high) return std::unexpected(high.error());
                result += *high;
            }
        }
        if (!take('}')) return no_repetition();
        out_ += result + '}';
        if (take('?')) out_ += '?';
        return {};
    }

    std::expected<void, Error> group() {
        if (!next("(?")) {
            groups_.push_back(groups_.back());
            copy(1);
            return {};
        }
        // A named group. Its name is copied as it is, so that nothing in it is read as a part of the pattern.
        if (next("(?P<") || (next("(?<") && !next("(?<=") && !next("(?<!"))) {
            groups_.push_back(groups_.back());
            const size_t end = pattern_.find('>', at_);
            copy(end == std::string_view::npos ? pattern_.size() - at_ : end + 1 - at_);
            return {};
        }

        size_t end = at_ + 2;
        std::string on;
        std::string off;
        std::string seen;
        bool negated = false;
        bool valid = true;
        Flags flags = groups_.back();
        for (; end < pattern_.size() && pattern_[end] != ':' && pattern_[end] != ')'; ++end) {
            const char c = pattern_[end];
            if (c == '-') {
                valid = valid && !negated;
                negated = true;
                continue;
            }
            if (c == 'x' || c == 'R') return refuse(std::format("the flag {} is not supported", c));
            if (std::string_view("imsUu").find(c) == std::string_view::npos) break;
            valid = valid && !seen.contains(c);
            seen += c;
            if (c == 'u') {
                flags.unicode = !negated;
                continue;
            }
            if (c == 'i') flags.fold = !negated;
            (negated ? off : on) += c;
        }
        if (end >= pattern_.size() || (pattern_[end] != ':' && pattern_[end] != ')')) {
            // Not flags, such as a lookahead, which RE2 refuses.
            groups_.push_back(groups_.back());
            copy(2);
            return {};
        }
        const bool only_flags = pattern_[end] == ')';
        if (!valid || (negated && pattern_[end - 1] == '-') || (only_flags && seen.empty())) {
            return refuse("invalid flags");
        }
        // RE2 folds the case of all characters; a filter without Unicode means that of ASCII letters only.
        if (flags.fold && !flags.unicode) return refuse("the flag i together with -u is not supported");
        at_ = end + 1;

        const std::string kept = on + (off.empty() ? "" : "-" + off);
        out_ += "(?";
        out_ += kept;
        if (only_flags) {
            // `(?)` is no flags, so an empty group stands for `(?-u)`.
            if (kept.empty()) out_ += ':';
            out_ += ')';
            groups_.back() = flags;
            after_flags_ = true;
        } else {
            out_ += ':';
            groups_.push_back(flags);
        }
        return {};
    }

    // At a `\` that is followed by x, u or U. The character that the escape stands for, after it.
    std::expected<uint32_t, Error> hexEscape() {
        const char kind = pattern_[at_ + 1];
        at_ += 2;
        const bool braced = take('{');
        const size_t digits_wanted = kind == 'x' ? 2 : kind == 'u' ? 4 : 8;
        uint32_t value = 0;
        size_t count = 0;
        while (braced || count < digits_wanted) {
            const auto digit = hexValue(peek());
            if (!digit) break;
            value = value * 16 + *digit;
            if (value > 0x10FFFF) return refuse("an escape for no character");
            ++at_;
            ++count;
        }
        const bool complete = braced ? count > 0 && take('}') : count == digits_wanted;
        if (!complete || (value >= 0xD800 && value <= 0xDFFF)) return refuse("an escape for no character");
        return value;
    }

    // The literal that begins with the `\` here, for RE2. It means the same in a class and outside.
    std::expected<std::string, Error> literalEscape() {
        if (at_ + 1 >= pattern_.size()) return refuse(R"(a '\' at the end)");
        const char c = pattern_[at_ + 1];
        const size_t start = at_;
        if (c == 'x' || c == 'u' || c == 'U') {
            const bool two_digits = c == 'x' && peek(2) != '{';
            const auto value = hexEscape();
            if (!value) return std::unexpected(value.error());
            // Without Unicode, this means a byte.
            if (two_digits && *value > 0x7F && !groups_.back().unicode) {
                return refuse(R"(a byte above 7F with '\x' is not supported without Unicode)");
            }
            if (c == 'x') return std::string(pattern_.substr(start, at_ - start));
            return std::format(R"(\x{{{:X}}})", *value);
        }
        // A `\` before any other character of ASCII that is no letter and no digit means that character, except `<` and
        // `>`.
        const bool punctuation = static_cast<unsigned char>(c) < 0x80 && !isAsciiAlnum(c) && c != '<' && c != '>';
        if (!punctuation && std::string_view("aftnrv").find(c) == std::string_view::npos) {
            if (c == '<' || c == '>')
                return refuse(R"('\<' and '\>' are boundaries of words, which are not supported)");
            size_t end = at_ + 1;
            decodeUtf8(pattern_, end);
            return refuse(std::format("the escape '{}' is not supported", pattern_.substr(start, end - start)));
        }
        at_ += 2;
        return std::string(pattern_.substr(start, 2));
    }

    // \p{...}, \P{...} and their forms of one letter, which RE2 reads itself.
    std::expected<std::string, Error> unicodeClass() {
        const size_t start = at_;
        at_ += 2;
        std::string_view name;
        if (take('{')) {
            const size_t end = pattern_.find('}', at_);
            name = pattern_.substr(at_, end == std::string_view::npos ? end : end - at_);
            at_ = end == std::string_view::npos ? pattern_.size() : end + 1;
        } else if (at_ < pattern_.size()) {
            const size_t letter = at_;
            decodeUtf8(pattern_, at_);
            name = pattern_.substr(letter, at_ - letter);
        }
        if (name.starts_with('^')) name.remove_prefix(1);
        // The category Other of RE2 lacks the code points that are not assigned.
        if (name == "C") return refuse(R"(the category C of '\p' is not supported)");
        return std::string(pattern_.substr(start, at_ - start));
    }

    // \d, \w, \s and their negations, at the `\`. In a class, the content alone.
    std::expected<std::string, Error> perlClass(bool in_class) {
        const char c = pattern_[at_ + 1];
        const bool unicode = groups_.back().unicode;
        const bool negated = c == 'D' || c == 'W' || c == 'S';
        std::string text(pattern_.substr(at_, 2));
        at_ += 2;
        if (c == 'd' || c == 'D') {
            if (unicode) text = negated ? R"(\P{Nd})" : R"(\p{Nd})";
            return text;
        }
        const bool word = c == 'w' || c == 'W';
        if (!unicode) {
            if (word) return text;
            if (in_class) return std::string(negated ? kNotAsciiSpace : kAsciiSpace);
            return std::format("[{}{}]", negated ? "^" : "", kAsciiSpace);
        }
        const std::string_view content = word ? kWord : kSpace;
        if (!in_class) return std::format("[{}{}]", negated ? "^" : "", content);
        // A class of RE2 cannot take the negation of a list.
        if (negated) return refuse(std::format(R"('\{}' inside a class is not supported)", c));
        return std::string(content);
    }

    std::expected<void, Error> escape() {
        const char c = peek(1);
        std::expected<std::string, Error> text;
        if (std::string_view("dDwWsS").find(c) != std::string_view::npos && c != '\0') {
            text = perlClass(false);
        } else if (c == 'p' || c == 'P') {
            text = unicodeClass();
        } else if (c == 'b' || c == 'B') {
            const char side = peek(3);
            if (c == 'b' && peek(2) == '{' && (side == '-' || (isAsciiAlnum(side) && !isDigit(side)))) {
                return refuse(R"(the forms of '\b{...}' are not supported)");
            }
            // RE2 knows the letters of ASCII only, so in a URL that was typed with other letters it can see a boundary
            // beside one of them where a filter should see none. Refusing `\b` would cost every script that has it.
            copy(2);
            return {};
        } else if (c == 'A' || c == 'z') {
            copy(2);
            return {};
        } else {
            text = literalEscape();
        }
        if (!text) return std::unexpected(text.error());
        out_ += *text;
        return {};
    }

    // One item of a class.
    std::expected<Item, Error> item() {
        if (peek() != '\\') {
            const size_t start = at_;
            decodeUtf8(pattern_, at_);
            const std::string_view character = pattern_.substr(start, at_ - start);
            // Escaped, so that RE2 cannot take them for a part of a range, of a name or of the end of the class.
            if (character == "-" || character == "[" || character == "]") return Item{"\\" + std::string(character)};
            return Item{std::string(character)};
        }
        const char c = peek(1);
        const bool perl = c != '\0' && std::string_view("dDwWsS").find(c) != std::string_view::npos;
        if (c == 'b' || c == 'B' || c == 'A' || c == 'z') return refuse("an assertion inside a class");
        auto text = perl ? perlClass(true) : c == 'p' || c == 'P' ? unicodeClass() : literalEscape();
        if (!text) return std::unexpected(text.error());
        return Item{std::move(*text), perl || c == 'p' || c == 'P'};
    }

    // Whether a `[:name:]` of ASCII begins here, which RE2 reads alike. Any other `[` in a class begins a class inside
    // the class in a filter and is a character for RE2.
    bool takeAsciiClass() {
        static constexpr std::array<std::string_view, 14> kNames = {"alnum", "alpha", "ascii", "blank", "cntrl",
                                                                    "digit", "graph", "lower", "print", "punct",
                                                                    "space", "upper", "word",  "xdigit"};
        for (const std::string_view name : kNames) {
            for (const std::string_view opening : {"[:", "[:^"}) {
                const std::string whole = std::string(opening) + std::string(name) + ":]";
                if (!next(whole)) continue;
                copy(whole.size());
                return true;
            }
        }
        return false;
    }

    std::expected<void, Error> bracketed() {
        const auto unclosed = [] { return refuse("a class without ']'"); };
        const auto set_operation = [this] { return next("&&") || next("--") || next("~~"); };
        const auto refuse_set_operation = [] { return refuse("'&&', '--' and '~~' in a class are not supported"); };
        copy(1);
        if (peek() == '^') copy(1);
        bool empty = true;
        while (peek() == '-') {
            if (set_operation()) return refuse_set_operation();
            out_ += R"(\-)";
            ++at_;
            empty = false;
        }
        if (empty && take(']')) out_ += R"(\])";

        while (at_ < pattern_.size()) {
            if (take(']')) {
                out_ += ']';
                return {};
            }
            if (set_operation()) return refuse_set_operation();
            if (peek() == '[') {
                if (!takeAsciiClass()) return refuse("a class inside a class is not supported");
                continue;
            }
            const auto first = item();
            if (!first) return std::unexpected(first.error());
            // A `-` before the end of the class or before another `-` makes no range.
            if (peek() != '-' || peek(1) == ']' || peek(1) == '-') {
                out_ += first->text;
                continue;
            }
            ++at_;
            if (at_ >= pattern_.size()) return unclosed();
            const auto last = item();
            if (!last) return std::unexpected(last.error());
            if (first->is_class || last->is_class) return refuse("a class as an end of a range");
            out_ += first->text + "-" + last->text;
        }
        return unclosed();
    }

    std::string_view pattern_;
    size_t at_ = 0;
    std::string out_;
    std::vector<Flags> groups_{Flags{}};
    bool after_flags_ = false;
};

}  // namespace

std::expected<std::string, Error> translateFilter(std::string_view pattern) {
    if (!isUtf8(pattern)) return std::unexpected(Error{"the pattern is not UTF-8"});
    return Translation(pattern).run();
}

struct UrlFilter::Compiled {
    std::string substring{};
    std::unique_ptr<const re2::RE2> expression{};  // null for a substring
};

std::expected<UrlFilter, Error> UrlFilter::create(std::string_view filter) {
    auto compiled = std::make_shared<Compiled>();
    if (filter.find_first_of("*^$") == std::string_view::npos) {
        compiled->substring = filter;
    } else {
        const auto translated = translateFilter(filter);
        if (!translated) return std::unexpected(translated.error());
        // Quiet: the caller reports the error.
        compiled->expression = std::make_unique<const re2::RE2>(*translated, re2::RE2::Quiet);
        if (!compiled->expression->ok()) return std::unexpected(Error{compiled->expression->error()});
    }
    return UrlFilter(std::move(compiled));
}

bool UrlFilter::matches(std::string_view url) const {
    if (compiled_->expression) return re2::RE2::PartialMatch(url, *compiled_->expression);
    return url.contains(compiled_->substring);
}

}  // namespace dwso
