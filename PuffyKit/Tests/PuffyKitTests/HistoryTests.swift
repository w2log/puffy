import XCTest
@testable import PuffyKit

final class HistoryTests: XCTestCase {
    private func connected(log: [Data]) async throws -> (PeakPro, SimulatedPeak) {
        let device = SimulatedPeak()
        await device.setLog(log)
        let peak = PeakPro(link: device)
        try await peak.connect()
        return (peak, device)
    }

    private func entry(secondsAgo: Double, slot: Int = 1) -> Data {
        SimulatedPeak.logEntry(
            date: .now.addingTimeInterval(-secondsAgo), code: 20, slot: slot, celsius: 254, heatUp: 2150
        )
    }

    private func readAll(_ peak: PeakPro, from start: LogCursor? = nil) async throws -> ([LoggedSession], LogCursor?) {
        var cursor = start
        var sessions: [LoggedSession] = []
        while let part = try await peak.readLog(from: cursor) {
            sessions += part.sessions
            cursor = part.cursor
            if part.isComplete { break }
        }
        return (sessions, cursor)
    }

    // MARK: Log

    func testReadingTheLog() async throws {
        var log = (0..<50).map { entry(secondsAgo: Double(50 - $0) * 3600) }
        log[10] = SimulatedPeak.logEntry(date: .now, code: 15)
        let (peak, device) = try await connected(log: log)
        let (sessions, cursor) = try await readAll(peak)
        XCTAssertEqual(sessions.count, 49, "only sessions that got hot")
        XCTAssertEqual(Set(sessions.map(\.index)).count, 49)
        XCTAssertEqual(sessions.first?.slot, 1)
        XCTAssertEqual(sessions.first?.celsius, 254)
        XCTAssertEqual(sessions.first?.heatUpSeconds, 21.5)
        XCTAssertEqual(sessions.first?.date.timeIntervalSinceNow ?? 0, -3600, accuracy: 5)

        await device.appendLog(entry(secondsAgo: 10))
        let (new, later) = try await readAll(peak, from: cursor)
        XCTAssertEqual(new.map(\.index), [51], "only what's new")
        let (none, _) = try await readAll(peak, from: later)
        XCTAssertEqual(none, [])
    }

    func testSessionsThatEndWhileOlderOnesAreRead() async throws {
        let (peak, device) = try await connected(log: (0..<60).map { entry(secondsAgo: Double(60 - $0) * 3600) })
        let part = try await peak.readLog(from: nil)
        XCTAssertEqual(part?.sessions.map(\.index), Array((51...60).reversed()), "the newest ones first")
        XCTAssertEqual(part?.progress ?? 0, 10.0 / 60, accuracy: 0.001)
        XCTAssertEqual(part?.isComplete, false)
        await device.appendLog(entry(secondsAgo: 5))
        let (rest, cursor) = try await readAll(peak, from: part?.cursor)
        XCTAssertEqual(rest.map(\.index).sorted(), Array(1...50) + [61])
        XCTAssertEqual(cursor, LogCursor(low: 1, high: 61, hasPassedBoot: false))
    }

    /// More new entries than fit in one part leave a gap, which is filled first.
    func testManyNewSessionsWhileOlderOnesAreUnread() async throws {
        let (peak, device) = try await connected(log: (0..<30).map { entry(secondsAgo: Double(100 - $0) * 3600) })
        let start = try await peak.readLog(from: nil)
        for number in 0..<25 { await device.appendLog(entry(secondsAgo: Double(50 - number) * 3600)) }
        let part = try await peak.readLog(from: start?.cursor)
        XCTAssertEqual(part?.sessions.map(\.index), Array((46...55).reversed()))
        XCTAssertEqual(part?.progress ?? 0, 20.0 / 55, accuracy: 0.001)

        // Simulate an app restart.
        let saved = try JSONEncoder().encode(XCTUnwrap(part).cursor)
        let (rest, end) = try await readAll(peak, from: JSONDecoder().decode(LogCursor.self, from: saved))
        XCTAssertEqual(rest.map(\.index), Array((31...45).reversed()) + Array((1...20).reversed()), "each once")
        XCTAssertEqual(end, LogCursor(low: 1, high: 55, hasPassedBoot: false))
    }

