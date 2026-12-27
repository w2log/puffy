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

TEST(saveProfileBoostAndVapor) {
    SimulatedPeak device;
    PeakPro peak(device);
    peak.connect();
    peak.saveProfile(2, "Boosted", temperature::celsius(520), 40, Boost{20, 30}, 1.0f);
    CHECK_NEAR(*device.value(fields::profileBoostHeat(2)), 20, 0.01);
    CHECK_NEAR(*device.value(fields::profileBoostTime(2)), 30, 0.01);
    CHECK_NEAR(*device.value(fields::profileVapor(2)), 1.0, 0.01);
    const auto snapshot = peak.snapshot();
    const auto* saved = snapshot.profile(2);
    CHECK(saved && saved->boost == (Boost{20, 30}) && saved->vapor == 1.0f && saved->name == "Boosted");
    // The same limits as the iPhone: 0 to 36 °F, 0 to 60 s, and the boosted session within 590 °F.
    CHECK_THROWS(PeakError, peak.saveProfile(2, "x", temperature::celsius(500), 40, Boost{37, 10}, std::nullopt),
                 is(PeakError::Kind::boostOutOfRange));
    CHECK_THROWS(PeakError, peak.saveProfile(2, "x", temperature::celsius(500), 40, Boost{10, 61}, std::nullopt),
                 is(PeakError::Kind::boostOutOfRange));
    CHECK_THROWS(PeakError, peak.saveProfile(2, "x", temperature::celsius(580), 40, Boost{20, 10}, std::nullopt),
                 is(PeakError::Kind::boostOutOfRange));
    CHECK_THROWS(PeakError, peak.saveProfile(2, "x", temperature::celsius(500), 40, std::nullopt, 0.7f),
                 is(PeakError::Kind::invalidVapor));
    CHECK_NEAR(*device.value(fields::profileBoostHeat(2)), 20, 0.01);
    peak.saveProfile(2, "Boosted", temperature::celsius(585), 40, Boost{5, 0}, 1.5f);
    CHECK_NEAR(*device.value(fields::profileBoostHeat(2)), 5, 0.01);
    CHECK_NEAR(*device.value(fields::profileVapor(2)), 1.5, 0.01);
    peak.saveProfile(2, "Renamed", temperature::celsius(585), 40, std::nullopt, std::nullopt);
    CHECK(peak.snapshot().profile(2)->boost == (Boost{5, 0}));
    CHECK(peak.snapshot().profile(2)->vapor == 1.5f);
}

TEST(settingsRefusedWhileHeating) {
    SimulatedPeak device(20);
    PeakPro peak(device);
    peak.connect();
    peak.start(1);
    CHECK_THROWS(PeakError, peak.setStealth(true), is(PeakError::Kind::stillHeating));
    CHECK_THROWS(PeakError, peak.setBrightness(0.5f), is(PeakError::Kind::stillHeating));
    CHECK_THROWS(PeakError, peak.lanternOn(), is(PeakError::Kind::stillHeating));
    CHECK_THROWS(PeakError, peak.lanternOff(), is(PeakError::Kind::stillHeating));
    CHECK_THROWS(PeakError, peak.setChargeLimit(80), is(PeakError::Kind::stillHeating));
    CHECK_THROWS(PeakError, peak.setReadyProfile(1), is(PeakError::Kind::stillHeating));
    CHECK_THROWS(PeakError, peak.rename("Hot"), is(PeakError::Kind::stillHeating));
    CHECK_THROWS(PeakError, peak.saveProfile(0, "x", temperature::celsius(500), 30, Boost{10, 15}, 0.5f),
                 is(PeakError::Kind::stillHeating));
    CHECK(device.value(fields::stealth) == uint8_t{0});
    peak.stop();
    peak.rename("Desk Peak");
    CHECK(device.value(fields::name) == std::string("Desk Peak"));
    CHECK(peak.snapshot().info.name == "Desk Peak");
    CHECK_THROWS(PeakError, peak.rename(std::string(30, 'x')), is(PeakError::Kind::nameTooLong));
}

