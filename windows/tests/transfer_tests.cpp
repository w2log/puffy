// The vectors are shared with PuffyKitTests/TransferTests.swift and were made independently with
// Python's cryptography package.

#include "check.h"
#include "device/peak_pro.h"
#include "protocol/peak_fields.h"
#include "transfer/saved_profiles.h"
#include "transfer/transfer.h"
#include "transport/simulated_peak.h"

#include <filesystem>
#include <fstream>

using namespace puffy;
using namespace puffy::transfer;

namespace {

Bytes hex(const char* text) {
    Bytes out;
    for (size_t i = 0; text[i] && text[i + 1]; i += 2) {
        out.push_back(static_cast<uint8_t>(std::stoi(std::string(text + i, 2), nullptr, 16)));
    }
    return out;
}

const Bytes pcPublic = hex(
    "04d60cff3495fa8f493fc901e7a994e1ee0aaeae9a2e7fb476c570b148b0f154e5be0844cfae40e6b597ec9af2ea8fe76c1a07b3df958a02"
    "3872aee7133e748d16");
const Bytes pcPrivate = hex("d8463bd3ba4b10e5916f65fa7b0c1f9f91f67ca40cc25b48810fb2f5a3340488");
const Bytes phonePublic = hex(
    "040074a11a8236dc999d980abbc86df228595cdbb1f75ffdde568c88e560b28d7bf854b4c35a7ccc8f29bb05e89a6c1a30535efcc7b6fd9e"
    "3108a15e198bad10c4");
const Bytes phonePrivate = hex("45569da57f4b7bf472d7a864ef4781451cae6383fee9fb0ae40c59aa1ce475b7");
const Bytes secret = hex("f5b42fd4ddd64decd6525ed691abdf522f39f3988667a421e2b00e0816d82ecc");
const Bytes pcNonce = hex("000102030405060708090a0b0c0d0e0f");
const Bytes phoneNonce = hex("101112131415161718191a1b1c1d1e1f");
const Bytes expectedCommitment = hex("3c345b0a0db397d7591c373f8fda27d91c925483596398a075a44ee457085cc4");
const Bytes expectedKey = hex("7fae34ea157645fe0ac30605379fd7daf4c1e8bd3cb15abef6b3fdeba6ad61d0");
const Bytes expectedSealed = hex("3e5c201d70445ca2c51081af325b8549dc688419c28c6bfcffc0cdb8f914790cdfad90319109c0a981c1d9");
const std::string plainText = R"({"version":1,"profiles":[]})";
// PC to iPhone: the same keys and nonces, with "puffy transfer 1 to phone" in the transcript.
const Bytes toPhoneKey = hex("8ced5326e679ae6f2c680099030f85c99b4308e202631d0b5d9ec62f5b6eb637");
const Bytes toPhoneSealed = hex("c2e6dbf7341c7e905228d3d703271816cb105acc6a7713b50a28d50b22a072974c18eee564655c38494887");

Bytes bytes(const std::string& text) { return Bytes(text.begin(), text.end()); }

// Passes every message through packets of `size`, like Bluetooth would.
Bytes carry(const Bytes& message, size_t size) {
    Assembler assembler;
    std::optional<Bytes> whole;
    for (const auto& piece : fragments(message, size)) {
        CHECK(!whole);
        CHECK(piece.size() <= size);
        whole = assembler.add(piece);
    }
    CHECK(whole.has_value());
    return *whole;
}

bool shakeHands(Receiver& pc, Sender& phone, size_t packet = 20) {
    auto toPhone = std::optional<Bytes>(pc.start("Desk PC"));
    while (toPhone) {
        const auto answer = phone.handle(carry(*toPhone, packet));
        if (!answer) return false;
        toPhone = pc.handle(carry(*answer, packet));
        if (pc.state() == Receiver::State::failed) return false;
    }
    return pc.state() == Receiver::State::waitingForSend;
}

bool shakeHands(PcSender& pc, PhoneReceiver& phone, size_t packet = 20) {
    auto toPhone = std::optional<Bytes>(pc.start("Desk PC"));
    while (toPhone) {
        const auto answer = phone.handle(carry(*toPhone, packet));
        if (!answer) return false;
        toPhone = pc.handle(carry(*answer, packet));
        if (pc.state() == PcSender::State::failed) return false;
    }
    return pc.state() == PcSender::State::waitingForSend;
}

SavedProfile sample() {
    SavedProfile profile;
    profile.id = "E621E1F8-C36C-495A-93FC-0C247A3E6E5F";
    profile.name = "Terps";
    profile.celsius = temperature::celsius(480);
    profile.seconds = 50;
    profile.vapor = 0.5f;
    profile.boost = Boost{15, 10};
    profile.light = StoredLight{LightColor{200, 40, 120, LightColor::Animation::steady}.wire()};
    return profile;
}

std::filesystem::path scratchFile(const char* name) {
    auto folder = std::filesystem::temp_directory_path() / "puffy-tests" / "transfer";
    std::filesystem::create_directories(folder);
    auto file = folder / name;
    std::filesystem::remove(file);
    return file;
}

}  // namespace

