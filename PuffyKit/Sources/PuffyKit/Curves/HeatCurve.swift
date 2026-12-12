import Foundation

/// A temperature curve made of straight lines between points.
/// Points are in °F because that's what the web app's `curves.json` uses.
public struct HeatCurve: Identifiable, Equatable, Sendable {
    public struct Point: Codable, Equatable, Sendable {
        public var seconds: Double
        public var fahrenheit: Double

        public init(seconds: Double, fahrenheit: Double) {
            self.seconds = seconds
            self.fahrenheit = fahrenheit
        }
    }

    public static let fahrenheit: ClosedRange<Double> = 400...590
    public static let length = Double(Limits.seconds.lowerBound)...Double(Limits.seconds.upperBound)
    public static let maximumPoints = 12

    public let id: String
    public var name: String
    public var details: String
    /// Sorted by time. The first is at 0, the last one ends the session.
    public private(set) var points: [Point]

    public init(id: String = UUID().uuidString, name: String, details: String = "", points: [Point]) {
        self.id = id
        self.name = name
        self.details = details
        self.points = points
    }

    public var seconds: Double { points.last?.seconds ?? 0 }

    public var isValid: Bool {
        guard points.count >= 2, points[0].seconds == 0, Self.length.contains(seconds) else { return false }
        return points.allSatisfy { Self.fahrenheit.contains($0.fahrenheit) }
            && zip(points, points.dropFirst()).allSatisfy { $0.seconds < $1.seconds }
    }

    // MARK: Cleaning

    private static let cleaningID = "puffy.cleaning"

    /// Runs as a curve, so it borrows a profile and gets the same heater checks.
    public static func cleaning(fahrenheit: Double) -> HeatCurve {
        let range = Limits.cleaningFahrenheit
        let heat = min(max(fahrenheit, range.lowerBound), range.upperBound)
        return HeatCurve(id: cleaningID, name: "Cleaning", points: [
            Point(seconds: 0, fahrenheit: heat), Point(seconds: Limits.cleaningSeconds, fahrenheit: heat),
        ])
    }

    public var isCleaning: Bool {
        id == Self.cleaningID && points.count == 2 && seconds == Limits.cleaningSeconds
            && points.allSatisfy { Limits.cleaningFahrenheit.contains($0.fahrenheit) }
    }

    public func fahrenheit(at time: Double) -> Double {
        guard let first = points.first, let last = points.last else { return Self.fahrenheit.lowerBound }
        if time <= first.seconds { return first.fahrenheit }
        for (start, end) in zip(points, points.dropFirst()) where time < end.seconds {
            let part = (time - start.seconds) / (end.seconds - start.seconds)
            return start.fahrenheit + (end.fahrenheit - start.fahrenheit) * part
        }
        return last.fahrenheit
    }

    func celsius(at time: Float) -> Float {
        Temperature.celsius(fahrenheit: Float(fahrenheit(at: Double(time))))
    }

    // MARK: Editing

    public mutating func move(_ index: Int, to point: Point) {
        guard points.indices.contains(index) else { return }
        var earliest = index == 0 ? 0 : points[index - 1].seconds + 1
        var latest = index == 0 ? 0 : Self.length.upperBound
        if index == points.count - 1, index > 0 {
            earliest = max(earliest, Self.length.lowerBound)
        } else if index > 0 {
            latest = points[index + 1].seconds - 1
        }
        points[index] = Point(
            seconds: min(max(point.seconds, earliest), max(earliest, latest)),
            fahrenheit: min(max(point.fahrenheit, Self.fahrenheit.lowerBound), Self.fahrenheit.upperBound)
        )
    }