    func testInterruptedReadingKeepsWhatItHas() async throws {
        let device = SimulatedPeak(latency: .milliseconds(5))
        await device.setLog((0..<60).map { entry(secondsAgo: Double(60 - $0) * 3600) })
        let peak = PeakPro(link: device)
        try await peak.connect()
        async let reading = peak.readLog(from: nil, limit: 60)
        try await Task.sleep(for: .milliseconds(300))
        await device.close()
        let part = try await reading
        let count = part?.sessions.count ?? 0
        XCTAssertTrue((1..<60).contains(count), "\(count)")
        XCTAssertEqual(part?.cursor, LogCursor(low: UInt32(61 - count), high: 60, hasPassedBoot: false))
        XCTAssertEqual(part?.isComplete, false)
    }

    func testFileFromAnOlderVersion() throws {
        let json = #"{"records":[],"cursors":{"A":{"low":3,"high":9,"hasPassedBoot":false}}}"#
        let history = try JSONDecoder().decode(SessionHistory.self, from: Data(json.utf8))
        XCTAssertEqual(history.cursors["A"], LogCursor(low: 3, high: 9, hasPassedBoot: false))
        XCTAssertNil(history.lastSync)
    }

    func testClearedLogIsReadAgain() async throws {
        let (peak, _) = try await connected(log: [entry(secondsAgo: 100), entry(secondsAgo: 50)])
        let (sessions, _) = try await readAll(peak, from: LogCursor(low: 1, high: 900, hasPassedBoot: false))
        XCTAssertEqual(sessions.count, 2)
    }

    /// Without a clock, times count from boot. Entries before that can't be dated.
    func testTimesSinceTheLastStart() async throws {
        func relative(_ seconds: Double, code: UInt8) -> Data {
            SimulatedPeak.logEntry(date: Date(timeIntervalSince1970: seconds), code: code, celsius: 254)
        }
        let device = SimulatedPeak()
        await device.setLog([relative(500, code: 20), relative(1, code: 8), relative(600, code: 20)])
        await device.set(PeakFields.clock, 1000)
        let peak = PeakPro(link: device)
        try await peak.connect()
        let (sessions, _) = try await readAll(peak)
        XCTAssertEqual(sessions.map(\.index), [3])
        XCTAssertEqual(sessions.first?.date.timeIntervalSinceNow ?? 0, -400, accuracy: 5)
    }

    func testOlderEntryLayout() {
        var bytes = Data(littleEndian: UInt32(1_760_000_000)) + Data([9, 0xA0])
        bytes += Data(littleEndian: UInt16(2712))
        bytes += Data([0, 0, 0, 0])
        bytes += Data(littleEndian: UInt16(2000))
        bytes += Data(littleEndian: UInt16(1830))
        let session = LogEntry(index: 1, data: bytes)?.session(deviceClock: 0, now: .now, isFromThisBoot: true)
        XCTAssertEqual(session?.slot, 2)
        XCTAssertEqual(session?.celsius ?? 0, 271.2, accuracy: 0.01)
        XCTAssertEqual(session?.heatUpSeconds, 18.3)
        XCTAssertNil(LogEntry(index: 1, data: Data(count: 8)))
    }

    func testLogWaitsForASession() async throws {
        let (peak, _) = try await connected(log: [entry(secondsAgo: 100)])
        try await peak.start(slot: 0)
        _ = try await peak.readState()
        await assertThrows(.stillHeating) { try await peak.readLog(from: nil) }
        try await peak.stop()
    }

    // MARK: Recording

    private func snapshot(_ state: PeakState, elapsed: Float? = nil, total: Float? = nil) -> PeakSnapshot {
        var snapshot = PeakSnapshot()
        snapshot.connection = .connected
        snapshot.state = state
        snapshot.elapsed = elapsed
        snapshot.total = total
        snapshot.celsius = 250
        snapshot.selectedSlot = 2
        snapshot.profiles = [
            HeatProfile(slot: 2, name: "High", celsius: 271, seconds: 40, storedLight: nil, layout: .original),
        ]
        return snapshot
    }

    func testRecordingASession() throws {
        var recorder = SessionRecorder()
        let start = Date(timeIntervalSince1970: 1_760_000_000)
        XCTAssertNil(recorder.follow(snapshot(.preheating), at: start))
        for tick in 0...130 {
            let elapsed = Float(tick) * 0.3
            XCTAssertNil(recorder.follow(
                snapshot(.active, elapsed: elapsed, total: 40), at: start.addingTimeInterval(20 + Double(elapsed))
            ))
        }
        let record = try XCTUnwrap(recorder.follow(snapshot(.fading), at: start.addingTimeInterval(59.5)))
        XCTAssertEqual(record.name, "High")
        XCTAssertEqual(record.celsius, 271)
        XCTAssertEqual(record.date.timeIntervalSince(start), 20, accuracy: 0.1)
        XCTAssertEqual(record.heatUpSeconds ?? 0, 20, accuracy: 0.1)
        XCTAssertEqual(record.seconds ?? 0, 39, accuracy: 0.1)
        XCTAssertTrue((30...41).contains(record.samples.count), "one a second, not \(record.samples.count)")
        XCTAssertNil(recorder.follow(snapshot(.idle), at: start.addingTimeInterval(61)), "only once")
    }