TEST(transferMatchesTheSharedVectors) {
    const auto pc = KeyPair::fromPrivate(pcPublic, pcPrivate);
    const auto phone = KeyPair::fromPrivate(phonePublic, phonePrivate);
    CHECK(pc.agree(phonePublic) == secret);
    CHECK(phone.agree(pcPublic) == secret);
    CHECK(commitment(phonePublic, phoneNonce) == expectedCommitment);
    const auto secrets = derive(secret, pcPublic, phonePublic, pcNonce, phoneNonce);
    CHECK(secrets.key == expectedKey);
    CHECK(secrets.code == "7045");
    CHECK(seal(expectedKey, bytes(plainText)) == expectedSealed);
    CHECK(open(expectedKey, expectedSealed) == bytes(plainText));
}

TEST(transferUsesNewKeysAfterAFailure) {
    Receiver pc;
    const auto first = pc.start("Desk PC");
    pc.handle({0xff});
    CHECK(pc.state() == Receiver::State::failed);
    CHECK(pc.start("Desk PC") != first);
}

TEST(transferRunsTheWholeExchange) {
    Receiver pc;
    pc.useKeys(KeyPair::fromPrivate(pcPublic, pcPrivate), pcNonce);
    Sender phone(bytes(plainText));
    phone.useKeys(KeyPair::fromPrivate(phonePublic, phonePrivate), phoneNonce);
    CHECK(shakeHands(pc, phone));
    CHECK(phone.pcName() == "Desk PC");
    CHECK(pc.code() == "7045");
    CHECK(phone.code() == "7045");

    const auto payload = phone.send();
    CHECK(!pc.handle(carry(payload, 185)));
    CHECK(pc.state() == Receiver::State::received);
    CHECK(pc.payload() == bytes(plainText));
    CHECK(!phone.handle(pc.done(3)));
    CHECK(phone.state() == Sender::State::finished);
    CHECK(phone.kept() == 3);
}

TEST(transferWithFreshKeysAgrees) {
    Receiver pc;
    Sender phone(saved::formatPayload({sample()}));
    CHECK(shakeHands(pc, phone));
    CHECK(pc.code().size() == 4);
    CHECK(pc.code() == phone.code());
    pc.handle(carry(phone.send(), 64));
    CHECK(pc.state() == Receiver::State::received);
    const auto received = saved::parsePayload(pc.payload());
    CHECK(received.profiles.size() == 1);
    CHECK(received.profiles[0] == sample());
}

TEST(transferRefusesATamperedPayload) {
    Receiver pc;
    Sender phone(bytes(plainText));
    CHECK(shakeHands(pc, phone));
    auto payload = phone.send();
    payload[5] ^= 1;
    pc.handle(payload);
    CHECK(pc.state() == Receiver::State::failed);
    CHECK(pc.payload().empty());
}

TEST(transferRefusesANonceThatBreaksTheCommitment) {
    Receiver pc;
    Sender phone(bytes(plainText));
    const auto key = phone.handle(pc.start("PC"));
    CHECK(key.has_value());
    const auto nonce = pc.handle(*key);
    CHECK(nonce.has_value());
    auto reveal = *phone.handle(*nonce);
    reveal.back() ^= 1;
    pc.handle(reveal);
    CHECK(pc.state() == Receiver::State::failed);
    CHECK(pc.code().empty());
}

