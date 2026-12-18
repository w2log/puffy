#include "protocol/lorax.h"

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <stdexcept>

namespace puffy::lorax {

namespace {
const Bytes unlockKey = {
    0x64, 0xc6, 0x45, 0x62, 0x56, 0xf2, 0x6f, 0x5b,
    0x1c, 0xa1, 0x27, 0x37, 0xa5, 0xdd, 0x71, 0xfb,
};
}  // namespace

Bytes frame(uint16_t sequence, Opcode opcode, const Bytes& payload) {
    Bytes out = littleEndian(sequence);
    out.push_back(static_cast<uint8_t>(opcode));
    append(out, payload);
    return out;
}

std::optional<Reply> parseReply(const Bytes& bytes) {
    if (bytes.size() < 3) return std::nullopt;
    return Reply{
        static_cast<uint16_t>(bytes[0] | (bytes[1] << 8)),
        bytes[2],
        Bytes(bytes.begin() + 3, bytes.end()),
    };
}

Bytes readPayload(std::string_view path, uint16_t maxLength, uint16_t offset) {
    Bytes out = littleEndian(offset);
    append(out, littleEndian(maxLength));
    append(out, bytesOf(path));
    return out;
}

Bytes writePayload(std::string_view path, const Bytes& value, uint16_t offset, bool replacing) {
    Bytes out = littleEndian(offset);
    out.push_back(replacing ? truncate : 0);
    append(out, bytesOf(path));
    out.push_back(0);
    append(out, value);
    return out;
}

Bytes unlockToken(const Bytes& seed) {
    Bytes input = unlockKey;
    input.insert(input.end(), seed.begin(), seed.begin() + static_cast<std::ptrdiff_t>(std::min<size_t>(16, seed.size())));
    Bytes hash = sha256(input);
    hash.resize(16);
    return hash;
}

Bytes sha256(const Bytes& data) {
    Bytes out(32);
    const NTSTATUS status = BCryptHash(
        BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, const_cast<PUCHAR>(data.data()), static_cast<ULONG>(data.size()),
        out.data(), static_cast<ULONG>(out.size()));
    if (!BCRYPT_SUCCESS(status)) throw std::runtime_error("SHA-256 failed");
    return out;
}

}  // namespace puffy::lorax
