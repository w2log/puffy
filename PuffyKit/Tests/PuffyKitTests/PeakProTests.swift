import XCTest
@testable import PuffyKit

final class PeakProTests: XCTestCase {
    private func connected(speed: Double = 1) async throws -> (PeakPro, SimulatedPeak) {
        let device = SimulatedPeak(speed: speed)
        let peak = PeakPro(link: device)
        try await peak.connect()
        return (peak, device)
    }

    func testConnectLoadsDevice() async throws {
        let (peak, _) = try await connected()
        let snapshot = await peak.snapshot
        XCTAssertEqual(snapshot.connection, .connected)
        XCTAssertEqual(snapshot.info.name, "Demo Peak")
        XCTAssertEqual(snapshot.info.totalDabs, 128)
        XCTAssertEqual(snapshot.info.activated, Date(timeIntervalSince1970: 1_700_000_000))
        XCTAssertEqual(snapshot.profiles.map(\.name), ["Low", "Medium", "High", "Max"])
        XCTAssertEqual(snapshot.selectedSlot, 1)
        XCTAssertEqual(snapshot.battery, 82)
        XCTAssertEqual(snapshot.chargeLimit, 90)
        XCTAssertEqual(snapshot.sessionsLeft, 24)
    }

    func testProxyIsRefused() async {
        let device = SimulatedPeak()
        await device.set(PeakFields.apiVersion, 1 << 16)
        let peak = PeakPro(link: device)
        await assertThrows(.notAPeakPro) { try await peak.connect() }
        let connection = await peak.snapshot.connection
        XCTAssertEqual(connection, .disconnected)
    }

    func testSessionRunsToTheEnd() async throws {
        let (peak, device) = try await connected(speed: 20)
        try await peak.start(slot: 0)
        try await wait("the session is active", for: peak) { $0.state == .active && $0.total == 45 }
        try await wait("the session is over", for: peak) { $0.state == .idle }
        let log = await device.modeLog
        XCTAssertEqual(log, [7])
    }

    func testStopSendsAbortThenIdle() async throws {
        let (peak, device) = try await connected()
        try await peak.start(slot: 0)
        try await peak.stop()
        let log = await device.modeLog
        XCTAssertEqual(log, [7, 8, 2])
        let state = await device.currentState()
        XCTAssertFalse(state.isHeating)
    }

    func testIgnoredStopIsReported() async throws {
        let (peak, device) = try await connected()
        try await peak.start(slot: 0)
        await device.setIgnoresStop(true)
        await assertThrows(.stopNotConfirmed) { try await peak.stop() }
        let unconfirmed = await peak.snapshot.stopUnconfirmed
        XCTAssertTrue(unconfirmed)
        let aborts = await device.modeLog.filter { $0 == 8 }.count
        XCTAssertGreaterThan(aborts, 1, "it should keep trying")
    }

    /// Whatever the timing, a stop during a start must leave the heater off.
    func testStopWinsAgainstStart() async throws {
        var stoppedBeforeHeating = 0
        var stoppedAfterHeating = 0
        for step in 0..<20 {
            let device = SimulatedPeak(latency: .milliseconds(5))
            let peak = PeakPro(link: device)
            try await peak.connect()
            let before = await device.requestCount
            let start = Task { try await peak.start(slot: 0) }
            while await device.requestCount < before + step, await !device.modeLog.contains(7) {
                try await Task.sleep(for: .microseconds(200))
            }
            try await peak.stop()
            _ = await start.result
            let state = await device.currentState()
            XCTAssertFalse(state.isHeating, "still heating after a stop at request \(step)")
            if await device.modeLog.contains(7) {
                stoppedAfterHeating += 1
            } else {
                stoppedBeforeHeating += 1
            }
        }
        XCTAssertGreaterThan(stoppedBeforeHeating, 0, "no stop came before the start command")
        XCTAssertGreaterThan(stoppedAfterHeating, 0, "no stop came after the start command")
    }

    func testOverheatingStopsTheSession() async throws {
        let (peak, device) = try await connected(speed: 5)
        try await peak.start(slot: 0)
        await device.setTarget(celsius: 340)
        try await wait("the fault shows", for: peak) { $0.fault == .tooHot && !$0.state.isHeating }
        let log = await device.modeLog
        XCTAssertTrue(log.contains(8))
    }

    func testLosingReadingsIsAFault() async throws {
        let (peak, device) = try await connected()
        try await peak.start(slot: 0)
        try await wait("it heats", for: peak) { $0.state.isHeating }
        await device.setSilent(true)
        try await wait("the fault shows", for: peak) { $0.fault == .lostReadings }
        await peak.disconnect()
    }

