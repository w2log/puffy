import Foundation

public struct SessionRecord: Codable, Equatable, Identifiable, Sendable {
    public struct Sample: Codable, Equatable, Sendable {
        public var seconds: Double
        public var celsius: Float
    }

    public var id = UUID()
    /// When the bowl reached its temperature.
    public var date: Date
    public var name: String
    public var celsius: Float?
    public var heatUpSeconds: Double?
    /// Only known for sessions Puffy followed.
    public var seconds: Double?
    public var samples: [Sample] = []
    public var curve: [HeatCurve.Point]?
    public var logIndex: UInt32?

    public var isCleaning: Bool { Self.isCleaning(celsius) }

    /// Cleaning runs cooler than any session can.
    static func isCleaning(_ celsius: Float?) -> Bool { celsius.map { $0 < 190 } ?? false }
}

/// Newest first. Merges sessions Puffy followed with the device's log.
public struct SessionHistory: Codable, Equatable, Sendable {
    public private(set) var records: [SessionRecord] = []
    /// By serial number.
    public var cursors: [String: LogCursor] = [:]
    /// Nil in files from before 0.5.1.
    public var lastSync: Sync?

    public struct Sync: Codable, Equatable, Sendable {
        public var date: Date
        /// 0 to 1.
        public var progress: Double

        public init(date: Date, progress: Double) {
            self.date = date
            self.progress = progress
        }

        public var isComplete: Bool { progress >= 1 }
    }

    /// Records closer together than this are the same session.
    private static let tolerance: TimeInterval = 45

    public init() {}

    public mutating func add(_ record: SessionRecord) {
        var record = record
        if let index = records.firstIndex(where: {
            $0.logIndex != nil && $0.seconds == nil && abs($0.date.timeIntervalSince(record.date)) < Self.tolerance
        }) {
            record.logIndex = records[index].logIndex
            record.heatUpSeconds = record.heatUpSeconds ?? records[index].heatUpSeconds
            records.remove(at: index)
        }
        insert(record)
    }

    public mutating func add(_ sessions: [LoggedSession], profiles: [HeatProfile]) {
        for session in sessions {
            if let index = records.firstIndex(where: {
                abs($0.date.timeIntervalSince(session.date)) < Self.tolerance
            }) {
                records[index].logIndex = session.index
                records[index].heatUpSeconds = records[index].heatUpSeconds ?? session.heatUpSeconds
                continue
            }
            insert(SessionRecord(
                date: session.date, name: Self.name(for: session, profiles: profiles), celsius: session.celsius,
                heatUpSeconds: session.heatUpSeconds, logIndex: session.index
            ))
        }
    }

    private static func name(for session: LoggedSession, profiles: [HeatProfile]) -> String {
        if SessionRecord.isCleaning(session.celsius) { return "Cleaning" }
        guard let slot = session.slot else { return "Session" }
        let name = profiles.first { $0.slot == slot }?.name ?? ""
        return name.isEmpty ? "Profile \(slot + 1)" : name
    }

    /// Keeps the cursors, otherwise the device's log would bring everything back.
    public mutating func removeAll() { records = [] }

    private mutating func insert(_ record: SessionRecord) {
        let index = records.firstIndex { $0.date <= record.date } ?? records.count
        records.insert(record, at: index)
    }
}

// MARK: - Metrics

public enum HistoryPeriod: String, CaseIterable, Sendable { case week, month, year }

public struct HistoryMetrics: Equatable, Sendable {
    public struct Bar: Equatable, Sendable, Identifiable {
        /// Start of the day or month.
        public let date: Date
        public let count: Int
        public var id: Date { date }
    }

    public let count: Int
    public let bars: [Bar]
    /// Averaged from the first known session, not over empty days.
    public let perDay: Double
    public let mostUsed: String?
    public let averageCelsius: Float?
    public let averageHeatUp: Double?

    public init(_ history: SessionHistory, period: HistoryPeriod, now: Date = .now, calendar: Calendar = .current) {
        let unit: Calendar.Component = period == .year ? .month : .day
        let length: Int
        switch period {
        case .week: length = 7
        case .month: length = 30
        case .year: length = 12
        }
        let current = calendar.dateInterval(of: unit, for: now)?.start ?? now
        let starts = (0..<length).reversed().compactMap { calendar.date(byAdding: unit, value: -$0, to: current) }
        let first = starts.first ?? current
        let records = history.records.filter { !$0.isCleaning && $0.date >= first && $0.date <= now }

        let groups = Dictionary(grouping: records) { calendar.dateInterval(of: unit, for: $0.date)?.start ?? $0.date }
        bars = starts.map { Bar(date: $0, count: groups[$0]?.count ?? 0) }
        count = records.count

        let oldest = history.records.last.map { max($0.date, first) } ?? first
        let days = calendar.dateComponents(
            [.day], from: calendar.startOfDay(for: oldest), to: calendar.startOfDay(for: now)
        ).day ?? 0
        perDay = Double(records.count) / Double(max(0, days) + 1)

        let names = Dictionary(grouping: records, by: \.name).mapValues(\.count)
        // Break ties by name so it doesn't jump around.
        mostUsed = names.max { ($0.value, $1.key) < ($1.value, $0.key) }?.key
        let temperatures = records.compactMap(\.celsius)
        averageCelsius = temperatures.isEmpty ? nil : temperatures.reduce(0, +) / Float(temperatures.count)
        let heatUps = records.compactMap(\.heatUpSeconds)
        averageHeatUp = heatUps.isEmpty ? nil : heatUps.reduce(0, +) / Double(heatUps.count)
    }
}
