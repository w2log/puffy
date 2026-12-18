#pragma once

#include "protocol/bytes.h"

/// Device values. Port of PuffyKit's Models.swift and Limits.swift.
namespace puffy {

enum class PeakState : uint8_t {
    startingMemory, startingVersion, startingBattery,
    off, sleep, idle, choosingTemperature,
    preheating, active, fading,
    showingVersion, showingBattery,
    factoryTest, pairing,
    unknown = 255,
};

PeakState peakState(uint8_t code);
bool isHeating(PeakState state);
bool canStartHeating(PeakState state);
const char* name(PeakState state);

enum class ModeCommand : uint8_t {
    off = 0,
    sleep = 1,
    idle = 2,
    startHeating = 7,
    abortHeating = 8,
};

std::optional<ModeCommand> modeCommand(uint8_t code);

enum class Chamber : uint8_t { none, classic, xl, threeD, unknown = 255 };

Chamber chamber(uint8_t code);
const char* name(Chamber chamber);

enum class ChargeState : uint8_t { charging, toppingUp, full, pausedForTemperature, notCharging, unknown = 255 };

ChargeState chargeState(uint8_t code);

struct LightColor {
    enum class Animation : uint8_t {
        unchanged = 0,
        steady = 1,
        breathing = 5,
        rising = 6,
        circling = 7,
        circlingSlowly = 21,
    };

    uint8_t red = 0;
    uint8_t green = 0;
    uint8_t blue = 0;
    Animation animation = Animation::unchanged;

    bool operator==(const LightColor&) const = default;

    /// Byte 3 is the kind, 0 means plain RGB.
    static std::optional<LightColor> fromWire(const Bytes& wire);
    Bytes wire() const;

    /// Mixes in white until it's readable. Pure LED blue is too dark on black.
    LightColor readableOnBlack() const;
    /// WCAG relative luminance.
    double luminance() const;
};

std::optional<LightColor::Animation> animation(uint8_t code);

/// The firmware version as Puffco writes it, e.g. "AW" for 39. Empty for 0.
std::string firmwareLetters(uint32_t version);

namespace temperature {
constexpr float celsius(float fahrenheit) { return (fahrenheit - 32) * 5 / 9; }
constexpr float fahrenheit(float celsius) { return celsius * 9 / 5 + 32; }
}  // namespace temperature

/// Safety limits. Everything that heats must check them.
namespace limits {
inline constexpr float minCelsius = temperature::celsius(400);
inline constexpr float maxCelsius = temperature::celsius(590);
inline constexpr float minSeconds = 15;
inline constexpr float maxSeconds = 120;
/// Any session ends when the bowl gets this hot.
inline constexpr float cutoffCelsius = temperature::celsius(600);
}  // namespace limits

}  // namespace puffy
