#pragma once

#include "protocol/models.h"

#include <array>

namespace puffy {

enum class LightZone : uint8_t { base, baseLeft, baseRight, glass, glassLeft, glassRight, logoTop, logoBottom, back, sides };

inline constexpr size_t zoneCount = 10;

// LED zones, split the way Puffco's app does.
enum class LightLayout : uint8_t {
    original,
    // Opal, Indiglow, Guardian and everything after.
    later,
};

inline constexpr size_t ledCount = 20;

LightLayout lightLayout(std::optional<uint32_t> modelCode);
const std::vector<LightZone>& zones(LightLayout layout);
const std::vector<int>& leds(LightZone zone);

LightColor mixed(const LightColor& a, const LightColor& b, double amount);

// Newer Peak Pros use either format, so check the stored bytes.
enum class LightFormat {
    shortForm,
    lamp,
};

std::optional<LightFormat> lightFormat(const Bytes& stored);

struct ProfileLight {
    LightLayout layout = LightLayout::original;
    LightColor::Animation animation = LightColor::Animation::unchanged;

    ProfileLight() = default;
    ProfileLight(LightLayout layout, LightColor color, std::optional<LightColor::Animation> animation = std::nullopt);

    LightColor operator[](LightZone zone) const;
    void set(LightZone zone, LightColor color);
    void setAll(LightColor color);

    bool isOneColor() const;
    LightColor main() const;
    // The device may name an effect we left unchanged, so that doesn't count as a difference.
    bool looksLike(const std::optional<ProfileLight>& other) const;

    bool operator==(const ProfileLight& other) const;

    // 32 entries plus an offset per LED, in 4096ths of an entry.
    std::vector<uint32_t> offsets() const;

    Bytes singleColor() const;
    Bytes colorList() const;
    Bytes offsetList() const;
    // User lists 0-7 come after the firmware's own 8.
    Bytes pointer(uint8_t list) const;
    static std::optional<uint8_t> listInPointer(const Bytes& stored);
    static std::optional<ProfileLight> fromPointer(
        LightLayout layout, const Bytes& pointer, const Bytes& colorList, const Bytes& offsetList);

    Bytes lamp() const;
    static std::optional<ProfileLight> fromLamp(LightLayout layout, const Bytes& lamp);

private:
    static std::optional<ProfileLight> fromTable(
        LightLayout layout, const std::vector<LightColor>& colors, const std::vector<uint32_t>& offsets,
        LightColor::Animation animation);
    std::vector<LightColor> entryColors() const;
    uint8_t tableAnimation() const;

    std::array<LightColor, zoneCount> colors_{};
};

struct StoredLight;

struct LightPattern {
    // How far the loop moves on with each turn of the effect. With 0 steps it moves by itself,
    // or not at all if there are turns.
    struct Lock {
        uint8_t steps = 0;
        uint8_t turns = 0;
        bool operator==(const Lock&) const = default;
    };

    std::vector<LightColor> colors;
    // Where each LED starts, in entries of `colors`.
    std::vector<double> offsets;
    uint8_t speed = 0;
    LightColor::Animation effect = LightColor::Animation::steady;
    Lock lock;

    bool operator==(const LightPattern&) const = default;

    static std::optional<LightPattern> make(
        std::vector<LightColor> colors, std::vector<double> offsets, uint8_t speed,
        LightColor::Animation effect = LightColor::Animation::steady, Lock lock = {});

    LightColor main() const;
    LightColor colorAt(double position) const;
    LightPattern resampled(size_t count) const;
    StoredLight stored(LightFormat format) const;

    static std::vector<uint32_t> offsetsFrom(const Bytes& stored);
    static std::optional<std::pair<uint8_t, uint8_t>> listsInPointer(const Bytes& stored);
    static std::optional<LightPattern> fromPointer(const Bytes& pointer, const Bytes& colorList, const Bytes& offsetList);
    static std::optional<LightPattern> fromLamp(const Bytes& lamp);

private:
    static std::optional<LightPattern> fromTable(
        std::vector<LightColor> colors, const std::vector<uint32_t>& offsets, uint8_t speed, uint8_t animation,
        uint8_t steps, uint8_t turns);
};

std::vector<LightColor> colorsFromList(const Bytes& stored);

// A light exactly as the device stores it, so themes survive being moved around.
struct StoredLight {
    Bytes value;
    std::optional<Bytes> colors;
    std::optional<Bytes> offsets;

    bool operator==(const StoredLight&) const = default;

    std::optional<LightFormat> format() const { return lightFormat(value); }
    std::optional<ProfileLight> light(LightLayout layout) const;
    std::optional<LightPattern> pattern(LightLayout layout) const;
    Bytes valueInList(uint8_t list) const;
};

}  // namespace puffy
