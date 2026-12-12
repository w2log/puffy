import Foundation

struct CurveRun {
    enum Steering {
        /// Write the session target. It's in RAM, so there's no flash wear.
        case target
        /// Write an offset from the start temperature, like the Puffco app does. Capped by the firmware.
        case offset
    }

    let curve: HeatCurve
    /// `stopCount` at the start. If it differs, someone pressed Stop.
    let stops: Int
    var startedAt: ContinuousClock.Instant
    var hasHeated = false
    var quietReadings = 0
    /// Heat added by the user, in °C.
    var shift: Float = 0
    var steering: Steering?
    /// Session temperature before any steering.
    var base: Float = 0
    /// Recently sent targets, oldest first.
    var sent: [Float] = []
    var lastWrite: ContinuousClock.Instant?
    var misses = 0
}

extension PeakPro {
    /// Curves borrow the fourth profile, same as the web app.
    static let curveSlot = 3
    /// In °C.
    private static let allowedDrift: Float = 3
    private static let allowedMisses = 6

    private var backupKey: String { snapshot.info.serialNumber }

    // MARK: Starting

    /// Backs up the profile it borrows and restores it afterwards. The device gets the exact
    /// length, so the session ends on time even if the phone disappears.
    public func start(_ curve: HeatCurve) async throws {
        guard curve.isValid || curve.isCleaning else { throw PeakError.invalidCurve }
        guard snapshot.connection == .connected else { throw PeakError.notConnected }
        guard !isReadOnly else { throw PeakError.readOnly }
        guard !isStarting, curveRun == nil else { throw PeakError.notReady }
        isStarting = true
        defer { isStarting = false }
        let stops = stopCount

        try await restoreProfile()
        try await checkReady()
        let slot = Self.curveSlot
        let temperature = PeakFields.profileTemperature(slot)
        let time = PeakFields.profileTime(slot)
        let celsius = curve.celsius(at: 0)
        let seconds = Float(curve.seconds)
        let oldTemperature = try await client.read(Field<Data>.bytes(temperature.path))
        let oldTime = try await client.read(Field<Data>.bytes(time.path))
        let backup = CurveBackup(
            slot: slot,
            temperature: .init(original: oldTemperature, written: temperature.encode(celsius)),
            time: .init(original: oldTime, written: time.encode(seconds)),
            selectedSlot: snapshot.selectedSlot
        )
        do {
            try backups.save(backup, for: backupKey)
        } catch {
            throw PeakError.backupFailed
        }
        update { $0.hasBorrowedProfile = true }

        do {
            try await client.write(temperature, celsius)
            try await client.write(time, seconds)
            guard abs(try await client.read(temperature) - celsius) < Limits.tolerance,
                  abs(try await client.read(time) - seconds) < Limits.tolerance
            else { throw PeakError.notSaved }
            guard stops == stopCount else { throw PeakError.stopped }
            curveRun = CurveRun(curve: curve, stops: stops, startedAt: clock.now)
            update {
                $0.curve = curve
                $0.curveShift = 0
            }
            try await begin(slot: slot, stops: stops, isCleaning: curve.isCleaning)
            curveRun?.startedAt = clock.now
        } catch {
            await endCurve()
            throw error
        }
    }

    // MARK: Steering

    func steerCurve(elapsed: Float, heaterTarget: Float) async throws {
        guard let run = curveRun, run.stops == stopCount else { return }
        curveRun?.hasHeated = true
        curveRun?.quietReadings = 0
        guard snapshot.state == .active else { return }
        // The device should have ended it by now.
        if elapsed > Float(run.curve.seconds) + 3 {
            try? await stop()
            return
        }

        if run.steering == nil {
            let base = try await client.readIfAvailable(PeakFields.sessionTarget)
            // Out of range means this firmware uses the field for something else.
            let isUsable = base.map { (120...400).contains($0) } ?? false
            let first = run.curve.celsius(at: 0)
            curveRun?.steering = isUsable ? .target : .offset
            curveRun?.base = isUsable ? base ?? first : first
            curveRun?.sent = [first]
            // Some firmware may raise such a low profile. The running session might still take it.
            if run.curve.isCleaning, isUsable, let base, abs(base - first) > Self.allowedDrift {
                try? await client.write(PeakFields.sessionTarget, first)
                curveRun?.base = first
            }
        }
        guard try await checkHeaterFollows(heaterTarget) else { return }

        guard let run = curveRun, let last = run.sent.last else { return }
        let wanted = min(Limits.celsius.upperBound, run.curve.celsius(at: elapsed) + run.shift)
        let change = abs(wanted - last)
        let wait = run.lastWrite.map { clock.now - $0 } ?? .seconds(60)
        guard (change >= 1 && wait >= .milliseconds(500)) || (change >= 0.3 && wait >= .milliseconds(2500)) else {
            return
        }
        guard run.stops == stopCount else { return }
        do {
            switch run.steering {
            case .target: try await client.write(PeakFields.sessionTarget, wanted)
            case .offset: try await client.write(PeakFields.temperatureBoost, wanted - run.base)
            case nil: return
            }
            curveRun?.sent = run.sent.suffix(2) + [wanted]
            curveRun?.lastWrite = clock.now
        } catch LoraxError.status {
            await steeringFailed()
        }
    }

