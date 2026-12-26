#include "check.h"
#include "device/battery_learner.h"
#include "device/peak_pro.h"
#include "protocol/peak_fields.h"
#include "transfer/battery_file.h"
#include "transport/simulated_peak.h"

#include <fstream>
#include <thread>

using namespace puffy;
using namespace puffy::battery;
using namespace std::chrono_literals;

namespace {

PeakSnapshot idle(float percent, int dabs) {
    PeakSnapshot s;
    s.connection = PeakSnapshot::Connection::connected;
    s.state = PeakState::idle;
    s.info.serialNumber = "PEAK1";
    s.info.totalDabs = dabs;
    s.battery = percent;
    s.charge = ChargeState::notCharging;
    s.chargeSource = ChargeSource::none;
    s.targetCelsius = 240.0f;
    return s;
}

PeakSnapshot heating(PeakSnapshot s, PeakState state = PeakState::active, float elapsed = 10) {
    s.state = state;
    if (state == PeakState::active) s.elapsed = elapsed;
    return s;
}

// One whole session, from `percent` down by `used`, ending at `now` + 100.
void session(Learner& learner, double& now, float percent, float used, int& dabs) {
    learner.follow(idle(percent, dabs), now);
    learner.follow(heating(idle(percent, dabs), PeakState::preheating), now + 1);
    learner.follow(heating(idle(percent, dabs), PeakState::active, 20), now + 20);
    ++dabs;
    learner.follow(idle(percent - used - 1, dabs), now + 40);
    learner.follow(idle(percent - used, dabs), now + 101);
    now += 200;
}

Sample sample(const std::string& id, const std::string& from, double date, float used, int startDabs, int endDabs,
              Sample::Kind kind = Sample::Kind::watched) {
    Sample s;
    s.id = id;
    s.from = from;
    s.kind = kind;
    s.date = date;
    s.startPercent = 80;
    s.endPercent = 80 - used;
    s.startDabs = startDabs;
    s.endDabs = endDabs;
    return s;
}

}  // namespace

TEST(batteryLearnsFromWatchedSessions) {
    Learner learner;
    double now = 1'000'000;
    int dabs = 100;
    float percent = 90;
    for (int i = 0; i < 4; ++i, percent -= 8) session(learner, now, percent, 8, dabs);
    const auto& samples = learner.book().peaks.at("PEAK1").samples;
    CHECK(samples.size() == 4);
    CHECK(samples[0].kind == Sample::Kind::watched);
    CHECK_NEAR(samples[0].used(), 8, 0.01);
    CHECK(samples[0].startDabs == 100);
    CHECK(samples[0].endDabs == 101);
    CHECK(samples[0].celsius == 240.0f);
    CHECK(samples[0].seconds == 20.0f);
    auto e = learner.estimate(idle(percent, dabs));
    CHECK(e.sessionsSeen == 4);
    CHECK(!e.sessionsLeft);

    session(learner, now, percent, 8, dabs);
    percent -= 8;
    auto s = idle(percent, dabs);
    s.sessionsLeft = 12;
    e = learner.estimate(s);
    CHECK_NEAR(*e.perSession, 8, 0.01);
    CHECK(e.sessionsLeft == 4);
    // The Peak assumes 38 / 12 ≈ 3.2 % a session.
    CHECK_NEAR(*e.health, 38.0 / 12 / 8, 0.01);
}

TEST(batteryIgnoresSessionsWhilePluggedIn) {
    Learner learner;
    double now = 0;
    auto start = idle(80, 10);
    learner.follow(start, now);
    auto charging = heating(start);
    charging.charge = ChargeState::charging;
    charging.chargeSource = ChargeSource::usb;
    learner.follow(charging, 1);
    learner.follow(idle(75, 11), 30);
    learner.follow(idle(75, 11), 100);
    CHECK(learner.book().peaks.at("PEAK1").samples.empty());
}

