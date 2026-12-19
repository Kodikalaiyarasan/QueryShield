#include "proxy_server.hpp"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <regex>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include "fingerprinter.hpp"
#include "guardrail.hpp"
#include "redis_client.hpp"
#include "wire_protocol.hpp"

namespace queryshield {
namespace {

using Clock = std::chrono::steady_clock;
using wire::Frame;

struct PendingQuery {
    std::string fingerprint;
    std::string sql;
};

bool isAnalyzableQuery(const std::string& sql) {
    static const std::regex select_statement(R"(^\s*(?:select|with)\b)", std::regex::icase);
    return std::regex_search(sql, select_statement);
}

bool setNoDelay(int fd) {
    int enabled = 1;
    return ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &enabled, sizeof(enabled)) == 0;
}

class ClientSession {
public:
    ClientSession(int client_fd, std::string client_ip, const Config& config)
        : client_fd_(client_fd),
          client_ip_(std::move(client_ip)),
          config_(config),
          redis_(config),
          guardrail_(config) {
        setNoDelay(client_fd_);
    }

    void run() {
        // The proxy deliberately has no AWS/LLM dependency. If Redis is
        // unavailable, allow/decision caching fails open while PostgreSQL
        // connectivity remains usable.
        redis_.connect();

        if (!connectBackend()) {
            return;
        }
        if (!negotiateStartup()) {
            return;
        }
        if (!relayAuthentication()) {
            return;
        }
        relayQueries();
    }

private:
    int client_fd_ = -1;
    int backend_fd_ = -1;
    std::string client_ip_;
    const Config& config_;
    RedisClient redis_;
    Guardrail guardrail_;
    Fingerprinter fingerprinter_;

    std::vector<uint8_t> client_buffer_;
    std::vector<uint8_t> backend_buffer_;
    std::unordered_map<std::string, std::string> statement_sql_;
    std::unordered_map<std::string, std::string> statement_fingerprints_;

    bool skip_until_sync_ = false;
    bool timing_query_ = false;
    bool query_had_error_ = false;
    Clock::time_point query_started_;
    std::vector<PendingQuery> active_queries_;

    bool connectBackend() {
        addrinfo hints{};
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;

        addrinfo* addresses = nullptr;
        const std::string port = std::to_string(config_.postgres_port);
        const int status = ::getaddrinfo(config_.postgres_host.c_str(), port.c_str(), &hints, &addresses);
        if (status != 0) {
            std::cerr << "PostgreSQL DNS resolution failed for " << config_.postgres_host
                      << ": " << gai_strerror(status) << '\n';
            return false;
        }

        for (addrinfo* address = addresses; address != nullptr; address = address->ai_next) {
            const int fd = ::socket(address->ai_family, address->ai_socktype, address->ai_protocol);
            if (fd < 0) {
                continue;
            }
            if (::connect(fd, address->ai_addr, address->ai_addrlen) == 0) {
                backend_fd_ = fd;
                setNoDelay(backend_fd_);
                break;
            }
            ::close(fd);
        }

        ::freeaddrinfo(addresses);
        if (backend_fd_ < 0) {
            std::cerr << "Could not connect to PostgreSQL at " << config_.postgres_host << ':'
                      << config_.postgres_port << '\n';
            return false;
        }
        return true;
    }

    bool negotiateStartup() {
        while (true) {
            std::vector<uint8_t> packet;
            uint32_t code = 0;
            if (!wire::readStartupPacket(client_fd_, packet, code)) {
                return false;
            }

            if (code == wire::kSslRequestCode || code == wire::kGssEncryptionRequestCode) {
                const uint8_t no_tls = static_cast<uint8_t>('N');
                if (!wire::writeAll(client_fd_, &no_tls, 1)) {
                    return false;
                }
                continue;
            }

            if (code == wire::kCancelRequestCode) {
                wire::forwardStartupPacket(backend_fd_, packet);
                return false;
            }

            return wire::forwardStartupPacket(backend_fd_, packet);
        }
    }

    bool forwardClientFrame(const Frame& frame) {
        return wire::writeFrame(backend_fd_, frame.type, frame.payload);
    }

    bool forwardBackendFrame(const Frame& frame) {
        return wire::writeFrame(client_fd_, frame.type, frame.payload);
    }

