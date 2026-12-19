#pragma once

#include <atomic>
#include <string>

#include "config.hpp"

namespace queryshield {

class ProxyServer {
public:
    explicit ProxyServer(const Config& config);
    ~ProxyServer();

    ProxyServer(const ProxyServer&) = delete;
    ProxyServer& operator=(const ProxyServer&) = delete;

    bool start();
    void run();
    void stop();

private:
    const Config& config_;
    int listen_fd_ = -1;
    std::atomic<bool> running_{false};

    void handleClient(int client_fd, const std::string& client_ip);
};

} // namespace queryshield