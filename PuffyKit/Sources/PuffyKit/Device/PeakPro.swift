import Foundation

/// Controls one Peak Pro. All safety rules are enforced here.
public actor PeakPro {
    /// Supports a single observer.
    public nonisolated let updates: AsyncStream<PeakSnapshot>
    public private(set) var snapshot = PeakSnapshot()

    private let output: AsyncStream<PeakSnapshot>.Continuation
    let client: LoraxClient
    let backups: any CurveBackupStore
    let isReadOnly: Bool
    let clock = ContinuousClock()
    private var polling: Task<Void, Never>?
    private var lastReading: ContinuousClock.Instant
    private var failedPolls = 0
    private var isInBackground = false
    private var quietPolls = 0
    private var lastSlowPoll: ContinuousClock.Instant?
    var isStarting = false
    /// Some firmware replaces added time instead of adding to it.
    private var replacesAddedTime = false
    /// Lets a start in progress notice that it was cancelled.
    private(set) var stopCount = 0
    var curveRun: CurveRun?
    var restoring: Task<Void, Error>?
    var lastRestore: ContinuousClock.Instant?
    /// Lets a background refresh notice that its values are outdated.
    var settingsChanges = 0
    private(set) var lightLayout = LightLayout.original
    var lanternBeforePreview: (light: Data, isOn: Bool)?
    var previewWork: Task<Void, Error>?

    /// `isReadOnly` blocks every write, including our own safety stops.
    public init(link: any Link, backups: any CurveBackupStore = MemoryBackupStore(), isReadOnly: Bool = false) {
        self.backups = backups
        self.isReadOnly = isReadOnly
        client = LoraxClient(link: link, isReadOnly: isReadOnly)
        lastReading = ContinuousClock().now
        (updates, output) = AsyncStream.makeStream(bufferingPolicy: .bufferingNewest(1))
    }

    deinit {
        polling?.cancel()
        output.finish()
    }

    // MARK: Connection

    public func connect() async throws {
        guard snapshot.connection == .disconnected else { return }
        update { $0.connection = .connecting }
        do {
            try await client.connect()
            // Firmware without this field is a Peak Pro.
            let api = try await client.readIfAvailable(PeakFields.apiVersion) ?? 0
            guard api >> 16 == 0 else { throw PeakError.notAPeakPro }
            try await loadDetails()
            // A dropped curve may have left its values in a profile.
            if backups.load(for: snapshot.info.serialNumber) != nil {
                update { $0.hasBorrowedProfile = true }
                do {
                    try await restoreProfile()
                } catch LoraxError.notConnected {
                    throw LoraxError.notConnected
                } catch {
                    // Retried while polling.
                }
            }
            try await readSettings()
            try await readBattery()
        } catch {
            await client.disconnect()
            update { $0.connection = .disconnected }
            throw error
        }
        lastReading = clock.now
        failedPolls = 0
        update { $0.connection = .connected }
        startPolling()
    }

    /// A running session continues until the device's own timer ends.
    public func disconnect() async {
        polling?.cancel()
        polling = nil
        await client.disconnect()
        update { $0.connection = .disconnected }
    }

    private func loadDetails() async throws {
        var info = PeakInfo()
        info.name = try await client.readIfAvailable(PeakFields.name) ?? ""
        info.serialNumber = try await client.readIfAvailable(PeakFields.serialNumber) ?? ""
        info.firmware = try await client.readIfAvailable(PeakFields.firmware)
        info.firmwareBuild = try await client.readIfAvailable(PeakFields.firmwareBuild) ?? ""
        info.chamber = try await client.readIfAvailable(PeakFields.chamber)
            .flatMap(Chamber.init(rawValue:)) ?? .unknown
        info.totalDabs = try await client.readIfAvailable(PeakFields.totalDabs)
            .flatMap { Int(exactly: $0.rounded()) }
        // Before 2015 means it was never set.
        info.activated = try await client.readIfAvailable(PeakFields.activated)
            .flatMap { $0 > 1_420_070_400 ? Date(timeIntervalSince1970: TimeInterval($0)) : nil }

        lightLayout = LightLayout(modelCode: try await client.readIfAvailable(PeakFields.modelCode))
        info.lightLayout = lightLayout
        var profiles: [HeatProfile] = []
        for slot in Limits.slots { profiles.append(try await readProfile(slot)) }
        let selected = try await client.readIfAvailable(PeakFields.selectedProfile)
        update { [info, profiles] in
            $0.info = info
            $0.profiles = profiles
            $0.selectedSlot = selected.map(Int.init).flatMap { Limits.slots.contains($0) ? $0 : nil }
        }
    }

    private func readSettings() async throws {
        let changes = settingsChanges
        var settings = PeakSettings()
        settings.stealth = try await client.readIfAvailable(PeakFields.stealth).map { $0 != 0 }
        settings.brightness = try await client.readIfAvailable(PeakFields.brightness)?.first.map { Float($0) / 255 }
        settings.lanternOn = try await client.readIfAvailable(PeakFields.lanternRemaining).map { $0 > 0 }
        settings.lanternColor = try await client.readIfAvailable(PeakFields.lanternColor)
        settings.readySlot = try await client.readIfAvailable(PeakFields.readyProfile)
            .flatMap { Int(exactly: $0.rounded()) }
            .flatMap { Limits.slots.contains($0) ? $0 : nil }
        guard changes == settingsChanges else { return }
        update { [settings] in $0.settings = settings }
    }

    // MARK: Heating

    public func start(slot: Int) async throws {
        guard Limits.slots.contains(slot) else { throw PeakError.invalidSlot }
        guard snapshot.connection == .connected else { throw PeakError.notConnected }
        guard !isReadOnly else { throw PeakError.readOnly }
        guard !isStarting, curveRun == nil else { throw PeakError.notReady }
        isStarting = true
        defer { isStarting = false }
        let stops = stopCount
        try await restoreProfile()
        try await checkReady()
        try await begin(slot: slot, stops: stops)
    }

    func checkReady() async throws {
        guard try await readState().canStartHeating else { throw PeakError.notReady }
        guard try await client.read(PeakFields.chamber) != Chamber.none.rawValue else { throw PeakError.noChamber }
        guard try await client.read(PeakFields.battery) >= Limits.minimumBattery else { throw PeakError.batteryLow }
        guard try await client.read(PeakFields.temperature) < Limits.cutoffCelsius else { throw PeakError.tooHot }
    }

    /// Won't start if a stop arrived since `stops` was read.
    func begin(slot: Int, stops: Int, isCleaning: Bool = false) async throws {
        let celsius = try await client.read(PeakFields.profileTemperature(slot))
        let isAllowed = isCleaning
            ? Limits.cleaningFahrenheit.contains(Double(Temperature.fahrenheit(celsius: celsius)).rounded())
            : Limits.allows(celsius: celsius)
        guard isAllowed else { throw PeakError.temperatureOutOfRange }
        let seconds = try await client.read(PeakFields.profileTime(slot))
        guard Limits.allows(seconds: seconds) else { throw PeakError.timeOutOfRange }

        try await client.write(PeakFields.selectedProfile, Int8(slot))
        guard stops == stopCount else { throw PeakError.stopped }
        update {
            $0.selectedSlot = slot
            $0.fault = nil
            $0.stopUnconfirmed = false
        }
        do {
            try await client.write(PeakFields.mode, .startHeating)
        } catch {
            // The command may have landed even if the reply didn't.
            try? await stop()
            throw error
        }
        // A stop pressed during that write has to win.
        if stops != stopCount {
            try await stop()
            throw PeakError.stopped
        }
    }

    /// Returns once the device reports twice in a row that it isn't heating.
    public func stop() async throws {
        guard !isReadOnly else { throw PeakError.readOnly }
        stopCount += 1
        var quietReadings = 0
        for _ in 0..<8 {
            if quietReadings == 0 {
                try? await client.write(PeakFields.mode, .abortHeating, urgent: true)
                try? await client.write(PeakFields.mode, .idle, urgent: true)
            }
            do {
                let state = try await readState(urgent: true)
                quietReadings = state.isHeating || state == .unknown ? 0 : quietReadings + 1
            } catch LoraxError.notConnected {
                break
            } catch {
                quietReadings = 0
            }
            if quietReadings >= 2 {
                update { $0.stopUnconfirmed = false }
                return
            }
            try? await Task.sleep(for: .milliseconds(250))
        }
        update { $0.stopUnconfirmed = true }
        throw PeakError.stopNotConfirmed
    }

    /// During a curve this shifts the rest of it up.
    public func addHeat(celsius increment: Float) async throws {
        guard curveRun?.curve.isCleaning != true else { throw PeakError.notDuringCleaning }
        let state = try await readState()
        guard state.isHeating, curveRun == nil || state == .active else { throw PeakError.notHeating }
        let target = try await client.read(PeakFields.target)
        guard increment > 0, Limits.allows(celsius: target + increment) else {
            throw PeakError.temperatureOutOfRange
        }
        if let run = curveRun {
            curveRun?.shift = run.shift + increment
            update { $0.curveShift = run.shift + increment }
            return
        }
        // The device keeps a single offset, so include the earlier steps.
        let reported = try await client.readIfAvailable(PeakFields.temperatureBoost) ?? 0
        let start = snapshot.profiles.first { $0.slot == snapshot.selectedSlot }?.celsius ?? target
        let offset = max(0, reported, target - start) + increment
        guard Limits.allows(celsius: start + offset) else { throw PeakError.temperatureOutOfRange }
        try await client.write(PeakFields.temperatureBoost, offset)
        // The firmware caps the offset silently, so check the actual target.
        try await Task.sleep(for: .milliseconds(300))
        let after = try await client.read(PeakFields.target)
        update { $0.targetCelsius = after }
        if after < target + 0.3 { throw PeakError.boostLimit }
    }

    /// Only while active. During preheat the timer means something else.
    public func addTime(seconds increment: Float) async throws {
        guard curveRun == nil, !snapshot.hasBorrowedProfile else { throw PeakError.notDuringCurve }
        guard try await readState() == .active else { throw PeakError.notHeating }
        let total = try await client.read(PeakFields.total)
        guard increment > 0, Limits.allows(seconds: total + increment) else { throw PeakError.timeOutOfRange }
        let before = try await client.readIfAvailable(PeakFields.timeBoost) ?? 0
        if before > 0, replacesAddedTime {
            return try await client.write(PeakFields.timeBoost, before + increment)
        }
        // If a new value replaces the old one, a smaller step briefly shortens the session.
        // Close to the end that would finish it, so write the sum there.
        if before > increment, total - before + increment < (try await client.read(PeakFields.elapsed)) + 2 {
            guard Limits.allows(seconds: total + before + increment) else { throw PeakError.timeOutOfRange }
            return try await client.write(PeakFields.timeBoost, before + increment)
        }
        try await client.write(PeakFields.timeBoost, increment)
        // Writing the same number twice may do nothing, in which case we add up ourselves.
        guard before > 0 else { return }
        try await Task.sleep(for: .milliseconds(300))
        guard try await client.read(PeakFields.total) < total + 1 else { return }
        guard Limits.allows(seconds: total + before + increment) else { throw PeakError.timeOutOfRange }
        replacesAddedTime = true
        try await client.write(PeakFields.timeBoost, before + increment)
    }

    // MARK: Profiles

    public func select(slot: Int) async throws {
        guard Limits.slots.contains(slot) else { throw PeakError.invalidSlot }
        try await requireNotHeating()
        try await restoreProfile()
        try await client.write(PeakFields.selectedProfile, Int8(slot))
        update { $0.selectedSlot = slot }
    }

    public func save(_ profile: HeatProfile) async throws {
        let slot = profile.slot
        guard Limits.slots.contains(slot) else { throw PeakError.invalidSlot }
        guard Limits.allows(celsius: profile.celsius) else { throw PeakError.temperatureOutOfRange }
        guard Limits.allows(seconds: profile.seconds) else { throw PeakError.timeOutOfRange }
        guard profile.name.utf8.count <= Limits.profileNameBytes else { throw PeakError.nameTooLong }
        try await requireNotHeating()
        try await restoreProfile()

        let stored = try await readProfile(slot)
        // A boost set elsewhere may be higher, and shouldn't block changing the name.
        if profile.boost != stored.boost || profile.celsius != stored.celsius {
            try Limits.check(profile.boost, celsius: profile.celsius)
        }
        try await write(profile, over: stored)
        var written: StoredLight?
        if let theme = profile.theme {
            written = try await writeLight(theme, slot: slot)
        } else if let light = profile.light, light != stored.light {
            try await writeLight(light, slot: slot)
        }
        let saved = try await reload(slot)
        let isLightSaved = written.map { hasLight(saved, $0) }
            ?? profile.light.map { $0.looksLike(saved.light) } ?? true
        guard matches(saved, profile), isLightSaved else {
            throw PeakError.notSaved
        }
    }

    /// The slot's profile as it is on the device now, to keep on the phone.
    public func savedProfile(slot: Int) async throws -> SavedProfile {
        guard Limits.slots.contains(slot) else { throw PeakError.invalidSlot }
        try await requireNotHeating()
        // A curve may have left its values in there.
        try await restoreProfile()
        return SavedProfile(try await readProfile(slot))
    }

    /// Overwrites everything in the slot, lights included.
    public func replace(slot: Int, with saved: SavedProfile) async throws {
        guard Limits.slots.contains(slot) else { throw PeakError.invalidSlot }
        try saved.check()
        try await requireNotHeating()
        try await restoreProfile()
        let stored = try await readProfile(slot)
        var profile = saved.profile(layout: lightLayout)
        // Not every firmware has these.
        if stored.vapor == nil || profile.vapor == nil { profile.vapor = stored.vapor }
        if stored.boost == nil || profile.boost == nil { profile.boost = stored.boost }
        try Limits.check(profile.boost, celsius: profile.celsius)

        // First, because it's the only part the device may refuse.
        if let light = saved.light { try await writeLight(light, slot: slot) }
        try await write(profile, over: stored, slot: slot)
        let now = try await reload(slot)
        guard matches(now, profile), saved.light.map({ hasLight(now, $0) }) ?? true else { throw PeakError.notSaved }
    }

    /// Profiles are in flash, so this only writes what changed.
    private func write(_ profile: HeatProfile, over stored: HeatProfile, slot: Int? = nil) async throws {
        let slot = slot ?? profile.slot
        if stored.celsius != profile.celsius {
            try await client.write(PeakFields.profileTemperature(slot), profile.celsius)
        }
        if stored.seconds != profile.seconds {
            try await client.write(PeakFields.profileTime(slot), profile.seconds)
        }
        if stored.name != profile.name { try await client.write(PeakFields.profileName(slot), profile.name) }
        if let vapor = profile.vapor, vapor != stored.vapor {
            try await client.write(PeakFields.profileVapor(slot), vapor.rawValue)
        }
        if let boost = profile.boost, boost != stored.boost {
            try await client.write(PeakFields.profileBoostHeat(slot), boost.fahrenheit)
            try await client.write(PeakFields.profileBoostTime(slot), boost.seconds)
        }
    }

    private func reload(_ slot: Int) async throws -> HeatProfile {
        // The device keeps a copy of the selected profile and only refreshes it when selected.
        if try await client.readIfAvailable(PeakFields.selectedProfile) == Int8(slot) {
            try await client.write(PeakFields.selectedProfile, Int8(slot))
        }
        let saved = try await readProfile(slot)
        update { state in
            if let index = state.profiles.firstIndex(where: { $0.slot == slot }) { state.profiles[index] = saved }
        }
        return saved
    }

    private func matches(_ saved: HeatProfile, _ wanted: HeatProfile) -> Bool {
        func isClose(_ a: Float?, _ b: Float?) -> Bool {
            guard let b else { return true }
            return a.map { abs($0 - b) < Limits.tolerance } ?? false
        }
        return isClose(saved.celsius, wanted.celsius) && isClose(saved.seconds, wanted.seconds)
            && saved.name == wanted.name
            && (wanted.vapor == nil || saved.vapor == wanted.vapor)
            && isClose(saved.boost?.fahrenheit, wanted.boost?.fahrenheit)
            && isClose(saved.boost?.seconds, wanted.boost?.seconds)
    }

    func readProfile(_ slot: Int) async throws -> HeatProfile {
        let light = try await readLight(slot)
        let heat = try await client.readIfAvailable(PeakFields.profileBoostHeat(slot))
        let time = try await client.readIfAvailable(PeakFields.profileBoostTime(slot))
        var boost: Boost?
        if let heat, let time {
            // Out of range means this firmware uses the fields for something else.
            let value = Boost(fahrenheit: heat, seconds: time)
            boost = value.isValid ? value : nil
        }
        return HeatProfile(
            slot: slot,
            name: try await client.readIfAvailable(PeakFields.profileName(slot)) ?? "",
            celsius: try await client.read(PeakFields.profileTemperature(slot)),
            seconds: try await client.read(PeakFields.profileTime(slot)),
            vapor: try await client.readIfAvailable(PeakFields.profileVapor(slot)).flatMap(VaporLevel.init(stored:)),
            boost: boost,
            storedLight: light,
            layout: lightLayout
        )
    }

    // MARK: Battery

    public func setChargeLimit(percent: Float) async throws {
        guard (50...100).contains(percent) else { throw PeakError.invalidChargeLimit }
        try await client.write(PeakFields.chargeLimit, percent)
        try await readBattery()
        guard abs((snapshot.chargeLimit ?? 100) - percent) < 1 else { throw PeakError.notSaved }
    }

    // MARK: Lights and power

    public func setStealth(_ on: Bool) async throws {
        settingsChanges += 1
        try await client.write(PeakFields.stealth, on ? 1 : 0)
        update { $0.settings.stealth = on }
    }

    /// The device accepts 0.15 to 1.
    public func setBrightness(_ level: Float) async throws {
        let value = UInt8((min(1, max(0.15, level)) * 255).rounded())
        settingsChanges += 1
        try await client.write(PeakFields.brightness, Data(repeating: value, count: 4))
        update { $0.settings.brightness = Float(value) / 255 }
    }

    /// Stays on for up to two hours. Keeps the current color unless given one.
    public func lanternOn(_ color: LightColor? = nil) async throws {
        settingsChanges += 1
        if let color { try await client.write(PeakFields.lanternColor, color) }
        try await client.write(PeakFields.lantern, 1)
        try await client.write(PeakFields.lanternTime, 7200)
        update {
            $0.settings.lanternOn = true
            if let color { $0.settings.lanternColor = color }
        }
    }

    public func lanternOff() async throws {
        settingsChanges += 1
        try await client.write(PeakFields.lantern, 0)
        update { $0.settings.lanternOn = false }
    }

    /// Nil turns ready mode off.
    public func setReadyProfile(slot: Int?) async throws {
        if let slot, !Limits.slots.contains(slot) { throw PeakError.invalidSlot }
        settingsChanges += 1
        try await client.write(PeakFields.readyProfile, Float(slot ?? -1))
        update { $0.settings.readySlot = slot }
    }

    public func rename(_ name: String) async throws {
        guard name.utf8.count <= Limits.deviceNameBytes else { throw PeakError.nameTooLong }
        try await client.write(PeakFields.name, name)
        update { $0.info.name = name }
    }

    public func sleep() async throws {
        try await requireNotHeating()
        try await client.write(PeakFields.mode, .sleep)
    }

    public func powerOff() async throws {
        if try await readState().isHeating { try await stop() }
        // Not worth blocking power off for, the backup is kept.
        if snapshot.hasBorrowedProfile { try? await restoreProfile() }
        try await client.write(PeakFields.lantern, 0)
        do {
            try await client.write(PeakFields.mode, .off)
        } catch LoraxError.notConnected, LoraxError.timedOut {
            // It can switch off before replying.
        }
    }

    // MARK: Polling

    /// In the background we keep polling for two minutes after a session, while the Live
    /// Activity offers Restart. After that it slows down so iOS can suspend the app.
    public func setInBackground(_ inBackground: Bool) {
        guard isInBackground != inBackground else { return }
        isInBackground = inBackground
        quietPolls = 0
        if !inBackground, snapshot.connection == .connected { startPolling() }
    }

    private func startPolling() {
        polling?.cancel()
        polling = Task { [weak self] in
            while !Task.isCancelled {
                guard let pause = await self?.poll() else { return }
                try? await Task.sleep(for: pause)
            }
        }
    }

    /// Returns the delay until the next poll, or nil once disconnected.
    private func poll() async -> Duration? {
        do {
            let celsius = try await client.read(PeakFields.temperature)
            let state = try await readState()
            let target = try await client.read(PeakFields.target)
            lastReading = clock.now
            failedPolls = 0
            update {
                $0.celsius = celsius
                $0.targetCelsius = target
            }
            if state.isHeating, celsius >= Limits.cutoffCelsius {
                await stopForFault(.tooHot)
            } else if state.isHeating {
                let elapsed = try await client.read(PeakFields.elapsed)
                let total = try await client.read(PeakFields.total)
                update {
                    $0.elapsed = elapsed
                    $0.total = total
                }
                try await steerCurve(elapsed: elapsed, heaterTarget: target)
            } else {
                update {
                    $0.elapsed = nil
                    $0.total = nil
                    if state != .unknown { $0.stopUnconfirmed = false }
                }
                if state != .unknown { await settleCurve() }
                if lastSlowPoll.map({ clock.now - $0 > .seconds(30) }) ?? true {
                    try await readBattery()
                    try await readSettings()
                }
            }
        } catch LoraxError.notConnected {
            if !Task.isCancelled { update { $0.connection = .disconnected } }
            return nil
        } catch {
            failedPolls += 1
            // Needs two failures, because the last reading is always old after the app was suspended.
            if snapshot.state.isHeating, failedPolls >= 2, clock.now - lastReading > .seconds(4) {
                await stopForFault(.lostReadings)
            }
        }
        if snapshot.state.isHeating {
            quietPolls = 0
            return .milliseconds(300)
        }
        let isBusy = isStarting || curveRun != nil || snapshot.hasBorrowedProfile || snapshot.state == .fading
        quietPolls = isBusy ? 0 : quietPolls + 1
        return isInBackground && quietPolls > 130 ? .seconds(60) : .seconds(1)
    }

    func stopForFault(_ fault: PeakSnapshot.Fault) async {
        guard !isReadOnly else { return }
        update { $0.fault = fault }
        try? await stop()
    }

    private func readBattery() async throws {
        let battery = try await client.readIfAvailable(PeakFields.battery)
        let charge = try await client.readIfAvailable(PeakFields.chargeState)
            .flatMap(ChargeState.init(rawValue:)) ?? .unknown
        // Out of range means this firmware uses the field for something else.
        let limit = try await client.readIfAvailable(PeakFields.chargeLimit)
            .flatMap { (20...100).contains($0) ? $0 : nil }
        let isCharging = charge == .charging || charge == .toppingUp
        let timeToFull = !isCharging ? nil : try await client.readIfAvailable(PeakFields.timeToFull)
            .flatMap { (30...43_200).contains($0) ? $0 : nil }
        let sessions = try await client.readIfAvailable(PeakFields.sessionsLeft)
            .flatMap { (0...500).contains($0) ? Int($0.rounded()) : nil }
        let dabs = try await client.readIfAvailable(PeakFields.totalDabs).flatMap { Int(exactly: $0.rounded()) }
        lastSlowPoll = clock.now
        update {
            if let dabs { $0.info.totalDabs = dabs }
            $0.battery = battery
            $0.charge = charge
            $0.chargeLimit = limit.flatMap { $0 < 99.5 ? $0 : nil }
            $0.canLimitCharge = limit != nil
            $0.timeToFull = timeToFull
            $0.sessionsLeft = sessions
        }
    }

    func readState(urgent: Bool = false) async throws -> PeakState {
        let state = PeakState(code: try await client.read(PeakFields.state, urgent: urgent))
        update {
            // The timer restarts with every state.
            if $0.state != state {
                $0.elapsed = nil
                $0.total = nil
            }
            $0.state = state
        }
        return state
    }

    func requireNotHeating() async throws {
        if try await readState().isHeating { throw PeakError.stillHeating }
    }

    func update(_ change: (inout PeakSnapshot) -> Void) {
        var next = snapshot
        change(&next)
        guard next != snapshot else { return }
        snapshot = next
        output.yield(next)
    }
}
