import PuffyKit

// User-facing text
extension PeakModel {
    var connectionStatus: String {
        switch step {
        case nil, .connecting: "Looking for it"
        case .pairing: "Pairing"
        case .findingServices, .subscribing: "Connecting"
        }
    }

    var faultMessage: String? {
        switch snapshot.fault {
        case .tooHot:
            "The last session was stopped because the bowl reached \(temperature(Limits.cutoffCelsius))."
        case .lostReadings:
            "The last session was stopped because temperature readings stopped arriving."
        case .curveNotFollowed where lastRun?.isCleaning == true:
            "Cleaning was stopped because the Peak Pro heated more than it should."
        case .curveNotFollowed:
            "The last curve was stopped because the Peak Pro didn't follow its temperature."
        case nil:
            nil
        }
    }

    func temperature(fahrenheit: Double) -> String {
        temperature(Temperature.celsius(fahrenheit: Float(fahrenheit)))
    }

    func temperature(_ celsius: Float) -> String {
        "\(Int(displayed(celsius).rounded()))°"
    }

    func displayed(_ celsius: Float) -> Float {
        usesCelsius ? celsius : Temperature.fahrenheit(celsius: celsius)
    }

    func celsius(fromDisplayed value: Float) -> Float {
        usesCelsius ? value : Temperature.celsius(fahrenheit: value)
    }

    /// e.g. "+10° 15 s"
    func boostText(_ boost: Boost) -> String {
        "+\(Int(displayedBoost(boost).rounded()))° \(Int(boost.seconds.rounded())) s"
    }

    /// A difference, so there's no 32 to add.
    func displayedBoost(_ boost: Boost) -> Float {
        usesCelsius ? boost.fahrenheit * 5 / 9 : boost.fahrenheit
    }

    func explain(_ error: Error) -> String {
        switch error {
        case BluetoothError.poweredOff:
            "Bluetooth is off."
        case BluetoothError.notAllowed:
            "Puffy isn't allowed to use Bluetooth. Turn it on in Settings."
        case BluetoothError.unsupported:
            "This device has no Bluetooth."
        case BluetoothError.timedOut(.connecting), BluetoothError.deviceNotFound:
            "Couldn't connect. Hold the Peak Pro's button until it glows blue and try again."
        case BluetoothError.timedOut(.pairing), BluetoothError.pairingRefused:
            "Pairing didn't finish. Hold the Peak Pro's button until it glows blue, then accept the pairing request."
        case BluetoothError.pairingOutdated:
            "The Peak Pro no longer knows this iPhone. Forget it in Settings, Bluetooth, then connect again."
        case BluetoothError.firmwareTooOld:
            "The Peak Pro's firmware is too old. Update it first."
        case BluetoothError.notAPeakPro, PeakError.notAPeakPro:
            "This isn't a Peak Pro."
        case BluetoothError.disconnected:
            "The Peak Pro closed the connection."
        case PeakError.notReady:
            "The Peak Pro isn't ready to heat."
        case PeakError.notHeating:
            "That only works during a session."
        case PeakError.stillHeating:
            "Stop the session first."
        case PeakError.noChamber:
            "No chamber attached."
        case PeakError.batteryLow:
            "The battery is under \(Int(Limits.minimumBattery))%. Charge the Peak Pro first."
        case PeakError.tooHot:
            "The bowl is too hot. Let it cool down."
        case PeakError.temperatureOutOfRange:
            "The temperature has to stay between \(temperature(Limits.celsius.lowerBound)) and \(temperature(Limits.celsius.upperBound))."
        case PeakError.timeOutOfRange:
            "The time has to stay between \(Int(Limits.seconds.lowerBound)) and \(Int(Limits.seconds.upperBound)) seconds."
        case PeakError.nameTooLong:
            "That name is too long."
        case PeakError.boostLimit:
            "The Peak Pro won't add more heat to this session."
        case PeakError.boostOutOfRange:
            "The temperature and boost together can't go over \(temperature(Limits.celsius.upperBound))."
        case PeakError.notDuringCurve:
            "A curve has a fixed length."
        case PeakError.notDuringCleaning:
            "Cleaning has a fixed temperature."
        case PeakError.invalidCurve:
            "This curve is outside the temperature or time limits."
        case PeakError.backupFailed:
            "The curve didn't start because the profile it borrows couldn't be backed up on this iPhone."
        case PeakError.lightsNotSupported:
            "Puffy can't change the lights on this firmware."
        case PeakError.notSaved:
            "The Peak Pro didn't keep the change."
        default:
            "The Peak Pro didn't answer."
        }
    }
}
