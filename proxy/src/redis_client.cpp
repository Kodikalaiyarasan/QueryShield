#include "redis_client.hpp"

#include <chrono>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <sstream>

#include "wire_protocol.hpp"

namespace queryshield {
namespace {

constexpr const char* kTokenBucketLua = R"LUA(
local key = KEYS[1]
local rate = tonumber(ARGV[1])
local burst = tonumber(ARGV[2])
local now = tonumber(ARGV[3])
local values = redis.call('HMGET', key, 'tokens', 'timestamp')
local tokens = tonumber(values[1])
local timestamp = tonumber(values[2])
if tokens == nil or timestamp == nil then
  tokens = burst
  timestamp = now
end
local elapsed_ms = math.max(0, now - timestamp)
tokens = math.min(burst, tokens + (elapsed_ms / 1000.0) * rate)
local allowed = 0
if tokens >= 1.0 then
  tokens = tokens - 1.0
  allowed = 1
end
redis.call('HMSET', key, 'tokens', tokens, 'timestamp', now)
local ttl_ms = math.ceil((burst / rate) * 2000.0) + 1000
redis.call('PEXPIRE', key, ttl_ms)
return allowed
)LUA";

} // namespace

RedisClient::RedisClient(const Config& config) : config_(config) {}

RedisClient::~RedisClient() {
    disconnect();
}

void RedisClient::disconnect() {
    if (context_ != nullptr) {
        redisFree(context_);
        context_ = nullptr;
    }
}

bool RedisClient::connect() {
    disconnect();

    timeval timeout{};
    timeout.tv_sec = 1;
    timeout.tv_usec = 0;
    context_ = redisConnectWithTimeout(config_.redis_host.c_str(), config_.redis_port, timeout);
    if (context_ == nullptr || context_->err != 0) {
        std::cerr << "Redis connection failed: "
                  << (context_ != nullptr ? context_->errstr : "allocation failure") << '\n';
        disconnect();
        return false;
    }

    redisSetTimeout(context_, timeout);

    if (!config_.redis_password.empty()) {
        redisReply* reply = static_cast<redisReply*>(redisCommand(
            context_, "AUTH %b", config_.redis_password.data(), config_.redis_password.size()));
        const bool ok = reply != nullptr && reply->type != REDIS_REPLY_ERROR;
        if (reply != nullptr) {
            freeReplyObject(reply);
        }
        if (!ok) {
            std::cerr << "Redis authentication failed\n";
            disconnect();
            return false;
        }
    }

    if (config_.redis_db != 0) {
        redisReply* reply = static_cast<redisReply*>(redisCommand(context_, "SELECT %d", config_.redis_db));
        const bool ok = reply != nullptr && reply->type != REDIS_REPLY_ERROR;
        if (reply != nullptr) {
            freeReplyObject(reply);
        }
        if (!ok) {
            std::cerr << "Redis database selection failed\n";
            disconnect();
            return false;
        }
    }

    return true;
}

bool RedisClient::isConnected() const {
    return context_ != nullptr && context_->err == 0;
}

bool RedisClient::ensureConnected() {
    if (isConnected()) {
        return true;
    }
    return connect();
}

bool RedisClient::allowRequest(const std::string& client_ip) {
    if (config_.rate_limit_rps <= 0.0 || config_.rate_limit_burst <= 0.0) {
        return true;
    }
    if (!ensureConnected()) {
        // Redis is an optimization and protection layer; a Redis outage must not
        // take down every database client.
        return true;
    }

    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
                         std::chrono::system_clock::now().time_since_epoch())
                         .count();
    const std::string key = "qs:rate:" + client_ip;

    const std::string rate_argument = std::to_string(config_.rate_limit_rps);
    const std::string burst_argument = std::to_string(config_.rate_limit_burst);
    const std::string now_argument = std::to_string(static_cast<long long>(now));

    redisReply* reply = static_cast<redisReply*>(redisCommand(
        context_,
        "EVAL %s 1 %s %s %s %s",
        kTokenBucketLua,
        key.c_str(),
        rate_argument.c_str(),
        burst_argument.c_str(),
        now_argument.c_str()));

    if (reply == nullptr) {
        disconnect();
        return true;
    }
    const bool allowed = reply->type == REDIS_REPLY_INTEGER && reply->integer == 1;
    const bool valid_reply = reply->type == REDIS_REPLY_INTEGER;
    freeReplyObject(reply);
    if (!valid_reply) {
        return true;
    }
    return allowed;
}