    private func checkHeaterFollows(_ heaterTarget: Float) async throws -> Bool {
        guard let run = curveRun else { return false }
        func matches(_ extra: Float) -> Bool {
            run.sent.contains { abs($0 + extra - heaterTarget) <= Self.allowedDrift }
        }
        var follows = matches(0)
        if !follows, run.steering == .target {
            // Heat added on the device itself comes on top of the target.
            let offset = try await client.readIfAvailable(PeakFields.temperatureBoost) ?? 0
            follows = matches(offset)
        }
        curveRun?.misses = follows ? 0 : run.misses + 1
        guard !follows, run.misses + 1 >= Self.allowedMisses else { return true }
        await steeringFailed()
        return false
    }

    /// Falls back to the offset, then gives up and stops. Holding the wrong temperature could
    /// mean staying hot when the curve should cool.
    private func steeringFailed() async {
        guard let run = curveRun, run.stops == stopCount else { return }
        if run.steering == .target {
            try? await client.write(PeakFields.sessionTarget, run.base)
            curveRun?.steering = .offset
            curveRun?.sent = [run.base]
            curveRun?.lastWrite = nil
            curveRun?.misses = 0
        } else {
            await stopForFault(.curveNotFollowed)
        }
    }

    // MARK: Ending

    func settleCurve() async {
        guard !isStarting else { return }
        if let run = curveRun {
            let quiet = run.quietReadings + 1
            curveRun?.quietReadings = quiet
            // It can take a few seconds to report that it started.
            let hasEnded = run.hasHeated ? quiet >= 2 : clock.now - run.startedAt > .seconds(8)
            if hasEnded || run.stops != stopCount { await endCurve() }
        } else if snapshot.hasBorrowedProfile, lastRestore.map({ clock.now - $0 > .seconds(30) }) ?? true {
            try? await restoreProfile()
        }
    }

    func endCurve() async {
        let usedOffset = curveRun?.steering == .offset
        curveRun = nil
        update {
            $0.curve = nil
            $0.curveShift = 0
        }
        if usedOffset { try? await client.write(PeakFields.temperatureBoost, 0) }
        // If this fails the backup stays, and `settleCurve` or the next connection retries.
        try? await restoreProfile()
    }

    func restoreProfile() async throws {
        if let restoring { return try await restoring.value }
        guard !isReadOnly, let backup = backups.load(for: backupKey) else { return }
        let task = Task { try await restore(backup) }
        restoring = task
        defer { restoring = nil }
        try await task.value
    }

    private func restore(_ backup: CurveBackup) async throws {
        try await requireNotHeating()
        // Set after the check, so an attempt while heating doesn't delay the next one.
        lastRestore = clock.now
        try await restore(backup.temperature, at: PeakFields.profileTemperature(backup.slot))
        try await restore(backup.time, at: PeakFields.profileTime(backup.slot))
        if let selected = backup.selectedSlot, selected != backup.slot,
           try await client.read(PeakFields.selectedProfile) == Int8(backup.slot) {
            try await client.write(PeakFields.selectedProfile, Int8(selected))
            update { $0.selectedSlot = selected }
        }
        let profile = try await readProfile(backup.slot)
        backups.remove(for: backupKey)
        update { state in
            state.hasBorrowedProfile = false
            if let index = state.profiles.firstIndex(where: { $0.slot == profile.slot }) {
                state.profiles[index] = profile
            }
        }
    }

    /// Skips values that changed since, e.g. in the Puffco app. The newer one wins.
    private func restore(_ value: CurveBackup.Value, at field: Field<Float>) async throws {
        guard let written = field.decode(value.written),
              abs(try await client.read(field) - written) < Limits.tolerance
        else { return }
        let raw = Field<Data>.bytes(field.path)
        guard value.original != value.written else { return }
        try await client.write(raw, value.original)
        guard try await client.read(raw) == value.original else { throw PeakError.notSaved }
    }
}