    func testReconnectingDuringASession() async throws {
        let (first, device) = try await connected()
        try await first.start(slot: 0)
        await device.close()
        try await wait("the drop is noticed", for: first) { $0.connection == .disconnected }

        let second = PeakPro(link: device)
        try await second.connect()
        try await wait("it still heats", for: second) { $0.state.isHeating }
        let log = await device.modeLog
        XCTAssertEqual(log, [7], "reconnecting must not send anything")
        try await second.stop()
        let state = await device.currentState()
        XCTAssertFalse(state.isHeating)
    }

    func testWhichFailuresAreRetried() {
        XCTAssertTrue(Reconnect.shouldRetry(after: BluetoothError.timedOut(.connecting)))
        XCTAssertTrue(Reconnect.shouldRetry(after: BluetoothError.disconnected("")))
        XCTAssertTrue(Reconnect.shouldRetry(after: BluetoothError.poweredOff))
        XCTAssertTrue(Reconnect.shouldRetry(after: LoraxError.timedOut))
        XCTAssertFalse(Reconnect.shouldRetry(after: BluetoothError.timedOut(.pairing)))
        XCTAssertFalse(Reconnect.shouldRetry(after: BluetoothError.pairingOutdated))
        XCTAssertFalse(Reconnect.shouldRetry(after: PeakError.notAPeakPro))
    }

    func testStartChecks() async throws {
        let (peak, device) = try await connected()
        await assertThrows(.invalidSlot) { try await peak.start(slot: 4) }

        await device.set(PeakFields.battery, 8)
        await assertThrows(.batteryLow) { try await peak.start(slot: 0) }
        await device.set(PeakFields.battery, 80)

        await device.set(PeakFields.chamber, 0)
        await assertThrows(.noChamber) { try await peak.start(slot: 0) }
        await device.set(PeakFields.chamber, 1)

        await device.set(PeakFields.profileTemperature(0), Temperature.celsius(fahrenheit: 620))
        await assertThrows(.temperatureOutOfRange) { try await peak.start(slot: 0) }
        await device.set(PeakFields.profileTemperature(0), Temperature.celsius(fahrenheit: 590))

        await device.set(PeakFields.profileTime(0), 180)
        await assertThrows(.timeOutOfRange) { try await peak.start(slot: 0) }
        await device.set(PeakFields.profileTime(0), 120)

        var log = await device.modeLog
        XCTAssertEqual(log, [], "a refused start must not send anything")
        try await peak.start(slot: 0)
        log = await device.modeLog
        XCTAssertEqual(log, [7], "the limits themselves are allowed")
        await assertThrows(.notReady) { try await peak.start(slot: 0) }
    }

    func testBoostStaysInsideLimits() async throws {
        let (peak, _) = try await connected()
        await assertThrows(.notHeating) { try await peak.addHeat(celsius: 5) }
        try await peak.start(slot: 3)
        try await peak.addHeat(celsius: 5)
        await assertThrows(.temperatureOutOfRange) { try await peak.addHeat(celsius: 30) }
        await assertThrows(.notHeating) { try await peak.addTime(seconds: 10) }
    }

    func testOddBatteryValuesAreHidden() async throws {
        let values: [(Float, Float)] = [(100, -1), (0, 9000), (.nan, .infinity)]
        for (limit, sessions) in values {
            let device = SimulatedPeak()
            await device.set(PeakFields.chargeLimit, limit)
            await device.set(PeakFields.sessionsLeft, sessions)
            let peak = PeakPro(link: device)
            try await peak.connect()
            let snapshot = await peak.snapshot
            XCTAssertNil(snapshot.chargeLimit, "limit \(limit)")
            XCTAssertNil(snapshot.sessionsLeft, "sessions \(sessions)")
            XCTAssertEqual(snapshot.battery, 82)
            await peak.disconnect()
        }
    }

    func testTimeToFullOnlyWhileCharging() async throws {
        let cases: [(ChargeState, Float, Float?)] = [
            (.charging, 1500, 1500), (.toppingUp, 600, 600), (.charging, 0, nil), (.notCharging, 1500, nil),
        ]
        for (charge, seconds, expected) in cases {
            let device = SimulatedPeak()
            await device.set(PeakFields.chargeState, charge.rawValue)
            await device.set(PeakFields.timeToFull, seconds)
            let peak = PeakPro(link: device)
            try await peak.connect()
            let shown = await peak.snapshot.timeToFull
            XCTAssertEqual(shown, expected)
            await peak.disconnect()
        }
    }