TEST(transferRefusesAKeyOffTheCurve) {
    Receiver pc;
    pc.start("PC");
    Bytes key{static_cast<uint8_t>(Type::key), version};
    Bytes bogus(publicKeySize, 7);
    bogus[0] = 4;
    key.insert(key.end(), bogus.begin(), bogus.end());
    const Bytes nonce(nonceSize, 1);
    const auto promise = commitment(bogus, nonce);
    key.insert(key.end(), promise.begin(), promise.end());
    CHECK(pc.handle(key).has_value());
    Bytes reveal{static_cast<uint8_t>(Type::reveal)};
    reveal.insert(reveal.end(), nonce.begin(), nonce.end());
    pc.handle(reveal);
    CHECK(pc.state() == Receiver::State::failed);
}

TEST(transferSendsNothingBeforeTheNonce) {
    Sender phone(bytes(plainText));
    CHECK_THROWS(std::logic_error, phone.send(), [](const std::logic_error&) { return true; });
    Receiver pc;
    phone.handle(pc.start("PC"));
    CHECK_THROWS(std::logic_error, phone.send(), [](const std::logic_error&) { return true; });
}

TEST(transferTurnsAwayASecondPC) {
    Sender phone(bytes(plainText));
    Receiver first, second;
    phone.handle(first.start("First"));
    const auto answer = phone.handle(second.start("Second"));
    CHECK(answer == Bytes{static_cast<uint8_t>(Type::busy)});
    second.handle(*answer);
    CHECK(second.state() == Receiver::State::failed);
    CHECK(phone.pcName() == "First");
}

TEST(transferHandlesCancelling) {
    Receiver pc;
    pc.start("PC");
    pc.handle({static_cast<uint8_t>(Type::cancelled)});
    CHECK(pc.state() == Receiver::State::failed);
    CHECK(pc.problem() == "Sending was cancelled on the phone.");
}

TEST(transferShortensLongNames) {
    Receiver pc;
    Sender phone(bytes(plainText));
    phone.handle(pc.start(std::string(39, 'a') + "\xE2\x82\xAC"));
    CHECK(phone.pcName() == std::string(39, 'a'));
}

TEST(transferFragmentsReassemble) {
    Bytes message(1000);
    for (size_t i = 0; i < message.size(); ++i) message[i] = static_cast<uint8_t>(i);
    CHECK(carry(message, 20) == message);
    CHECK(fragments({}, 20).size() == 1);
    CHECK(carry({}, 20).empty());
    Assembler assembler;
    Bytes big(maxMessage + 10, 0);
    CHECK_THROWS(std::runtime_error, assembler.add(big), [](const std::runtime_error&) { return true; });
}

TEST(toPhoneMatchesTheSharedVectors) {
    const auto secrets = derive(secret, pcPublic, phonePublic, pcNonce, phoneNonce, Direction::toPhone);
    CHECK(secrets.key == toPhoneKey);
    CHECK(secrets.code == "0170");
    CHECK(seal(toPhoneKey, bytes(plainText)) == toPhoneSealed);
    CHECK(open(toPhoneKey, toPhoneSealed) == bytes(plainText));
    CHECK(!open(expectedKey, toPhoneSealed));
    CHECK(!open(toPhoneKey, expectedSealed));
}

