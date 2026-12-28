#ifndef DWSO_ENGINE_PROXY_H_
#define DWSO_ENGINE_PROXY_H_

#include <asio/ip/address.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "model/proxy_sources.h"

namespace dwso {

// Which proxy a request takes, by the environment variables and the settings of Windows. The ProxyServer and
// ProxyOverride of Windows are read as Windows writes them, with entries for each protocol and `<local>`.
class ProxyRules {
public:
    explicit ProxyRules(const ProxySources& sources);

    // The proxy for this URL, as `scheme://[user[:password]@]host:port`; empty for none.
    std::string proxyFor(std::string_view url) const;

private:
    // The addresses that share the first `prefix` bits with `address`.
    struct Network {
        asio::ip::address address;
        unsigned prefix;
    };

    bool bypasses(std::string_view host) const;

    std::string http_;
    std::string https_;
    std::vector<Network> networks_;
    std::vector<std::string> domains_;
    bool local_ = false;  // `<local>`: names without a dot are asked directly
};

}  // namespace dwso

#endif  // DWSO_ENGINE_PROXY_H_