    func testChargeLimit() async throws {
        let (peak, device) = try await connected()
        try await peak.setChargeLimit(percent: 80)
        var snapshot = await peak.snapshot
        XCTAssertEqual(snapshot.chargeLimit, 80)
        try await peak.setChargeLimit(percent: 100)
        snapshot = await peak.snapshot
        XCTAssertNil(snapshot.chargeLimit)
        XCTAssertTrue(snapshot.canLimitCharge, "it can be turned on again")
        await assertThrows(.invalidChargeLimit) { try await peak.setChargeLimit(percent: 20) }
        let stored = await device.value(PeakFields.chargeLimit)
        XCTAssertEqual(stored, 100)
    }

    func testRepeatedHeatAddsUp() async throws {
        let (peak, device) = try await connected()
        try await peak.start(slot: 0)
        let start = await device.currentTarget()
        try await peak.addHeat(celsius: 4)
        try await peak.addHeat(celsius: 4)
        let target = await device.currentTarget()
        XCTAssertEqual(target, start + 8, accuracy: 0.1)
        // The firmware caps it at 15 °F (8.3 °C).
        await assertThrows(.boostLimit) {
            try await peak.addHeat(celsius: 4)
            try await peak.addHeat(celsius: 4)
        }
        try await peak.stop()
    }

    func testRepeatedTimeAddsUp() async throws {
        for replaces in [false, true] {
            let (peak, device) = try await connected(speed: 8)
            await device.setReplacesAddedTime(replaces)
            try await peak.start(slot: 0)
            try await wait("it's active", for: peak) { $0.state == .active && $0.total == 45 }
            try await peak.addTime(seconds: 10)
            try await peak.addTime(seconds: 10)
            try await wait("both steps count", for: peak) { $0.total == 65 }
            try await peak.addTime(seconds: 5)
            try await wait("a smaller step counts", for: peak) { $0.total == 70 }
            try await peak.stop()
        }
    }

    func testSavingAProfile() async throws {
        let (peak, device) = try await connected()
        var profile = await peak.snapshot.profiles[2]
        profile.name = "Rosin"
        profile.celsius = Temperature.celsius(fahrenheit: 475)
        profile.seconds = 60
        try await peak.save(profile)
        let name = await device.value(PeakFields.profileName(2))
        XCTAssertEqual(name, "Rosin")
        let saved = await peak.snapshot.profiles[2]
        XCTAssertEqual(saved, profile)

        profile.celsius = Temperature.celsius(fahrenheit: 650)
        await assertThrows(.temperatureOutOfRange) { try await peak.save(profile) }
        profile.celsius = saved.celsius
        profile.name = String(repeating: "x", count: 32)
        await assertThrows(.nameTooLong) { try await peak.save(profile) }
    }

    func testVaporAndBoost() async throws {
        let (peak, device) = try await connected()
        var profile = await peak.snapshot.profiles[0]
        XCTAssertEqual(profile.vapor, .smooth)
        XCTAssertEqual(profile.boost, .standard)
        profile.vapor = .intense
        profile.boost = Boost(fahrenheit: 18, seconds: 20)
        try await peak.save(profile)
        let vapor = await device.value(PeakFields.profileVapor(0))
        let heat = await device.value(PeakFields.profileBoostHeat(0))
        let time = await device.value(PeakFields.profileBoostTime(0))
        XCTAssertEqual(vapor, 1)
        XCTAssertEqual(heat, 18, "stored in °F")
        XCTAssertEqual(time, 20)
        let other = await device.value(PeakFields.profileBoostHeat(1))
        XCTAssertEqual(other, 10)

        profile.celsius = Temperature.celsius(fahrenheit: 580)
        await assertThrows(.boostOutOfRange) { try await peak.save(profile) }
        profile.boost = Boost(fahrenheit: 10, seconds: 20)
        try await peak.save(profile)
    }

    func testHighBoostFromElsewhereDoesNotBlockRenaming() async throws {
        let device = SimulatedPeak()
        await device.set(PeakFields.profileBoostHeat(3), 36)
        await device.set(PeakFields.profileTemperature(3), Temperature.celsius(fahrenheit: 580))
        let peak = PeakPro(link: device)
        try await peak.connect()
        var profile = await peak.snapshot.profiles[3]
        profile.name = "Renamed"
        try await peak.save(profile)
    }