TEST(toPhoneRunsTheWholeExchange) {
    PcSender pc(bytes(plainText));
    pc.useKeys(KeyPair::fromPrivate(pcPublic, pcPrivate), pcNonce);
    PhoneReceiver phone;
    phone.useKeys(KeyPair::fromPrivate(phonePublic, phonePrivate), phoneNonce);

    const auto offer = pc.start("Desk PC");
    Bytes expectedOffer{static_cast<uint8_t>(Type::offer), version};
    expectedOffer.insert(expectedOffer.end(), pcPublic.begin(), pcPublic.end());
    for (char c : std::string("Desk PC")) expectedOffer.push_back(static_cast<uint8_t>(c));
    CHECK(offer == expectedOffer);
    const auto key = phone.handle(offer);
    Bytes expectedKeyMessage{static_cast<uint8_t>(Type::key), version};
    expectedKeyMessage.insert(expectedKeyMessage.end(), phonePublic.begin(), phonePublic.end());
    expectedKeyMessage.insert(expectedKeyMessage.end(), expectedCommitment.begin(), expectedCommitment.end());
    CHECK(key == expectedKeyMessage);
    CHECK(phone.pcName() == "Desk PC");
    CHECK_THROWS(std::logic_error, pc.send(), [](const std::logic_error&) { return true; });

    const auto nonce = pc.handle(*key);
    Bytes expectedNonce{static_cast<uint8_t>(Type::nonce)};
    expectedNonce.insert(expectedNonce.end(), pcNonce.begin(), pcNonce.end());
    CHECK(nonce == expectedNonce);
    const auto reveal = phone.handle(*nonce);
    CHECK(reveal.has_value());
    CHECK(!pc.handle(*reveal));
    CHECK(pc.state() == PcSender::State::waitingForSend);
    CHECK(pc.code() == "0170");
    CHECK(phone.code() == "0170");

    const auto profiles = pc.send();
    Bytes expectedProfiles{static_cast<uint8_t>(Type::profiles)};
    expectedProfiles.insert(expectedProfiles.end(), toPhoneSealed.begin(), toPhoneSealed.end());
    CHECK(profiles == expectedProfiles);
    CHECK(pc.state() == PcSender::State::sent);
    CHECK(!phone.handle(carry(profiles, 185)));
    CHECK(phone.state() == PhoneReceiver::State::received);
    CHECK(phone.payload() == bytes(plainText));
    const auto kept = phone.done(2);
    CHECK(kept == (Bytes{static_cast<uint8_t>(Type::kept), 2}));
    CHECK(!pc.handle(kept));
    CHECK(pc.state() == PcSender::State::finished);
    CHECK(pc.kept() == 2);
}

TEST(toPhoneWithFreshKeysAgrees) {
    PcSender pc(saved::formatPayload({sample()}));
    PhoneReceiver phone;
    CHECK(shakeHands(pc, phone));
    CHECK(pc.code().size() == 4);
    CHECK(pc.code() == phone.code());
    phone.handle(carry(pc.send(), 64));
    CHECK(phone.state() == PhoneReceiver::State::received);
    const auto received = saved::parsePayload(phone.payload());
    CHECK(received.profiles.size() == 1);
    CHECK(received.profiles[0] == sample());
}

TEST(toPhoneNotKeptWhenTheIPhoneSaysNo) {
    PcSender pc(saved::formatPayload({sample()}));
    PhoneReceiver phone;
    CHECK(shakeHands(pc, phone));
    phone.handle(carry(pc.send(), 64));
    CHECK(pc.state() == PcSender::State::sent);
    pc.handle(Bytes{static_cast<uint8_t>(Type::cancelled)});
    CHECK(pc.state() == PcSender::State::failed);
    CHECK(pc.problem() == "Not kept on the phone.");
    CHECK(pc.kept() == 0);
}

TEST(toPhoneSendsNothingBeforeTheCodes) {
    PcSender pc(bytes(plainText));
    PhoneReceiver phone;
    CHECK_THROWS(std::logic_error, pc.send(), [](const std::logic_error&) { return true; });
    const auto key = phone.handle(pc.start("PC"));
    CHECK(key.has_value());
    CHECK_THROWS(std::logic_error, pc.send(), [](const std::logic_error&) { return true; });
    pc.handle(*key);
    CHECK_THROWS(std::logic_error, pc.send(), [](const std::logic_error&) { return true; });
}

TEST(toPhoneRefusesTheOtherDirection) {
    PcSender pc(bytes(plainText));
    pc.useKeys(KeyPair::fromPrivate(pcPublic, pcPrivate), pcNonce);
    PhoneReceiver phone;
    phone.useKeys(KeyPair::fromPrivate(phonePublic, phonePrivate), phoneNonce);
    CHECK(shakeHands(pc, phone));
    Bytes replayed{static_cast<uint8_t>(Type::profiles)};
    replayed.insert(replayed.end(), expectedSealed.begin(), expectedSealed.end());
    phone.handle(replayed);
    CHECK(phone.state() == PhoneReceiver::State::failed);
    CHECK(phone.payload().empty());

    Sender sender(bytes(plainText));
    PcSender other(bytes(plainText));
    sender.handle(other.start("PC"));
    CHECK(sender.state() == Sender::State::failed);
    Receiver receiver;
    PhoneReceiver getter;
    getter.handle(receiver.start("PC"));
    CHECK(getter.state() == PhoneReceiver::State::failed);
}

