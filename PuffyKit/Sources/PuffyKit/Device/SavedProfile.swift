import Foundation

/// Vapor Control. How hard the heater pushes during a session.
public enum VaporLevel: Float, CaseIterable, Codable, Sendable {
    case smooth = 0
    case bold = 0.5
    case intense = 1
    /// Meant for the 3DXL chamber.
    case extreme = 1.5

    init?(stored: Float) {
        guard let level = Self.allCases.first(where: { abs($0.rawValue - stored) < 0.01 }) else { return nil }
        self = level
    }
}

/// What a double press of the button adds during a session. The device does this by itself.
public struct Boost: Equatable, Codable, Sendable {
    /// A difference, not a temperature. Stored in °F, unlike everything else on the device.
    public var fahrenheit: Float
    public var seconds: Float

    public static let standard = Boost(fahrenheit: 10, seconds: 15)
    public static let fahrenheitRange: ClosedRange<Float> = 0...36
    public static let secondsRange: ClosedRange<Float> = 0...60

    public init(fahrenheit: Float, seconds: Float) {
        self.fahrenheit = fahrenheit
        self.seconds = seconds
    }

    var celsius: Float { fahrenheit * 5 / 9 }

    var isValid: Bool {
        Self.fahrenheitRange.contains(fahrenheit) && Self.secondsRange.contains(seconds)
    }
}

/// A light exactly as the device stores it, so themes survive being moved around.
public struct StoredLight: Equatable, Codable, Sendable {
    let value: Data
    /// The lists `value` refers to, if any.
    let colors: Data?
    let offsets: Data?

    init(value: Data, colors: Data? = nil, offsets: Data? = nil) {
        self.value = value
        self.colors = colors
        self.offsets = offsets
    }

    /// One color, in the older format. Converted when the device uses the other one.
    public init(color: LightColor) { self.init(value: color.wire) }

    var format: LightFormat? { LightFormat(value) }

    /// Nil when zones can't represent it.
    public func light(layout: LightLayout) -> ProfileLight? {
        switch format {
        case .lamp:
            return ProfileLight(layout: layout, lamp: value)
        case .short:
            if let color = LightColor(wire: value) { return ProfileLight(layout: layout, color: color) }
            guard ProfileLight.list(inPointer: value) != nil, let colors, let offsets else { return nil }
            return ProfileLight(layout: layout, pointer: value, colorList: colors, offsetList: offsets)
        case nil:
            return nil
        }
    }

    public func pattern(layout: LightLayout) -> LightPattern? {
        guard light(layout: layout) == nil else { return nil }
        if format == .lamp { return LightPattern(lamp: value) }
        guard let colors, let offsets else { return nil }
        return LightPattern(pointer: value, colorList: colors, offsetList: offsets)
    }

    /// Keeps the format.
    func replaced(with light: ProfileLight) -> StoredLight {
        if format == .lamp { return StoredLight(value: light.lamp) }
        if light.isOneColor { return StoredLight(value: light.singleColor) }
        return StoredLight(value: light.pointer(list: 0), colors: light.colorList, offsets: light.offsetList)
    }

    /// The value, pointing at `list` if it has its own lists.
    func value(inList list: UInt8) -> Data {
        guard colors != nil, offsets != nil else { return value }
        var bytes = [UInt8](value)
        let index = 8 + list
        bytes[6] = index << 4 | index
        return Data(bytes)
    }
}

/// A heat profile kept on the phone. The device only has room for four.
public struct SavedProfile: Equatable, Codable, Sendable, Identifiable {
    public var id: UUID
    public var name: String
    public var celsius: Float
    public var seconds: Float
    /// Nil when it came from firmware without it.
    public var vapor: VaporLevel?
    public var boost: Boost?
    public var light: StoredLight?

    public init(
        id: UUID = UUID(), name: String, celsius: Float, seconds: Float,
        vapor: VaporLevel? = .smooth, boost: Boost? = .standard, light: StoredLight?
    ) {
        self.id = id
        self.name = name
        self.celsius = celsius
        self.seconds = seconds
        self.vapor = vapor
        self.boost = boost
        self.light = light
    }

    public init(_ profile: HeatProfile) {
        self.init(
            name: profile.name, celsius: profile.celsius, seconds: profile.seconds,
            vapor: profile.vapor, boost: profile.boost, light: profile.storedLight
        )
    }

    /// For showing and editing. The slot isn't a real one.
    public func profile(layout: LightLayout) -> HeatProfile {
        HeatProfile(
            slot: -1, name: name, celsius: celsius, seconds: seconds,
            vapor: vapor, boost: boost, storedLight: light, layout: layout
        )
    }

    /// Takes over edits made to `profile(layout:)`.
    public mutating func apply(_ edited: HeatProfile, layout: LightLayout) throws {
        var next = self
        next.name = edited.name
        next.celsius = edited.celsius
        next.seconds = edited.seconds
        next.vapor = edited.vapor
        next.boost = edited.boost
        if let theme = edited.theme {
            next.light = theme.pattern.stored(as: light?.format ?? .short)
        } else if let changed = edited.light, changed != light?.light(layout: layout) {
            next.light = (light ?? StoredLight(color: changed.main)).replaced(with: changed)
        }
        try next.check()
        self = next
    }

    /// Throws when Puffy wouldn't write this to a device.
    public func check() throws {
        guard Limits.allows(celsius: celsius) else { throw PeakError.temperatureOutOfRange }
        guard Limits.allows(seconds: seconds) else { throw PeakError.timeOutOfRange }
        guard name.utf8.count <= Limits.profileNameBytes else { throw PeakError.nameTooLong }
        try Limits.check(boost, celsius: celsius)
    }
}