    /// Splits the longest gap without changing the shape. Returns the new index.
    public mutating func addPoint() -> Int? {
        guard points.count < Self.maximumPoints else { return nil }
        let gaps = zip(points, points.dropFirst()).map { $1.seconds - $0.seconds }
        guard let longest = gaps.max(), longest >= 2, let index = gaps.firstIndex(of: longest) else { return nil }
        let time = (points[index].seconds + longest / 2).rounded()
        points.insert(Point(seconds: time, fahrenheit: fahrenheit(at: time).rounded()), at: index + 1)
        return index + 1
    }

    public func canRemove(_ index: Int) -> Bool { index > 0 && index < points.count - 1 }

    public mutating func removePoint(_ index: Int) {
        if canRemove(index) { points.remove(at: index) }
    }

    // MARK: Imported curves

    /// Clamps an imported curve to our limits. Nil if nothing usable is left.
    func adjustedToLimits(seconds wanted: Double?) -> HeatCurve? {
        var sorted: [Point] = []
        for point in points.sorted(by: { $0.seconds < $1.seconds })
        where point.seconds.isFinite && point.fahrenheit.isFinite && point.seconds >= 0 {
            let temperature = min(max(point.fahrenheit, Self.fahrenheit.lowerBound), Self.fahrenheit.upperBound)
            // Two points at the same time are a step. Spread it slightly.
            let time = sorted.last.map { max(point.seconds, $0.seconds + 0.5) } ?? point.seconds
            sorted.append(Point(seconds: time, fahrenheit: temperature))
        }
        guard let first = sorted.first, let last = sorted.last else { return nil }
        if first.seconds > 0 { sorted.insert(Point(seconds: 0, fahrenheit: first.fahrenheit), at: 0) }

        let asked = wanted.flatMap { $0.isFinite && $0 > 0 ? $0 : nil } ?? last.seconds
        let end = min(max(asked, Self.length.lowerBound), Self.length.upperBound)
        let whole = HeatCurve(id: id, name: name, details: details, points: sorted)
        var kept = sorted.filter { $0.seconds < end }
        kept.append(Point(seconds: end, fahrenheit: whole.fahrenheit(at: end)))
        return HeatCurve(id: id, name: name, details: details, points: kept)
    }
}

// MARK: - File format

extension HeatCurve {
    public enum FileError: Error { case noCurves }

    private struct Entry: Codable {
        struct Keyframe: Codable {
            var time_s: Double
            var temp_f: Double
        }

        var id: String?
        var name: String?
        var description: String?
        var duration_s: Double?
        var keyframes: [Keyframe]
    }

    private struct Wrapper: Decodable { var curves: [Entry] }

    /// `adjusted` counts the curves that had to change to fit the limits.
    public static func decode(_ data: Data) throws -> (curves: [HeatCurve], adjusted: Int) {
        let decoder = JSONDecoder()
        let entries: [Entry]
        do {
            entries = try decoder.decode([Entry].self, from: data)
        } catch {
            guard let wrapper = try? decoder.decode(Wrapper.self, from: data) else { throw error }
            entries = wrapper.curves
        }
        var curves: [HeatCurve] = []
        var adjusted = 0
        for entry in entries {
            let original = HeatCurve(
                id: entry.id ?? UUID().uuidString,
                name: entry.name ?? "",
                details: entry.description ?? "",
                points: entry.keyframes.map { Point(seconds: $0.time_s, fahrenheit: $0.temp_f) }
            )
            guard let curve = original.adjustedToLimits(seconds: entry.duration_s), curve.isValid else { continue }
            if curve.points != original.points { adjusted += 1 }
            curves.append(curve)
        }
        guard !curves.isEmpty || entries.isEmpty else { throw FileError.noCurves }
        return (curves, adjusted)
    }

    public static func encode(_ curves: [HeatCurve]) throws -> Data {
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.prettyPrinted, .sortedKeys]
        return try encoder.encode(curves.map { curve in
            Entry(
                id: curve.id, name: curve.name, description: curve.details, duration_s: curve.seconds,
                keyframes: curve.points.map { Entry.Keyframe(time_s: $0.seconds, temp_f: $0.fahrenheit) }
            )
        })
    }
}
