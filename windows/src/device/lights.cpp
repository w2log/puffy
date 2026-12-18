#include "device/lights.h"

#include "protocol/cbor.h"

#include <algorithm>
#include <cmath>
#include <set>

namespace puffy {

namespace {
constexpr int entries = 32;
constexpr uint32_t unit = 4096;
constexpr uint32_t unlit = 16 * unit;
/// What Puffco uses for lights that don't move.
constexpr uint8_t stillSpeed = 64;
const LightColor black{0, 0, 0};

LightColor::Animation animationOr(std::optional<uint64_t> code, LightColor::Animation fallback) {
    if (!code || *code > 255) return fallback;
    return animation(static_cast<uint8_t>(*code)).value_or(fallback);
}

std::optional<uint8_t> byteValue(const Cbor& param, std::string_view key) {
    const auto* item = param.find(key);
    if (!item) return std::nullopt;
    const auto value = item->asInteger();
    if (!value || *value > 255) return std::nullopt;
    return static_cast<uint8_t>(*value);
}

std::vector<LightColor> rgbTriples(const Bytes& raw) {
    std::vector<LightColor> colors;
    for (size_t i = 0; i + 2 < raw.size(); i += 3) colors.push_back({raw[i], raw[i + 1], raw[i + 2]});
    return colors;
}

std::vector<uint32_t> integers(const Cbor& array) {
    std::vector<uint32_t> out;
    for (const auto& item : array.items) {
        if (const auto value = item.asInteger(); value && *value <= 0xffffffff) out.push_back(static_cast<uint32_t>(*value));
    }
    return out;
}

/// The lamp's "param" map, or nil.
const Cbor* lampParam(const std::optional<Cbor>& decoded, std::string* name) {
    if (!decoded) return nullptr;
    const auto* lamp = decoded->find("lamp");
    if (!lamp) return nullptr;
    const auto* nameItem = lamp->find("name");
    if (!nameItem || nameItem->kind != Cbor::Kind::text) return nullptr;
    *name = nameItem->textValue;
    return lamp->find("param");
}

}  // namespace

// MARK: Layout

LightLayout lightLayout(std::optional<uint32_t> modelCode) {
    static const std::set<uint32_t> later = {1, 2, 4, 12, 13, 15, 17, 19, 22, 23, 25, 26, 71, 72, 74};
    return modelCode && later.contains(*modelCode) ? LightLayout::later : LightLayout::original;
}

const std::vector<LightZone>& zones(LightLayout layout) {
    using enum LightZone;
    static const std::vector<LightZone> original = {baseLeft, glassRight, logoTop, logoBottom, baseRight, glassLeft};
    static const std::vector<LightZone> later = {base, glass, logoTop, logoBottom, back, sides};
    return layout == LightLayout::later ? later : original;
}

const std::vector<int>& leds(LightZone zone) {
    static const std::array<std::vector<int>, zoneCount> table = {{
        {0, 1, 2, 3, 4, 5},   // base
        {0, 1, 5},            // baseLeft
        {2, 3, 4},            // baseRight
        {10, 11, 14, 15, 19}, // glass
        {14, 15},             // glassLeft
        {10, 11, 19},         // glassRight
        {7},                  // logoTop
        {8},                  // logoBottom
        {12, 13},             // back
        {6, 9},               // sides
    }};
    return table[static_cast<size_t>(zone)];
}

LightColor mixed(const LightColor& a, const LightColor& b, double amount) {
    auto mix = [amount](uint8_t from, uint8_t to) {
        return static_cast<uint8_t>(std::lround(from + (static_cast<double>(to) - from) * amount));
    };
    return {mix(a.red, b.red), mix(a.green, b.green), mix(a.blue, b.blue)};
}

std::optional<LightFormat> lightFormat(const Bytes& stored) {
    if (stored.size() == 8 && (stored[3] == 0 || stored[3] == 1 || stored[3] == 255)) return LightFormat::shortForm;
    if (!stored.empty() && ((stored[0] >= 0xa0 && stored[0] <= 0xbf) || stored[0] == 0xf6)) return LightFormat::lamp;
    return std::nullopt;
}

std::vector<LightColor> colorsFromList(const Bytes& stored) {
    std::vector<LightColor> colors;
    for (size_t i = 0; i + 3 < stored.size(); i += 4) colors.push_back({stored[i], stored[i + 1], stored[i + 2]});
    return colors;
}

// MARK: Zones

namespace {
LightColor plain(LightColor color) { return {color.red, color.green, color.blue}; }
}  // namespace

ProfileLight::ProfileLight(LightLayout layout, LightColor color, std::optional<LightColor::Animation> animation)
    : layout(layout), animation(animation.value_or(color.animation)) {
    setAll(color);
}

LightColor ProfileLight::operator[](LightZone zone) const { return colors_[static_cast<size_t>(zone)]; }

void ProfileLight::set(LightZone zone, LightColor color) { colors_[static_cast<size_t>(zone)] = plain(color); }

void ProfileLight::setAll(LightColor color) {
    for (const auto zone : zones(layout)) set(zone, color);
}

bool ProfileLight::isOneColor() const {
    const auto& list = zones(layout);
    return std::all_of(list.begin(), list.end(), [&](LightZone zone) { return (*this)[zone] == (*this)[list[0]]; });
}

LightColor ProfileLight::main() const {
    for (const auto zone : zones(layout)) {
        if ((*this)[zone] != black) return (*this)[zone];
    }
    return black;
}

bool ProfileLight::looksLike(const std::optional<ProfileLight>& other) const {
    if (!other || other->layout != layout) return false;
    for (const auto zone : zones(layout)) {
        if ((*this)[zone] != (*other)[zone]) return false;
    }
    return animation == LightColor::Animation::unchanged || animation == other->animation;
}

bool ProfileLight::operator==(const ProfileLight& other) const {
    if (layout != other.layout || animation != other.animation) return false;
    return colors_ == other.colors_;
}

std::vector<LightColor> ProfileLight::entryColors() const {
    std::vector<LightColor> colors;
    for (const auto zone : zones(layout)) colors.push_back((*this)[zone]);
    colors.resize(entries, black);
    return colors;
}

std::vector<uint32_t> ProfileLight::offsets() const {
    std::vector<uint32_t> offsets(ledCount, unlit);
    const auto& list = zones(layout);
    for (size_t index = 0; index < list.size(); ++index) {
        for (const int led : leds(list[index])) offsets[static_cast<size_t>(led)] = static_cast<uint32_t>(index) * unit;
    }
    return offsets;
}

uint8_t ProfileLight::tableAnimation() const {
    return static_cast<uint8_t>(animation == LightColor::Animation::unchanged ? LightColor::Animation::steady : animation);
}

std::optional<ProfileLight> ProfileLight::fromTable(
    LightLayout layout, const std::vector<LightColor>& colors, const std::vector<uint32_t>& offsets,
    LightColor::Animation animation) {
    if (offsets.size() < ledCount) return std::nullopt;
    ProfileLight light(layout, black, animation);
    for (const auto zone : zones(layout)) {
        const uint32_t offset = offsets[static_cast<size_t>(leds(zone)[0])];
        const uint32_t entry = offset / unit;
        // In between two entries is a blend, which zones can't represent.
        if (offset % unit != 0 || entry >= entries) return std::nullopt;
        if (entry < colors.size()) light.set(zone, colors[entry]);
    }
    return light;
}

// MARK: Short format

Bytes ProfileLight::singleColor() const {
    LightColor color = main();
    color.animation = animation;
    return color.wire();
}

Bytes ProfileLight::colorList() const {
    Bytes out;
    for (const auto& color : entryColors()) out.insert(out.end(), {color.red, color.green, color.blue, 0});
    return out;
}

Bytes ProfileLight::offsetList() const {
    Bytes out;
    for (const uint32_t offset : offsets()) append(out, littleEndian(offset));
    return out;
}

Bytes ProfileLight::pointer(uint8_t list) const {
    const auto index = static_cast<uint8_t>(8 + list);
    return {255, stillSpeed, tableAnimation(), 1, 0, 1, static_cast<uint8_t>(index << 4 | index), entries};
}

std::optional<uint8_t> ProfileLight::listInPointer(const Bytes& stored) {
    if (stored.size() != 8 || stored[3] != 1 || stored[4] != 0 || stored[5] == 0) return std::nullopt;
    const uint8_t index = stored[6] & 0x0f;
    if (index >= 8 && stored[6] >> 4 == index) return static_cast<uint8_t>(index - 8);
    return std::nullopt;
}

std::optional<ProfileLight> ProfileLight::fromPointer(
    LightLayout layout, const Bytes& pointer, const Bytes& colorList, const Bytes& offsetList) {
    if (pointer.size() != 8) return std::nullopt;
    return fromTable(
        layout, colorsFromList(colorList), LightPattern::offsetsFrom(offsetList),
        puffy::animation(pointer[2]).value_or(LightColor::Animation::unchanged));
}

// MARK: Lamp format

Bytes ProfileLight::lamp() const {
    Bytes colors;
    for (const auto& color : entryColors()) colors.insert(colors.end(), {color.red, color.green, color.blue});
    return Cbor::lamp(tableAnimation(), colors, 0, 1, stillSpeed, offsets());
}

std::optional<ProfileLight> ProfileLight::fromLamp(LightLayout layout, const Bytes& lamp) {
    const auto decoded = Cbor::decode(lamp);
    std::string name;
    const auto* param = lampParam(decoded, &name);
    if (!param) return std::nullopt;
    const auto* colorItem = param->find("color");
    if (!colorItem || colorItem->kind != Cbor::Kind::bytes || colorItem->bytesValue.size() < 3) return std::nullopt;
    const auto colors = rgbTriples(colorItem->bytesValue);
    const auto* anim = param->find("anim");
    const auto effect = animationOr(anim ? anim->asInteger() : std::nullopt, LightColor::Animation::unchanged);
    if (name == "solid") return ProfileLight(layout, colors[0], effect);

    const auto* steps = param->find("plNum");
    const auto* lock = param->find("plDenom");
    const auto* offsets = param->find("offset");
    if (name != "pikaled2" || !steps || steps->asInteger() != 0u || !lock || !lock->asInteger() ||
        *lock->asInteger() == 0 || !offsets || offsets->kind != Cbor::Kind::array) {
        return std::nullopt;
    }
    return fromTable(layout, colors, integers(*offsets), effect);
}

// MARK: Patterns

std::optional<LightPattern> LightPattern::make(
    std::vector<LightColor> colors, std::vector<double> offsets, uint8_t speed, LightColor::Animation effect, Lock lock) {
    if (colors.empty() || offsets.size() < ledCount) return std::nullopt;
    return LightPattern{std::move(colors), std::move(offsets), speed, effect, lock};
}

LightColor LightPattern::main() const {
    for (const auto& color : colors) {
        if (color != black) return color;
    }
    return black;
}

LightColor LightPattern::colorAt(double position) const {
    const double count = static_cast<double>(colors.size());
    const double wrapped = position - std::floor(position / count) * count;
    const size_t index = static_cast<size_t>(wrapped) % colors.size();
    return mixed(colors[index], colors[(index + 1) % colors.size()], wrapped - std::floor(wrapped));
}

LightPattern LightPattern::resampled(size_t count) const {
    if (colors.size() == count) return *this;
    const double scale = static_cast<double>(count) / static_cast<double>(colors.size());
    std::vector<LightColor> next;
    for (size_t i = 0; i < count; ++i) next.push_back(colorAt(static_cast<double>(i) / scale));
    std::vector<double> nextOffsets;
    for (const double offset : offsets) nextOffsets.push_back(offset * scale);
    // Locked to the effect, the length doesn't matter.
    const auto nextSpeed = lock.steps > 0 ? speed : static_cast<uint8_t>(std::min(255.0, std::round(speed * scale)));
    return LightPattern{std::move(next), std::move(nextOffsets), nextSpeed, effect, lock};
}

StoredLight LightPattern::stored(LightFormat format) const {
    const auto pattern = colors.size() > entries ? resampled(entries) : *this;
    auto padded = pattern.colors;
    padded.resize(entries, black);
    std::vector<uint32_t> stored;
    for (size_t i = 0; i < std::min(ledCount, pattern.offsets.size()); ++i) {
        stored.push_back(static_cast<uint32_t>(std::llround(pattern.offsets[i] * unit)));
    }
    const auto anim = static_cast<uint8_t>(effect);
    const uint8_t speedValue = pattern.speed == 0 ? stillSpeed : pattern.speed;
    const uint8_t turns =
        pattern.speed == 0 && lock.steps == 0 ? std::max<uint8_t>(1, lock.turns) : lock.turns;
    const auto length = static_cast<uint8_t>(pattern.colors.size());
    if (format == LightFormat::shortForm) {
        Bytes colorBytes;
        for (const auto& color : padded) colorBytes.insert(colorBytes.end(), {color.red, color.green, color.blue, 0});
        Bytes offsetBytes;
        for (const uint32_t offset : stored) append(offsetBytes, littleEndian(offset));
        return {{255, speedValue, anim, 1, lock.steps, turns, 0x88, length}, colorBytes, offsetBytes};
    }
    Bytes rgb;
    for (const auto& color : padded) rgb.insert(rgb.end(), {color.red, color.green, color.blue});
    return {Cbor::lamp(anim, rgb, lock.steps, turns, speedValue, stored, length), std::nullopt, std::nullopt};
}

std::vector<uint32_t> LightPattern::offsetsFrom(const Bytes& stored) {
    std::vector<uint32_t> offsets;
    for (size_t i = 0; i + 3 < stored.size(); i += 4) {
        offsets.push_back(static_cast<uint32_t>(stored[i] | stored[i + 1] << 8 | stored[i + 2] << 16) |
                          static_cast<uint32_t>(stored[i + 3]) << 24);
    }
    return offsets;
}

std::optional<std::pair<uint8_t, uint8_t>> LightPattern::listsInPointer(const Bytes& stored) {
    if (stored.size() != 8 || stored[3] != 1) return std::nullopt;
    const uint8_t colorIndex = stored[6] & 0x0f;
    const uint8_t offsetIndex = stored[6] >> 4;
    if (colorIndex < 8 || offsetIndex < 8) return std::nullopt;
    return std::pair<uint8_t, uint8_t>{static_cast<uint8_t>(colorIndex - 8), static_cast<uint8_t>(offsetIndex - 8)};
}

std::optional<LightPattern> LightPattern::fromTable(
    std::vector<LightColor> colors, const std::vector<uint32_t>& offsets, uint8_t speed, uint8_t animationCode,
    uint8_t steps, uint8_t turns) {
    const bool isStill = steps == 0 && turns != 0;
    std::vector<double> positions;
    for (const uint32_t offset : offsets) positions.push_back(offset / 4096.0);
    return make(
        std::move(colors), std::move(positions), isStill ? 0 : speed,
        animation(animationCode).value_or(LightColor::Animation::unchanged), Lock{steps, turns});
}

std::optional<LightPattern> LightPattern::fromPointer(const Bytes& pointer, const Bytes& colorList, const Bytes& offsetList) {
    if (pointer.size() != 8) return std::nullopt;
    auto colors = colorsFromList(colorList);
    // Themes store 0 and use the whole list.
    const size_t count = pointer[7] == 0 ? colors.size() : pointer[7];
    if (colors.size() > count) colors.resize(count);
    return fromTable(std::move(colors), offsetsFrom(offsetList), pointer[1], pointer[2], pointer[4], pointer[5]);
}

std::optional<LightPattern> LightPattern::fromLamp(const Bytes& lamp) {
    const auto decoded = Cbor::decode(lamp);
    std::string name;
    const auto* param = lampParam(decoded, &name);
    if (!param || name != "pikaled2") return std::nullopt;
    const auto* colorItem = param->find("color");
    const auto* offsets = param->find("offset");
    if (!colorItem || colorItem->kind != Cbor::Kind::bytes || !offsets || offsets->kind != Cbor::Kind::array) {
        return std::nullopt;
    }
    const auto speed = byteValue(*param, "speed");
    const auto steps = byteValue(*param, "plNum");
    const auto turns = byteValue(*param, "plDenom");
    if (!speed || !steps || !turns) return std::nullopt;
    auto colors = rgbTriples(colorItem->bytesValue);
    if (const auto length = byteValue(*param, "colorLen"); length && colors.size() > *length) colors.resize(*length);
    return fromTable(std::move(colors), integers(*offsets), *speed, byteValue(*param, "anim").value_or(1), *steps, *turns);
}

// MARK: Stored

std::optional<ProfileLight> StoredLight::light(LightLayout layout) const {
    const auto kind = format();
    if (!kind) return std::nullopt;
    if (*kind == LightFormat::lamp) return ProfileLight::fromLamp(layout, value);
    if (const auto color = LightColor::fromWire(value)) return ProfileLight(layout, *color);
    if (!ProfileLight::listInPointer(value) || !colors || !offsets) return std::nullopt;
    return ProfileLight::fromPointer(layout, value, *colors, *offsets);
}

std::optional<LightPattern> StoredLight::pattern(LightLayout layout) const {
    if (light(layout)) return std::nullopt;
    if (format() == LightFormat::lamp) return LightPattern::fromLamp(value);
    if (!colors || !offsets) return std::nullopt;
    return LightPattern::fromPointer(value, *colors, *offsets);
}

Bytes StoredLight::valueInList(uint8_t list) const {
    if (!colors || !offsets || value.size() < 7) return value;
    Bytes bytes = value;
    const auto index = static_cast<uint8_t>(8 + list);
    bytes[6] = static_cast<uint8_t>(index << 4 | index);
    return bytes;
}

}  // namespace puffy
