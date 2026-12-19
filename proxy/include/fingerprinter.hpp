#pragma once

#include <string>

namespace queryshield {

class Fingerprinter {
public:
    // Produces a stable SQL fingerprint input: lowercase, single-spaced SQL with
    // string, numeric, dollar-quoted, and positional literals replaced by '?'.
    std::string normalize(const std::string& sql) const;

    // Returns the lowercase SHA-256 hex digest of normalize(sql).
    std::string fingerprint(const std::string& sql) const;

    static std::string sha256Hex(const std::string& value);
};

} // namespace queryshield