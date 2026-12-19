#pragma once

#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

namespace queryshield::wire {

constexpr std::size_t kMaxMessageBytes = 64U * 1024U * 1024U;
constexpr uint32_t kSslRequestCode = 80877103U;
constexpr uint32_t kGssEncryptionRequestCode = 80877104U;
constexpr uint32_t kCancelRequestCode = 80877102U;
constexpr uint32_t kProtocolVersion3 = 196608U;

struct Frame {
    char type = 0;
    std::vector<uint8_t> payload;
};

uint32_t readUInt32BE(const uint8_t* bytes);
void appendUInt32BE(std::vector<uint8_t>& output, uint32_t value);

bool readExact(int fd, void* buffer, std::size_t length);
bool writeAll(int fd, const void* buffer, std::size_t length);
bool writeFrame(int fd, char type, const std::vector<uint8_t>& payload);
bool writeFrame(int fd, char type, const std::string& payload);

bool readStartupPacket(int fd, std::vector<uint8_t>& packet, uint32_t& code);
bool forwardStartupPacket(int fd, const std::vector<uint8_t>& packet);

bool popFrame(std::vector<uint8_t>& buffer, Frame& frame, std::string& error);

std::string payloadCString(const std::vector<uint8_t>& payload, std::size_t offset = 0);
bool parseParseMessage(const std::vector<uint8_t>& payload, std::string& statement, std::string& sql);
bool parseBindMessage(const std::vector<uint8_t>& payload, std::string& portal, std::string& statement);

std::vector<uint8_t> errorResponse(const std::string& sqlstate, const std::string& message);
std::vector<uint8_t> readyForQuery();
std::string jsonEscape(const std::string& value);
std::string lowercase(std::string value);

} // namespace queryshield::wire