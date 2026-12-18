#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace puffy {

using Bytes = std::vector<uint8_t>;

template <class T>
Bytes littleEndian(T value) {
    static_assert(std::is_integral_v<T>);
    using U = std::make_unsigned_t<T>;
    const auto bits = static_cast<U>(value);
    Bytes out(sizeof(T));
    for (size_t i = 0; i < sizeof(T); ++i) out[i] = static_cast<uint8_t>(bits >> (8 * i));
    return out;
}

/// Nil when there are too few bytes. Extra bytes are ignored.
template <class T>
std::optional<T> readLittleEndian(const Bytes& data) {
    static_assert(std::is_integral_v<T>);
    using U = std::make_unsigned_t<T>;
    if (data.size() < sizeof(T)) return std::nullopt;
    U bits = 0;
    for (size_t i = 0; i < sizeof(T); ++i) bits = static_cast<U>(bits | (static_cast<U>(data[i]) << (8 * i)));
    return static_cast<T>(bits);
}

inline void append(Bytes& to, const Bytes& more) { to.insert(to.end(), more.begin(), more.end()); }

inline Bytes bytesOf(std::string_view text) { return Bytes(text.begin(), text.end()); }

inline std::string hex(const Bytes& data) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(data.size() * 2);
    for (uint8_t byte : data) {
        out += digits[byte >> 4];
        out += digits[byte & 0x0f];
    }
    return out;
}

}  // namespace puffy
