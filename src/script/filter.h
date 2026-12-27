#ifndef DWSO_SCRIPT_FILTER_H_
#define DWSO_SCRIPT_FILTER_H_

#include <expected>
#include <memory>
#include <string>
#include <string_view>

#include "base/error.h"

// The URL filter of a handler, a regular expression that RE2 runs after a translation.

namespace dwso {

// The pattern in the syntax of RE2 that matches what the pattern of a filter means. A filter decides which URLs, and
// with them which hosts, a handler that supplies credentials sees. So a pattern that RE2 would compile and read
// differently is refused here, with the reason, and so is what could widen a match by mistake. RE2 itself
// refuses the rest.
std::expected<std::string, Error> translateFilter(std::string_view pattern);

// A filter with `*`, `^` or `$` is a regular expression, any other one a substring. Both are searched for anywhere in
// the URL. A copy shares what was compiled.
class UrlFilter {
public:
    // The error is the reason alone, for the caller to name the filter with.
    static std::expected<UrlFilter, Error> create(std::string_view filter);

    bool matches(std::string_view url) const;

private:
    struct Compiled;

    explicit UrlFilter(std::shared_ptr<const Compiled> compiled) : compiled_(std::move(compiled)) {}

    std::shared_ptr<const Compiled> compiled_;
};

}  // namespace dwso

#endif  // DWSO_SCRIPT_FILTER_H_
