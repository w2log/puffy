import Foundation

public enum LightZone: String, CaseIterable, Sendable {
    case base, baseLeft, baseRight
    case glass, glassLeft, glassRight
    case logoTop, logoBottom
    case back, sides
}

/// LED zones, using the same split as Puffco's app.
public enum LightLayout: Sendable {
    case original
    /// Opal, Indiglow, Guardian and everything after.
    case later

    static let ledCount = 20

    /// Unknown codes count as the original, as in Puffco's app.
    init(modelCode: UInt32?) {
        let later: Set<UInt32> = [1, 2, 4, 12, 13, 15, 17, 19, 22, 23, 25, 26, 71, 72, 74]
        self = modelCode.map(later.contains) == true ? .later : .original
    }

    /// In the order of Puffco's color list.
    public var zones: [LightZone] {
        switch self {
        case .original: [.baseLeft, .glassRight, .logoTop, .logoBottom, .baseRight, .glassLeft]
        case .later: [.base, .glass, .logoTop, .logoBottom, .back, .sides]
        }
    }

    public var zonesByPart: [LightZone] { LightZone.allCases.filter(zones.contains) }

    func leds(in zone: LightZone) -> [Int] {
        switch zone {
        case .base: [0, 1, 2, 3, 4, 5]
        case .baseLeft: [0, 1, 5]
        case .baseRight: [2, 3, 4]
        case .glass: [10, 11, 14, 15, 19]
        case .glassLeft: [14, 15]
        case .glassRight: [10, 11, 19]
        case .logoTop: [7]
        case .logoBottom: [8]
        case .back: [12, 13]
        case .sides: [6, 9]
        }
    }
}

/// One color per zone and one effect for all of them.
public struct ProfileLight: Equatable, Sendable {
    public let layout: LightLayout
    private var colors: [LightZone: LightColor] = [:]
    public var animation: LightColor.Animation

    public init(layout: LightLayout, color: LightColor, animation: LightColor.Animation? = nil) {
        self.layout = layout
        self.animation = animation ?? color.animation
        setAll(color)
    }

    public subscript(zone: LightZone) -> LightColor {
        get { colors[zone] ?? LightColor(red: 0, green: 0, blue: 0) }
        set { colors[zone] = Self.plain(newValue) }
    }

    public mutating func setAll(_ color: LightColor) {
        for zone in layout.zones { colors[zone] = Self.plain(color) }
    }

    public var isOneColor: Bool { Set(layout.zones.map { self[$0].wire }).count == 1 }

    /// First color that isn't black.
    public var main: LightColor {
        let black = LightColor(red: 0, green: 0, blue: 0)
        return layout.zones.map { self[$0] }.first { $0 != black } ?? black
    }

    /// The device may name an effect we left unchanged, so that doesn't count as a difference.
    func looksLike(_ other: ProfileLight?) -> Bool {
        guard let other, layout == other.layout else { return false }
        return layout.zones.allSatisfy { self[$0] == other[$0] }
            && (animation == .unchanged || animation == other.animation)
    }

    private static func plain(_ color: LightColor) -> LightColor {
        LightColor(red: color.red, green: color.green, blue: color.blue)
    }
}

/// A light whose colors blend or move along the LEDs. `LightTheme` is for editing one.
public struct LightPattern: Equatable, Sendable {
    /// How far the loop moves on with each turn of the effect. With 0 steps it moves by itself,
    /// or not at all if there are turns.
    struct Lock: Equatable, Sendable {
        let steps: UInt8
        let turns: UInt8
    }

    /// The LEDs walk through these in a loop.
    public let colors: [LightColor]
    /// Where each LED starts, in entries of `colors`.
    let offsets: [Double]
    /// As stored. 0 when it doesn't move.
    let speed: UInt8
    let effect: LightColor.Animation
    let lock: Lock

    init?(
        colors: [LightColor], offsets: [Double], speed: UInt8,
        effect: LightColor.Animation = .steady, lock: Lock = Lock(steps: 0, turns: 0)
    ) {
        guard !colors.isEmpty, offsets.count >= LightLayout.ledCount else { return nil }
        self.colors = colors
        self.offsets = offsets
        self.speed = speed
        self.effect = effect
        self.lock = lock
    }

    /// First color that isn't black.
    public var main: LightColor {
        let black = LightColor(red: 0, green: 0, blue: 0)
        return colors.first { $0 != black } ?? black
    }

    /// Each zone gets the color of its first LED. The tempo is worked out from how Puffco's app
    /// sets the speed, and the effects are only roughly what the device does.
    public func light(layout: LightLayout, seconds: Double) -> ProfileLight {
        var light = ProfileLight(layout: layout, color: LightColor(red: 0, green: 0, blue: 0))
        let turns = seconds * Double(speed) / 32
        let shift = lock.steps > 0 && lock.turns > 0
            ? turns * Double(colors.count) * Double(lock.steps) / Double(lock.turns)
            : seconds * Double(speed) / 4
        for (index, zone) in layout.zones.enumerated() {
            let place: Double
            switch effect {
            case .circling, .circlingSlowly: place = Double(index) / Double(layout.zones.count)
            case .breathing, .rising: place = 0
            case .steady, .unchanged:
                light[zone] = color(at: offsets[layout.leds(in: zone)[0]] + shift)
                continue
            }
            let brightness = 0.55 + 0.45 * cos((turns - place) * 2 * .pi)
            light[zone] = LightColor(red: 0, green: 0, blue: 0)
                .mixed(with: color(at: offsets[layout.leds(in: zone)[0]] + shift), amount: brightness)
        }
        return light
    }

    func color(at position: Double) -> LightColor {
        let count = Double(colors.count)
        let wrapped = position - (position / count).rounded(.down) * count
        let index = Int(wrapped) % colors.count
        return colors[index].mixed(
            with: colors[(index + 1) % colors.count], amount: wrapped - wrapped.rounded(.down)
        )
    }

    /// The same look with another number of colors.
    func resampled(to count: Int) -> LightPattern {
        guard colors.count != count else { return self }
        let scale = Double(count) / Double(colors.count)
        return LightPattern(
            colors: (0..<count).map { color(at: Double($0) / scale) },
            offsets: offsets.map { $0 * scale },
            // Locked to the effect, the length doesn't matter.
            speed: lock.steps > 0 ? speed : UInt8(min(255, (Double(speed) * scale).rounded())),
            effect: effect, lock: lock
        )!
    }

    func with(colors: [LightColor], speed: UInt8) -> LightPattern {
        // It didn't move before, so let the colors go.
        let isStarting = self.speed == 0 && speed > 0
        return LightPattern(
            colors: colors, offsets: offsets, speed: speed, effect: effect,
            lock: isStarting ? Lock(steps: 0, turns: 0) : lock
        )!
    }
}
