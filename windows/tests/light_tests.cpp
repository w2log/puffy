// Port of PuffyKitTests/LightTests.swift.

#include "check.h"
#include "device/peak_pro.h"
#include "protocol/peak_fields.h"
#include "transport/simulated_peak.h"

using namespace puffy;
using Animation = LightColor::Animation;

namespace {

const LightColor red{255, 0, 0};
const LightColor blue{0, 0, 255};

ProfileLight twoColors(LightLayout layout = LightLayout::original) {
    ProfileLight light(layout, red, Animation::breathing);
    light.set(zones(layout)[1], blue);
    return light;
}

Bytes offsetsEvery(uint32_t step) {
    Bytes out;
    for (uint32_t i = 0; i < 20; ++i) append(out, littleEndian(i * step));
    return out;
}

}  // namespace

/// Offsets from Puffco's app for six regions.
TEST(offsetsMatchPuffco) {
    CHECK(ProfileLight(LightLayout::original, red).offsets() == (std::vector<uint32_t>{
        0, 0, 16384, 16384, 16384, 0, 65536, 8192, 12288, 65536,
        4096, 4096, 65536, 65536, 20480, 20480, 65536, 65536, 65536, 4096,
    }));
    CHECK(ProfileLight(LightLayout::later, red).offsets() == (std::vector<uint32_t>{
        0, 0, 0, 0, 0, 0, 20480, 8192, 12288, 20480,
        4096, 4096, 16384, 16384, 4096, 4096, 65536, 65536, 65536, 4096,
    }));
}

TEST(layoutFromModelCode) {
    CHECK(lightLayout(13) == LightLayout::later);
    CHECK(lightLayout(0) == LightLayout::original);
    CHECK(lightLayout(std::nullopt) == LightLayout::original);
}

TEST(shortFormat) {
    const auto light = twoColors();
    CHECK(light.pointer(3) == (Bytes{255, 64, 5, 1, 0, 1, 0xbb, 32}));
    CHECK(light.colorList().size() == 128);
    CHECK(light.offsetList().size() == 80);
    CHECK(ProfileLight::listInPointer(light.pointer(3)) == uint8_t{3});
    CHECK(!ProfileLight::listInPointer({255, 64, 1, 1, 0, 0, 0xbb, 32}).has_value());  // it moves
    CHECK(!ProfileLight::listInPointer({255, 64, 1, 1, 0, 1, 0x33, 32}).has_value());  // a firmware list
    const auto decoded = ProfileLight::fromPointer(LightLayout::original, light.pointer(3), light.colorList(), light.offsetList());
    CHECK(decoded == light);
}

TEST(lampFormat) {
    for (const auto layout : {LightLayout::original, LightLayout::later}) {
        const auto light = twoColors(layout);
        const auto lamp = light.lamp();
        CHECK(lightFormat(lamp) == LightFormat::lamp);
        auto padded = lamp;
        padded.resize(lamp.size() + 40, 0);
        CHECK(ProfileLight::fromLamp(layout, padded) == light);
        for (size_t length = 0; length < lamp.size(); ++length) {
            CHECK(!ProfileLight::fromLamp(layout, Bytes(lamp.begin(), lamp.begin() + static_cast<std::ptrdiff_t>(length))));
        }
    }
}

TEST(formats) {
    CHECK(lightFormat(red.wire()) == LightFormat::shortForm);
    CHECK(lightFormat({255, 40, 1, 1, 0, 0, 0xaa, 15}) == LightFormat::shortForm);
    CHECK(lightFormat({0xf6}) == LightFormat::lamp);
    CHECK(!lightFormat({1, 2, 3}).has_value());
}

TEST(patternStoredRoundTrip) {
    std::vector<LightColor> colors;
    for (int i = 0; i < 40; ++i) colors.push_back(i < 20 ? red : blue);
    std::vector<double> offsets;
    for (int i = 0; i < 20; ++i) offsets.push_back(i * 0.5);
    const auto pattern = LightPattern::make(colors, offsets, 30, Animation::steady);
    CHECK(pattern.has_value());
    // More than 32 colors get resampled.
    const auto shortStored = pattern->stored(LightFormat::shortForm);
    CHECK(shortStored.value[7] == 32);
    const auto back = shortStored.pattern(LightLayout::original);
    CHECK(back && back->colors.size() == 32);
    const auto lampStored = pattern->stored(LightFormat::lamp);
    const auto fromLamp = lampStored.pattern(LightLayout::original);
    CHECK(fromLamp && fromLamp->colors == back->colors && fromLamp->speed == back->speed);
}

