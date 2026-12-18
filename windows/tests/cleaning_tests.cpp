// Port of the cleaning part of PuffyKitTests/CareTests.swift.

#include "check.h"
#include "device/peak_pro.h"
#include "protocol/peak_fields.h"
#include "transport/simulated_peak.h"

#include <filesystem>
#include <thread>

using namespace puffy;
using namespace std::chrono_literals;

namespace {

template <class Predicate>
void waitFor(PeakPro& peak, const char* what, Predicate done, std::chrono::milliseconds limit = 20s) {
    const auto end = std::chrono::steady_clock::now() + limit;
    while (std::chrono::steady_clock::now() < end) {
        if (done(peak.snapshot())) return;
        std::this_thread::sleep_for(20ms);
    }
    throw check::Failure(std::string("timed out waiting until ") + what);
}

/// The demo's fourth profile is Max, 550 °F for 30 s.
void checkRestored(SimulatedPeak& device) {
    CHECK_NEAR(*device.value(fields::profileTemperature(3)), temperature::celsius(550), 0.05);
    CHECK_NEAR(*device.value(fields::profileTime(3)), 30, 0.05);
}

std::filesystem::path scratchFolder(const char* name) {
    auto folder = std::filesystem::temp_directory_path() / "puffy-tests" / name;
    std::filesystem::remove_all(folder);
    return folder;
}

}  // namespace

TEST(cleaningStaysLowAndRestoresTheProfile) {
    SimulatedPeak device(6);
    PeakPro peak(device);
    peak.connect();
    const auto selectedBefore = device.value(fields::selectedProfile);
    peak.startCleaning(300);
    CHECK(peak.snapshot().cleaningCelsius.has_value());
    CHECK(peak.snapshot().hasBorrowedProfile);
    CHECK(device.value(fields::selectedProfile) == int8_t{3});
    waitFor(peak, "it's warm", [](const PeakSnapshot& s) { return s.state == PeakState::active && s.elapsed.value_or(0) > 5; });
    CHECK_NEAR(*peak.snapshot().targetCelsius, temperature::celsius(300), 0.5);
    CHECK_THROWS(PeakError, peak.addHeat(5), [](const PeakError& e) { return e.kind == PeakError::Kind::notDuringCleaning; });
    waitFor(peak, "it's over", [](const PeakSnapshot& s) { return !s.cleaningCelsius && !s.hasBorrowedProfile; });
    CHECK(peak.snapshot().fault == PeakSnapshot::Fault::none);
    CHECK(peak.snapshot().cleaningsFinished == 1);
    checkRestored(device);
    CHECK(device.value(fields::selectedProfile) == selectedBefore);
}

/// Firmware that won't go below 400 °F, not even during the session.
TEST(cleaningStopsWhenTheDeviceHeatsMore) {
    SimulatedPeak device(2);
    device.setMinimumTarget(204);
    PeakPro peak(device);
    peak.connect();
    peak.startCleaning(325);
    waitFor(peak, "Puffy gives up", [](const PeakSnapshot& s) {
        return s.fault == PeakSnapshot::Fault::cleaningNotFollowed && !s.hasBorrowedProfile;
    });
    CHECK(!isHeating(device.currentState()));
    CHECK(peak.snapshot().cleaningsFinished == 0);
    checkRestored(device);
}

TEST(cleaningTemperatureIsClamped) {
    SimulatedPeak device(1);
    PeakPro peak(device);
    peak.connect();
    peak.startCleaning(900);
    CHECK_NEAR(*device.value(fields::profileTemperature(3)), temperature::celsius(350), 0.05);
    CHECK_NEAR(*device.value(fields::profileTime(3)), 30, 0.05);
    peak.stop();
    waitFor(peak, "it's put back", [](const PeakSnapshot& s) { return !s.hasBorrowedProfile; });
    checkRestored(device);
}

/// A crash mid-cleaning leaves the backup on disk. The next connection puts the profile back.
TEST(backupSurvivesACrash) {
    const auto folder = scratchFolder("crash");
    SimulatedPeak device(20);
    {
        PeakPro peak(device);
        peak.setBackupFolder(folder);
        peak.connect();
        peak.startCleaning(325);
        CHECK(std::filesystem::exists(folder));
        CHECK(!std::filesystem::is_empty(folder));
        // Gone without ending the cleaning, as if the app was killed.
        device.dropConnection();
    }
    CHECK_NEAR(*device.value(fields::profileTemperature(3)), temperature::celsius(325), 0.05);
    // The device finishes on its own.
    SimulatedPeak& same = device;
    PeakPro again(same);
    again.setBackupFolder(folder);
    waitFor(again, "the device is idle", [&](const PeakSnapshot&) { return !isHeating(same.currentState()); });
    again.connect();
    waitFor(again, "it's put back", [](const PeakSnapshot& s) { return !s.hasBorrowedProfile; });
    checkRestored(device);
    CHECK(std::filesystem::is_empty(folder));
}

/// A change made elsewhere since, like in Puffco's app, wins over the backup.
TEST(restoreKeepsNewerChanges) {
    SimulatedPeak device(1);
    PeakPro peak(device);
    peak.connect();
    peak.startCleaning(325);
    peak.stop();
    device.set(fields::profileTime(3), 45.0f);
    waitFor(peak, "it's put back", [](const PeakSnapshot& s) { return !s.hasBorrowedProfile; });
    CHECK_NEAR(*device.value(fields::profileTemperature(3)), temperature::celsius(550), 0.05);
    CHECK_NEAR(*device.value(fields::profileTime(3)), 45, 0.05);
}
