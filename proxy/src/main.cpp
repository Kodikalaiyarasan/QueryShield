#include <atomic>
#include <csignal>
#include <iostream>

#include "config.hpp"
#include "proxy_server.hpp"

namespace {

std::atomic<bool> g_shutdown_requested{false};
queryshield::ProxyServer* g_server = nullptr;

void handleSignal(int) {
    g_shutdown_requested.store(true);
    if (g_server != nullptr) {
        g_server->stop();
    }
}

} // namespace

int main() {
    std::signal(SIGPIPE, SIG_IGN);
    std::signal(SIGINT, handleSignal);
    std::signal(SIGTERM, handleSignal);

    const queryshield::Config config = queryshield::Config::fromEnvironment();
    queryshield::ProxyServer server(config);
    g_server = &server;

    if (!server.start()) {
        return 1;
    }

    std::cout << "Guardrails: PII columns=";
    for (const auto& column : config.pii_columns) {
        std::cout << column << ',';
    }
    std::cout << " slow_query_threshold_ms=" << config.slow_query_threshold_ms
              << " rate_limit_rps=" << config.rate_limit_rps
              << " rate_limit_burst=" << config.rate_limit_burst << '\n';

    server.run();
    g_server = nullptr;

    if (g_shutdown_requested.load()) {
        std::cout << "QueryShield proxy stopped cleanly\n";
    }
    return 0;
}