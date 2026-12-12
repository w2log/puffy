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
