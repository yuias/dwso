#ifndef DWSO_MODEL_TEXT_H_
#define DWSO_MODEL_TEXT_H_

#include <cstdint>
#include <string>
#include <string_view>

// Texts of values as they are shown and read.

namespace dwso {

// In quotes, with escapes for the characters of ASCII that need one.
std::string quoted(std::string_view text);

// In binary units up to TB, with two decimals above bytes.
std::string formatSize(uint64_t bytes);

// Bytes per second in binary units up to GB, with one decimal above bytes.
std::string formatSpeed(double bytes_per_second);

// `h:mm:ss`.
std::string formatDuration(uint64_t seconds);

// `downloaded` of `total` in whole percent, at most 255; 0 when both are 0.
uint8_t percent(uint64_t downloaded, uint64_t total);

// The text of a small file: UTF-16LE when it starts with the mark FF FE, else UTF-8 without its mark. Ill-formed input
// becomes U+FFFD.
std::string decodeTextFile(std::string_view bytes);

}  // namespace dwso

#endif  // DWSO_MODEL_TEXT_H_
