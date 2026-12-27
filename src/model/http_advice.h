#ifndef DWSO_MODEL_HTTP_ADVICE_H_
#define DWSO_MODEL_HTTP_ADVICE_H_

#include <string>

namespace dwso {

struct HttpAdvice {
    std::string title;   // `Not Found`
    std::string advice;  // what the user can do about it
};

HttpAdvice httpAdvice(long status);

}  // namespace dwso

#endif  // DWSO_MODEL_HTTP_ADVICE_H_
