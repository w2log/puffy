// Port of the safety parts of PuffyKitTests/PeakProTests.swift, against the simulated Peak.

#include "check.h"
#include "device/peak_pro.h"
#include "protocol/peak_fields.h"
#include "transport/simulated_peak.h"

#include <thread>

using namespace puffy;
using namespace std::chrono_literals;

namespace {

template <class Predicate>
void waitUntil(PeakPro& peak, const char* what, Predicate done, std::chrono::milliseconds limit = 10s) {
    const auto end = std::chrono::steady_clock::now() + limit;
    while (std::chrono::steady_clock::now() < end) {
        if (done(peak.snapshot())) return;
        std::this_thread::sleep_for(20ms);
    }
    throw check::Failure(std::string("timed out waiting until ") + what);
}

auto is(PeakError::Kind kind) {
    return [kind](const PeakError& error) { return error.kind == kind; };
}

}  // namespace

TEST(connectLoadsTheDevice) {
    SimulatedPeak device;
    PeakPro peak(device);
    int updates = 0;
    peak.setObserver([&](const PeakSnapshot&) { ++updates; });
    peak.connect();
    const auto s = peak.snapshot();
    CHECK(s.connection == PeakSnapshot::Connection::connected);
    CHECK(s.info.name == "Demo Peak");
    CHECK(s.info.firmware == 39u);
    CHECK(s.profiles.size() == 4);
    CHECK(s.profiles[3].name == "Max");
    CHECK(s.profiles[1].color == (LightColor{47, 191, 113}));
    CHECK(s.profiles[0].boost == (Boost{10, 15}));
    CHECK(s.selectedSlot == 1);
    CHECK(s.battery == 82.0f);
    CHECK(s.settings.brightness.has_value());
    CHECK(updates > 0);
    waitUntil(peak, "polled", [](const PeakSnapshot& s) { return s.celsius.has_value(); });
}

TEST(startAndStop) {
    SimulatedPeak device(20);
    PeakPro peak(device);
    peak.connect();
    peak.start(2);
    CHECK(isHeating(device.currentState()));
    CHECK(device.value(fields::selectedProfile) == int8_t{2});
    waitUntil(peak, "heating shows", [](const PeakSnapshot& s) { return isHeating(s.state); });
    peak.stop();
    CHECK(!isHeating(device.currentState()));
    CHECK(!peak.snapshot().stopUnconfirmed);
}

TEST(readOnlyNeverHeats) {
    SimulatedPeak device;
    PeakPro peak(device, /*readOnly=*/true);
    peak.connect();
    CHECK_THROWS(PeakError, peak.start(1), is(PeakError::Kind::readOnly));
    CHECK_THROWS(PeakError, peak.saveProfile(1, "x", 250, 30), is(PeakError::Kind::readOnly));
    CHECK(device.currentState() == PeakState::idle);
}

TEST(refusesProfilesOutsideTheLimits) {
    SimulatedPeak device;
    device.set(fields::profileTemperature(0), temperature::celsius(650));
    device.set(fields::profileTime(1), 300.0f);
    PeakPro peak(device);
    peak.connect();
    CHECK_THROWS(PeakError, peak.start(0), is(PeakError::Kind::temperatureOutOfRange));
    CHECK_THROWS(PeakError, peak.start(1), is(PeakError::Kind::timeOutOfRange));
    CHECK_THROWS(PeakError, peak.start(4), is(PeakError::Kind::invalidSlot));
    CHECK(device.currentState() == PeakState::idle);
}

TEST(refusesWithoutChamberOrBattery) {
    SimulatedPeak device;
    PeakPro peak(device);
    peak.connect();
    device.set(fields::chamber, static_cast<uint8_t>(Chamber::none));
    CHECK_THROWS(PeakError, peak.start(1), is(PeakError::Kind::noChamber));
    device.set(fields::chamber, static_cast<uint8_t>(Chamber::xl));
    device.set(fields::battery, 5.0f);
    CHECK_THROWS(PeakError, peak.start(1), is(PeakError::Kind::batteryLow));
    CHECK(device.currentState() == PeakState::idle);
}

TEST(unconfirmedStopIsReported) {
    SimulatedPeak device(20);
    PeakPro peak(device);
    peak.connect();
    peak.start(1);
    device.setIgnoresStop(true);
    CHECK_THROWS(PeakError, peak.stop(), is(PeakError::Kind::stopNotConfirmed));
    CHECK(peak.snapshot().stopUnconfirmed);
    device.setIgnoresStop(false);
    peak.stop();
    CHECK(!peak.snapshot().stopUnconfirmed);
}

TEST(tooHotStopsTheSession) {
    SimulatedPeak device(1);
    PeakPro peak(device);
    peak.connect();
    peak.start(1);
    device.setCelsius(temperature::celsius(620));
    waitUntil(peak, "the fault", [](const PeakSnapshot& s) { return s.fault == PeakSnapshot::Fault::tooHot; });
    waitUntil(peak, "stopped", [&](const PeakSnapshot&) { return !isHeating(device.currentState()); });
}

