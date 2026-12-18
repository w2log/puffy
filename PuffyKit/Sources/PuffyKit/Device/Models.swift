import Foundation

public enum PeakState: UInt8, Sendable {
    case startingMemory, startingVersion, startingBattery
    case off, sleep, idle, choosingTemperature
    case preheating, active, fading
    case showingVersion, showingBattery
    case factoryTest, pairing
    case unknown = 255

    init(code: UInt8) { self = PeakState(rawValue: code) ?? .unknown }

    public var isHeating: Bool { self == .preheating || self == .active }

    public var canStartHeating: Bool {
        switch self {
        case .sleep, .idle, .choosingTemperature, .showingVersion, .showingBattery: true
        default: false
        }
    }
}

enum ModeCommand: UInt8, Sendable {
    case off = 0
    case sleep = 1
    case idle = 2
    case startHeating = 7
    case abortHeating = 8
}

public enum Chamber: UInt8, Sendable {
    case none, classic, xl, threeD
    case unknown = 255
}

public enum ChargeState: UInt8, Sendable {
    case charging, toppingUp, full, pausedForTemperature, notCharging
    case unknown = 255
}

public struct LightColor: Equatable, Sendable {
    public enum Animation: UInt8, Sendable {
        case unchanged = 0
        case steady = 1
        case breathing = 5
        case rising = 6
        case circling = 7
        case circlingSlowly = 21
    }

    public var red: UInt8
    public var green: UInt8
    public var blue: UInt8
    public var animation: Animation

    public init(red: UInt8, green: UInt8, blue: UInt8, animation: Animation = .unchanged) {
        self.red = red
        self.green = green
        self.blue = blue
        self.animation = animation
    }

    /// Byte 3 is the kind, 0 means plain RGB.
    init?(wire: Data) {
        let wire = Data(wire)
        guard wire.count == 8, wire[3] == 0 else { return nil }
        self.init(
            red: wire[0], green: wire[1], blue: wire[2],
            animation: Animation(rawValue: wire[4]) ?? .unchanged
        )
    }

    /// Mixes in white until it's readable. Pure LED blue is too dark on black.
    public func readableOnBlack() -> LightColor {
        var color = self
        for step in 0...10 {
            let amount = Double(step) / 10
            func mix(_ channel: UInt8) -> UInt8 {
                let value = Double(channel)
                return UInt8((value + (255 - value) * amount).rounded())
            }
            color = LightColor(red: mix(red), green: mix(green), blue: mix(blue), animation: animation)
            if color.luminance >= 0.2 { break }
        }
        return color
    }

    /// WCAG relative luminance.
    var luminance: Double {
        func linear(_ channel: UInt8) -> Double {
            let value = Double(channel) / 255
            return value <= 0.04045 ? value / 12.92 : pow((value + 0.055) / 1.055, 2.4)
        }
        return 0.2126 * linear(red) + 0.7152 * linear(green) + 0.0722 * linear(blue)
    }

    var wire: Data { Data([red, green, blue, 0, animation.rawValue, 0, 0, 0]) }
}

public struct HeatProfile: Equatable, Sendable, Identifiable {
    public let slot: Int
    public var name: String
    public var celsius: Float
    public var seconds: Float
    /// Nil for anything zones can't represent. Saving leaves that alone.
    public var light: ProfileLight?
    /// Set instead of `light` for themes.
    public let pattern: LightPattern?
    /// Replaces `light` and `pattern` when saving.
    public var theme: LightTheme?
    public let canEditLight: Bool
    /// Nil when the firmware doesn't have it.
    public var vapor: VaporLevel?
    public var boost: Boost?
    /// `light` or `pattern` as read. Doesn't follow edits.
    let storedLight: StoredLight?

    public var color: LightColor? { light?.main ?? shownPattern?.main }

    /// The theme being edited, or the one on the device.
    public var shownPattern: LightPattern? { theme?.pattern ?? (light == nil ? pattern : nil) }

    public var id: Int { slot }

    public init(
        slot: Int, name: String, celsius: Float, seconds: Float,
        vapor: VaporLevel? = nil, boost: Boost? = nil, storedLight: StoredLight?, layout: LightLayout
    ) {
        self.slot = slot
        self.name = name
        self.celsius = celsius
        self.seconds = seconds
        self.vapor = vapor
        self.boost = boost
        self.storedLight = storedLight
        light = storedLight?.light(layout: layout)
        pattern = storedLight?.pattern(layout: layout)
        canEditLight = storedLight?.format != nil
    }
}

public struct PeakInfo: Equatable, Sendable {
    public var name = ""
    public var serialNumber = ""
    public var firmware: UInt32?
    public var firmwareBuild = ""
    public var chamber = Chamber.unknown
    public var totalDabs: Int?
    public var activated: Date?
    public var lightLayout = LightLayout.original

    /// The version as Puffco writes it, e.g. "AW" for 39.
    public var firmwareLetters: String? { firmware.flatMap(Self.letters) }

    /// A, B … Z, AA, AB … without I, L, O, Q and S.
    static func letters(for version: UInt32) -> String? {
        let alphabet = Array("ABCDEFGHJKMNPRTUVWXYZ")
        guard version > 0 else { return nil }
        var rest = Int(version)
        var letters = ""
        while rest > 0 {
            rest -= 1
            letters = String(alphabet[rest % alphabet.count]) + letters
            rest /= alphabet.count
        }
        return letters
    }
}

/// Nil means the firmware didn't report it.
public struct PeakSettings: Equatable, Sendable {
    public var stealth: Bool?
    /// 0 to 1.
    public var brightness: Float?
    public var lanternOn: Bool?
    public var lanternColor: LightColor?
    /// Nil when ready mode is off.
    public var readySlot: Int?
}

public struct PeakSnapshot: Equatable, Sendable {
    public enum Connection: Sendable { case disconnected, connecting, connected }

    public enum Fault: Sendable { case tooHot, lostReadings, curveNotFollowed }

    public var connection = Connection.disconnected
    public var state = PeakState.unknown
    public var celsius: Float?
    public var targetCelsius: Float?
    public var elapsed: Float?
    public var total: Float?
    public var battery: Float?
    public var charge = ChargeState.unknown
    /// In percent, nil when there's no limit below 100%.
    public var chargeLimit: Float?
    /// Also true when the limit is 100%.
    public var canLimitCharge = false
    /// Seconds, only while charging.
    public var timeToFull: Float?
    /// The device's own estimate.
    public var sessionsLeft: Int?
    public var selectedSlot: Int?
    public var profiles: [HeatProfile] = []
    public var info = PeakInfo()
    public var settings = PeakSettings()
    public var fault: Fault?
    public var curve: HeatCurve?
    /// Heat added to the running curve, in °C.
    public var curveShift: Float = 0
    /// A profile still holds a curve's values. Can be true after a reconnect.
    public var hasBorrowedProfile = false
    /// The last stop was never confirmed, so the bowl may still be heating.
    public var stopUnconfirmed = false

    public init() {}
}