TEST(toPhoneRefusesATamperedPayload) {
    PcSender pc(bytes(plainText));
    PhoneReceiver phone;
    CHECK(shakeHands(pc, phone));
    auto profiles = pc.send();
    profiles[5] ^= 1;
    phone.handle(profiles);
    CHECK(phone.state() == PhoneReceiver::State::failed);
}

TEST(toPhoneRefusesANonceThatBreaksTheCommitment) {
    PcSender pc(bytes(plainText));
    PhoneReceiver phone;
    const auto key = phone.handle(pc.start("PC"));
    const auto nonce = pc.handle(*key);
    auto reveal = *phone.handle(*nonce);
    reveal.back() ^= 1;
    pc.handle(reveal);
    CHECK(pc.state() == PcSender::State::failed);
    CHECK(pc.code().empty());
}

TEST(toPhoneTurnsAwayASecondPC) {
    PhoneReceiver phone;
    PcSender first(bytes(plainText)), second(bytes(plainText));
    phone.handle(first.start("First"));
    const auto answer = phone.handle(second.start("Second"));
    CHECK(answer == Bytes{static_cast<uint8_t>(Type::busy)});
    second.handle(*answer);
    CHECK(second.state() == PcSender::State::failed);
    CHECK(phone.pcName() == "First");
}

TEST(toPhoneHandlesCancelling) {
    PcSender pc(bytes(plainText));
    pc.start("PC");
    pc.handle({static_cast<uint8_t>(Type::cancelled)});
    CHECK(pc.state() == PcSender::State::failed);
    CHECK(pc.problem() == "Cancelled on the phone.");
    PhoneReceiver phone;
    phone.handle(pc.start("PC"));
    phone.handle(pc.cancel());
    CHECK(phone.state() == PhoneReceiver::State::failed);
}

TEST(savedProfilesReadTheIPhonesJson) {
    const std::string json =
        R"([{"id":"E621E1F8-C36C-495A-93FC-0C247A3E6E5F","name":"Low","celsius":232.22223,"seconds":45,)"
        R"("vapor":1.5,"boost":{"fahrenheit":10,"seconds":15},"light":{"value":"AQIDBA==","colors":"BQY=","offsets":"Bw=="}},)"
        R"({"id":"0E2C5B9A-0000-4000-8000-000000000001","name":"Old","celsius":250,"seconds":30}])";
    const auto profiles = saved::parseList(json);
    CHECK(profiles.size() == 2);
    CHECK(profiles[0].name == "Low");
    CHECK_NEAR(profiles[0].celsius, 232.22223, 0.0001);
    CHECK(profiles[0].vapor == 1.5f);
    CHECK(profiles[0].boost == (Boost{10, 15}));
    CHECK(profiles[0].light->value == (Bytes{1, 2, 3, 4}));
    CHECK(profiles[0].light->colors == (Bytes{5, 6}));
    CHECK(profiles[0].light->offsets == (Bytes{7}));
    CHECK(!profiles[1].vapor && !profiles[1].boost && !profiles[1].light);
    CHECK(saved::parseList(saved::formatList(profiles)) == profiles);
}

TEST(savedProfilesSkipUnsafeOnes) {
    auto hot = sample();
    hot.name = "Too hot";
    hot.celsius = temperature::celsius(650);
    auto boosted = sample();
    boosted.name = "Boosted";
    boosted.celsius = temperature::celsius(585);
    boosted.boost = Boost{20, 0};
    const auto payload = saved::parsePayload(saved::formatPayload({sample(), hot, boosted}));
    CHECK(payload.profiles.size() == 1);
    CHECK(payload.skipped.size() == 2);
    CHECK(payload.skipped[0].first == "Too hot");
    CHECK(payload.skipped[1].first == "Boosted");
}

TEST(savedProfilesRefuseOtherVersions) {
    CHECK_THROWS(std::runtime_error, saved::parsePayload(bytes(R"({"version":2,"profiles":[]})")),
                 [](const std::runtime_error&) { return true; });
    CHECK_THROWS(std::runtime_error, saved::parsePayload(bytes("not json")), [](const std::runtime_error&) { return true; });
}

