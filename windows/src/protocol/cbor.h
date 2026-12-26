#pragma once

#include "protocol/bytes.h"

// The subset of CBOR that lights use.
namespace puffy {

struct Cbor {
    enum class Kind { integer, bytes, text, array, map, /** Negative numbers, floats, booleans and null. */ other };

    Kind kind = Kind::other;
    uint64_t integerValue = 0;
    Bytes bytesValue;
    std::string textValue;
    // Array items, or map values in the same order as `keys`.
    std::vector<Cbor> items;
    std::vector<std::string> keys;

    static Cbor integer(uint64_t value);
    static Cbor bytes(Bytes value);
    static Cbor text(std::string value);
    static Cbor array(std::vector<Cbor> items);
    static Cbor map(std::vector<std::pair<std::string, Cbor>> entries);

    std::optional<uint64_t> asInteger() const;
    const Cbor* find(std::string_view key) const;

    Bytes encoded() const;

    // Only reads the first item: the device leaves old bytes after it.
    static std::optional<Cbor> decode(const Bytes& data);

    static Bytes lamp(
        uint8_t animation, const Bytes& colors, uint8_t steps, uint8_t turns, uint8_t speed,
        const std::vector<uint32_t>& offsets, uint64_t length = 32);
};

}  // namespace puffy
