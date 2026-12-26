#ifndef DWSO_BASE_UUID_H_
#define DWSO_BASE_UUID_H_

#include <array>
#include <compare>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace dwso {

struct Uuid {
    std::array<uint8_t, 16> bytes{};

    auto operator<=>(const Uuid&) const = default;

    static Uuid random();  // version 4
    // With hyphens, as 32 digits, in braces or as `urn:uuid:`.
    static std::optional<Uuid> parse(std::string_view text);
    std::string text() const;  // lower case with hyphens
};

}  // namespace dwso

#endif  // DWSO_BASE_UUID_H_
