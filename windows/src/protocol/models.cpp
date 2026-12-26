#include "protocol/models.h"

#include <cmath>

namespace puffy {

PeakState peakState(uint8_t code) {
    return code <= static_cast<uint8_t>(PeakState::pairing) ? static_cast<PeakState>(code) : PeakState::unknown;
}

bool isHeating(PeakState state) { return state == PeakState::preheating || state == PeakState::active; }

bool canStartHeating(PeakState state) {
    switch (state) {
    case PeakState::sleep:
    case PeakState::idle:
    case PeakState::choosingTemperature:
    case PeakState::showingVersion:
    case PeakState::showingBattery:
        return true;
    default:
        return false;
    }
}

const char* name(PeakState state) {
    switch (state) {
    case PeakState::startingMemory:
    case PeakState::startingVersion:
    case PeakState::startingBattery: return "starting";
    case PeakState::off: return "off";
    case PeakState::sleep: return "asleep";
    case PeakState::idle: return "idle";
    case PeakState::choosingTemperature: return "choosing a profile";
    case PeakState::preheating: return "preheating";
    case PeakState::active: return "heating";
    case PeakState::fading: return "cooling down";
    case PeakState::showingVersion: return "showing its version";
    case PeakState::showingBattery: return "showing its battery";
    case PeakState::factoryTest: return "in factory test";
    case PeakState::pairing: return "pairing";
    default: return "unknown";
    }
}

std::optional<ModeCommand> modeCommand(uint8_t code) {
    switch (code) {
    case 0: case 1: case 2: case 7: case 8: return static_cast<ModeCommand>(code);
    default: return std::nullopt;
    }
}

Chamber chamber(uint8_t code) {
    return code <= static_cast<uint8_t>(Chamber::threeD) ? static_cast<Chamber>(code) : Chamber::unknown;
}

const char* name(Chamber chamber) {
    switch (chamber) {
    case Chamber::none: return "none";
    case Chamber::classic: return "classic";
    case Chamber::xl: return "XL";
    case Chamber::threeD: return "3D";
    default: return "unknown";
    }
}

ChargeState chargeState(uint8_t code) {
    return code <= static_cast<uint8_t>(ChargeState::notCharging) ? static_cast<ChargeState>(code)
                                                                   : ChargeState::unknown;
}

ChargeSource chargeSource(uint8_t code) {
    return code <= static_cast<uint8_t>(ChargeSource::none) ? static_cast<ChargeSource>(code) : ChargeSource::unknown;
}

std::optional<LightColor::Animation> animation(uint8_t code) {
    switch (code) {
    case 0: case 1: case 5: case 6: case 7: case 21: return static_cast<LightColor::Animation>(code);
    default: return std::nullopt;
    }
}

std::optional<LightColor> LightColor::fromWire(const Bytes& wire) {
    if (wire.size() != 8 || wire[3] != 0) return std::nullopt;
    return LightColor{wire[0], wire[1], wire[2], puffy::animation(wire[4]).value_or(Animation::unchanged)};
}

Bytes LightColor::wire() const { return {red, green, blue, 0, static_cast<uint8_t>(animation), 0, 0, 0}; }

LightColor LightColor::readableOnBlack() const {
    LightColor color = *this;
    for (int step = 0; step <= 10; ++step) {
        const double amount = step / 10.0;
        auto mix = [amount](uint8_t channel) {
            const double value = channel;
            return static_cast<uint8_t>(std::lround(value + (255 - value) * amount));
        };
        color = LightColor{mix(red), mix(green), mix(blue), animation};
        if (color.luminance() >= 0.2) break;
    }
    return color;
}

double LightColor::luminance() const {
    auto linear = [](uint8_t channel) {
        const double value = channel / 255.0;
        return value <= 0.04045 ? value / 12.92 : std::pow((value + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * linear(red) + 0.7152 * linear(green) + 0.0722 * linear(blue);
}

std::string firmwareLetters(uint32_t version) {
    static constexpr char alphabet[] = "ABCDEFGHJKMNPRTUVWXYZ";
    constexpr uint32_t size = sizeof(alphabet) - 1;
    std::string letters;
    uint32_t rest = version;
    while (rest > 0) {
        rest -= 1;
        letters.insert(letters.begin(), alphabet[rest % size]);
        rest /= size;
    }
    return letters;
}

}  // namespace puffy
