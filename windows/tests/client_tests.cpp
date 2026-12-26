#include "check.h"
#include "protocol/peak_fields.h"
#include "transport/lorax_client.h"

#include <atomic>
#include <functional>
#include <map>
#include <thread>

using namespace puffy;
using namespace std::chrono_literals;

namespace {

class FakePeak : public Link {
public:
    std::map<std::string, Bytes> values;
    std::map<std::string, size_t> fixedSizes;
    bool unlocked = false;
    std::atomic<bool> silent = false;
    std::function<void()> onSend;
    int sends = 0;
    Bytes seed = Bytes{9, 8, 7, 6, 5, 4, 3, 2, 1, 0, 1, 2, 3, 4, 5, 6};

    void open(ReplyHandler onReply, DropHandler onDrop) override {
        reply_ = std::move(onReply);
        drop_ = std::move(onDrop);
        unlocked = false;
    }

    void send(const Bytes& frame) override {
        ++sends;
        if (onSend) onSend();
        if (silent) return;
        const uint16_t sequence = static_cast<uint16_t>(frame[0] | frame[1] << 8);
        const auto opcode = static_cast<lorax::Opcode>(frame[2]);
        const Bytes payload(frame.begin() + 3, frame.end());
        auto answer = [&](uint8_t status, const Bytes& data = {}) {
            Bytes out = littleEndian(sequence);
            out.push_back(status);
            append(out, data);
            reply_(out);
        };
        switch (opcode) {
        case lorax::Opcode::getLimits: return answer(0, littleEndian<uint16_t>(241));
        case lorax::Opcode::getAccessSeed: return answer(0, seed);
        case lorax::Opcode::unlockAccess:
            unlocked = payload == lorax::unlockToken(seed);
            return answer(unlocked ? 0 : 1);
        case lorax::Opcode::readShort: {
            if (!unlocked) return answer(1);
            const auto offset = static_cast<size_t>(payload[0] | payload[1] << 8);
            const auto length = static_cast<size_t>(payload[2] | payload[3] << 8);
            const std::string path(payload.begin() + 4, payload.end());
            const auto found = values.find(path);
            if (found == values.end() || offset > found->second.size()) return answer(2);
            const auto& value = found->second;
            const auto end = std::min(value.size(), offset + length);
            return answer(0, Bytes(value.begin() + static_cast<std::ptrdiff_t>(offset), value.begin() + static_cast<std::ptrdiff_t>(end)));
        }
        case lorax::Opcode::writeShort: {
            if (!unlocked) return answer(1);
            const auto offset = static_cast<size_t>(payload[0] | payload[1] << 8);
            const bool replacing = payload[2] == lorax::truncate;
            const auto zero = std::find(payload.begin() + 3, payload.end(), uint8_t{0});
            const std::string path(payload.begin() + 3, zero);
            const Bytes data(zero + 1, payload.end());
            if (fixedSizes.contains(path) && replacing) return answer(3);
            auto& value = values[path];
            if (replacing) value.clear();
            if (value.size() < offset + data.size()) value.resize(offset + data.size());
            std::copy(data.begin(), data.end(), value.begin() + static_cast<std::ptrdiff_t>(offset));
            return answer(0);
        }
        }
    }

    void close() override {
        reply_ = nullptr;
        drop_ = nullptr;
    }

    void dropNow() {
        if (drop_) drop_();
    }

private:
    ReplyHandler reply_;
    DropHandler drop_;
};

auto is(LoraxError::Kind kind) {
    return [kind](const LoraxError& error) { return error.kind == kind; };
}

}  // namespace

TEST(connectUnlocks) {
    FakePeak peak;
    LoraxClient client(peak);
    client.connect();
    CHECK(peak.unlocked);
    CHECK(client.isConnected());
    CHECK(client.maxPayload() == 241);
}

TEST(failedSendFreesTheTurn) {
    FakePeak peak;
    LoraxClient client(peak);
    client.connect();
    peak.onSend = [] { throw std::runtime_error("radio off"); };
    CHECK_THROWS(LoraxError, client.read(fields::state), is(LoraxError::Kind::notConnected));
    // Not a std::exception, like the errors of the Windows Runtime.
    peak.onSend = [] { throw 1; };
    bool threw = false;
    try {
        client.read(fields::state);
    } catch (int) {
        threw = true;
    }
    CHECK(threw);
    peak.onSend = nullptr;
    peak.values[fields::state.path] = {6};
    CHECK(client.readIfAvailable(fields::state).has_value());
}

TEST(wrongTokenIsRefused) {
    FakePeak peak;
    LoraxClient client(peak);
    peak.seed = {1, 2, 3};
    CHECK_THROWS(LoraxError, client.connect(), is(LoraxError::Kind::unreadableValue));
    CHECK(!client.isConnected());
}

