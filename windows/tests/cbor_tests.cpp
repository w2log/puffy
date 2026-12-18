#include "check.h"
#include "protocol/cbor.h"

using namespace puffy;

TEST(cborHeads) {
    CHECK(Cbor::integer(10).encoded() == Bytes{0x0a});
    CHECK(Cbor::integer(24).encoded() == (Bytes{0x18, 24}));
    CHECK(Cbor::integer(500).encoded() == (Bytes{0x19, 0x01, 0xf4}));
    CHECK(Cbor::integer(65536).encoded() == (Bytes{0x1a, 0, 1, 0, 0}));
    CHECK(Cbor::text("ab").encoded() == (Bytes{0x62, 'a', 'b'}));
    CHECK(Cbor::bytes({1, 2}).encoded() == (Bytes{0x42, 1, 2}));
}

TEST(lampRoundTrip) {
    Bytes colors;
    for (int i = 0; i < 32 * 3; ++i) colors.push_back(static_cast<uint8_t>(i));
    std::vector<uint32_t> offsets;
    for (uint32_t i = 0; i < 7; ++i) offsets.push_back(i * 4096);
    const auto lamp = Cbor::lamp(1, colors, 0, 1, 64, offsets, 5);

    CHECK(lamp.front() == 0xa1);  // a map with one entry, which LightFormat looks for
    auto stored = lamp;
    stored.resize(stored.size() + 40, 0);  // the device leaves old bytes after it
    const auto decoded = Cbor::decode(stored);
    CHECK(decoded.has_value());
    const auto* inner = decoded->find("lamp");
    CHECK(inner && inner->find("name") && inner->find("name")->textValue == "pikaled2");
    const auto* param = inner->find("param");
    CHECK(param != nullptr);
    CHECK(param->keys == (std::vector<std::string>{"anim", "color", "plNum", "speed", "bright", "offset", "plDenom", "colorLen"}));
    CHECK(param->find("color")->bytesValue == colors);
    CHECK(param->find("speed")->asInteger() == 64u);
    CHECK(param->find("colorLen")->asInteger() == 5u);
    const auto* decodedOffsets = param->find("offset");
    CHECK(decodedOffsets->items.size() == 7);
    CHECK(decodedOffsets->items[6].asInteger() == 6u * 4096);
    CHECK(decoded->encoded() == lamp);
}

TEST(cutOffLampIsRejected) {
    const auto lamp = Cbor::lamp(1, Bytes(96, 0), 0, 1, 64, std::vector<uint32_t>(7, 0));
    for (size_t length = 0; length < lamp.size(); ++length) {
        CHECK(!Cbor::decode(Bytes(lamp.begin(), lamp.begin() + static_cast<std::ptrdiff_t>(length))).has_value());
    }
}

TEST(cborOtherValues) {
    const auto null = Cbor::decode({0xf6});
    CHECK(null && null->kind == Cbor::Kind::other);
    const auto negative = Cbor::decode({0x20});
    CHECK(negative && negative->kind == Cbor::Kind::other);
    const auto tagged = Cbor::decode({0xc1, 0x05});
    CHECK(tagged && tagged->asInteger() == 5u);
    CHECK(!Cbor::decode({0x1c}).has_value());  // reserved length
}

TEST(cborDepthLimit) {
    Bytes nested(9, 0x81);
    nested.push_back(0x00);
    CHECK(!Cbor::decode(nested).has_value());
}