TEST(savedProfileLibraryKeepsAndReplaces) {
    const auto file = scratchFile("profiles.json");
    {
        saved::Library library(file);
        CHECK(library.profiles().empty());
        library.add({sample()});
    }
    saved::Library library(file);
    CHECK(library.profiles().size() == 1);
    auto changed = sample();
    changed.name = "Renamed";
    auto other = sample();
    other.id = "11111111-2222-4333-8444-555555555555";
    library.add({changed, other});
    CHECK(library.profiles().size() == 2);
    CHECK(library.profiles()[0].name == "Renamed");
    library.remove(other.id);
    CHECK(saved::Library(file).profiles().size() == 1);
}

TEST(savedProfileLibrarySetsAsideAnUnreadableFile) {
    const auto file = scratchFile("broken.json");
    std::ofstream(file) << "{ not a list";
    saved::Library library(file);
    CHECK(library.profiles().empty());
    CHECK(std::filesystem::exists(file.parent_path() / "profiles-unreadable.json"));
}

TEST(replaceProfileWritesEverything) {
    SimulatedPeak device(6);
    PeakPro peak(device);
    peak.connect();
    peak.replaceProfile(2, sample());
    CHECK(*device.value(fields::profileName(2)) == "Terps");
    CHECK_NEAR(*device.value(fields::profileTemperature(2)), temperature::celsius(480), 0.05);
    CHECK_NEAR(*device.value(fields::profileTime(2)), 50, 0.05);
    CHECK_NEAR(*device.value(fields::profileVapor(2)), 0.5, 0.01);
    CHECK_NEAR(*device.value(fields::profileBoostHeat(2)), 15, 0.01);
    CHECK_NEAR(*device.value(fields::profileBoostTime(2)), 10, 0.01);
    CHECK(device.value(fields::profileLight(2)) == sample().light->value);
    const auto snapshot = peak.snapshot();
    const auto* profile = snapshot.profile(2);
    CHECK(profile && profile->name == "Terps" && profile->vapor == 0.5f);
    CHECK(*device.value(fields::profileName(1)) == "Medium");
}

TEST(saveACopyKeepsEverythingWithANewId) {
    SimulatedPeak device(6);
    PeakPro peak(device);
    peak.connect();
    peak.replaceProfile(2, sample());
    const auto copy = peak.savedProfile(2);
    CHECK(copy.id != sample().id);
    CHECK(copy.id.size() == 36 && copy.id[14] == '4');
    CHECK(copy.id.find_first_of("abcdef") == std::string::npos);
    CHECK(copy.name == "Terps");
    CHECK_NEAR(copy.celsius, temperature::celsius(480), 0.05);
    CHECK_NEAR(copy.seconds, 50, 0.05);
    CHECK(copy.vapor == 0.5f);
    CHECK(copy.boost == (Boost{15, 10}));
    CHECK(copy.light && copy.light->value == sample().light->value);
    CHECK(peak.savedProfile(2).id != copy.id);
    peak.replaceProfile(0, copy);
    CHECK(*device.value(fields::profileName(0)) == "Terps");
    CHECK_THROWS(PeakError, peak.savedProfile(4), [](const PeakError& e) { return e.kind == PeakError::Kind::invalidSlot; });
}

TEST(saveACopyWaitsUntilNotHeating) {
    SimulatedPeak device(20);
    PeakPro peak(device);
    peak.connect();
    peak.start(1);
    CHECK_THROWS(PeakError, peak.savedProfile(1), [](const PeakError& e) { return e.kind == PeakError::Kind::stillHeating; });
    peak.stop();
}

TEST(replaceProfileRefusesUnsafeOnes) {
    SimulatedPeak device(6);
    PeakPro peak(device);
    peak.connect();
    auto hot = sample();
    hot.celsius = temperature::celsius(600);
    CHECK_THROWS(PeakError, peak.replaceProfile(0, hot),
                 [](const PeakError& e) { return e.kind == PeakError::Kind::temperatureOutOfRange; });
    CHECK_THROWS(PeakError, peak.replaceProfile(4, sample()),
                 [](const PeakError& e) { return e.kind == PeakError::Kind::invalidSlot; });
    CHECK(*device.value(fields::profileName(0)) == "Low");
}
