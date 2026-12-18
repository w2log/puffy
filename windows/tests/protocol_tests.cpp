// Port of PuffyKitTests/ProtocolTests.swift.
// Values marked "hardware" were recorded from a real Peak Pro by puffco-peak-control.

#include "check.h"
#include "protocol/lorax.h"
#include "protocol/peak_fields.h"

#include <bit>

using namespace puffy;

namespace {
Bytes concat(Bytes a, const Bytes& b) {
    append(a, b);
    return a;
}
}  // namespace

TEST(writeFrameLayout) {
    const auto payload = lorax::writePayload("/p/app/mc", {7});
    const auto frame = lorax::frame(0x1234, lorax::Opcode::writeShort, payload);
    CHECK(frame == concat(concat({0x34, 0x12, 0x11, 0, 0, 4}, bytesOf("/p/app/mc")), {0, 7}));
}

TEST(readPayloadLayout) {
    CHECK(lorax::readPayload("/p/bat/soc", 241) == concat({0, 0, 0xf1, 0}, bytesOf("/p/bat/soc")));
}

TEST(longValueOffsets) {
    CHECK(lorax::readPayload("/x", 96, 0x0160) == concat({0x60, 0x01, 96, 0}, bytesOf("/x")));
    CHECK(lorax::writePayload("/x", {9}, 80, false) == concat(concat({80, 0, 0}, bytesOf("/x")), {0, 9}));
}

TEST(replyParsing) {
    const auto reply = lorax::parseReply({5, 0, 2, 0xde, 0xad});
    CHECK(reply.has_value());
    CHECK(*reply == (lorax::Reply{5, 2, {0xde, 0xad}}));
    CHECK(!lorax::parseReply({5, 0}).has_value());
}

/// Expected value computed with Python's hashlib, same as PuffyKit's test.
TEST(unlockToken) {
    Bytes seed;
    for (uint8_t i = 0; i < 16; ++i) seed.push_back(i);
    CHECK(hex(lorax::unlockToken(seed)) == "cc4af4246a24eb8bb512bc7dc5157b9c");
}

TEST(sha256KnownAnswer) {
    CHECK(hex(lorax::sha256(bytesOf("abc"))) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
}

TEST(hardwareTemperatures) {
    const auto bowl = fields::temperature.decode({0x93, 0x37, 0xd2, 0x41});
    CHECK(bowl.has_value());
    CHECK_NEAR(*bowl, 26.3, 0.05);
    const auto medium = fields::profileTemperature(1).decode({0x1d, 0xc7, 0x84, 0x43});
    CHECK(medium.has_value());
    CHECK_NEAR(temperature::fahrenheit(*medium), 510, 0.1);
}

TEST(floatRoundTrip) {
    const auto field = fields::sessionTarget;
    CHECK(field.decode(field.encode(232.5f)) == 232.5f);
}

TEST(hardwareColor) {
    const Bytes blue = {0, 0, 0xff, 0, 0, 0, 0, 0};
    CHECK(LightColor::fromWire(blue) == (LightColor{0, 0, 255}));
    CHECK((LightColor{0, 0, 255}).wire() == blue);
    CHECK(!LightColor::fromWire({1, 2, 3, 1, 0, 0, 0, 0}).has_value());  // an animation table isn't a plain color
}

TEST(firmwareLetters) {
    CHECK(firmwareLetters(39) == "AW");  // seen on a real Peak Pro
    CHECK(firmwareLetters(1) == "A");
    CHECK(firmwareLetters(21) == "Z");
    CHECK(firmwareLetters(22) == "AA");
    CHECK(firmwareLetters(0).empty());
}

TEST(readableColors) {
    const auto blue = LightColor{0, 0, 255}.readableOnBlack();
    CHECK(blue.luminance() >= 0.2);
    CHECK(blue.blue == 255);
    CHECK(blue.blue > blue.red);  // it should still look blue
    const LightColor green{47, 191, 113};
    CHECK(green.readableOnBlack() == green);  // a readable color stays as it is
    CHECK(LightColor{}.readableOnBlack().luminance() >= 0.2);
}

TEST(badValuesAreRejected) {
    CHECK(!fields::temperature.decode({1, 2}).has_value());
    CHECK(!fields::temperature.decode(littleEndian(std::bit_cast<uint32_t>(std::nanf("")))).has_value());
}

TEST(signedIntegers) {
    CHECK(fields::selectedProfile.encode(-1) == Bytes{0xff});
    CHECK(fields::selectedProfile.decode({0xff}) == int8_t{-1});
}

TEST(textStopsAtZero) {
    CHECK(fields::name.decode(concat(bytesOf("Peak"), {0, 'x'})) == std::string("Peak"));
}

TEST(modeCommands) {
    CHECK(fields::mode.encode(ModeCommand::startHeating) == Bytes{7});
    CHECK(fields::mode.decode({8}) == ModeCommand::abortHeating);
    CHECK(!fields::mode.decode({3}).has_value());
}

TEST(profilePaths) {
    CHECK(fields::profileBoostHeat(2).path == "/u/app/hc/2/btmp");
    CHECK(fields::colorList(7).path == "/u/app/led/ca/7");
}
