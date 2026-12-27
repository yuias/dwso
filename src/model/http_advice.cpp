#include "model/http_advice.h"

#include <format>

namespace dwso {

HttpAdvice httpAdvice(long status) {
    switch (status) {
        case 400: return {"Bad Request", "The URL or request format is invalid. Check the download URL."};
        case 401: return {"Unauthorized", "Authentication required. Use authRequired hook to provide credentials."};
        case 403: return {"Forbidden", "Access denied. Try a different User-Agent or check permissions."};
        case 404: return {"Not Found", "The file no longer exists at this URL."};
        case 410: return {"Gone", "The file has been permanently removed."};
        case 429: return {"Too Many Requests", "Rate limited. Retry will happen automatically with delay."};
        case 500: return {"Internal Server Error", "Server-side issue. Retry may succeed."};
        case 502: return {"Bad Gateway", "Server connection issue. Retry may succeed."};
        case 503: return {"Service Unavailable", "Server temporarily unavailable. Retry will happen automatically."};
        case 504: return {"Gateway Timeout", "Server response timeout. Retry may succeed."};
        default: break;
    }
    if (status >= 400 && status < 500) {
        return {std::format("Client Error ({})", status), "Check the request details and URL."};
    }
    if (status >= 500) return {std::format("Server Error ({})", status), "Server-side issue. Retry may help."};
    return {std::format("HTTP Error ({})", status), "Unknown error. Check logs for details."};
}

}  // namespace dwso
