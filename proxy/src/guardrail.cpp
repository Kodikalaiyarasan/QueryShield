#include "guardrail.hpp"

#include <algorithm>
#include <cctype>
#include <regex>
#include <string>
#include <utility>

#include "fingerprinter.hpp"

namespace queryshield {
namespace {

std::string regexEscape(const std::string& value) {
    std::string escaped;
    for (const char c : value) {
        if (std::string("\\.^$|()[]{}*+?").find(c) != std::string::npos) {
            escaped.push_back('\\');
        }
        escaped.push_back(c);
    }
    return escaped;
}

bool containsWord(const std::string& sql, const std::string& word) {
    return std::regex_search(sql, std::regex("\\b" + regexEscape(word) + "\\b", std::regex::icase));
}

std::string selectProjection(const std::string& sql) {
    static const std::regex select_from(
        "\\bselect\\b([\\s\\S]*?)\\bfrom\\b", std::regex::icase);
    std::smatch match;
    if (std::regex_search(sql, match, select_from) && match.size() > 1) {
        return match[1].str();
    }
    return {};
}

bool hasWildcardProjection(const std::string& projection) {
    std::string cleaned = std::regex_replace(
        projection,
        std::regex("^\\s*(?:distinct|all)\\s+", std::regex::icase),
        "");
    cleaned = std::regex_replace(
        cleaned,
        std::regex("\\bcount\\s*\\(\\s*\\*\\s*\\)", std::regex::icase),
        "count(?)");
    const std::regex wildcard_token(
        "(^|,)\\s*(?:[a-z_][a-z0-9_$]*\\s*\\.\\s*)?\\*", std::regex::icase);
    return std::regex_search(cleaned, wildcard_token);
}

bool referencesTable(const std::string& sql, const std::string& table_pattern) {
    if (table_pattern.empty()) {
        return false;
    }
    return std::regex_search(
        sql,
        std::regex("\\b(?:" + table_pattern + ")\\b", std::regex::icase));
}

} // namespace

Guardrail::Guardrail(const Config& config) : config_(config) {}

GuardrailDecision Guardrail::evaluate(const std::string& sql, const std::string& fingerprint) const {
    Fingerprinter fingerprinter;
    const std::string normalized = fingerprinter.normalize(sql);

    if (normalized.empty() || normalized == ";") {
        return GuardrailDecision::allow();
    }

    if (std::find(config_.pii_allowlist_fingerprints.begin(),
                  config_.pii_allowlist_fingerprints.end(),
                  fingerprint) != config_.pii_allowlist_fingerprints.end()) {
        return GuardrailDecision::allow();
    }

    const bool wildcard_pii = hasWildcardPiiProjection(normalized);
    const bool explicit_pii = containsSensitiveColumn(normalized);
    if (std::regex_search(normalized, std::regex("\\bselect\\b")) &&
        explicit_pii && !isSafelyAggregated(normalized)) {
        return GuardrailDecision::block(
            "42501",
            "QueryShield Guardrail: Blocked PII column access",
            "PII");
    }

    if (hasUnboundedProtectedScan(normalized)) {
        return GuardrailDecision::block(
            "54000",
            "QueryShield Guardrail: Blocked unbounded full-table scan",
            "FULL_SCAN");
    }

    // A bounded wildcard still projects every PII column from a PII table.
    if (std::regex_search(normalized, std::regex("\\bselect\\b")) && wildcard_pii) {
        return GuardrailDecision::block(
            "42501",
            "QueryShield Guardrail: Blocked PII column access",
            "PII");
    }

    if (hasUnscopedWrite(normalized)) {
        return GuardrailDecision::block(
            "42501",
            "QueryShield Guardrail: Blocked unscoped DELETE/UPDATE",
            "DESTRUCTIVE");
    }

    return GuardrailDecision::allow();
}

GuardrailDecision Guardrail::fromCachedReason(const std::string& cached) const {
    if (cached == "ALLOW") {
        return GuardrailDecision::allow();
    }
    if (cached == "BLOCK:PII") {
        return GuardrailDecision::block(
            "42501",
            "QueryShield Guardrail: Blocked PII column access",
            "PII");
    }
    if (cached == "BLOCK:FULL_SCAN") {
        return GuardrailDecision::block(
            "54000",
            "QueryShield Guardrail: Blocked unbounded full-table scan",
            "FULL_SCAN");
    }
    if (cached == "BLOCK:DESTRUCTIVE") {
        return GuardrailDecision::block(
            "42501",
            "QueryShield Guardrail: Blocked unscoped DELETE/UPDATE",
            "DESTRUCTIVE");
    }
    return GuardrailDecision::allow();
}

bool Guardrail::containsSensitiveColumn(const std::string& normalized_sql) const {
    for (const auto& column : config_.pii_columns) {
        if (containsWord(normalized_sql, column)) {
            return true;
        }
    }
    return false;
}

bool Guardrail::hasWildcardPiiProjection(const std::string& normalized_sql) const {
    std::string table_pattern;
    for (const auto& table : config_.pii_tables) {
        if (!table_pattern.empty()) {
            table_pattern += "|";
        }
        table_pattern += regexEscape(table);
    }
    if (table_pattern.empty()) {
        return false;
    }

    return hasWildcardProjection(selectProjection(normalized_sql)) &&
           referencesTable(normalized_sql, table_pattern);
}

bool Guardrail::isSafelyAggregated(const std::string& normalized_sql) const {
    std::string without_safe_expressions = normalized_sql;
    for (const auto& column : config_.pii_columns) {
        const std::regex safe_aggregate(
            "\\bcount\\s*\\(\\s*(?:distinct\\s+)?" + regexEscape(column) + "\\s*\\)",
            std::regex::icase);
        without_safe_expressions = std::regex_replace(
            without_safe_expressions, safe_aggregate, "count(?)");

        for (const auto& function : config_.pii_mask_functions) {
            const std::regex safe_mask(
                "\\b" + regexEscape(function) + "\\s*\\(\\s*" + regexEscape(column) + "\\s*\\)",
                std::regex::icase);
            without_safe_expressions = std::regex_replace(
                without_safe_expressions, safe_mask, "masked(?)");
        }
    }
    for (const auto& column : config_.pii_columns) {
        if (containsWord(without_safe_expressions, column)) {
            return false;
        }
    }
    return true;
}

bool Guardrail::hasUnboundedProtectedScan(const std::string& normalized_sql) const {
    if (std::regex_search(normalized_sql, std::regex("\\bwhere\\b")) ||
        std::regex_search(normalized_sql, std::regex("\\blimit\\b"))) {
        return false;
    }

    std::string table_pattern;
    for (const auto& table : config_.protected_tables) {
        if (!table_pattern.empty()) {
            table_pattern += "|";
        }
        table_pattern += regexEscape(table);
    }
    if (table_pattern.empty()) {
        return false;
    }

    return hasWildcardProjection(selectProjection(normalized_sql)) &&
           referencesTable(normalized_sql, table_pattern);
}

bool Guardrail::hasUnscopedWrite(const std::string& normalized_sql) const {
    const bool has_where = std::regex_search(normalized_sql, std::regex("\\bwhere\\b"));
    if (has_where) {
        return false;
    }

    const std::regex delete_statement(
        "\\bdelete\\s+from\\s+(?:[a-z_][a-z0-9_$]*\\s*\\.\\s*)?[a-z_][a-z0-9_$]*",
        std::regex::icase);
    const std::regex update_statement(
        "\\bupdate\\s+(?:[a-z_][a-z0-9_$]*\\s*\\.\\s*)?[a-z_][a-z0-9_$]*\\s+set\\b",
        std::regex::icase);
    return std::regex_search(normalized_sql, delete_statement) ||
           std::regex_search(normalized_sql, update_statement);
}

} // namespace queryshield