TEST(savingZonesInTheShortFormat) {
    SimulatedPeak device;
    PeakPro peak(device);
    peak.connect();
    CHECK(peak.snapshot().profiles[2].light && peak.snapshot().profiles[2].light->isOneColor());
    peak.setProfileLight(2, twoColors());
    CHECK(peak.snapshot().profiles[2].light == twoColors());
    CHECK(device.value(fields::profileLight(2)) == twoColors().pointer(3));
    const auto other = peak.snapshot().profiles[1];
    CHECK(device.value(fields::profileLight(1)) == other.light->singleColor());  // the others stay as they are

    peak.setProfileLight(2, ProfileLight(LightLayout::original, blue, Animation::steady));
    CHECK(device.value(fields::profileLight(2)) == (Bytes{0, 0, 255, 0, 1, 0, 0, 0}));
    CHECK(peak.snapshot().profiles[2].color == blue);
}

TEST(savingZonesInTheLampFormat) {
    SimulatedPeak device;
    device.set(fields::modelCode, uint32_t{13});
    const ProfileLight start(LightLayout::later, red, Animation::steady);
    for (int slot = 0; slot < 4; ++slot) device.set(fields::profileLight(slot), start.lamp());
    PeakPro peak(device);
    peak.connect();
    CHECK(peak.snapshot().info.lightLayout == LightLayout::later);
    CHECK(peak.snapshot().profiles[0].light == start);
    CHECK(peak.snapshot().profiles[0].color == red);
    peak.setProfileLight(0, twoColors(LightLayout::later));
    CHECK(peak.snapshot().profiles[0].light == twoColors(LightLayout::later));
}

TEST(stageLightsFollowOnlyWhenUsed) {
    SimulatedPeak device;
    const auto stages = fields::profileStageLights(0);
    const Bytes unused = {0, 0, 0, 255, 0, 0, 0, 0};
    device.set(stages[0], red.wire());
    device.set(stages[1], unused);
    PeakPro peak(device);
    peak.connect();
    peak.setProfileLight(0, twoColors());
    CHECK(device.value(stages[0]) == twoColors().pointer(1));
    CHECK(device.value(stages[1]) == unused);
}

TEST(themeIsShownAndLeftAlone) {
    SimulatedPeak device;
    // Pointer as stored for a downloaded theme on firmware AW.
    const Bytes pointer = {255, 14, 1, 1, 0, 0, 0x99, 0};
    std::vector<LightColor> colors;
    Bytes colorList;
    for (int i = 0; i < 32; ++i) {
        const auto color = i < 16 ? red : blue;
        colors.push_back(color);
        colorList.insert(colorList.end(), {color.red, color.green, color.blue, 0});
    }
    device.set(fields::profileLight(0), pointer);
    device.set(fields::colorList(1), colorList);
    device.set(fields::offsetList(1), offsetsEvery(1024));
    PeakPro peak(device);
    peak.connect();
    const auto profile = peak.snapshot().profiles[0];
    CHECK(!profile.light.has_value());
    CHECK(profile.pattern && profile.pattern->colors == colors);
    CHECK(profile.pattern->offsets[5] == 1.25);
    CHECK(profile.pattern->speed == 14);
    CHECK(profile.color == red);
    peak.saveProfile(0, profile.name, profile.celsius, 50);
    CHECK(device.value(fields::profileLight(0)) == pointer);
    CHECK(peak.snapshot().profiles[0].pattern == profile.pattern);
}

TEST(movingPatternWithoutListsHasNoColors) {
    SimulatedPeak device;
    device.set(fields::profileLight(1), Bytes{255, 40, 1, 1, 0, 0, 0xaa, 15});
    PeakPro peak(device);
    peak.connect();
    const auto profile = peak.snapshot().profiles[1];
    CHECK(!profile.light.has_value());
    CHECK(profile.storedLight.has_value());
}

TEST(lightsRefusedWhileHeating) {
    SimulatedPeak device(20);
    PeakPro peak(device);
    peak.connect();
    peak.start(1);
    CHECK_THROWS(PeakError, peak.setProfileLight(0, twoColors()), [](const PeakError& e) {
        return e.kind == PeakError::Kind::stillHeating;
    });
    peak.stop();
}
