import Foundation

public enum Temperature {
    public static func celsius(fahrenheit: Float) -> Float { (fahrenheit - 32) * 5 / 9 }
    public static func fahrenheit(celsius: Float) -> Float { celsius * 9 / 5 + 32 }
}

/// Safety limits, enforced by `PeakPro`.
public enum Limits {
    public static let celsius = Temperature.celsius(fahrenheit: 400)...Temperature.celsius(fahrenheit: 590)
    public static let seconds: ClosedRange<Float> = 15...120
    public static let cleaningFahrenheit: ClosedRange<Double> = 300...350
    public static let cleaningSeconds: Double = 30
    /// Any session ends when the bowl gets this hot.
    public static let cutoffCelsius = Temperature.celsius(fahrenheit: 600)
    public static let minimumBattery: Float = 12
    public static let slots = 0..<4
    public static let profileNameBytes = 31
    public static let deviceNameBytes = 29

    /// For °F conversion and 32-bit float rounding.
    static let tolerance: Float = 0.1

    static func allows(celsius value: Float) -> Bool {
        value >= celsius.lowerBound - tolerance && value <= celsius.upperBound + tolerance
    }

    static func allows(seconds value: Float) -> Bool {
        value >= seconds.lowerBound - tolerance && value <= seconds.upperBound + tolerance
    }

    /// A boosted session has to stay within the limits too.
    static func check(_ boost: Boost?, celsius value: Float) throws {
        guard let boost else { return }
        guard boost.isValid, value + boost.celsius <= celsius.upperBound + tolerance else {
            throw PeakError.boostOutOfRange
        }
    }
}

public enum PeakError: Error, Equatable {
    case readOnly
    case notConnected
    case notAPeakPro
    case notReady
    case notHeating
    case stillHeating
    case noChamber
    case batteryLow
    case tooHot
    case temperatureOutOfRange
    case timeOutOfRange
    case nameTooLong
    case invalidSlot
    case stopped
    case stopNotConfirmed
    /// The write was accepted but reads back differently.
    case notSaved
    case lightsNotSupported
    case invalidChargeLimit
    case boostLimit
    case boostOutOfRange
    case notDuringCurve
    case notDuringCleaning
    case invalidCurve
    case backupFailed
}
