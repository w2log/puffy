import Foundation

/// Temperatures are °C, times are seconds.
enum PeakFields {
    static let apiVersion = Field<UInt32>.integer("/p/sys/fw/api")
    static let firmware = Field<UInt32>.integer("/p/sys/fw/ver")
    static let modelCode = Field<UInt32>.integer("/p/sys/hw/mdcd")
    static let firmwareBuild = Field<String>.text("/p/sys/fw/gith")
    static let serialNumber = Field<String>.text("/p/sys/hw/ser")
    /// Unix time.
    static let activated = Field<UInt32>.integer("/u/sys/bday")
    static let name = Field<String>.text("/u/sys/name")

    static let mode = Field<ModeCommand>.code("/p/app/mc")
    static let state = Field<UInt8>.integer("/p/app/stat/id")
    static let elapsed = Field<Float>.float("/p/app/stat/elap")
    static let total = Field<Float>.float("/p/app/stat/tott")
    static let temperature = Field<Float>.float("/p/app/htr/temp")
    static let target = Field<Float>.float("/p/app/htr/tcmd")
    /// Changes the running session without touching the profile.
    static let sessionTarget = Field<Float>.float("/p/app/thc/temp")
    /// Added to the session target. A new value replaces the last one.
    static let temperatureBoost = Field<Float>.float("/p/app/tmpo")
    static let timeBoost = Field<Float>.float("/p/app/timo")
    static let chamber = Field<UInt8>.integer("/p/htr/chmt")

    static let battery = Field<Float>.float("/p/bat/soc")
    static let chargeState = Field<UInt8>.integer("/p/bat/chg/stat")
    static let timeToFull = Field<Float>.float("/p/bat/chg/etf")
    /// Percent.
    static let chargeLimit = Field<Float>.float("/u/bat/msoc")
    static let sessionsLeft = Field<Float>.float("/p/app/info/drem")
    static let totalDabs = Field<Float>.float("/p/app/odom/0/nc")

    /// Unix time, or seconds since boot if the clock was never set.
    static let clock = Field<UInt32>.integer("/p/sys/time")
    /// Write an index to the selection, wait for the position to match, then read the entry.
    static let logBegin = Field<UInt32>.integer("/p/logv/aud/begn")
    static let logEnd = Field<UInt32>.integer("/p/logv/aud/end")
    static let logSelection = Field<Data>.bytes("/p/logv/aud/sel")
    static let logPosition = Field<UInt32>.integer("/p/logv/aud/curr")
    static let logEntry = Field<Data>.bytes("/p/logv/aud/entr")

    static let selectedProfile = Field<Int8>.integer("/p/app/hcs")
    static let readyProfile = Field<Float>.float("/u/app/rdym/hc")
    static let stealth = Field<UInt8>.integer("/u/app/ui/stlm")
    static let brightness = Field<Data>.bytes("/u/app/ui/lbrt")
    static let lantern = Field<UInt8>.integer("/p/app/ltrn/cmd")
    static let lanternTime = Field<Float>.float("/p/app/ltrn/time")
    static let lanternRemaining = Field<Float>.float("/p/app/ltrn/remt")
    /// Same path as `lanternColor`, but raw.
    static let lanternLight = Field<Data>.bytes("/p/app/ltrn/colr")
    static let lanternColor = Field<LightColor>.color("/p/app/ltrn/colr")

    static func profileName(_ slot: Int) -> Field<String> { .text("/u/app/hc/\(slot)/name") }
    static func profileTemperature(_ slot: Int) -> Field<Float> { .float("/u/app/hc/\(slot)/temp") }
    static func profileTime(_ slot: Int) -> Field<Float> { .float("/u/app/hc/\(slot)/time") }
    static func profileLight(_ slot: Int) -> Field<Data> { .bytes("/u/app/hc/\(slot)/colr") }
    static func profileVapor(_ slot: Int) -> Field<Float> { .float("/u/app/hc/\(slot)/intn") }
    /// °F, unlike the profile's temperature.
    static func profileBoostHeat(_ slot: Int) -> Field<Float> { .float("/u/app/hc/\(slot)/btmp") }
    static func profileBoostTime(_ slot: Int) -> Field<Float> { .float("/u/app/hc/\(slot)/btim") }
    /// Preheat and session lights, on firmware that has them.
    static func profileStageLights(_ slot: Int) -> [Field<Data>] {
        [.bytes("/u/app/hc/\(slot)/phcl"), .bytes("/u/app/hc/\(slot)/accl")]
    }

    /// Lists 0-7 that 8-byte lights can refer to.
    static func colorList(_ index: UInt8) -> Field<Data> { .bytes("/u/app/led/ca/\(index)") }
    static func offsetList(_ index: UInt8) -> Field<Data> { .bytes("/u/app/led/oa/\(index)") }
}