TEST(readAndWriteValues) {
    FakePeak peak;
    peak.values["/p/bat/soc"] = fields::battery.encode(87.5f);
    LoraxClient client(peak);
    client.connect();
    CHECK(client.read(fields::battery) == 87.5f);
    client.write(fields::profileName(2), std::string("Hot"));
    CHECK(peak.values["/u/app/hc/2/name"] == bytesOf("Hot"));
    CHECK(client.read(fields::profileName(2)) == "Hot");
}

TEST(missingValuesAreNil) {
    FakePeak peak;
    LoraxClient client(peak);
    client.connect();
    CHECK(!client.readIfAvailable(fields::chargeLimit).has_value());
    CHECK_THROWS(LoraxError, client.read(fields::chargeLimit), is(LoraxError::Kind::status));
    peak.values["/p/app/htr/temp"] = {1, 2};
    CHECK(!client.readIfAvailable(fields::temperature).has_value());
}

TEST(readOnlyRefusesWrites) {
    FakePeak peak;
    LoraxClient client(peak, 2s, /*readOnly=*/true);
    client.connect();
    const int before = peak.sends;
    CHECK_THROWS(LoraxError, client.write(fields::mode, ModeCommand::startHeating), is(LoraxError::Kind::readOnly));
    CHECK_THROWS(LoraxError, client.writeAll(fields::colorList(0), {1}), is(LoraxError::Kind::readOnly));
    CHECK(peak.sends == before);
}

TEST(longValuesTravelInParts) {
    FakePeak peak;
    LoraxClient client(peak);
    client.connect();
    Bytes value;
    for (int i = 0; i < 250; ++i) value.push_back(static_cast<uint8_t>(i));
    const int before = peak.sends;
    client.writeAll(fields::colorList(3), value);
    CHECK(peak.sends - before == 4);  // 80 + 80 + 80 + 10
    CHECK(peak.values["/u/app/led/ca/3"] == value);
    CHECK(client.readAllIfAvailable(fields::colorList(3)) == value);
    CHECK(!client.readAllIfAvailable(fields::colorList(4)).has_value());
}

TEST(fixedSizeValuesAreOverwritten) {
    FakePeak peak;
    peak.values["/u/app/led/oa/0"] = Bytes(8, 0xee);
    peak.fixedSizes["/u/app/led/oa/0"] = 8;
    LoraxClient client(peak);
    client.connect();
    client.writeAll(fields::offsetList(0), {1, 2, 3});
    CHECK(peak.values["/u/app/led/oa/0"] == (Bytes{1, 2, 3, 0xee, 0xee, 0xee, 0xee, 0xee}));
}

TEST(silenceTimesOut) {
    FakePeak peak;
    LoraxClient client(peak, 100ms);
    client.connect();
    peak.silent = true;
    CHECK_THROWS(LoraxError, client.read(fields::battery), is(LoraxError::Kind::timedOut));
}

TEST(dropFailsTheWaitingRequest) {
    FakePeak peak;
    LoraxClient client(peak, 5s);
    client.connect();
    peak.silent = true;
    std::thread dropper([&] {
        std::this_thread::sleep_for(50ms);
        peak.dropNow();
    });
    const auto start = std::chrono::steady_clock::now();
    CHECK_THROWS(LoraxError, client.read(fields::battery), is(LoraxError::Kind::notConnected));
    dropper.join();
    CHECK(std::chrono::steady_clock::now() - start < 2s);
    CHECK(!client.isConnected());
    CHECK_THROWS(LoraxError, client.read(fields::battery), is(LoraxError::Kind::notConnected));
}

TEST(urgentRequestsSupersedeTheQueue) {
    FakePeak peak;
    peak.values["/p/bat/soc"] = fields::battery.encode(50.0f);
    LoraxClient client(peak, 300ms);
    client.connect();
    peak.silent = true;  // the first request holds the turn until it times out

    std::atomic<int> superseded = 0;
    std::thread first([&] {
        try { client.read(fields::battery); } catch (const LoraxError&) {}
    });
    std::this_thread::sleep_for(50ms);
    std::thread queued([&] {
        try {
            client.read(fields::battery);
        } catch (const LoraxError& error) {
            if (error.kind == LoraxError::Kind::superseded) ++superseded;
        }
    });
    std::this_thread::sleep_for(50ms);
    std::thread urgent([&] {
        peak.silent = false;
        client.write(fields::mode, ModeCommand::abortHeating, /*urgent=*/true);
    });
    first.join();
    queued.join();
    urgent.join();
    CHECK(superseded == 1);
    CHECK(peak.values["/p/app/mc"] == Bytes{8});
}

TEST(reconnectAfterDrop) {
    FakePeak peak;
    peak.values["/p/bat/soc"] = fields::battery.encode(42.0f);
    LoraxClient client(peak);
    client.connect();
    peak.dropNow();
    CHECK(!client.isConnected());
    client.connect();
    CHECK(client.read(fields::battery) == 42.0f);
}