    func testStoppedWhileHeatingUpDoesNotCount() {
        var recorder = SessionRecorder()
        XCTAssertNil(recorder.follow(snapshot(.preheating)))
        XCTAssertNil(recorder.follow(snapshot(.idle)))
    }

    func testSessionThatEndsDuringADrop() throws {
        var recorder = SessionRecorder()
        let start = Date(timeIntervalSince1970: 1_760_000_000)
        XCTAssertNil(recorder.follow(snapshot(.active, elapsed: 10, total: 40), at: start))
        var dropped = snapshot(.active)
        dropped.connection = .disconnected
        XCTAssertNil(recorder.follow(dropped, at: start.addingTimeInterval(1)))
        let record = try XCTUnwrap(recorder.follow(snapshot(.idle), at: start.addingTimeInterval(300)))
        XCTAssertEqual(record.seconds, 40)
    }

    // MARK: History

    private let calendar: Calendar = {
        var calendar = Calendar(identifier: .gregorian)
        calendar.timeZone = TimeZone(identifier: "UTC")!
        return calendar
    }()

    func testOneSessionFromTwoSources() {
        let date = Date(timeIntervalSince1970: 1_760_000_000)
        let logged = LoggedSession(index: 7, date: date.addingTimeInterval(4), slot: 2, celsius: 271, heatUpSeconds: 22)
        let followed = SessionRecord(date: date, name: "High", celsius: 271, seconds: 40)
        for logFirst in [true, false] {
            var history = SessionHistory()
            if logFirst { history.add([logged], profiles: []) }
            history.add(followed)
            history.add([logged], profiles: [])
            XCTAssertEqual(history.records.count, 1)
            XCTAssertEqual(history.records[0].seconds, 40)
            XCTAssertEqual(history.records[0].logIndex, 7)
            XCTAssertEqual(history.records[0].heatUpSeconds, 22)
        }
    }

    func testHistorySurvivesSaving() throws {
        var history = SessionHistory()
        history.cursors["A"] = LogCursor(low: 1, high: 9, hasPassedBoot: true)
        history.add(SessionRecord(
            date: Date(timeIntervalSince1970: 1_760_000_000), name: "Two steps",
            samples: [.init(seconds: 1, celsius: 250)], curve: [.init(seconds: 0, fahrenheit: 510)]
        ))
        let copy = try JSONDecoder().decode(SessionHistory.self, from: JSONEncoder().encode(history))
        XCTAssertEqual(copy, history)
    }

    func testMetrics() {
        // Friday noon
        let now = Date(timeIntervalSince1970: 1_760_097_600)
        var history = SessionHistory()
        for (daysAgo, name, celsius) in [(0, "High", 270), (0, "Low", 230), (2, "High", 271), (10, "Max", 288)] {
            history.add(SessionRecord(
                date: now.addingTimeInterval(Double(-daysAgo * 86_400) - Double(celsius)),
                name: name, celsius: Float(celsius), heatUpSeconds: 20
            ))
        }
        let week = HistoryMetrics(history, period: .week, now: now, calendar: calendar)
        XCTAssertEqual(week.count, 3)
        XCTAssertEqual(week.bars.map(\.count), [0, 0, 0, 0, 1, 0, 2])
        XCTAssertEqual(week.mostUsed, "High")
        XCTAssertEqual(week.averageCelsius ?? 0, 257, accuracy: 0.01)
        XCTAssertEqual(week.averageHeatUp, 20)
        XCTAssertEqual(week.perDay, 3.0 / 7, accuracy: 0.001)

        let month = HistoryMetrics(history, period: .month, now: now, calendar: calendar)
        XCTAssertEqual(month.bars.count, 30)
        XCTAssertEqual(month.count, 4)
        XCTAssertEqual(month.perDay, 4.0 / 11, accuracy: 0.001, "since the first known session")

        let year = HistoryMetrics(history, period: .year, now: now, calendar: calendar)
        XCTAssertEqual(year.bars.count, 12)
        XCTAssertEqual(year.bars.map(\.count).reduce(0, +), 4)

        let empty = HistoryMetrics(SessionHistory(), period: .week, now: now, calendar: calendar)
        XCTAssertEqual(empty.count, 0)
        XCTAssertNil(empty.mostUsed)
    }
}
