import XCTest
@testable import PuffyKit

final class CurveTests: XCTestCase {
    private let cooling = HeatCurve(name: "Cooling", points: [
        .init(seconds: 0, fahrenheit: 530), .init(seconds: 40, fahrenheit: 430),
    ])

    private func connected(
        _ device: SimulatedPeak, _ backups: any CurveBackupStore = MemoryBackupStore()
    ) async throws -> PeakPro {
        let peak = PeakPro(link: device, backups: backups)
        try await peak.connect()
        return peak
    }

    // MARK: The curve itself

    func testInterpolation() {
        XCTAssertEqual(cooling.fahrenheit(at: -1), 530)
        XCTAssertEqual(cooling.fahrenheit(at: 10), 505)
        XCTAssertEqual(cooling.fahrenheit(at: 99), 430)
        XCTAssertTrue(cooling.isValid)
    }

    func testEditingStaysInsideLimits() {
        var curve = cooling
        XCTAssertEqual(curve.addPoint(), 1)
        XCTAssertEqual(curve.points[1], .init(seconds: 20, fahrenheit: 480), "a new point doesn't change the shape")
        curve.move(1, to: .init(seconds: 90, fahrenheit: 900))
        XCTAssertEqual(curve.points[1], .init(seconds: 39, fahrenheit: 590))
        curve.move(0, to: .init(seconds: 12, fahrenheit: 100))
        XCTAssertEqual(curve.points[0], .init(seconds: 0, fahrenheit: 400))
        curve.move(2, to: .init(seconds: 500, fahrenheit: 450))
        XCTAssertEqual(curve.seconds, 120)
        curve.removePoint(0)
        curve.removePoint(1)
        XCTAssertEqual(curve.points.count, 2, "the ends stay")
        curve.move(1, to: .init(seconds: 2, fahrenheit: 450))
        XCTAssertEqual(curve.seconds, 15)
        XCTAssertTrue(curve.isValid)
    }

    func testFileFormat() throws {
        let file = """
        [{"id": "a", "name": "Fine", "description": "Stays", "duration_s": 60,
          "keyframes": [{"time_s": 0, "temp_f": 535}, {"time_s": 60, "temp_f": 420}]},
         {"name": "Too cold, too long", "duration_s": 200,
          "keyframes": [{"time_s": 5, "temp_f": 350}, {"time_s": 200, "temp_f": 500}]},
         {"name": "Empty", "keyframes": []}]
        """
        let (curves, adjusted) = try HeatCurve.decode(Data(file.utf8))
        XCTAssertEqual(curves.map(\.name), ["Fine", "Too cold, too long"])
        XCTAssertEqual(adjusted, 1)
        XCTAssertTrue(curves.allSatisfy(\.isValid))
        XCTAssertEqual(curves[1].seconds, 120)
        let again = try HeatCurve.decode(HeatCurve.encode(curves))
        XCTAssertEqual(again.curves, curves)
        XCTAssertEqual(again.adjusted, 0)
        XCTAssertThrowsError(try HeatCurve.decode(Data("{}".utf8)))
    }

    // MARK: Running

    func testCurveIsFollowedAndProfileRestored() async throws {
        let device = SimulatedPeak(speed: 4)
        let peak = try await connected(device)
        try await peak.start(cooling)
        try await wait("it's halfway", for: peak) { $0.state == .active && ($0.elapsed ?? 0) > 20 }
        let snapshot = await peak.snapshot
        let wanted = cooling.celsius(at: snapshot.elapsed ?? 0)
        XCTAssertEqual(snapshot.targetCelsius ?? 0, wanted, accuracy: 8)
        XCTAssertEqual(snapshot.total, 40, "the device has the curve's exact length")
        try await wait("the curve is over", for: peak) { $0.curve == nil && !$0.hasBorrowedProfile }
        let log = await device.modeLog
        XCTAssertEqual(log, [7], "the device ended the session by itself")
        let fault = await peak.snapshot.fault
        XCTAssertNil(fault)
        await assertProfileRestored(device)
    }

    func testFallsBackToTheOffset() async throws {
        let device = SimulatedPeak(speed: 2)
        await device.setIgnoresTarget(true)
        let peak = try await connected(device)
        try await peak.start(cooling)
        try await wait("it cools", for: peak) { $0.state == .active && ($0.elapsed ?? 0) > 32 }
        let target = await device.currentTarget()
        XCTAssertLessThan(target, Temperature.celsius(fahrenheit: 480))
        try await peak.stop()
        try await wait("the profile is back", for: peak) { !$0.hasBorrowedProfile }
        await assertProfileRestored(device)
    }

    func testSessionEndsWhenTheCurveIsNotFollowed() async throws {
        let device = SimulatedPeak(speed: 2)
        await device.setIgnoresTarget(true)
        await device.setIgnoresOffset(true)
        let peak = try await connected(device)
        try await peak.start(cooling)
        try await wait("the fault shows", for: peak) { $0.fault == .curveNotFollowed && !$0.state.isHeating }
        let log = await device.modeLog
        XCTAssertTrue(log.contains(8))
        try await wait("the profile is back", for: peak) { !$0.hasBorrowedProfile }
        await assertProfileRestored(device)
    }