    bool relayAuthentication() {
        while (true) {
            pollfd descriptors[2] = {
                {client_fd_, POLLIN, 0},
                {backend_fd_, POLLIN, 0},
            };
            const int ready = ::poll(descriptors, 2, -1);
            if (ready < 0) {
                if (errno == EINTR) {
                    continue;
                }
                return false;
            }

            if ((descriptors[0].revents & POLLIN) != 0) {
                uint8_t buffer[16384];
                const ssize_t received = ::recv(client_fd_, buffer, sizeof(buffer), 0);
                if (received <= 0) {
                    return false;
                }
                client_buffer_.insert(client_buffer_.end(), buffer, buffer + received);

                Frame frame;
                std::string error;
                while (wire::popFrame(client_buffer_, frame, error)) {
                    if (!forwardClientFrame(frame)) {
                        return false;
                    }
                }
                if (!error.empty()) {
                    std::cerr << "Client protocol error: " << error << '\n';
                    return false;
                }
            }

            if ((descriptors[1].revents & POLLIN) != 0) {
                uint8_t buffer[16384];
                const ssize_t received = ::recv(backend_fd_, buffer, sizeof(buffer), 0);
                if (received <= 0) {
                    return false;
                }
                backend_buffer_.insert(backend_buffer_.end(), buffer, buffer + received);

                Frame frame;
                std::string error;
                while (wire::popFrame(backend_buffer_, frame, error)) {
                    if (!forwardBackendFrame(frame)) {
                        return false;
                    }
                    if (frame.type == 'Z') {
                        return true;
                    }
                }
                if (!error.empty()) {
                    std::cerr << "Backend protocol error: " << error << '\n';
                    return false;
                }
            }

            if ((descriptors[0].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0 ||
                (descriptors[1].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
                return false;
            }
        }
    }

    bool checkRateLimit(bool extended_protocol) {
        if (redis_.allowRequest(client_ip_)) {
            return true;
        }
        redis_.incrementStat("rate_limited");
        const auto error = wire::errorResponse(
            "53300", "QueryShield Rate Limit: too many requests from this client");
        wire::writeFrame(client_fd_, 'E', error);
        if (!extended_protocol) {
            wire::writeFrame(client_fd_, 'Z', wire::readyForQuery());
        }
        return false;
    }

    GuardrailDecision decide(const std::string& sql, const std::string& fingerprint) {
        const auto cached = redis_.getDecision(fingerprint);
        if (cached.has_value()) {
            redis_.incrementStat("cache_hits");
            return guardrail_.fromCachedReason(*cached);
        }

        GuardrailDecision decision = guardrail_.evaluate(sql, fingerprint);
        redis_.putDecision(fingerprint,
                           decision.allowed ? "ALLOW" : "BLOCK:" + decision.reason);
        return decision;
    }

    void recordBlockedDecision(const std::string& reason) {
        if (reason == "PII") {
            redis_.incrementStat("blocked_pii");
        } else if (reason == "FULL_SCAN") {
            redis_.incrementStat("blocked_full_scans");
        } else if (reason == "DESTRUCTIVE") {
            redis_.incrementStat("blocked_destructive");
        }
    }

    void sendGuardrailError(const GuardrailDecision& decision, bool extended_protocol) {
        recordBlockedDecision(decision.reason);
        const auto error = wire::errorResponse(decision.sqlstate, decision.message);
        wire::writeFrame(client_fd_, 'E', error);
        if (!extended_protocol) {
            wire::writeFrame(client_fd_, 'Z', wire::readyForQuery());
        }
    }

    void beginTiming() {
        if (!timing_query_) {
            timing_query_ = true;
            query_had_error_ = false;
            query_started_ = Clock::now();
        }
    }

    void handleSimpleQuery(const Frame& frame) {
        const std::string sql = wire::payloadCString(frame.payload);
        if (sql.find_first_not_of(" \t\r\n;") == std::string::npos) {
            forwardClientFrame(frame);
            return;
        }

        redis_.incrementStat("total_queries");
        if (!checkRateLimit(false)) {
            return;
        }

        const std::string fingerprint = fingerprinter_.fingerprint(sql);
        const GuardrailDecision decision = decide(sql, fingerprint);
        if (!decision.allowed) {
            sendGuardrailError(decision, false);
            return;
        }

        active_queries_.clear();
        if (isAnalyzableQuery(sql)) {
            active_queries_.push_back({fingerprint, sql});
        }
        if (!forwardClientFrame(frame)) {
            return;
        }
        beginTiming();
    }

    void handleParse(const Frame& frame) {
        std::string statement;
        std::string sql;
        if (!wire::parseParseMessage(frame.payload, statement, sql)) {
            forwardClientFrame(frame);
            return;
        }

        redis_.incrementStat("total_queries");
        if (!checkRateLimit(true)) {
            skip_until_sync_ = true;
            return;
        }

        const std::string fingerprint = fingerprinter_.fingerprint(sql);
        const GuardrailDecision decision = decide(sql, fingerprint);
        if (!decision.allowed) {
            sendGuardrailError(decision, true);
            skip_until_sync_ = true;
            return;
        }

        statement_sql_[statement] = sql;
        statement_fingerprints_[statement] = fingerprint;
        if (isAnalyzableQuery(sql)) {
            active_queries_.push_back({fingerprint, sql});
        }
        if (forwardClientFrame(frame)) {
            beginTiming();
        }
    }

    void handleBind(const Frame& frame) {
        std::string portal;
        std::string statement;
        if (wire::parseBindMessage(frame.payload, portal, statement)) {
            const auto sql = statement_sql_.find(statement);
            const auto fingerprint = statement_fingerprints_.find(statement);
            if (sql != statement_sql_.end() && fingerprint != statement_fingerprints_.end()) {
                statement_sql_["portal:" + portal] = sql->second;
                statement_fingerprints_["portal:" + portal] = fingerprint->second;
            }
        }
        forwardClientFrame(frame);
    }

    bool processClientBuffer() {
        Frame frame;
        std::string error;
        while (wire::popFrame(client_buffer_, frame, error)) {
            if (skip_until_sync_) {
                if (frame.type == 'S') {
                    // Let PostgreSQL acknowledge the Sync for any statements
                    // that were validly pipelined before the rejected Parse.
                    skip_until_sync_ = false;
                    if (!forwardClientFrame(frame)) {
                        return false;
                    }
                } else if (frame.type == 'X') {
                    forwardClientFrame(frame);
                    return false;
                }
                continue;
            }

            switch (frame.type) {
                case 'Q':
                    handleSimpleQuery(frame);
                    break;
                case 'P':
                    handleParse(frame);
                    break;
                case 'B':
                    handleBind(frame);
                    break;
                case 'S':
                case 'D':
                case 'E':
                case 'H':
                case 'C':
                    if (!forwardClientFrame(frame)) {
                        return false;
                    }
                    break;
                case 'X':
                    forwardClientFrame(frame);
                    return false;
                default:
                    // PasswordMessage, SASLInitialResponse, SASLResponse,
                    // FunctionCall, and future protocol extensions pass through.
                    if (!forwardClientFrame(frame)) {
                        return false;
                    }
                    break;
            }
        }
        if (!error.empty()) {
            std::cerr << "Client protocol error from " << client_ip_ << ": " << error << '\n';
            return false;
        }
        return true;
    }

    void finishTiming() {
        if (!timing_query_) {
            return;
        }
        const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
            Clock::now() - query_started_);
        const double latency_ms = static_cast<double>(elapsed.count()) / 1000.0;

        if (!query_had_error_ && latency_ms >= static_cast<double>(config_.slow_query_threshold_ms)) {
            const auto timestamp = std::chrono::system_clock::now();
            for (const auto& query : active_queries_) {
                redis_.enqueueSlowQuery(query.fingerprint, query.sql, latency_ms, timestamp);
            }
        }

        timing_query_ = false;
        query_had_error_ = false;
        active_queries_.clear();
    }

    bool processBackendBuffer() {
        Frame frame;
        std::string error;
        while (wire::popFrame(backend_buffer_, frame, error)) {
            if (!forwardBackendFrame(frame)) {
                return false;
            }
            if (frame.type == 'E') {
                query_had_error_ = true;
            }
            if (frame.type == 'Z') {
                finishTiming();
            }
        }
        if (!error.empty()) {
            std::cerr << "Backend protocol error: " << error << '\n';
            return false;
        }
        return true;
    }

    void relayQueries() {
        while (true) {
            pollfd descriptors[2] = {
                {client_fd_, POLLIN, 0},
                {backend_fd_, POLLIN, 0},
            };
            const int ready = ::poll(descriptors, 2, -1);
            if (ready < 0) {
                if (errno == EINTR) {
                    continue;
                }
                return;
            }

            if ((descriptors[0].revents & POLLIN) != 0) {
                uint8_t buffer[16384];
                const ssize_t received = ::recv(client_fd_, buffer, sizeof(buffer), 0);
                if (received <= 0) {
                    return;
                }
                client_buffer_.insert(client_buffer_.end(), buffer, buffer + received);
                if (!processClientBuffer()) {
                    return;
                }
            }

            if ((descriptors[1].revents & POLLIN) != 0) {
                uint8_t buffer[16384];
                const ssize_t received = ::recv(backend_fd_, buffer, sizeof(buffer), 0);
                if (received <= 0) {
                    return;
                }
                backend_buffer_.insert(backend_buffer_.end(), buffer, buffer + received);
                if (!processBackendBuffer()) {
                    return;
                }
            }

            if ((descriptors[0].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0 ||
                (descriptors[1].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
                return;
            }
        }
    }
};

} // namespace

ProxyServer::ProxyServer(const Config& config) : config_(config) {}

ProxyServer::~ProxyServer() {
    stop();
}

bool ProxyServer::start() {
    listen_fd_ = ::socket(AF_INET6, SOCK_STREAM, 0);
    if (listen_fd_ < 0) {
        listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
        if (listen_fd_ < 0) {
            std::cerr << "Could not create listening socket: " << std::strerror(errno) << '\n';
            return false;
        }
    }

    int enabled = 1;
    ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &enabled, sizeof(enabled));

    if (listen_fd_ >= 0) {
        sockaddr_in6 address6{};
        address6.sin6_family = AF_INET6;
        address6.sin6_port = htons(static_cast<uint16_t>(config_.listen_port));
        address6.sin6_addr = in6addr_any;
        int ipv6_only = 0;
        ::setsockopt(listen_fd_, IPPROTO_IPV6, IPV6_V6ONLY, &ipv6_only, sizeof(ipv6_only));
        if (::bind(listen_fd_, reinterpret_cast<sockaddr*>(&address6), sizeof(address6)) != 0) {
            ::close(listen_fd_);
            listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
            ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &enabled, sizeof(enabled));
            sockaddr_in address4{};
            address4.sin_family = AF_INET;
            address4.sin_port = htons(static_cast<uint16_t>(config_.listen_port));
            address4.sin_addr.s_addr = htonl(INADDR_ANY);
            if (::bind(listen_fd_, reinterpret_cast<sockaddr*>(&address4), sizeof(address4)) != 0) {
                std::cerr << "Could not bind proxy port " << config_.listen_port << ": "
                          << std::strerror(errno) << '\n';
                return false;
            }
        }
    }

