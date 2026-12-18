#include "protocol/cbor.h"

namespace puffy {

Cbor Cbor::integer(uint64_t value) {
    Cbor item;
    item.kind = Kind::integer;
    item.integerValue = value;
    return item;
}

Cbor Cbor::bytes(Bytes value) {
    Cbor item;
    item.kind = Kind::bytes;
    item.bytesValue = std::move(value);
    return item;
}

Cbor Cbor::text(std::string value) {
    Cbor item;
    item.kind = Kind::text;
    item.textValue = std::move(value);
    return item;
}

Cbor Cbor::array(std::vector<Cbor> items) {
    Cbor item;
    item.kind = Kind::array;
    item.items = std::move(items);
    return item;
}

Cbor Cbor::map(std::vector<std::pair<std::string, Cbor>> entries) {
    Cbor item;
    item.kind = Kind::map;
    for (auto& [key, value] : entries) {
        item.keys.push_back(std::move(key));
        item.items.push_back(std::move(value));
    }
    return item;
}

std::optional<uint64_t> Cbor::asInteger() const {
    if (kind != Kind::integer) return std::nullopt;
    return integerValue;
}

const Cbor* Cbor::find(std::string_view key) const {
    if (kind != Kind::map) return nullptr;
    for (size_t i = 0; i < keys.size(); ++i) {
        if (keys[i] == key) return &items[i];
    }
    return nullptr;
}

// MARK: Encoding

namespace {

void head(Bytes& out, uint8_t major, uint64_t value) {
    const auto type = static_cast<uint8_t>(major << 5);
    auto bigEndian = [&out](uint64_t bits, int size) {
        for (int i = size - 1; i >= 0; --i) out.push_back(static_cast<uint8_t>(bits >> (8 * i)));
    };
    if (value < 24) {
        out.push_back(static_cast<uint8_t>(type | value));
    } else if (value <= 0xff) {
        out.push_back(type | 24);
        bigEndian(value, 1);
    } else if (value <= 0xffff) {
        out.push_back(type | 25);
        bigEndian(value, 2);
    } else if (value <= 0xffffffff) {
        out.push_back(type | 26);
        bigEndian(value, 4);
    } else {
        out.push_back(type | 27);
        bigEndian(value, 8);
    }
}

void encode(const Cbor& item, Bytes& out) {
    switch (item.kind) {
    case Cbor::Kind::integer:
        head(out, 0, item.integerValue);
        break;
    case Cbor::Kind::bytes:
        head(out, 2, item.bytesValue.size());
        append(out, item.bytesValue);
        break;
    case Cbor::Kind::text:
        head(out, 3, item.textValue.size());
        append(out, bytesOf(item.textValue));
        break;
    case Cbor::Kind::array:
        head(out, 4, item.items.size());
        for (const auto& child : item.items) encode(child, out);
        break;
    case Cbor::Kind::map:
        head(out, 5, item.keys.size());
        for (size_t i = 0; i < item.keys.size(); ++i) {
            encode(Cbor::text(item.keys[i]), out);
            encode(item.items[i], out);
        }
        break;
    case Cbor::Kind::other:
        out.push_back(0xf6);
        break;
    }
}

// MARK: Decoding

struct Reader {
    const Bytes& bytes;
    size_t position = 0;

    bool take(uint64_t count, Bytes* into) {
        if (count > bytes.size() - position) return false;
        const auto start = bytes.begin() + static_cast<std::ptrdiff_t>(position);
        if (into) into->assign(start, start + static_cast<std::ptrdiff_t>(count));
        position += static_cast<size_t>(count);
        return true;
    }

    std::optional<Cbor> item(int depth) {
        Bytes first;
        if (depth >= 8 || !take(1, &first)) return std::nullopt;
        const uint8_t info = first[0] & 0x1f;
        uint64_t value = info;
        if (info >= 24) {
            Bytes extra;
            if (info > 27 || !take(uint64_t{1} << (info - 24), &extra)) return std::nullopt;
            value = 0;
            for (uint8_t byte : extra) value = value << 8 | byte;
        }
        switch (first[0] >> 5) {
        case 0:
            return Cbor::integer(value);
        case 2: {
            Bytes data;
            if (!take(value, &data)) return std::nullopt;
            return Cbor::bytes(std::move(data));
        }
        case 3: {
            Bytes data;
            if (!take(value, &data)) return std::nullopt;
            return Cbor::text(std::string(data.begin(), data.end()));
        }
        case 4: {
            if (value > bytes.size()) return std::nullopt;
            std::vector<Cbor> items;
            for (uint64_t i = 0; i < value; ++i) {
                auto next = item(depth + 1);
                if (!next) return std::nullopt;
                items.push_back(std::move(*next));
            }
            return Cbor::array(std::move(items));
        }
        case 5: {
            if (value > bytes.size()) return std::nullopt;
            std::vector<std::pair<std::string, Cbor>> entries;
            for (uint64_t i = 0; i < value; ++i) {
                auto key = item(depth + 1);
                if (!key) return std::nullopt;
                auto next = item(depth + 1);
                if (!next) return std::nullopt;
                if (key->kind == Cbor::Kind::text) entries.emplace_back(std::move(key->textValue), std::move(*next));
            }
            return Cbor::map(std::move(entries));
        }
        case 6:
            return item(depth + 1);
        default:
            return Cbor{};
        }
    }
};

}  // namespace

Bytes Cbor::encoded() const {
    Bytes out;
    encode(*this, out);
    return out;
}

std::optional<Cbor> Cbor::decode(const Bytes& data) {
    Reader reader{data};
    return reader.item(0);
}

Bytes Cbor::lamp(
    uint8_t animation, const Bytes& colors, uint8_t steps, uint8_t turns, uint8_t speed,
    const std::vector<uint32_t>& offsets, uint64_t length) {
    std::vector<Cbor> offsetItems;
    for (uint32_t offset : offsets) offsetItems.push_back(integer(offset));
    Cbor param = map({
        {"anim", integer(animation)},
        {"color", bytes(colors)},
        {"plNum", integer(steps)},
        {"speed", integer(speed)},
        {"bright", integer(255)},
        {"offset", array(std::move(offsetItems))},
        {"plDenom", integer(turns)},
        {"colorLen", integer(length)},
    });
    return map({{"lamp", map({{"name", text("pikaled2")}, {"param", std::move(param)}})}}).encoded();
}

}  // namespace puffy
