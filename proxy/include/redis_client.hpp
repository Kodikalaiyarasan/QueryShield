#pragma once

#include <chrono>
#include <optional>
#include <string>

#include <hiredis/hiredis.h>

#include "config.hpp"

namespace queryshield {

class RedisClient {
public:
    explicit RedisClient(const Config& config);
    ~RedisClient();

    RedisClient(const RedisClient&) = delete;
    RedisClient& operator=(const RedisClient&) = delete;

    bool connect();
    bool isConnected() const;

    bool allowRequest(const std::string& client_ip);
    std::optional<std::string> getDecision(const std::string& fingerprint);
    void putDecision(const std::string& fingerprint, const std::string& decision);

    void enqueueSlowQuery(const std::string& fingerprint,
                          const std::string& sql,
                          double latency_ms,
                          std::chrono::system_clock::time_point timestamp);

    void incrementStat(const std::string& name, long long amount = 1);

private:
    const Config& config_;
    redisContext* context_ = nullptr;

    bool ensureConnected();
    void disconnect();
};

} // namespace queryshield