TEST(batteryIgnoresCleaningAndAbortedHeats) {
    Learner learner;
    auto start = idle(80, 10);
    learner.follow(start, 0);
    auto cleaning = heating(start);
    cleaning.cleaningCelsius = 160.0f;
    learner.follow(cleaning, 1);
    learner.follow(idle(78, 10), 100);
    learner.follow(heating(idle(78, 10), PeakState::preheating), 200);
    learner.follow(idle(77, 10), 300);
    CHECK(learner.book().peaks.at("PEAK1").samples.empty());
}

TEST(batteryDropsASessionWhenTheLinkDrops) {
    Learner learner;
    learner.follow(idle(80, 10), 0);
    learner.follow(heating(idle(80, 10)), 1);
    auto gone = idle(80, 10);
    gone.connection = PeakSnapshot::Connection::disconnected;
    learner.follow(gone, 10);
    learner.follow(idle(72, 11), 200);
    learner.follow(idle(72, 11), 300);
    const auto& samples = learner.book().peaks.at("PEAK1").samples;
    CHECK(samples.size() == 1);
    CHECK(samples[0].kind == Sample::Kind::missed);
    CHECK(samples[0].sessions() == 1);
    CHECK_NEAR(samples[0].used(), 8, 0.01);
}

TEST(batteryCountsSessionsBetweenConnections) {
    Learner learner;
    learner.follow(idle(90, 200), 0);
    auto gone = idle(90, 200);
    gone.connection = PeakSnapshot::Connection::disconnected;
    learner.follow(gone, 10);
    learner.follow(idle(54, 204), 5000);
    const auto& samples = learner.book().peaks.at("PEAK1").samples;
    CHECK(samples.size() == 1);
    CHECK(samples[0].sessions() == 4);
    CHECK_NEAR(samples[0].used() / samples[0].sessions(), 9, 0.01);

    Learner restarted(learner.book());
    restarted.follow(idle(45, 205), 9000);
    CHECK(restarted.book().peaks.at("PEAK1").samples.size() == 2);
}

TEST(batteryIgnoresAChargeBetweenConnections) {
    Learner learner;
    learner.follow(idle(40, 200), 0);
    Learner later(learner.book());
    later.follow(idle(85, 203), 5000);
    CHECK(later.book().peaks.at("PEAK1").samples.empty());

    auto plugged = idle(85, 203);
    plugged.chargeSource = ChargeSource::wireless;
    Learner third;
    third.follow(plugged, 0);
    Learner fourth(third.book());
    fourth.follow(idle(70, 205), 6000);
    CHECK(fourth.book().peaks.at("PEAK1").samples.empty());
}

TEST(batteryHeatingAgainBeforeSettlingEndsTheLastOne) {
    Learner learner;
    learner.follow(idle(80, 10), 0);
    learner.follow(heating(idle(80, 10)), 1);
    learner.follow(idle(73, 11), 50);
    learner.follow(heating(idle(73, 11)), 70);
    const auto& samples = learner.book().peaks.at("PEAK1").samples;
    CHECK(samples.size() == 1);
    CHECK_NEAR(samples[0].used(), 7, 0.01);
}

TEST(batteryEstimateCountsRecentSessionsMore) {
    PeakRecord record;
    for (int i = 0; i < 10; ++i) record.add(sample("old" + std::to_string(i), "pc", i, 3, i, i + 1));
    for (int i = 10; i < 20; ++i) record.add(sample("new" + std::to_string(i), "pc", i, 9, i, i + 1));
    const auto e = estimate(record, 80.0f, std::nullopt);
    CHECK(*e.perSession > 7);
    CHECK(*e.perSession < 9);
    CHECK(!e.health);
}

TEST(batteryEstimateIgnoresOddReadings) {
    PeakRecord record;
    for (int i = 0; i < 19; ++i) record.add(sample(std::to_string(i), "pc", i, 5, i, i + 1));
    record.add(sample("odd", "pc", 30, 45, 30, 31));
    CHECK_NEAR(*estimate(record, 50.0f, std::nullopt).perSession, 5, 0.01);
}

TEST(batteryStartOverForgetsSamples) {
    PeakRecord record;
    for (int i = 0; i < 6; ++i) record.add(sample(std::to_string(i), "pc", i, 5, i, i + 1));
    record.startOver(100);
    CHECK(record.samples.empty());
    CHECK(estimate(record, 50.0f, 10).sessionsSeen == 0);
}

