import XCTest
@testable import PuffyKit

final class CareTests: XCTestCase {
    // MARK: Cleaning

    func testCleaningStaysLowAndRestoresTheProfile() async throws {
        let device = SimulatedPeak(speed: 4)
        let peak = PeakPro(link: device)
        try await peak.connect()
        try await peak.start(.cleaning(fahrenheit: 300))
        try await wait("it's warm", for: peak) { $0.state == .active && $0.total == 30 && ($0.elapsed ?? 0) > 5 }
        let target = await peak.snapshot.targetCelsius ?? 0
        XCTAssertEqual(target, Temperature.celsius(fahrenheit: 300), accuracy: 0.5)
        await assertThrows(.notDuringCleaning) { try await peak.addHeat(celsius: 5) }
        try await wait("it's over", for: peak) { $0.curve == nil && !$0.hasBorrowedProfile }
        let fault = await peak.snapshot.fault
        XCTAssertNil(fault)
        await assertProfileRestored(device)
    }

    /// Firmware that won't go below 400°F, not even during the session.
    func testCleaningStopsWhenTheDeviceHeatsMore() async throws {
        let device = SimulatedPeak(speed: 2)
        await device.setMinimumTarget(celsius: 204)
        let peak = PeakPro(link: device)
        try await peak.connect()
        try await peak.start(.cleaning(fahrenheit: 325))
        try await wait("Puffy gives up", for: peak) { $0.fault == .curveNotFollowed && !$0.hasBorrowedProfile }
        let state = await device.currentState()
        XCTAssertFalse(state.isHeating)
        await assertProfileRestored(device)
    }

    func testCleaningLimits() async throws {
        XCTAssertTrue(HeatCurve.cleaning(fahrenheit: 350).isCleaning)
        XCTAssertEqual(HeatCurve.cleaning(fahrenheit: 900).points.map(\.fahrenheit), [350, 350])
        XCTAssertEqual(HeatCurve.cleaning(fahrenheit: 0).points.map(\.fahrenheit), [300, 300])
        XCTAssertFalse(HeatCurve.cleaning(fahrenheit: 325).isValid, "not an ordinary curve")

        let peak = PeakPro(link: SimulatedPeak())
        try await peak.connect()
        let cold = HeatCurve(name: "Cold", points: [
            .init(seconds: 0, fahrenheit: 325), .init(seconds: 30, fahrenheit: 325),
        ])
        await assertThrows(.invalidCurve) { try await peak.start(cold) }
    }

    func testCleaningIsNotASession() {
        let now = Date(timeIntervalSince1970: 1_760_097_600)
        var history = SessionHistory()
        history.add(SessionRecord(date: now.addingTimeInterval(-60), name: "High", celsius: 271))
        history.add([
            LoggedSession(index: 4, date: now.addingTimeInterval(-600), slot: 3, celsius: 163, heatUpSeconds: 9),
        ], profiles: [])
        XCTAssertEqual(history.records.map(\.name), ["High", "Cleaning"])
        let metrics = HistoryMetrics(history, period: .week, now: now)
        XCTAssertEqual(metrics.count, 1)
        XCTAssertEqual(metrics.averageCelsius, 271)
    }

    func testLifetimeCounterIsKeptUpToDate() async throws {
        let device = SimulatedPeak(speed: 8)
        let peak = PeakPro(link: device)
        try await peak.connect()
        let before = await peak.snapshot.info.totalDabs
        XCTAssertEqual(before, 128)
        await device.set(PeakFields.totalDabs, 129)
        try await peak.setChargeLimit(percent: 90)
        let after = await peak.snapshot.info.totalDabs
        XCTAssertEqual(after, 129)
    }

    // MARK: Care

    func testTasksComeDueOnce() {
        var care = CareLog()
        XCTAssertFalse(care.hasDevice)
        XCTAssertEqual(care.update(device: "A", total: 500), [], "starts counting now")
        XCTAssertEqual(care.update(device: "A", total: 519), [])
        XCTAssertEqual(care.update(device: "A", total: 520), [.wipe])
        XCTAssertEqual(care.update(device: "A", total: 521), [], "announced once")
        XCTAssertEqual(care.due, [.wipe])
        XCTAssertEqual(care.sessionsSince(.wipe), 21)

        care.markDone(.wipe)
        XCTAssertEqual(care.due, [])
        XCTAssertEqual(care.update(device: "A", total: 550), [.wipe, .deepClean])
        care.markDone(.deepClean)
        XCTAssertEqual(care.due, [], "a deep clean includes the small one")
        XCTAssertEqual(care.update(device: "A", total: 600), [.wipe, .deepClean, .inspect])
    }

    func testCareIntervals() {
        var care = CareLog()
        _ = care.update(device: "A", total: 100)
        _ = care.update(device: "A", total: 110)
        XCTAssertEqual(care.interval(for: .water), 0)
        care.setInterval(5, for: .water)
        XCTAssertEqual(care.due, [], "counts from when it was turned on")
        care.setInterval(10, for: .wipe)
        XCTAssertEqual(care.update(device: "A", total: 110), [.wipe])
        care.setInterval(0, for: .wipe)
        XCTAssertEqual(care.due, [])
        XCTAssertEqual(care.update(device: "A", total: 115), [.water])
    }

    func testCareOfSeveralDevices() throws {
        var care = CareLog()
        _ = care.update(device: "A", total: 100)
        _ = care.update(device: "B", total: 7)
        XCTAssertEqual(care.update(device: "A", total: 120), [.wipe])
        XCTAssertEqual(care.update(device: "B", total: 8), [])
        XCTAssertEqual(care.due, [])
        XCTAssertEqual(care.update(device: "A", total: 3), [], "a reset counter starts over")
        XCTAssertEqual(care.sessionsSince(.wipe), 0)
        XCTAssertEqual(try JSONDecoder().decode(CareLog.self, from: JSONEncoder().encode(care)), care)
    }
}
