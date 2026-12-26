#ifndef DWSO_BASE_ERROR_H_
#define DWSO_BASE_ERROR_H_

#include <string>
#include <system_error>

namespace dwso {

struct Error {
    std::string message;
};

// The English text of the generic condition and the number, as in "permission denied (os error 5)".
std::string errorText(const std::error_code& code);

}  // namespace dwso

#endif  // DWSO_BASE_ERROR_H_
