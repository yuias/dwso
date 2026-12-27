#ifndef DWSO_MODEL_MESSAGE_JSON_H_
#define DWSO_MODEL_MESSAGE_JSON_H_

#include <expected>
#include <string>
#include <string_view>

#include "base/error.h"
#include "model/messages.h"

namespace dwso {

// Each message is one line of JSON whose `type` names it. The functions write and read the line without its line
// feed. In reading, ill-formed UTF-8 becomes U+FFFD, and white space around the
// message does not count.
std::string encodeRequest(const Request& request);
std::expected<Request, Error> decodeRequest(std::string_view line);
std::string encodeResponse(const Response& response);
std::expected<Response, Error> decodeResponse(std::string_view line);

// The value of `type` of the request, which names it without any of its content.
std::string_view requestType(const Request& request);

// The value of `type` of the response.
std::string_view responseType(const Response& response);

}  // namespace dwso

#endif  // DWSO_MODEL_MESSAGE_JSON_H_
