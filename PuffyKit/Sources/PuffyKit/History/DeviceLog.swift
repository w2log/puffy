import Foundation

/// From the device's own log, which includes sessions Puffy didn't see.
public struct LoggedSession: Equatable, Sendable {
    public let index: UInt32
    public let date: Date
    public let slot: Int?
    public let celsius: Float?
    public let heatUpSeconds: Double?
}

/// The range of the log we've read. Empty when `low` is above `high`.
public struct LogCursor: Codable, Equatable, Sendable {
    struct Range: Codable, Equatable, Sendable {
        var low: UInt32
        var high: UInt32
        var hasPassedBoot: Bool
    }

    var low: UInt32
    var high: UInt32
    /// Entries from before the last restart can't be dated unless the clock was set.
    var hasPassedBoot: Bool
    /// Older ranges, newest first. The gap above each one is read first.
    var earlier: [Range]?

    mutating func begin(at last: UInt32) {
        if low <= high {
            earlier = [Range(low: low, high: high, hasPassedBoot: hasPassedBoot)] + (earlier ?? [])
        }
        low = last + 1
        high = last
        hasPassedBoot = false
    }

    mutating func join() {
        while let next = earlier?.first, low <= next.high + 1 {
            low = min(low, next.low)
            hasPassedBoot = hasPassedBoot || next.hasPassedBoot
            earlier?.removeFirst()
        }
        if earlier?.isEmpty == true { earlier = nil }
    }

    func unread(from first: UInt32) -> Int {
        var count = 0
        var low = low
        for range in earlier ?? [] {
            count += max(0, Int(low) - Int(max(first, range.high + 1)))
            low = range.low
        }
        return count + max(0, Int(low) - Int(first))
    }
}

public struct LogPart: Sendable {
    public let sessions: [LoggedSession]
    public let cursor: LogCursor
    /// 0 to 1, for the whole log.
    public let progress: Double
    public let isComplete: Bool
}

struct LogEntry {
    private static let boot: UInt8 = 8
    private static let reachedTemperatureOld: UInt8 = 9
    private static let reachedTemperature: UInt8 = 20
    /// Anything lower is seconds since boot, because the clock wasn't set.
    private static let firstRealTime: UInt32 = 1_000_000_000

    let index: UInt32
    let time: UInt32
    let code: UInt8
    let bytes: [UInt8]

    init?(index: UInt32, data: Data) {
        guard data.count >= 16, let time = data.littleEndian(as: UInt32.self) else { return nil }
        self.index = index
        self.time = time
        bytes = [UInt8](data)
        code = bytes[4]
    }

    var isBoot: Bool { code == Self.boot }

    func session(deviceClock: UInt32, now: Date, isFromThisBoot: Bool) -> LoggedSession? {
        guard code == Self.reachedTemperature || code == Self.reachedTemperatureOld else { return nil }
        let clockHasRealTime = deviceClock >= Self.firstRealTime
        let date: Date
        if time >= Self.firstRealTime {
            // Correct a slightly wrong clock. A big difference means it was set in between.
            let error = clockHasRealTime ? now.timeIntervalSince1970 - Double(deviceClock) : 0
            date = Date(timeIntervalSince1970: Double(time) + (abs(error) < 3600 ? error : 0))
        } else {
            guard isFromThisBoot, !clockHasRealTime, time <= deviceClock else { return nil }
            date = now.addingTimeInterval(Double(time) - Double(deviceClock))
        }

        let isOld = code == Self.reachedTemperatureOld
        let heatUp = Double(short(at: isOld ? 14 : 12)) / 100
        var slot: Int?
        var celsius: Float?
        if isOld {
            if bytes[5] & 0x80 != 0 {
                slot = Int(bytes[5] >> 4 & 7)
                celsius = Float(short(at: 6)) / 10
            }
        } else if bytes[7] != 0 {
            slot = Int(bytes[6] & 7)
            celsius = Float(bytes[7]) + 150
        }
        return LoggedSession(
            index: index, date: date,
            slot: slot.flatMap { Limits.slots.contains($0) ? $0 : nil },
            celsius: celsius.flatMap { (150...350).contains($0) ? $0 : nil },
            heatUpSeconds: (1...180).contains(heatUp) ? heatUp : nil
        )
    }

    private func short(at offset: Int) -> UInt16 { UInt16(bytes[offset]) | UInt16(bytes[offset + 1]) << 8 }
}

extension PeakPro {
    /// Reads up to `limit` unread entries, newest first. Call it again with the returned
    /// cursor until it's complete. Nil when there is no log. If it gets interrupted, it
    /// returns what it has so far.
    public func readLog(from cursor: LogCursor?, limit: UInt32 = 10) async throws -> LogPart? {
        guard let begin = try await client.readIfAvailable(PeakFields.logBegin),
              let end = try await client.readIfAvailable(PeakFields.logEnd),
              let deviceClock = try await client.readIfAvailable(PeakFields.clock),
              // Both ends are exclusive.
              end > begin, end - begin > 1
        else { return nil }
        let now = Date()
        let first = begin + 1
        let last = end - 1
        // Past the end means the log was cleared.
        var cursor = cursor.flatMap { $0.high <= last ? $0 : nil }
            ?? LogCursor(low: last + 1, high: last, hasPassedBoot: false)
        if cursor.high < last { cursor.begin(at: last) }

        let floor = max(first, (cursor.earlier?.first?.high ?? 0) + 1)
        var sessions: [LoggedSession] = []
        var count: UInt32 = 0
        while cursor.low > floor, count < limit {
            let index = cursor.low - 1
            do {
                // Don't compete with a session for the link.
                if snapshot.state.isHeating || isStarting { throw PeakError.stillHeating }
                if let entry = try await readLogEntry(index) {
                    if entry.isBoot { cursor.hasPassedBoot = true }
                    if let session = entry.session(
                        deviceClock: deviceClock, now: now, isFromThisBoot: !cursor.hasPassedBoot
                    ) {
                        sessions.append(session)
                    }
                }
            } catch {
                guard count > 0 else { throw error }
                break
            }
            cursor.low = index
            count += 1
        }
        cursor.join()
        let unread = cursor.unread(from: first)
        return LogPart(
            sessions: sessions, cursor: cursor,
            progress: 1 - Double(unread) / Double(last - first + 1), isComplete: unread == 0
        )
    }

    private func readLogEntry(_ index: UInt32) async throws -> LogEntry? {
        try await client.writeAll(PeakFields.logSelection, Data(littleEndian: index))
        for _ in 0..<5 {
            // The position can take a moment to move.
            if try await client.read(PeakFields.logPosition) == index {
                return LogEntry(index: index, data: try await client.read(PeakFields.logEntry))
            }
            try await Task.sleep(for: .milliseconds(50))
        }
        return nil
    }
}
