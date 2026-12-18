import Foundation

/// A moving light while it's being edited. The device gets it as a loop of 32 colors, a starting
/// point in that loop for every LED, and a speed.
public struct LightTheme: Equatable, Sendable {
    public static let length = 32
    public static let maximumStops = 12
    /// The fastest Puffco's app goes.
    public static let speeds: ClosedRange<UInt8> = 2...160

    public struct Stop: Equatable, Sendable {
        /// Entry in the loop, 0 to 31.
        public internal(set) var position: Int
        public let color: LightColor
        /// Stays the same until the next stop instead of blending into it.
        public let holds: Bool

        public init(position: Int, color: LightColor, holds: Bool = false) {
            self.position = position
            self.color = LightColor(red: color.red, green: color.green, blue: color.blue)
            self.holds = holds
        }
    }

    public enum Style: String, CaseIterable, Sendable {
        case fade, spin, disco, split, fill
    }

    /// Sorted, at different positions, and never empty.
    public private(set) var stops: [Stop]
    /// Nil keeps the movement of the theme this started from.
    public private(set) var style: Style?
    /// As stored. 0 when it doesn't move.
    public private(set) var speed: UInt8
    /// The theme this started from, always 32 colors long.
    private let source: LightPattern?

    /// Colors spread evenly over the loop.
    public init(colors: [LightColor], style: Style = .fade, speed: UInt8 = 20) {
        var colors = Array(colors.prefix(Self.maximumStops))
        // One color has nothing to blend with.
        while colors.count < 2 { colors.append(LightColor(red: 0, green: 0, blue: 0)) }
        stops = colors.enumerated().map { Stop(position: $0 * Self.length / colors.count, color: $1) }
        self.style = style
        self.speed = Self.clamped(speed)
        source = nil
    }

    /// Each color of the zones once.
    public init(_ light: ProfileLight) {
        let black = LightColor(red: 0, green: 0, blue: 0)
        var colors: [LightColor] = []
        for zone in light.layout.zones where light[zone] != black && !colors.contains(light[zone]) {
            colors.append(light[zone])
        }
        self.init(colors: colors)
    }

    /// To edit an existing theme. Very detailed ones lose some detail.
    public init(_ pattern: LightPattern) {
        let pattern = pattern.resampled(to: Self.length)
        source = pattern
        style = nil
        speed = pattern.speed
        stops = []
        for tolerance in [1, 4, 8, 16, 32, 64, 96, 128, 160, 255] {
            stops = Self.stops(for: pattern.colors, tolerance: tolerance)
            if stops.count <= Self.maximumStops { break }
        }
    }

    // MARK: Editing

    public var hasOwnStyle: Bool { source != nil }

    /// Where the stop ended up. It can't pass or cover its neighbors.
    @discardableResult
    public mutating func move(_ index: Int, to position: Int) -> Int {
        let lowest = index > 0 ? stops[index - 1].position + 1 : 0
        let highest = index + 1 < stops.count ? stops[index + 1].position - 1 : Self.length - 1
        stops[index].position = min(highest, max(lowest, position))
        return stops[index].position
    }

    public mutating func setColor(_ color: LightColor, at index: Int) {
        stops[index] = Stop(position: stops[index].position, color: color, holds: stops[index].holds)
    }

    public mutating func setHolds(_ holds: Bool, at index: Int) {
        stops[index] = Stop(position: stops[index].position, color: stops[index].color, holds: holds)
    }

    /// In the middle of the widest gap, with the color that's already there. Nil when it's full.
    public mutating func addStop() -> Int? {
        guard stops.count < Self.maximumStops else { return nil }
        let gaps = stops.indices.map { gap(after: $0) }
        guard let widest = gaps.indices.max(by: { gaps[$0] < gaps[$1] }), gaps[widest] > 1 else { return nil }
        let position = (stops[widest].position + gaps[widest] / 2) % Self.length
        let stop = Stop(position: position, color: colors[position], holds: stops[widest].holds)
        let index = stops.firstIndex { $0.position > position } ?? stops.endIndex
        stops.insert(stop, at: index)
        return index
    }

    public mutating func removeStop(at index: Int) {
        guard stops.count > 1 else { return }
        stops.remove(at: index)
    }

    public mutating func setStyle(_ style: Style?) {
        guard style != nil || hasOwnStyle else { return }
        self.style = style
        if style != nil { speed = speed == 0 ? 20 : Self.clamped(speed) }
    }

    public mutating func setSpeed(_ speed: UInt8) { self.speed = Self.clamped(speed) }

    private static func clamped(_ speed: UInt8) -> UInt8 {
        min(speeds.upperBound, max(speeds.lowerBound, speed))
    }