TEST(batteryMergeSkipsWhatItHas) {
    PeakRecord pc;
    pc.add(sample("a", "pc", 100, 8, 10, 11));
    PeakRecord phone;
    phone.add(sample("b", "iphone", 500, 7, 20, 21));
    CHECK(pc.merge(phone) == 1);
    CHECK(pc.merge(phone) == 0);
    CHECK(pc.samples.size() == 2);
    CHECK(pc.samples[1].id == "b");
}

TEST(batteryMergeCountsTheSameSessionOnce) {
    PeakRecord pc;
    pc.add(sample("a", "pc", 100, 8, 10, 11));
    PeakRecord phone;
    phone.add(sample("b", "iphone", 110, 8, 10, 11));
    PeakRecord both;
    auto x = sample("x", "pc", 1000, 6, 0, 0);
    x.startDabs.reset();
    x.endDabs.reset();
    both.add(x);
    auto y = sample("y", "iphone", 1020, 6, 0, 0);
    y.startDabs.reset();
    y.endDabs.reset();
    PeakRecord other;
    other.add(y);
    CHECK(pc.merge(phone) == 0);
    CHECK(both.merge(other) == 0);
}

TEST(batteryMergeKeepsTheNarrowerMeasurement) {
    PeakRecord pc;
    // The PC missed dabs 10 to 14, and the phone watched dab 12.
    pc.add(sample("wide", "pc", 100, 30, 10, 14, Sample::Kind::missed));
    PeakRecord phone;
    phone.add(sample("narrow", "iphone", 90, 8, 12, 13));
    CHECK(pc.merge(phone) == 1);
    CHECK(pc.samples.size() == 1);
    CHECK(pc.samples[0].id == "narrow");
    PeakRecord again;
    again.add(sample("wide2", "iphone", 100, 30, 10, 14, Sample::Kind::missed));
    CHECK(pc.merge(again) == 0);
}

TEST(batteryMergeTakesTheLaterStartOver) {
    PeakRecord pc;
    pc.add(sample("a", "pc", 100, 8, 10, 11));
    pc.add(sample("b", "pc", 300, 8, 11, 12));
    PeakRecord phone;
    phone.resetAt = 200;
    phone.add(sample("c", "iphone", 50, 8, 1, 2));
    pc.merge(phone);
    CHECK(pc.resetAt == 200.0);
    CHECK(pc.samples.size() == 1);
    CHECK(pc.samples[0].id == "b");
}