    if (::listen(listen_fd_, 256) != 0) {
        std::cerr << "Could not listen on proxy port " << config_.listen_port << ": "
                  << std::strerror(errno) << '\n';
        return false;
    }

    running_.store(true);
    std::cout << "QueryShield proxy listening on " << config_.listen_host << ':'
              << config_.listen_port << " -> PostgreSQL " << config_.postgres_host << ':'
              << config_.postgres_port << '\n';
    return true;
}

void ProxyServer::run() {
    while (running_.load()) {
        sockaddr_storage client_address{};
        socklen_t address_length = sizeof(client_address);
        const int client_fd = ::accept(listen_fd_, reinterpret_cast<sockaddr*>(&client_address),
                                       &address_length);
        if (client_fd < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (running_.load()) {
                std::cerr << "Accept failed: " << std::strerror(errno) << '\n';
            }
            break;
        }

        char ip_buffer[INET6_ADDRSTRLEN] = {};
        if (client_address.ss_family == AF_INET) {
            const auto* address = reinterpret_cast<sockaddr_in*>(&client_address);
            ::inet_ntop(AF_INET, &address->sin_addr, ip_buffer, sizeof(ip_buffer));
        } else if (client_address.ss_family == AF_INET6) {
            const auto* address = reinterpret_cast<sockaddr_in6*>(&client_address);
            ::inet_ntop(AF_INET6, &address->sin6_addr, ip_buffer, sizeof(ip_buffer));
        } else {
            std::snprintf(ip_buffer, sizeof(ip_buffer), "unknown");
        }

        std::thread(&ProxyServer::handleClient, this, client_fd, std::string(ip_buffer)).detach();
    }
}

void ProxyServer::stop() {
    running_.store(false);
    if (listen_fd_ >= 0) {
        ::close(listen_fd_);
        listen_fd_ = -1;
    }
}

void ProxyServer::handleClient(int client_fd, const std::string& client_ip) {
    ClientSession session(client_fd, client_ip, config_);
    session.run();
    ::close(client_fd);
}

} // namespace queryshield