std::optional<std::string> RedisClient::getDecision(const std::string& fingerprint) {
    if (!ensureConnected()) {
        return std::nullopt;
    }

    const std::string key = "qs:decision:" + fingerprint;
    redisReply* reply = static_cast<redisReply*>(
        redisCommand(context_, "GET %s", key.c_str()));
    if (reply == nullptr) {
        disconnect();
        return std::nullopt;
    }

    std::optional<std::string> result;
    if (reply->type == REDIS_REPLY_STRING) {
        result = std::string(reply->str, reply->len);
    }
    freeReplyObject(reply);
    return result;
}

void RedisClient::putDecision(const std::string& fingerprint, const std::string& decision) {
    if (!ensureConnected()) {
        return;
    }

    const std::string key = "qs:decision:" + fingerprint;
    redisReply* reply = static_cast<redisReply*>(redisCommand(
        context_,
        "SET %s %b EX %d",
        key.c_str(),
        decision.data(),
        decision.size(),
        config_.decision_cache_ttl_seconds));
    if (reply == nullptr) {
        disconnect();
    } else {
        freeReplyObject(reply);
    }
}

void RedisClient::enqueueSlowQuery(const std::string& fingerprint,
                                   const std::string& sql,
                                   double latency_ms,
                                   std::chrono::system_clock::time_point timestamp) {
    if (!ensureConnected()) {
        return;
    }

    const std::string dedup_key = "qs:queued:" + fingerprint;
    redisReply* dedup_reply = static_cast<redisReply*>(redisCommand(
        context_,
        "SET %s 1 EX %d NX",
        dedup_key.c_str(),
        config_.queued_fingerprint_ttl_seconds));

    if (dedup_reply == nullptr) {
        disconnect();
        return;
    }
    const bool should_queue = dedup_reply->type == REDIS_REPLY_STATUS &&
                              dedup_reply->str != nullptr &&
                              std::strcmp(dedup_reply->str, "OK") == 0;
    freeReplyObject(dedup_reply);
    if (!should_queue) {
        return;
    }

    std::ostringstream json;
    const auto epoch_seconds = std::chrono::duration_cast<std::chrono::seconds>(
                                   timestamp.time_since_epoch())
                                   .count();
    json << std::fixed << std::setprecision(3)
         << "{\"fingerprint\":\"" << wire::jsonEscape(fingerprint)
         << "\",\"sql\":\"" << wire::jsonEscape(sql)
         << "\",\"latency_ms\":" << latency_ms
         << ",\"timestamp\":" << epoch_seconds << "}";

    const std::string payload = json.str();
    redisReply* push_reply = static_cast<redisReply*>(redisCommand(
        context_,
        "LPUSH %s %b",
        "queryshield:slow_queue",
        payload.data(),
        payload.size()));
    if (push_reply == nullptr) {
        disconnect();
        return;
    }
    freeReplyObject(push_reply);
    incrementStat("slow_queries_queued");
}

void RedisClient::incrementStat(const std::string& name, long long amount) {
    if (!ensureConnected()) {
        return;
    }
    const std::string key = "qs:stats:" + name;
    redisReply* reply = static_cast<redisReply*>(
        redisCommand(context_, "INCRBY %s %lld", key.c_str(), amount));
    if (reply == nullptr) {
        disconnect();
    } else {
        freeReplyObject(reply);
    }
}

} // namespace queryshield