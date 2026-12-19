#include "wire_protocol.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstddef>
#include <cstring>
#include <iomanip>
#include <sstream>

#include <sys/socket.h>
#include <unistd.h>

namespace queryshield::wire {
namespace {

std::size_t cstringEnd(const std::vector<uint8_t>& payload, std::size_t offset) {
    const auto begin = payload.begin() + static_cast<std::ptrdiff_t>(offset);
    const auto end = std::find(begin, payload.end(), static_cast<uint8_t>(0));
    return static_cast<std::size_t>(std::distance(payload.begin(), end));
}

} // namespace

uint32_t readUInt32BE(const uint8_t* bytes) {
    return (static_cast<uint32_t>(bytes[0]) << 24U) |
           (static_cast<uint32_t>(bytes[1]) << 16U) |
           (static_cast<uint32_t>(bytes[2]) << 8U) |
           static_cast<uint32_t>(bytes[3]);
}

void appendUInt32BE(std::vector<uint8_t>& output, uint32_t value) {
    output.push_back(static_cast<uint8_t>((value >> 24U) & 0xffU));
    output.push_back(static_cast<uint8_t>((value >> 16U) & 0xffU));
    output.push_back(static_cast<uint8_t>((value >> 8U) & 0xffU));
    output.push_back(static_cast<uint8_t>(value & 0xffU));
}

bool readExact(int fd, void* buffer, std::size_t length) {
    auto* destination = static_cast<uint8_t*>(buffer);
    std::size_t offset = 0;
    while (offset < length) {
        const ssize_t received = ::read(fd, destination + offset, length - offset);
        if (received > 0) {
            offset += static_cast<std::size_t>(received);
            continue;
        }
        if (received == 0) {
            return false;
        }
        if (errno == EINTR) {
            continue;
        }
        return false;
    }
    return true;
}

bool writeAll(int fd, const void* buffer, std::size_t length) {
    const auto* source = static_cast<const uint8_t*>(buffer);
    std::size_t offset = 0;
    while (offset < length) {
        const ssize_t sent = ::send(fd, source + offset, length - offset, MSG_NOSIGNAL);
        if (sent > 0) {
            offset += static_cast<std::size_t>(sent);
            continue;
        }
        if (sent < 0 && errno == EINTR) {
            continue;
        }
        return false;
    }
    return true;
}

bool writeFrame(int fd, char type, const std::vector<uint8_t>& payload) {
    std::vector<uint8_t> frame;
    frame.reserve(payload.size() + 5);
    frame.push_back(static_cast<uint8_t>(type));
    appendUInt32BE(frame, static_cast<uint32_t>(payload.size() + 4));
    frame.insert(frame.end(), payload.begin(), payload.end());
    return writeAll(fd, frame.data(), frame.size());
}

bool writeFrame(int fd, char type, const std::string& payload) {
    std::vector<uint8_t> bytes(payload.begin(), payload.end());
    return writeFrame(fd, type, bytes);
}

bool readStartupPacket(int fd, std::vector<uint8_t>& packet, uint32_t& code) {
    uint8_t length_bytes[4];
    if (!readExact(fd, length_bytes, sizeof(length_bytes))) {
        return false;
    }
    const uint32_t length = readUInt32BE(length_bytes);
    if (length < 8 || length > kMaxMessageBytes) {
        return false;
    }

    packet.resize(length);
    std::memcpy(packet.data(), length_bytes, sizeof(length_bytes));
    if (!readExact(fd, packet.data() + 4, length - 4)) {
        return false;
    }
    code = readUInt32BE(packet.data() + 4);
    return true;
}

bool forwardStartupPacket(int fd, const std::vector<uint8_t>& packet) {
    return writeAll(fd, packet.data(), packet.size());
}

bool popFrame(std::vector<uint8_t>& buffer, Frame& frame, std::string& error) {
    if (buffer.size() < 5) {
        return false;
    }

    const uint32_t length = readUInt32BE(buffer.data() + 1);
    if (length < 4 || length > kMaxMessageBytes) {
        error = "Invalid PostgreSQL frame length: " + std::to_string(length);
        return false;
    }

    const std::size_t total_size = static_cast<std::size_t>(length) + 1;
    if (buffer.size() < total_size) {
        return false;
    }

    frame.type = static_cast<char>(buffer[0]);
    frame.payload.assign(buffer.begin() + 5, buffer.begin() + static_cast<std::ptrdiff_t>(total_size));
    buffer.erase(buffer.begin(), buffer.begin() + static_cast<std::ptrdiff_t>(total_size));
    return true;
}

std::string payloadCString(const std::vector<uint8_t>& payload, std::size_t offset) {
    if (offset >= payload.size()) {
        return {};
    }
    const std::size_t end = cstringEnd(payload, offset);
    return std::string(payload.begin() + static_cast<std::ptrdiff_t>(offset),
                       payload.begin() + static_cast<std::ptrdiff_t>(end));
}

bool parseParseMessage(const std::vector<uint8_t>& payload, std::string& statement, std::string& sql) {
    if (payload.empty()) {
        return false;
    }
    const std::size_t statement_end = cstringEnd(payload, 0);
    if (statement_end >= payload.size()) {
        return false;
    }
    statement = payloadCString(payload, 0);
    sql = payloadCString(payload, statement_end + 1);
    return true;
}

bool parseBindMessage(const std::vector<uint8_t>& payload, std::string& portal, std::string& statement) {
    if (payload.empty()) {
        return false;
    }
    const std::size_t portal_end = cstringEnd(payload, 0);
    if (portal_end >= payload.size()) {
        return false;
    }
    portal = payloadCString(payload, 0);
    statement = payloadCString(payload, portal_end + 1);
    return true;
}

std::vector<uint8_t> errorResponse(const std::string& sqlstate, const std::string& message) {
    std::vector<uint8_t> payload;
    auto addField = [&payload](char code, const std::string& value) {
        payload.push_back(static_cast<uint8_t>(code));
        payload.insert(payload.end(), value.begin(), value.end());
        payload.push_back(0);
    };

    addField('S', "ERROR");
    addField('V', "ERROR");
    addField('C', sqlstate);
    addField('M', message);
    payload.push_back(0);
    return payload;
}

std::vector<uint8_t> readyForQuery() {
    return std::vector<uint8_t>{static_cast<uint8_t>('I')};
}

std::string jsonEscape(const std::string& value) {
    std::ostringstream escaped;
    for (const unsigned char c : value) {
        switch (c) {
            case '"': escaped << "\\\""; break;
            case '\\': escaped << "\\\\"; break;
            case '\b': escaped << "\\b"; break;
            case '\f': escaped << "\\f"; break;
            case '\n': escaped << "\\n"; break;
            case '\r': escaped << "\\r"; break;
            case '\t': escaped << "\\t"; break;
            default:
                if (c < 0x20U) {
                    escaped << "\\u" << std::hex << std::setw(4) << std::setfill('0')
                            << static_cast<unsigned int>(c) << std::dec;
                } else {
                    escaped << static_cast<char>(c);
                }
        }
    }
    return escaped.str();
}

std::string lowercase(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return value;
}

} // namespace queryshield::wire