TEST(lostReadingsStopTheSession) {
    SimulatedPeak device(1);
    PeakPro peak(device, false, 300ms);
    peak.connect();
    peak.start(1);
    waitUntil(peak, "heating shows", [](const PeakSnapshot& s) { return isHeating(s.state); });
    device.setSilent(true);
    waitUntil(peak, "the fault", [](const PeakSnapshot& s) { return s.fault == PeakSnapshot::Fault::lostReadings; });
    device.setSilent(false);
    waitUntil(peak, "stopped", [&](const PeakSnapshot&) { return !isHeating(device.currentState()); });
}

TEST(addHeatUpToTheFirmwareLimit) {
    SimulatedPeak device(20);
    PeakPro peak(device);
    peak.connect();
    peak.start(1);
    const float before = device.currentTarget();
    peak.addHeat(10.0f * 5 / 9);
    CHECK(device.currentTarget() > before + 5);
    peak.addHeat(5.0f * 5 / 9);
    // The simulated firmware allows 15 °F in all and caps the rest silently.
    CHECK_THROWS(PeakError, peak.addHeat(5.0f * 5 / 9), is(PeakError::Kind::boostLimit));
    peak.stop();
    CHECK_THROWS(PeakError, peak.addHeat(1), is(PeakError::Kind::notHeating));
}

TEST(addTimeWhileActive) {
    SimulatedPeak device(20);
    PeakPro peak(device);
    peak.connect();
    peak.start(1);
    CHECK_THROWS(PeakError, peak.addTime(10), is(PeakError::Kind::notHeating));  // still preheating
    waitUntil(peak, "active", [&](const PeakSnapshot&) { return device.currentState() == PeakState::active; });
    const float total = device.currentTotal();
    peak.addTime(10);
    CHECK(device.currentTotal() >= total + 9.9f);
    peak.stop();
}

TEST(saveProfileWritesOnlyChanges) {
    SimulatedPeak device;
    PeakPro peak(device);
    peak.connect();
    peak.saveProfile(2, "Hotter", temperature::celsius(530), 50);
    CHECK(device.value(fields::profileName(2)) == std::string("Hotter"));
    CHECK_NEAR(temperature::fahrenheit(*device.value(fields::profileTemperature(2))), 530, 0.01);
    CHECK(peak.snapshot().profile(2)->seconds == 50);
    CHECK_THROWS(PeakError, peak.saveProfile(2, "x", temperature::celsius(620), 50), is(PeakError::Kind::temperatureOutOfRange));
    CHECK_THROWS(PeakError, peak.saveProfile(2, std::string(40, 'x'), temperature::celsius(500), 50), is(PeakError::Kind::nameTooLong));
    // 585 °F plus the 10 °F boost would pass 590 °F.
    CHECK_THROWS(PeakError, peak.saveProfile(2, "x", temperature::celsius(585), 50), is(PeakError::Kind::boostOutOfRange));
}

TEST(noEditsWhileHeating) {
    SimulatedPeak device(20);
    PeakPro peak(device);
    peak.connect();
    peak.start(1);
    CHECK_THROWS(PeakError, peak.select(0), is(PeakError::Kind::stillHeating));
    CHECK_THROWS(PeakError, peak.saveProfile(0, "x", temperature::celsius(500), 30), is(PeakError::Kind::stillHeating));
    peak.stop();
    peak.select(0);
    CHECK(peak.snapshot().selectedSlot == 0);
}

TEST(dropShowsDisconnected) {
    SimulatedPeak device;
    PeakPro peak(device);
    peak.connect();
    device.dropConnection();
    waitUntil(peak, "disconnected", [](const PeakSnapshot& s) {
        return s.connection == PeakSnapshot::Connection::disconnected;
    });
    peak.connect();
    CHECK(peak.snapshot().connection == PeakSnapshot::Connection::connected);
}

TEST(settings) {
    SimulatedPeak device;
    PeakPro peak(device);
    peak.connect();
    peak.setStealth(true);
    CHECK(device.value(fields::stealth) == uint8_t{1});
    peak.setBrightness(0.01f);
    CHECK(device.value(fields::brightness) == Bytes(4, 38));  // clamped to 0.15
    peak.lanternOn(LightColor{255, 0, 0});
    CHECK(peak.snapshot().settings.lanternOn == true);
    CHECK(device.value(fields::lanternRemaining) == 7200.0f);
    peak.lanternOff();
    CHECK(device.value(fields::lanternRemaining) == 0.0f);
    CHECK_THROWS(PeakError, peak.setChargeLimit(30), is(PeakError::Kind::invalidChargeLimit));
}