TEST(batteryFileRoundTrips) {
    Book book;
    auto& record = book.peaks["PEAK1"];
    record.resetAt = 1'766'250'000;
    auto s = sample("A", "pc", 1'766'253'600, 8, 7012, 7013);
    s.celsius = 232.0f;
    s.seconds = 45.0f;
    record.add(s);
    record.add(sample("B", "iphone", 1'766'260'000, 20, 7013, 7016, Sample::Kind::missed));
    record.lastSeen = LastSeen{1'766'260'000, 52, 7016, false};
    CHECK(parse(format(book)) == book);

    const auto sent = parse(format(book, false));
    CHECK(!sent.peaks.at("PEAK1").lastSeen);
    CHECK(sent.peaks.at("PEAK1").samples == record.samples);

    CHECK(isoDate(1'766'253'600) == "2025-12-20T18:00:00Z");
    CHECK(parseIsoDate("2025-12-20T18:00:00Z") == 1'766'253'600.0);
    CHECK(!parseIsoDate("yesterday"));
    CHECK_THROWS(std::runtime_error, parse("{\"version\":2,\"peaks\":{}}"), [](const auto&) { return true; });
}

TEST(batteryFileSkipsBrokenSamples) {
    const auto book = parse(R"({"version":1,"peaks":{"P":{"samples":[
        {"id":"ok","from":"iphone","kind":"watched","date":"2026-01-01T00:00:00Z","startPercent":80,"endPercent":72},
        {"id":"nodate","kind":"watched","startPercent":80,"endPercent":72},
        {"id":"weird","kind":"guessed","date":"2026-01-01T00:00:00Z","startPercent":80,"endPercent":72},
        {"id":"range","kind":"watched","date":"2026-01-01T00:00:00Z","startPercent":180,"endPercent":72}
    ]}}})");
    CHECK(book.peaks.at("P").samples.size() == 1);
    CHECK(book.peaks.at("P").samples[0].id == "ok");
}

TEST(batteryFileSavesAndLoads) {
    const auto folder = std::filesystem::temp_directory_path() / "puffy-tests" / "battery";
    std::filesystem::remove_all(folder);
    const auto file = folder / "battery.json";
    CHECK(load(file).peaks.empty());
    Book book;
    book.peaks["PEAK1"].add(sample("A", "pc", 1000, 8, 1, 2));
    save(file, book);
    CHECK(load(file) == book);
    std::ofstream(file) << "{broken";
    CHECK(load(file).peaks.empty());
    CHECK(std::filesystem::exists(folder / "battery-unreadable.json"));
}

TEST(batterySimulatedPeakDrainsWhenUnplugged) {
    SimulatedPeak device(40);
    device.set(fields::chargeState, static_cast<uint8_t>(ChargeState::notCharging));
    device.set(fields::chargeSource, static_cast<uint8_t>(ChargeSource::none));
    PeakPro peak(device);
    peak.connect();
    peak.start(3);
    const auto end = std::chrono::steady_clock::now() + 10s;
    while (std::chrono::steady_clock::now() < end && device.value(fields::battery) == 82.0f) {
        std::this_thread::sleep_for(20ms);
    }
    CHECK(device.value(fields::battery) < 82.0f);
    peak.stop();
}

namespace {

PeakSnapshot gone(PeakSnapshot s) {
    s.connection = PeakSnapshot::Connection::disconnected;
    return s;
}

constexpr double hour = 3600;

}  // namespace

TEST(batteryMeasuresIdleWhileConnected) {
    Learner learner;
    learner.follow(idle(80, 10), 0);
    learner.follow(idle(79, 10), 1 * hour);
    learner.follow(idle(78, 10), 2 * hour);
    CHECK(learner.follow(gone(idle(78, 10)), 2 * hour + 10));
    const auto& record = learner.book().peaks.at("PEAK1");
    CHECK(record.idle.size() == 1);
    CHECK(record.idle[0].connected);
    CHECK_NEAR(record.idle[0].used(), 2, 0.01);
    CHECK_NEAR(record.idle[0].hours(), 2, 0.01);
}

TEST(batteryIdleStopsForUseChargingAndTheLantern) {
    Learner learner;
    learner.follow(idle(80, 10), 0);
    learner.follow(idle(80, 10), 0.4 * hour);
    learner.follow(heating(idle(80, 10)), 0.45 * hour);
    CHECK(learner.book().peaks.at("PEAK1").idle.empty());

    Learner second;
    second.follow(idle(80, 10), 0);
    auto plugged = idle(79, 10);
    plugged.chargeSource = ChargeSource::usb;
    second.follow(idle(79, 10), 2 * hour);
    second.follow(plugged, 2 * hour + 1);
    CHECK(second.book().peaks.at("PEAK1").idle.size() == 1);
    second.follow(plugged, 5 * hour);
    CHECK(second.book().peaks.at("PEAK1").idle.size() == 1);

    Learner third;
    auto lantern = idle(80, 10);
    lantern.settings.lanternOn = true;
    third.follow(lantern, 0);
    third.follow(lantern, 3 * hour);
    third.follow(gone(lantern), 3 * hour + 1);
    CHECK(third.book().peaks.at("PEAK1").idle.empty());
}

TEST(batteryLongIdleIsSavedInParts) {
    Learner learner;
    for (int h = 0; h <= 9; ++h) learner.follow(idle(90.0f - h * 0.5f, 10), h * hour);
    CHECK(learner.book().peaks.at("PEAK1").idle.size() == 2);
}

TEST(batteryMeasuresIdleWhileAway) {
    Learner learner;
    learner.follow(idle(80, 10), 0);
    learner.follow(idle(80, 10), 100);
    learner.follow(gone(idle(80, 10)), 200);
    Learner restarted(learner.book());
    restarted.follow(idle(78, 10), 100 + 10 * hour);
    const auto& record = restarted.book().peaks.at("PEAK1");
    CHECK(record.samples.empty());
    CHECK(record.idle.size() == 1);
    CHECK(!record.idle[0].connected);
    CHECK_NEAR(record.idle[0].hours(), 10, 0.01);
    CHECK_NEAR(record.idle[0].used(), 2, 0.01);
}

TEST(batteryIdleRateShowsWithoutEverDisconnecting) {
    // 2.25 % an hour, in fractions of a %, over days of being connected.
    Learner learner;
    for (int minute = 0; minute <= 24 * 60; ++minute) learner.follow(idle(80.0f - minute * 0.0375f, 10), minute * 60.0);
    auto e = learner.estimate(idle(26, 10));
    CHECK_NEAR(*e.idleConnected, 2.25, 0.01);
    CHECK(!e.idleAway);
    CHECK(e.idleAwayHours == 0);
    CHECK(!e.connectionCost());

    learner.follow(gone(idle(26, 10)), 24 * hour + 1);
    learner.follow(idle(25.5f, 10), 26 * hour);
    e = learner.estimate(idle(25.5f, 10));
    CHECK_NEAR(*e.idleAway, 0.25, 0.01);
    CHECK_NEAR(*e.connectionCost(), 2.0, 0.01);
}

TEST(batteryEstimatesWhatTheConnectionCosts) {
    PeakRecord record;
    IdleSample on{"on", "pc", true, 0, 8 * hour, 80, 76};
    IdleSample off{"off", "pc", false, 10 * hour, 30 * hour, 76, 74};
    record.add(on);
    auto e = estimate(record, 70.0f, std::nullopt);
    CHECK_NEAR(*e.idleConnected, 0.5, 0.001);
    CHECK(!e.idleAway);
    CHECK(!e.connectionCost());
    record.add(off);
    e = estimate(record, 70.0f, std::nullopt);
    CHECK_NEAR(*e.idleAway, 0.1, 0.001);
    CHECK_NEAR(*e.connectionCost(), 0.4, 0.001);
}

TEST(batteryTakesIdleDrainOffMissedSessions) {
    PeakRecord record;
    record.add(IdleSample{"off", "pc", false, 0, 20 * hour, 80, 78});
    // Five sessions over ten hours away: 30 %, of which 1 % was idle.
    auto missed = sample("m", "pc", 40 * hour, 30, 10, 15, Sample::Kind::missed);
    missed.startDate = 30 * hour;
    record.add(missed);
    CHECK_NEAR(*estimate(record, 50.0f, std::nullopt).perSession, 29.0 / 5, 0.01);
}

TEST(batteryMergeDropsAwayTimeTheOtherWasConnected) {
    PeakRecord pc;
    pc.add(IdleSample{"pcAway", "pc", false, 0, 10 * hour, 80, 78});
    PeakRecord phone;
    phone.add(IdleSample{"phoneOn", "iphone", true, 2 * hour, 6 * hour, 80, 79});
    CHECK(pc.merge(phone) == 1);
    CHECK(pc.idle.size() == 1);
    CHECK(pc.idle[0].id == "phoneOn");
    PeakRecord back;
    back.add(IdleSample{"pcAway2", "pc", false, 0, 10 * hour, 80, 78});
    CHECK(pc.merge(back) == 0);
    CHECK(pc.merge(phone) == 0);
}

TEST(batteryFileKeepsIdleReadings) {
    Book book;
    auto& record = book.peaks["PEAK1"];
    record.add(IdleSample{"I", "pc", false, 1'766'250'000, 1'766'290'000, 80, 77});
    auto missed = sample("M", "pc", 1'766'300'000, 20, 1, 4, Sample::Kind::missed);
    missed.startDate = 1'766'290'000;
    record.add(missed);
    CHECK(parse(format(book)) == book);
}

TEST(batteryStartOverForgetsIdle) {
    PeakRecord record;
    record.add(IdleSample{"I", "pc", true, 0, 8 * hour, 80, 76});
    record.startOver(9 * hour);
    CHECK(record.idle.empty());
}
