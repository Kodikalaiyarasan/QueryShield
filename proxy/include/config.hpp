#pragma once

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <sstream>
#include <string>
#include <vector>

namespace queryshield {

struct Config {
    std::string listen_host = "0.0.0.0";
    int listen_port = 5432;

    std::string postgres_host = "postgres";
    int postgres_port = 5432;

    std::string redis_host = "redis";
    int redis_port = 6379;
    int redis_db = 0;
    std::string redis_password;

    double rate_limit_rps = 100.0;
    double rate_limit_burst = 200.0;
    int slow_query_threshold_ms = 25;
    int decision_cache_ttl_seconds = 3600;
    int queued_fingerprint_ttl_seconds = 300;

    std::vector<std::string> pii_columns = {"ssn", "credit_card", "password_hash"};
    std::vector<std::string> protected_tables = {"orders", "users"};
    std::vector<std::string> pii_tables = {"users"};
    std::vector<std::string> pii_allowlist_fingerprints;
    std::vector<std::string> pii_mask_functions = {"mask", "redact", "anonymize", "mask_pii"};

    static std::string envString(const char* name, const std::string& fallback) {
        const char* value = std::getenv(name);
        return value == nullptr ? fallback : std::string(value);
    }

    static int envInt(const char* name, int fallback) {
        const char* value = std::getenv(name);
        if (value == nullptr || *value == '\0') {
            return fallback;
        }
        try {
            return std::stoi(value);
        } catch (...) {
            return fallback;
        }
    }

    static double envDouble(const char* name, double fallback) {
        const char* value = std::getenv(name);
        if (value == nullptr || *value == '\0') {
            return fallback;
        }
        try {
            return std::stod(value);
        } catch (...) {
            return fallback;
        }
    }

    static std::vector<std::string> splitCsv(const std::string& value) {
        std::vector<std::string> result;
        std::stringstream stream(value);
        std::string item;
        while (std::getline(stream, item, ',')) {
            const auto first = std::find_if_not(item.begin(), item.end(), [](unsigned char c) {
                return std::isspace(c) != 0;
            });
            const auto last = std::find_if_not(item.rbegin(), item.rend(), [](unsigned char c) {
                return std::isspace(c) != 0;
            }).base();
            if (first < last) {
                result.emplace_back(first, last);
            }
        }
        return result;
    }

    static Config fromEnvironment() {
        Config config;
        config.listen_host = envString("PROXY_LISTEN_HOST", config.listen_host);
        config.listen_port = envInt("PROXY_LISTEN_PORT", config.listen_port);
        config.postgres_host = envString("POSTGRES_HOST", config.postgres_host);
        config.postgres_port = envInt("POSTGRES_PORT", config.postgres_port);
        config.redis_host = envString("REDIS_HOST", config.redis_host);
        config.redis_port = envInt("REDIS_PORT", config.redis_port);
        config.redis_db = envInt("REDIS_DB", config.redis_db);
        config.redis_password = envString("REDIS_PASSWORD", config.redis_password);
        config.rate_limit_rps = envDouble("RATE_LIMIT_RPS", config.rate_limit_rps);
        config.rate_limit_burst = envDouble("RATE_LIMIT_BURST", config.rate_limit_burst);
        config.slow_query_threshold_ms = envInt("SLOW_QUERY_THRESHOLD_MS", config.slow_query_threshold_ms);
        config.decision_cache_ttl_seconds = envInt("DECISION_CACHE_TTL_SECONDS", config.decision_cache_ttl_seconds);
        config.queued_fingerprint_ttl_seconds = envInt("QUEUED_FINGERPRINT_TTL_SECONDS", config.queued_fingerprint_ttl_seconds);

        const auto pii = splitCsv(envString("PII_COLUMNS", ""));
        if (!pii.empty()) {
            config.pii_columns = pii;
        }
        const auto protected_tables = splitCsv(envString("PROTECTED_TABLES", ""));
        if (!protected_tables.empty()) {
            config.protected_tables = protected_tables;
        }
        const auto pii_tables = splitCsv(envString("PII_TABLES", ""));
        if (!pii_tables.empty()) {
            config.pii_tables = pii_tables;
        }
        config.pii_allowlist_fingerprints = splitCsv(envString("PII_ALLOWLIST_FINGERPRINTS", ""));
        const auto mask_functions = splitCsv(envString("PII_MASK_FUNCTIONS", ""));
        if (!mask_functions.empty()) {
            config.pii_mask_functions = mask_functions;
        }
        return config;
    }
};
} // namespace queryshield