    func testOlderFirmwareWithoutVaporAndBoost() async throws {
        let device = SimulatedPeak()
        // Too short to be a number.
        for field in [PeakFields.profileVapor(0), PeakFields.profileBoostHeat(0), PeakFields.profileBoostTime(0)] {
            await device.set(Field<Data>.bytes(field.path), Data([0]))
        }
        let peak = PeakPro(link: device)
        try await peak.connect()
        let profile = await peak.snapshot.profiles[0]
        XCTAssertNil(profile.vapor)
        XCTAssertNil(profile.boost)
        let saved = SavedProfile(name: "New", celsius: 260, seconds: 45, light: nil)
        try await peak.replace(slot: 0, with: saved)
        let after = await peak.snapshot.profiles[0]
        XCTAssertEqual(after.name, "New")
        XCTAssertNil(after.boost)
    }

    func testReplaceRejectsUnsafeProfiles() async throws {
        let (peak, device) = try await connected()
        let hot = SavedProfile(name: "Hot", celsius: 330, seconds: 45, light: nil)
        await assertThrows(.temperatureOutOfRange) { try await peak.replace(slot: 0, with: hot) }
        let long = SavedProfile(name: "Long", celsius: 260, seconds: 300, light: nil)
        await assertThrows(.timeOutOfRange) { try await peak.replace(slot: 0, with: long) }
        let writes = await device.writeCount
        XCTAssertEqual(writes, 0)
        try await peak.start(slot: 0)
        let fine = SavedProfile(name: "Fine", celsius: 260, seconds: 45, light: nil)
        await assertThrows(.stillHeating) { try await peak.replace(slot: 0, with: fine) }
        try await peak.stop()
    }

    func testSavingWritesOnlyWhatChanged() async throws {
        let (peak, device) = try await connected()
        var profile = await peak.snapshot.profiles[0]
        try await peak.save(profile)
        var writes = await device.writeCount
        XCTAssertEqual(writes, 0)
        profile.seconds = 50
        try await peak.save(profile)
        writes = await device.writeCount
        XCTAssertEqual(writes, 1)
    }

    func testSettings() async throws {
        let (peak, device) = try await connected()
        var settings = await peak.snapshot.settings
        XCTAssertEqual(settings.stealth, false)
        XCTAssertEqual(settings.lanternOn, false)
        XCTAssertNil(settings.readySlot)

        let red = LightColor(red: 255, green: 0, blue: 0, animation: .steady)
        try await peak.setStealth(true)
        try await peak.setBrightness(0)
        try await peak.setReadyProfile(slot: 2)
        try await peak.lanternOn(red)
        settings = await peak.snapshot.settings
        XCTAssertEqual(settings.stealth, true)
        XCTAssertEqual(settings.readySlot, 2)
        XCTAssertEqual(settings.lanternOn, true)
        XCTAssertEqual(settings.lanternColor, red)
        let brightness = await device.value(PeakFields.brightness)
        XCTAssertEqual(brightness, Data([38, 38, 38, 38]), "the lowest level the device takes")
        try await peak.lanternOff()
        let remaining = await device.value(PeakFields.lanternRemaining)
        XCTAssertEqual(remaining, 0)
    }

    func testPowerOffEndsTheSessionFirst() async throws {
        let (peak, device) = try await connected()
        try await peak.start(slot: 0)
        try await peak.powerOff()
        let log = await device.modeLog
        XCTAssertEqual(log, [7, 8, 2, 0])
        try await wait("the link is gone", for: peak) { $0.connection == .disconnected }
    }

    func testDroppedLinkAndReconnect() async throws {
        let (peak, device) = try await connected()
        await device.close()
        try await wait("the drop is noticed", for: peak) { $0.connection == .disconnected }
        try await peak.connect()
        let connection = await peak.snapshot.connection
        XCTAssertEqual(connection, .connected)
    }

    func testReadOnlyNeverWrites() async throws {
        let device = SimulatedPeak()
        let peak = PeakPro(link: device, isReadOnly: true)
        try await peak.connect()
        await assertThrows(.readOnly) { try await peak.start(slot: 0) }
        await assertThrows(.readOnly) { try await peak.stop() }
        try? await peak.setStealth(true)
        try? await peak.rename("Changed")
        try? await peak.powerOff()
        let writes = await device.writeCount
        XCTAssertEqual(writes, 0)
        let battery = await peak.snapshot.battery
        XCTAssertEqual(battery, 82)
    }

    func testSilentDeviceTimesOut() async throws {
        let device = SimulatedPeak()
        await device.setSilent(true)
        let client = LoraxClient(link: device, timeout: .milliseconds(100))
        do {
            try await client.connect()
            XCTFail("expected a timeout")
        } catch {
            XCTAssertEqual(error as? LoraxError, .timedOut)
        }
    }
}
