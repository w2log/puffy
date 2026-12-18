#pragma once

#include "protocol/models.h"

#include <array>

/// Profile lights. Port of PuffyKit's Lights.swift, LightCodec.swift and StoredLight.
namespace puffy {

enum class LightZone : uint8_t { base, baseLeft, baseRight, glass, glassLeft, glassRight, logoTop, logoBottom, back, sides };

inline constexpr size_t zoneCount = 10;

/// LED zones, using the same split as Puffco's app.
enum class LightLayout : uint8_t {
    original,
    /// Opal, Indiglow, Guardian and everything after.
    later,
};

inline constexpr size_t ledCount = 20;

/// Unknown codes count as the original, as in Puffco's app.
LightLayout lightLayout(std::optional<uint32_t> modelCode);
/// In the order of Puffco's color list.
const std::vector<LightZone>& zones(LightLayout layout);
const std::vector<int>& leds(LightZone zone);

LightColor mixed(const LightColor& a, const LightColor& b, double amount);

/// Newer Peak Pros use either format, so check the stored bytes.
enum class LightFormat {
    /// 8 bytes: a color, or a reference to a color list and an offset list.
    shortForm,
    /// CBOR with everything in it.
    lamp,
};

std::optional<LightFormat> lightFormat(const Bytes& stored);

/// One color per zone and one effect for all of them.
struct ProfileLight {
    LightLayout layout = LightLayout::original;
    LightColor::Animation animation = LightColor::Animation::unchanged;

    ProfileLight() = default;
    /// Without an animation, the color's own is used.
    ProfileLight(LightLayout layout, LightColor color, std::optional<LightColor::Animation> animation = std::nullopt);

    LightColor operator[](LightZone zone) const;
    void set(LightZone zone, LightColor color);
    void setAll(LightColor color);

    bool isOneColor() const;
    /// First color that isn't black.
    LightColor main() const;
    /// The device may name an effect we left unchanged, so that doesn't count as a difference.
    bool looksLike(const std::optional<ProfileLight>& other) const;

    bool operator==(const ProfileLight& other) const;

    // Both formats have 32 colors, plus an offset per LED in 4096ths of an entry.
    std::vector<uint32_t> offsets() const;

    // Short format
    /// Only valid when `isOneColor`.
    Bytes singleColor() const;
    Bytes colorList() const;
    Bytes offsetList() const;
    /// User lists 0-7 come after the firmware's own 8.
    Bytes pointer(uint8_t list) const;
    /// Nil for anything that moves or uses a firmware list.
    static std::optional<uint8_t> listInPointer(const Bytes& stored);
    static std::optional<ProfileLight> fromPointer(
        LightLayout layout, const Bytes& pointer, const Bytes& colorList, const Bytes& offsetList);

    // Lamp format
    Bytes lamp() const;
    /// Nil for anything zones can't represent.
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

/// A light whose colors blend or move along the LEDs.
struct LightPattern {
    /// How far the loop moves on with each turn of the effect. With 0 steps it moves by itself,
    /// or not at all if there are turns.
    struct Lock {
        uint8_t steps = 0;
        uint8_t turns = 0;
        bool operator==(const Lock&) const = default;
    };

    /// The LEDs walk through these in a loop.
    std::vector<LightColor> colors;
    /// Where each LED starts, in entries of `colors`.
    std::vector<double> offsets;
    /// As stored. 0 when it doesn't move.
    uint8_t speed = 0;
    LightColor::Animation effect = LightColor::Animation::steady;
    Lock lock;

    bool operator==(const LightPattern&) const = default;

    static std::optional<LightPattern> make(
        std::vector<LightColor> colors, std::vector<double> offsets, uint8_t speed,
        LightColor::Animation effect = LightColor::Animation::steady, Lock lock = {});

    /// First color that isn't black.
    LightColor main() const;
    LightColor colorAt(double position) const;
    /// The same look with another number of colors.
    LightPattern resampled(size_t count) const;
    /// In whichever format the profile already uses.
    StoredLight stored(LightFormat format) const;

    static std::vector<uint32_t> offsetsFrom(const Bytes& stored);
    /// Nil for the firmware's own lists, which can't be read.
    static std::optional<std::pair<uint8_t, uint8_t>> listsInPointer(const Bytes& stored);
    static std::optional<LightPattern> fromPointer(const Bytes& pointer, const Bytes& colorList, const Bytes& offsetList);
    static std::optional<LightPattern> fromLamp(const Bytes& lamp);

private:
    static std::optional<LightPattern> fromTable(
        std::vector<LightColor> colors, const std::vector<uint32_t>& offsets, uint8_t speed, uint8_t animation,
        uint8_t steps, uint8_t turns);
};

std::vector<LightColor> colorsFromList(const Bytes& stored);

/// A light exactly as the device stores it, so themes survive being moved around.
struct StoredLight {
    Bytes value;
    /// The lists `value` refers to, if any.
    std::optional<Bytes> colors;
    std::optional<Bytes> offsets;

    bool operator==(const StoredLight&) const = default;

    std::optional<LightFormat> format() const { return lightFormat(value); }
    /// Nil when zones can't represent it.
    std::optional<ProfileLight> light(LightLayout layout) const;
    std::optional<LightPattern> pattern(LightLayout layout) const;
    /// The value, pointing at `list` if it has its own lists.
    Bytes valueInList(uint8_t list) const;
};

}  // namespace puffy