    func testHeatCanBeAddedButNotTime() async throws {
        let device = SimulatedPeak(speed: 4)
        let peak = try await connected(device)
        try await peak.start(cooling)
        await assertThrows(.notDuringCurve) { try await peak.addTime(seconds: 10) }
        try await wait("it has cooled a little", for: peak) { $0.state == .active && ($0.elapsed ?? 0) > 10 }
        try await peak.addHeat(celsius: 5)
        try await peak.addHeat(celsius: 5)
        let shift = await peak.snapshot.curveShift
        XCTAssertEqual(shift, 10)
        try await peak.stop()
    }

    func testStopDuringPreheat() async throws {
        let device = SimulatedPeak()
        let peak = try await connected(device)
        try await peak.start(cooling)
        try await peak.stop()
        try await wait("the profile is back", for: peak) { $0.curve == nil && !$0.hasBorrowedProfile }
        await assertProfileRestored(device)
        try await peak.start(slot: 0)
        try await peak.stop()
    }

    func testStopWinsAgainstACurveStart() async throws {
        for step in stride(from: 0, to: 26, by: 2) {
            let device = SimulatedPeak(latency: .milliseconds(5))
            let peak = try await connected(device)
            let before = await device.requestCount
            let curve = cooling
            let start = Task { try await peak.start(curve) }
            while await device.requestCount < before + step, await !device.modeLog.contains(7) {
                try await Task.sleep(for: .microseconds(200))
            }
            try await peak.stop()
            _ = await start.result
            let state = await device.currentState()
            XCTAssertFalse(state.isHeating, "still heating after a stop at request \(step)")
            try await wait("the profile is back", for: peak) { $0.curve == nil && !$0.hasBorrowedProfile }
            await assertProfileRestored(device)
        }
    }

    // MARK: Backup

    func testLostConnectionRestoresLater() async throws {
        let device = SimulatedPeak()
        let backups = MemoryBackupStore()
        let first = try await connected(device, backups)
        try await first.start(cooling)
        try await wait("it heats", for: first) { $0.state.isHeating }
        await device.close()
        try await wait("the drop is noticed", for: first) { $0.connection == .disconnected }

        let second = try await connected(device, backups)
        var borrowed = await second.snapshot.hasBorrowedProfile
        XCTAssertTrue(borrowed, "it can't be restored while heating")
        await assertThrows(.notDuringCurve) { try await second.addTime(seconds: 10) }
        try await second.stop()
        try await second.start(slot: 0)
        borrowed = await second.snapshot.hasBorrowedProfile
        XCTAssertFalse(borrowed)
        try await second.stop()
        let celsius = await device.value(PeakFields.profileTemperature(3)) ?? 0
        XCTAssertEqual(celsius, Temperature.celsius(fahrenheit: 550), accuracy: 0.01)
    }

    func testReconnectingRestoresRightAfterTheSession() async throws {
        let device = SimulatedPeak()
        let backups = MemoryBackupStore()
        let first = try await connected(device, backups)
        try await first.start(cooling)
        await device.close()
        let second = try await connected(device, backups)
        try await second.stop()
        let stopped = ContinuousClock.now
        try await wait("the profile is back", for: second) { !$0.hasBorrowedProfile }
        XCTAssertLessThan(ContinuousClock.now - stopped, .seconds(10))
        await assertProfileRestored(device)
    }

    func testNewerProfileChangesWin() async throws {
        let device = SimulatedPeak()
        let backups = MemoryBackupStore()
        let first = try await connected(device, backups)
        try await first.start(cooling)
        await device.close()
        // The session ends and the profile gets edited somewhere else.
        await device.reset()
        await device.set(PeakFields.profileTemperature(3), 250)
        let second = try await connected(device, backups)
        let celsius = await device.value(PeakFields.profileTemperature(3))
        let seconds = await device.value(PeakFields.profileTime(3))
        XCTAssertEqual(celsius, 250)
        XCTAssertEqual(seconds, 30)
        let borrowed = await second.snapshot.hasBorrowedProfile
        XCTAssertFalse(borrowed)
    }

    func testNothingIsWrittenWithoutABackup() async throws {
        let device = SimulatedPeak()
        let peak = try await connected(device, MemoryBackupStore(refusesToSave: true))
        await assertThrows(.backupFailed) { try await peak.start(cooling) }
        let writes = await device.writeCount
        XCTAssertEqual(writes, 0)
    }

    func testInvalidCurveIsRefused() async throws {
        let device = SimulatedPeak()
        let peak = try await connected(device)
        let hot = HeatCurve(name: "", points: [.init(seconds: 0, fahrenheit: 500), .init(seconds: 30, fahrenheit: 620)])
        await assertThrows(.invalidCurve) { try await peak.start(hot) }
        let writes = await device.writeCount
        XCTAssertEqual(writes, 0)
    }

    func testBackupFiles() throws {
        let folder = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        defer { try? FileManager.default.removeItem(at: folder) }
        let store = FileBackupStore(directory: folder)
        let value = CurveBackup.Value(original: Data([1, 2, 3, 4]), written: Data([5, 6, 7, 8]))
        let backup = CurveBackup(slot: 3, temperature: value, time: value, selectedSlot: 1)
        XCTAssertNil(store.load(for: "A"))
        try store.save(backup, for: "A")
        XCTAssertEqual(store.load(for: "A"), backup)
        XCTAssertNil(store.load(for: "B"))
        store.remove(for: "A")
        XCTAssertNil(store.load(for: "A"))
    }
}
