#include "deck/zip.h"

#include <array>

namespace puffy::zip {

namespace {

void put16(std::string& out, uint16_t value) {
    out += static_cast<char>(value & 0xFF);
    out += static_cast<char>(value >> 8);
}

void put32(std::string& out, uint32_t value) {
    put16(out, static_cast<uint16_t>(value & 0xFFFF));
    put16(out, static_cast<uint16_t>(value >> 16));
}

uint16_t get16(const std::string& in, size_t at) {
    return static_cast<uint16_t>(static_cast<uint8_t>(in[at]) | static_cast<uint8_t>(in[at + 1]) << 8);
}

uint32_t get32(const std::string& in, size_t at) { return get16(in, at) | static_cast<uint32_t>(get16(in, at + 2)) << 16; }

// 1 January 2026, 00:00, in DOS form. A fixed time keeps the output the same for the same input.
constexpr uint16_t dosTime = 0;
constexpr uint16_t dosDate = ((2026 - 1980) << 9) | (1 << 5) | 1;
// Bit 11: names are UTF-8.
constexpr uint16_t utf8Flag = 1 << 11;

}  // namespace

uint32_t crc32(const std::string& data) {
    static const auto table = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[i] = c;
        }
        return t;
    }();
    uint32_t crc = 0xFFFFFFFFu;
    for (const char c : data) crc = table[(crc ^ static_cast<uint8_t>(c)) & 0xFF] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

std::string archive(const std::vector<Entry>& entries) {
    std::string out;
    std::string directory;
    for (const auto& entry : entries) {
        const auto offset = static_cast<uint32_t>(out.size());
        const uint32_t crc = crc32(entry.data);
        const auto size = static_cast<uint32_t>(entry.data.size());
        const auto nameLength = static_cast<uint16_t>(entry.name.size());

        put32(out, 0x04034b50);
        put16(out, 20);  // version needed
        put16(out, utf8Flag);
        put16(out, 0);  // stored
        put16(out, dosTime);
        put16(out, dosDate);
        put32(out, crc);
        put32(out, size);
        put32(out, size);
        put16(out, nameLength);
        put16(out, 0);
        out += entry.name;
        out += entry.data;

        put32(directory, 0x02014b50);
        put16(directory, 20);  // made by
        put16(directory, 20);
        put16(directory, utf8Flag);
        put16(directory, 0);
        put16(directory, dosTime);
        put16(directory, dosDate);
        put32(directory, crc);
        put32(directory, size);
        put32(directory, size);
        put16(directory, nameLength);
        put16(directory, 0);  // extra
        put16(directory, 0);  // comment
        put16(directory, 0);  // disk
        put16(directory, 0);  // internal attributes
        put32(directory, entry.name.ends_with('/') ? 0x10 : 0);  // folder attribute
        put32(directory, offset);
        directory += entry.name;
    }
    const auto directoryOffset = static_cast<uint32_t>(out.size());
    out += directory;
    put32(out, 0x06054b50);
    put16(out, 0);
    put16(out, 0);
    put16(out, static_cast<uint16_t>(entries.size()));
    put16(out, static_cast<uint16_t>(entries.size()));
    put32(out, static_cast<uint32_t>(directory.size()));
    put32(out, directoryOffset);
    put16(out, 0);
    return out;
}

std::vector<Entry> read(const std::string& archive) {
    std::vector<Entry> entries;
    if (archive.size() < 22) return {};
    const size_t end = archive.size() - 22;
    if (get32(archive, end) != 0x06054b50) return {};
    const uint16_t count = get16(archive, end + 10);
    size_t at = get32(archive, end + 16);
    for (uint16_t i = 0; i < count; ++i) {
        if (at + 46 > archive.size() || get32(archive, at) != 0x02014b50) return {};
        if (get16(archive, at + 10) != 0) return {};  // compressed
        const uint32_t size = get32(archive, at + 20);
        const uint16_t nameLength = get16(archive, at + 28);
        const uint16_t extra = get16(archive, at + 30);
        const uint16_t comment = get16(archive, at + 32);
        const uint32_t local = get32(archive, at + 42);
        if (at + 46 + nameLength > archive.size()) return {};
        Entry entry{archive.substr(at + 46, nameLength), {}};
        if (local + 30 > archive.size()) return {};
        const size_t data = local + 30 + get16(archive, local + 26) + get16(archive, local + 28);
        if (data + size > archive.size()) return {};
        entry.data = archive.substr(data, size);
        if (crc32(entry.data) != get32(archive, at + 16)) return {};
        entries.push_back(std::move(entry));
        at += 46 + nameLength + extra + comment;
    }
    return entries;
}

}  // namespace puffy::zip
