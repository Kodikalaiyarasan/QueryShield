#include "fingerprinter.hpp"

#include <cctype>
#include <iomanip>
#include <sstream>

#include <openssl/sha.h>

namespace queryshield {
namespace {

bool isIdentifierChar(unsigned char c) {
    return std::isalnum(c) != 0 || c == '_' || c == '$';
}

bool startsDollarQuote(const std::string& sql, std::size_t position, std::size_t& delimiter_end) {
    if (sql[position] != '$') {
        return false;
    }
    const std::size_t closing_dollar = sql.find('$', position + 1);
    if (closing_dollar == std::string::npos) {
        return false;
    }
    for (std::size_t i = position + 1; i < closing_dollar; ++i) {
        const unsigned char c = static_cast<unsigned char>(sql[i]);
        if (!(std::isalnum(c) != 0 || c == '_')) {
            return false;
        }
    }
    delimiter_end = closing_dollar;
    return true;
}

} // namespace

std::string Fingerprinter::normalize(const std::string& sql) const {
    std::string output;
    output.reserve(sql.size());

    auto appendSpace = [&output]() {
        if (!output.empty() && output.back() != ' ') {
            output.push_back(' ');
        }
    };

    std::size_t i = 0;
    while (i < sql.size()) {
        const unsigned char current = static_cast<unsigned char>(sql[i]);

        if (i + 1 < sql.size() && sql[i] == '-' && sql[i + 1] == '-') {
            i += 2;
            while (i < sql.size() && sql[i] != '\n' && sql[i] != '\r') {
                ++i;
            }
            appendSpace();
            continue;
        }

        if (i + 1 < sql.size() && sql[i] == '/' && sql[i + 1] == '*') {
            i += 2;
            int depth = 1;
            while (i < sql.size() && depth > 0) {
                if (i + 1 < sql.size() && sql[i] == '/' && sql[i + 1] == '*') {
                    ++depth;
                    i += 2;
                } else if (i + 1 < sql.size() && sql[i] == '*' && sql[i + 1] == '/') {
                    --depth;
                    i += 2;
                } else {
                    ++i;
                }
            }
            appendSpace();
            continue;
        }

        if (std::isspace(current) != 0) {
            appendSpace();
            ++i;
            continue;
        }

        // PostgreSQL escape strings (E'...') are one literal, not an identifier
        // followed by a literal.
        if ((current == 'e' || current == 'E') && i + 1 < sql.size() && sql[i + 1] == '\'' &&
            (i == 0 || !isIdentifierChar(static_cast<unsigned char>(sql[i - 1])))) {
            i += 2;
            while (i < sql.size()) {
                if (sql[i] == '\\' && i + 1 < sql.size()) {
                    i += 2;
                } else if (sql[i] == '\'') {
                    if (i + 1 < sql.size() && sql[i + 1] == '\'') {
                        i += 2;
                    } else {
                        ++i;
                        break;
                    }
                } else {
                    ++i;
                }
            }
            output.push_back('?');
            continue;
        }

        if (current == '\'') {
            ++i;
            while (i < sql.size()) {
                if (sql[i] == '\'') {
                    if (i + 1 < sql.size() && sql[i + 1] == '\'') {
                        i += 2;
                    } else {
                        ++i;
                        break;
                    }
                } else {
                    ++i;
                }
            }
            output.push_back('?');
            continue;
        }

        if (current == '$') {
            std::size_t delimiter_end = 0;
            if (startsDollarQuote(sql, i, delimiter_end)) {
                const std::string delimiter = sql.substr(i, delimiter_end - i + 1);
                const std::size_t content_start = delimiter_end + 1;
                const std::size_t closing = sql.find(delimiter, content_start);
                output.push_back('?');
                if (closing == std::string::npos) {
                    break;
                }
                i = closing + delimiter.size();
                continue;
            }
            if (i + 1 < sql.size() && std::isdigit(static_cast<unsigned char>(sql[i + 1])) != 0) {
                i += 2;
                while (i < sql.size() && std::isdigit(static_cast<unsigned char>(sql[i])) != 0) {
                    ++i;
                }
                output.push_back('?');
                continue;
            }
        }

        if (std::isdigit(current) != 0 &&
            (i == 0 || !isIdentifierChar(static_cast<unsigned char>(sql[i - 1])))) {
            bool has_digits = false;
            while (i < sql.size() && std::isdigit(static_cast<unsigned char>(sql[i])) != 0) {
                has_digits = true;
                ++i;
            }
            if (i < sql.size() && sql[i] == '.') {
                ++i;
                while (i < sql.size() && std::isdigit(static_cast<unsigned char>(sql[i])) != 0) {
                    has_digits = true;
                    ++i;
                }
            }
            if (has_digits && i < sql.size() && (sql[i] == 'e' || sql[i] == 'E')) {
                std::size_t exponent = i + 1;
                if (exponent < sql.size() && (sql[exponent] == '+' || sql[exponent] == '-')) {
                    ++exponent;
                }
                const std::size_t exponent_digits = exponent;
                while (exponent < sql.size() && std::isdigit(static_cast<unsigned char>(sql[exponent])) != 0) {
                    ++exponent;
                }
                if (exponent != exponent_digits) {
                    i = exponent;
                }
            }
            output.push_back('?');
            continue;
        }

        if (current == '"') {
            output.push_back('"');
            ++i;
            while (i < sql.size()) {
                output.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(sql[i]))));
                if (sql[i] == '"') {
                    if (i + 1 < sql.size() && sql[i + 1] == '"') {
                        output.push_back('"');
                        i += 2;
                    } else {
                        ++i;
                        break;
                    }
                } else {
                    ++i;
                }
            }
            continue;
        }

        output.push_back(static_cast<char>(std::tolower(current)));
        ++i;
    }

    if (!output.empty() && output.back() == ' ') {
        output.pop_back();
    }
    return output;
}

std::string Fingerprinter::sha256Hex(const std::string& value) {
    unsigned char digest[SHA256_DIGEST_LENGTH];
    SHA256(reinterpret_cast<const unsigned char*>(value.data()), value.size(), digest);

    std::ostringstream result;
    result << std::hex << std::setfill('0');
    for (const unsigned char byte : digest) {
        result << std::setw(2) << static_cast<unsigned int>(byte);
    }
    return result.str();
}

std::string Fingerprinter::fingerprint(const std::string& sql) const {
    return sha256Hex(normalize(sql));
}

} // namespace queryshield