TEST(settingsReadOnly) {
    SimulatedPeak device;
    PeakPro peak(device, /*readOnly=*/true);
    peak.connect();
    CHECK_THROWS(PeakError, peak.setStealth(true), is(PeakError::Kind::readOnly));
    CHECK_THROWS(PeakError, peak.rename("x"), is(PeakError::Kind::readOnly));
    CHECK_THROWS(PeakError, peak.saveProfile(0, "x", temperature::celsius(500), 30, Boost{10, 15}, 0.5f),
                 is(PeakError::Kind::readOnly));
}

TEST(chargeSource) {
    SimulatedPeak device;
    PeakPro peak(device);
    peak.connect();
    CHECK(peak.snapshot().chargeSource == ChargeSource::wireless);
    CHECK(chargeSource(0) == ChargeSource::usb);
    CHECK(chargeSource(2) == ChargeSource::powerDock);
    CHECK(chargeSource(3) == ChargeSource::none);
    CHECK(chargeSource(9) == ChargeSource::unknown);
}

TEST(unpluggingShowsWithinSeconds) {
    SimulatedPeak device;
    PeakPro peak(device);
    peak.connect();
    waitUntil(peak, "polled", [](const PeakSnapshot& s) { return s.celsius.has_value(); });
    device.set(fields::chargeSource, static_cast<uint8_t>(ChargeSource::none));
    device.set(fields::chargeState, static_cast<uint8_t>(ChargeState::notCharging));
    device.set(fields::battery, 64.0f);
    waitUntil(
        peak, "the charger is gone",
        [](const PeakSnapshot& s) {
            return s.chargeSource == ChargeSource::none && s.charge == ChargeState::notCharging && s.battery == 64.0f;
        },
        8s);
}

TEST(chargeLimit) {
    SimulatedPeak device;
    PeakPro peak(device);
    peak.connect();
    CHECK(peak.snapshot().canLimitCharge);
    CHECK(peak.snapshot().chargeLimit == 90.0f);
    peak.setChargeLimit(80);
    CHECK(peak.snapshot().chargeLimit == 80.0f);
    peak.setChargeLimit(100);
    CHECK(!peak.snapshot().chargeLimit);
    CHECK(peak.snapshot().canLimitCharge);
}

TEST(slowPollingStillNoticesHeatingInTime) {
    SimulatedPeak device;
    PeakPro peak(device);
    // Far over the limits, so PeakPro has to bring them back.
    peak.setPolling({.heating = 60s, .normal = 60s, .idle = 60s, .idleAfter = 0s});
    peak.connect();
    waitUntil(peak, "polled", [](const PeakSnapshot& s) { return s.celsius.has_value(); });
    std::this_thread::sleep_for(1s);
    device.pressButton();
    waitUntil(peak, "heating shows", [](const PeakSnapshot& s) { return isHeating(s.state); }, 6s);
    const float before = *peak.snapshot().celsius;
    waitUntil(peak, "it reads faster while heating", [&](const PeakSnapshot& s) { return *s.celsius != before; }, 1500ms);
    CHECK(peak.snapshot().fault == PeakSnapshot::Fault::none);
    peak.stop();
}

TEST(startingWakesSlowPolling) {
    SimulatedPeak device;
    PeakPro peak(device);
    peak.setPolling({.normal = 5s, .idle = 5s, .idleAfter = 0s});
    peak.connect();
    waitUntil(peak, "polled", [](const PeakSnapshot& s) { return s.celsius.has_value(); });
    peak.start(1);
    waitUntil(peak, "heating shows", [](const PeakSnapshot& s) { return isHeating(s.state); }, 1500ms);
    peak.stop();
}

TEST(usingPuffyEndsTheIdlePace) {
    SimulatedPeak device;
    PeakPro peak(device);
    peak.setPolling({.normal = 500ms, .idle = 5s, .idleAfter = 0s});
    peak.connect();
    waitUntil(peak, "polled", [](const PeakSnapshot& s) { return s.celsius.has_value(); });
    std::this_thread::sleep_for(500ms);
    device.pressButton();
    peak.noteUse();
    waitUntil(peak, "heating shows", [](const PeakSnapshot& s) { return isHeating(s.state); }, 1500ms);
    peak.stop();
}
