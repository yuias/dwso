#ifndef DWSO_MODEL_PROXY_SOURCES_H_
#define DWSO_MODEL_PROXY_SOURCES_H_

#include <string>

namespace dwso {

// What the system says about proxies, as it is written there. The platform reads it and the engine decides.
struct ProxySources {
    std::string all{};            // ALL_PROXY
    std::string http{};           // HTTP_PROXY
    std::string https{};          // HTTPS_PROXY
    std::string no{};             // NO_PROXY
    std::string system_server{};  // ProxyServer of the internet settings of the user
    std::string system_bypass{};  // ProxyOverride of the same
    bool system_enabled = false;  // ProxyEnable is not 0
};

}  // namespace dwso

#endif  // DWSO_MODEL_PROXY_SOURCES_H_
