#include "protocol/field.h"

#include <algorithm>
#include <bit>
#include <cmath>

namespace puffy {

Field<float> floatField(std::string path) {
    return Field<float>{
        std::move(path),
        [](const Bytes& data) -> std::optional<float> {
            const auto bits = readLittleEndian<uint32_t>(data);
            if (!bits) return std::nullopt;
            const float value = std::bit_cast<float>(*bits);
            if (!std::isfinite(value)) return std::nullopt;
            return value;
        },
        [](const float& value) { return littleEndian(std::bit_cast<uint32_t>(value)); },
    };
}

Field<std::string> textField(std::string path) {
    return Field<std::string>{
        std::move(path),
        [](const Bytes& data) -> std::optional<std::string> {
            const auto end = std::find(data.begin(), data.end(), uint8_t{0});
            return std::string(data.begin(), end);
        },
        [](const std::string& value) { return bytesOf(value); },
    };
}

Field<Bytes> bytesField(std::string path) {
    return Field<Bytes>{
        std::move(path),
        [](const Bytes& data) -> std::optional<Bytes> { return data; },
        [](const Bytes& value) { return value; },
    };
}

Field<LightColor> colorField(std::string path) {
    return Field<LightColor>{
        std::move(path),
        [](const Bytes& data) { return LightColor::fromWire(data); },
        [](const LightColor& value) { return value.wire(); },
    };
}

Field<ModeCommand> modeField(std::string path) {
    return Field<ModeCommand>{
        std::move(path),
        [](const Bytes& data) -> std::optional<ModeCommand> {
            if (data.empty()) return std::nullopt;
            return modeCommand(data[0]);
        },
        [](const ModeCommand& value) { return Bytes{static_cast<uint8_t>(value)}; },
    };
}

}  // namespace puffy
