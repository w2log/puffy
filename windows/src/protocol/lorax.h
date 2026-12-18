#pragma once

#include "protocol/bytes.h"

/// Framing for Lorax, the Peak Pro's request/reply protocol. Port of PuffyKit's Lorax.swift.
///
/// Request: sequence (u16 LE), opcode (u8), payload
/// Reply: sequence (u16 LE), status (u8, 0 = OK), data
namespace puffy::lorax {

enum class Opcode : uint8_t {
    getAccessSeed = 0x00,
    unlockAccess = 0x01,
    getLimits = 0x02,
    readShort = 0x10,
    writeShort = 0x11,
};

struct Reply {
    uint16_t sequence = 0;
    uint8_t status = 0;
    Bytes data;
    bool operator==(const Reply&) const = default;
};

/// Replace the whole value.
inline constexpr uint8_t truncate = 0x04;

Bytes frame(uint16_t sequence, Opcode opcode, const Bytes& payload = {});

std::optional<Reply> parseReply(const Bytes& bytes);

Bytes readPayload(std::string_view path, uint16_t maxLength, uint16_t offset = 0);

/// For long values, only the first part may replace what's there.
Bytes writePayload(std::string_view path, const Bytes& value, uint16_t offset = 0, bool replacing = true);

/// Answers the device's 16-byte challenge.
Bytes unlockToken(const Bytes& seed);

Bytes sha256(const Bytes& data);

}  // namespace puffy::lorax
