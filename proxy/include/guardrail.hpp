#pragma once

#include <string>

#include "config.hpp"

namespace queryshield {

struct GuardrailDecision {
    bool allowed = true;
    std::string sqlstate;
    std::string message;
    std::string reason = "ALLOW";

    static GuardrailDecision allow() {
        return {};
    }

    static GuardrailDecision block(std::string state, std::string text, std::string why) {
        GuardrailDecision decision;
        decision.allowed = false;
        decision.sqlstate = std::move(state);
        decision.message = std::move(text);
        decision.reason = std::move(why);
        return decision;
    }
};

class Guardrail {
public:
    explicit Guardrail(const Config& config);

    GuardrailDecision evaluate(const std::string& sql, const std::string& fingerprint) const;
    GuardrailDecision fromCachedReason(const std::string& cached) const;

private:
    const Config& config_;

    bool containsSensitiveColumn(const std::string& normalized_sql) const;
    bool hasWildcardPiiProjection(const std::string& normalized_sql) const;
    bool isSafelyAggregated(const std::string& normalized_sql) const;
    bool hasUnboundedProtectedScan(const std::string& normalized_sql) const;
    bool hasUnscopedWrite(const std::string& normalized_sql) const;
};

} // namespace queryshield