    private func gap(after index: Int) -> Int {
        let next = stops[(index + 1) % stops.count].position
        let distance = (next - stops[index].position + Self.length) % Self.length
        return distance == 0 ? Self.length : distance
    }

    // MARK: Result

    public var colors: [LightColor] { Self.colors(for: stops) }

    public var pattern: LightPattern {
        guard let style else {
            // The same 32 entries, so the theme's own offsets still fit.
            return source!.with(colors: colors, speed: speed)
        }
        // Puffco's app gives each color 5 entries and the offsets below are in 4096ths of those.
        let loop = Double(stops.count * 5 * 4096)
        let offsets = style.offsets(colors: stops.count).map {
            // Whole 4096ths, like they're stored.
            (Double($0 % Int(loop)) / loop * Double(Self.length) * 4096).rounded() / 4096
        }
        let isSpin = style == .spin
        return LightPattern(
            colors: colors, offsets: offsets, speed: speed, effect: isSpin ? .circling : .steady,
            // Moves on by one color with every turn.
            lock: isSpin ? .init(steps: 1, turns: UInt8(stops.count)) : .init(steps: 0, turns: 0)
        )!
    }

    private static func colors(for stops: [Stop]) -> [LightColor] {
        (0..<length).map { entry in
            let index = stops.lastIndex { $0.position <= entry } ?? stops.count - 1
            let from = stops[index]
            guard !from.holds, stops.count > 1 else { return from.color }
            let to = stops[(index + 1) % stops.count]
            let span = (to.position - from.position + length) % length
            let done = (entry - from.position + length) % length
            return from.color.mixed(with: to.color, amount: Double(done) / Double(span))
        }
    }

    /// The fewest stops that come within `tolerance` of every color.
    private static func stops(for colors: [LightColor], tolerance: Int) -> [Stop] {
        func color(_ entry: Int) -> LightColor { colors[entry % length] }
        var stops: [Stop] = []
        var start = 0
        while start < length {
            var best = (end: start + 1, holds: false)
            for end in start + 1...length {
                let from = color(start)
                let isBlend = (start...end).allSatisfy {
                    let amount = Double($0 - start) / Double(end - start)
                    return color($0).isClose(to: from.mixed(with: color(end), amount: amount), tolerance)
                }
                let isHeld = (start..<end).allSatisfy { color($0).isClose(to: from, tolerance) }
                if isBlend || isHeld, end > best.end { best = (end, !isBlend) }
            }
            stops.append(Stop(position: start, color: color(start), holds: best.holds))
            start = best.end
        }
        // The loop doesn't have to start on a stop.
        if stops.count > 1 {
            let shorter = Array(stops.dropFirst())
            let matches = zip(Self.colors(for: shorter), colors).allSatisfy { $0.isClose(to: $1, tolerance) }
            if matches { return shorter }
        }
        return stops
    }
}

extension LightTheme.Style {
    /// Puffco's values per LED. One color is 20480.
    func offsets(colors: Int) -> [Int] {
        switch self {
        case .fade, .spin:
            return Array(repeating: 0, count: LightLayout.ledCount)
        case .disco:
            return [
                15360, 18773, 1707, 5120, 8533, 11947, 15360, 10240, 10240, 5120,
                2844, 1138, 853, 19627, 19342, 17636, 0, 0, 0, 0,
            ].map { $0 * colors }
        case .split:
            // The top half is further along the loop the more colors there are.
            let extra = colors <= 2 ? 0 : colors <= 4 ? 20480 : 40960
            return [
                0, 0, 0, 0, 0, 0, 7680, 25600 + extra, 15360, 7680,
                12800 + extra, 12800 + extra, 17920 + extra, 17920 + extra, 12800 + extra, 12800 + extra,
                15360, 15360, 15360, 15360,
            ]
        case .fill:
            return [
                20480, 20480, 20480, 20480, 20480, 20480, 15930, 9100, 11835, 15930,
                0, 0, 6825, 6825, 0, 0, 20480, 20480, 20480, 20480,
            ]
        }
    }
}

extension LightColor {
    func mixed(with other: LightColor, amount: Double) -> LightColor {
        func mix(_ a: UInt8, _ b: UInt8) -> UInt8 {
            UInt8((Double(a) + (Double(b) - Double(a)) * amount).rounded())
        }
        return LightColor(
            red: mix(red, other.red), green: mix(green, other.green), blue: mix(blue, other.blue)
        )
    }

    func isClose(to other: LightColor, _ tolerance: Int) -> Bool {
        abs(Int(red) - Int(other.red)) <= tolerance
            && abs(Int(green) - Int(other.green)) <= tolerance
            && abs(Int(blue) - Int(other.blue)) <= tolerance
    }
}
