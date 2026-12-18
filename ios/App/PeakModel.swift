import Observation
import PuffyKit
import UIKit

/// App state for the connected Peak Pro. The safety rules live in `PeakPro`, not here.
@MainActor @Observable
final class PeakModel {
    enum Phase: Equatable {
        case idle
        case connecting
        case connected
        case reconnecting(wasHeating: Bool, bluetoothIsOff: Bool)
        case failed(String)
    }

    enum Sheet: Identifiable {
        case addDevice, care
        var id: Self { self }
    }

    enum LogSync { case none, reading, waitingForSession }

    enum LastSession { case profile(slot: Int), curve(HeatCurve) }

    private(set) var phase = Phase.idle {
        didSet { updateActivity() }
    }
    private(set) var snapshot = PeakSnapshot() {
        didSet {
            keepScreenOnDuringSession()
            updateActivity()
        }
    }

    /// Most recent first.
    private(set) var devices = SavedPeak.load() {
        didSet {
            if devices != oldValue { SavedPeak.save(devices) }
        }
    }
    private(set) var current: SavedPeak?
    private(set) var isDemo = false
    private(set) var step: BluetoothStep?

    private(set) var found: [DiscoveredPeak] = []
    private(set) var isSearching = false
    private(set) var searchProblem: String?

    private(set) var isStarting = false
    private(set) var isStopping = false
    private var startingCurve: HeatCurve?
    private(set) var lastRun: HeatCurve?
    private(set) var samples: [CurveSample] = []

    /// The demo gets its own, which is never saved.
    private(set) var history: HistoryStore
    private(set) var care: CareStore
    private(set) var library: ProfileLibrary
    private(set) var isSwapping = false
    private(set) var logSync = LogSync.none

    var sheet: Sheet?
    var message: String?
    var isCleaningDone = false
    var usesCelsius = UserDefaults.standard.bool(forKey: "usesCelsius") {
        didSet { UserDefaults.standard.set(usesCelsius, forKey: "usesCelsius") }
    }
    /// Connection log the user can copy. Never put the serial number in it.
    private(set) var log: [String] = []

    @ObservationIgnored private let bluetooth = Bluetooth()
    @ObservationIgnored private(set) var peak: PeakPro?
    @ObservationIgnored private let ownHistory = HistoryStore(file: HistoryStore.standardFile)
    @ObservationIgnored private let ownCare = CareStore(file: CareStore.standardFile)
    @ObservationIgnored private let ownLibrary = ProfileLibrary(file: ProfileLibrary.standardFile)
    @ObservationIgnored private var recorder = SessionRecorder()

    @ObservationIgnored private var work: Task<Void, Never>?
    @ObservationIgnored private var search: Task<Void, Never>?
    /// Has to finish before the next connection starts.
    @ObservationIgnored private var closing: Task<Void, Never>?
    @ObservationIgnored private var logWork: Task<Void, Never>?
    @ObservationIgnored private var logPeak: PeakPro?
    @ObservationIgnored private(set) var timeWork: Task<Void, Never>?

    @ObservationIgnored private var isPoweringOff = false
    @ObservationIgnored var isInBackground = false
    @ObservationIgnored var stopOwedSince: ContinuousClock.Instant?

    // Used by PeakModel+Activity
    @ObservationIgnored let activity = ActivityUpdater()
    @ObservationIgnored var hasClearedOldActivities = false
    @ObservationIgnored var restartOffer: Task<Void, Never>?
    @ObservationIgnored var restartFailed = false
    @ObservationIgnored var lastSession: LastSession?
    @ObservationIgnored var backgroundTime = UIBackgroundTaskIdentifier.invalid

    static let sessionWarning = "The Peak Pro keeps heating until its own timer ends. Use its button to stop it now."

    /// Also true when the bowl only might be heating, so Stop stays on screen.
    var isInSession: Bool {
        isStarting || isStopping || snapshot.state.isHeating || snapshot.stopUnconfirmed
    }

    var hasLostSession: Bool {
        if case .reconnecting(wasHeating: true, _) = phase { return true }
        return false
    }

    var currentCurve: HeatCurve? { snapshot.curve ?? (isStarting ? startingCurve : nil) }

    var allowsMoreTime: Bool { currentCurve == nil && !snapshot.hasBorrowedProfile }

    var selectedProfile: HeatProfile? {
        snapshot.profiles.first { $0.slot == snapshot.selectedSlot }
    }

    init() {
        history = ownHistory
        care = ownCare
        library = ownLibrary
    }

    // MARK: Connection

    func startSearch() {
        found = []
        searchProblem = nil
        isSearching = true
        note("Searching")
        search?.cancel()
        search = Task {
            do {
                try await bluetooth.ready()
                for await peak in bluetooth.discover() {
                    guard !devices.contains(where: { $0.id == peak.id }),
                          !found.contains(where: { $0.id == peak.id }) else { continue }
                    note("Found \(peak.name)")
                    found.append(peak)
                }
            } catch {
                guard !Task.isCancelled else { return }
                note("Failed: \(error)")
                searchProblem = explain(error)
                isSearching = false
            }
        }
    }

    func endSearch() {
        search?.cancel()
        search = nil
        isSearching = false
    }

    func add(_ device: DiscoveredPeak) {
        guard !isInSession else { return }
        endSearch()
        cancel()
        log = []
        note("Connecting to \(device.name)")
        open(bluetoothTarget(SavedPeak(id: device.id, name: device.name)), reconnecting: false)
    }

    func connect(to device: SavedPeak) {
        guard !isInSession, device.id != current?.id || phase != .connected else { return }
        cancel()
        log = []
        note("Looking for \(device.title)")
        rememberedID = device.id
        open(bluetoothTarget(device), reconnecting: true)
    }

    func remove(_ device: SavedPeak) {
        guard !isInSession else { return }
        if current?.id == device.id { cancel() }
        if rememberedID == device.id { rememberedID = nil }
        devices.removeAll { $0.id == device.id }
    }

    func connectDemo() {
        log = []
        let device = SimulatedPeak()
        cancel()
        open(Target(device: nil, backups: MemoryBackupStore(), makeLink: { device }), reconnecting: false)
        #if DEBUG
        // Simulator has no Bluetooth, so this fakes a dropped link.
        let delay = UserDefaults.standard.double(forKey: "dropDemoAfter")
        if delay > 0 {
            Task {
                try? await Task.sleep(for: .seconds(delay))
                await device.close()
            }
        }
        #endif
    }

    /// Reconnects on launch or foreground, unless the user disconnected on purpose.
    func resume() {
        switch phase {
        case .idle, .failed: break
        case .connecting, .reconnecting, .connected: return
        }
        guard !isDemo, sheet != .addDevice else { return }
        if let device = devices.first(where: { $0.id == rememberedID }) { connect(to: device) }
    }

    func disconnect() {
        if !isDemo { rememberedID = nil }
        cancel()
    }

    /// Unlike `disconnect`, this keeps the device remembered.
    func cancel() {
        work?.cancel()
        work = nil
        phase = .idle
        current = nil
        step = nil
        isDemo = false
        stopOwedSince = nil
        resetSession()
        recorder = SessionRecorder()
        stopReadingLog()
        endRestartOffer()
        lastSession = nil
        activity.endAll()
        history = ownHistory
        care = ownCare
        library = ownLibrary
        isCleaningDone = false
        guard let peak else { return }
        self.peak = nil
        let previous = closing
        closing = Task {
            await previous?.value
            await peak.disconnect()
        }
    }

    private struct Target {
        /// Nil for the demo.
        let device: SavedPeak?
        /// Shared between attempts so a borrowed profile can be restored after a drop.
        let backups: any CurveBackupStore
        let makeLink: @MainActor () -> any Link
    }

    private func bluetoothTarget(_ device: SavedPeak) -> Target {
        let backups = FileBackupStore(directory: .applicationSupportDirectory.appending(path: "curve-backups"))
        return Target(device: device, backups: backups) { [bluetooth, weak self] in
            bluetooth.link(to: device.id) { step in
                Task { @MainActor in self?.reached(step) }
            }
        }
    }

    private var rememberedID: UUID? {
        get { UserDefaults.standard.string(forKey: "lastPeak").flatMap(UUID.init(uuidString:)) }
        set { UserDefaults.standard.set(newValue?.uuidString, forKey: "lastPeak") }
    }

    /// Connects and keeps retrying after a drop. Must never start heating by itself.
    private func open(_ target: Target, reconnecting: Bool) {
        resetSession()
        recorder = SessionRecorder()
        stopReadingLog()
        lastSession = nil
        isDemo = target.device == nil
        current = target.device ?? SavedPeak(id: UUID(), name: "Demo Peak")
        history = isDemo ? HistoryStore(file: nil) : ownHistory
        library = isDemo ? ProfileLibrary(file: nil) : ownLibrary
        phase = reconnecting ? .reconnecting(wasHeating: false, bluetoothIsOff: false) : .connecting
        run { [self] in
            await closing?.value
            var retries = reconnecting
            while !Task.isCancelled {
                step = nil
                let peak = PeakPro(link: target.makeLink(), backups: target.backups)
                self.peak = peak
                do {
                    try await peak.connect()
                } catch {
                    guard self.peak === peak else { return }
                    guard retries, Reconnect.shouldRetry(after: error) else { throw error }
                    note("Trying again: \(error)")
                    if case .reconnecting(let wasHeating, _) = phase {
                        let isOff = error as? BluetoothError == .poweredOff
                        phase = .reconnecting(wasHeating: wasHeating, bluetoothIsOff: isOff)
                    }
                    try await Task.sleep(for: .seconds(2))
                    continue
                }
                guard self.peak === peak else { return await peak.disconnect() }
                snapshot = await peak.snapshot
                if let device = target.device { connected(to: device) }
                if isDemo, care === ownCare {
                    care = .demo(serial: snapshot.info.serialNumber, total: snapshot.info.totalDabs ?? 0)
                }
                phase = .connected
                note("Connected, firmware \(snapshot.info.firmwareBuild)")
                await peak.setInBackground(isInBackground)
                readLog(from: peak)

                guard let last = await follow(peak) else { return }
                note("Disconnected")
                let wasPoweredOff = isPoweringOff
                let wasHeating = isInSession || last.state.isHeating
                if isStopping || last.stopUnconfirmed { stopOwedSince = .now }
                self.peak = nil
                stopReadingLog()
                resetSession()
                guard !wasPoweredOff else { return cancel() }
                phase = .reconnecting(wasHeating: wasHeating, bluetoothIsOff: false)
                retries = true
                try await Task.sleep(for: .seconds(1))
                // Don't hold on to the device from the background without a session.
                while isInBackground, !wasHeating { try await Task.sleep(for: .seconds(1)) }
            }
        }
    }

    private func connected(to device: SavedPeak) {
        rememberedID = device.id
        var device = device
        if !snapshot.info.name.isEmpty { device.name = snapshot.info.name }
        current = device
        devices = [device] + devices.filter { $0.id != device.id }
        if care.notifies { Task { await care.askToNotify() } }
    }

    /// Returns the last snapshot once the link drops, or nil if the user left.
    private func follow(_ peak: PeakPro) async -> PeakSnapshot? {
        for await update in peak.updates {
            guard self.peak === peak else { return nil }
            guard update.connection != .disconnected else { return update }
            snapshot = update
            recordSample()
            if let record = recorder.follow(update) {
                history.add(record)
                readLog(from: peak)
                isCleaningDone = record.isCleaning && (record.seconds ?? 0) >= Limits.cleaningSeconds - 3
            }
            if !isInSession, let dabs = snapshot.info.totalDabs {
                care.update(device: snapshot.info.serialNumber, total: dabs)
            }
            sendOwedStop()
        }
        return nil
    }

    /// Resends a stop that was cut off by a drop, as long as it's still the same session.
    private func sendOwedStop() {
        guard let since = stopOwedSince, snapshot.state != .unknown else { return }
        stopOwedSince = nil
        if snapshot.state.isHeating, ContinuousClock.now - since < .seconds(180) {
            note("Sending the stop again")
            stop()
        }
    }

    func readLog(from peak: PeakPro) {
        guard logPeak !== peak else { return }
        stopReadingLog()
        logPeak = peak
        let store = history
        logWork = Task {
            var failures = 0
            while !Task.isCancelled, self.peak === peak, failures < 5 {
                if isInSession {
                    logSync = .waitingForSession
                    try? await Task.sleep(for: .seconds(1))
                    continue
                }
                logSync = .reading
                let device = snapshot.info.serialNumber
                do {
                    let part = try await peak.readLog(from: store.history.cursors[device])
                    guard !Task.isCancelled, self.peak === peak else { return }
                    guard let part else { break }
                    failures = 0
                    store.add(part, device: device, profiles: snapshot.profiles)
                    if part.isComplete { break }
                    #if DEBUG
                    let delay = UserDefaults.standard.double(forKey: "slowDemoLog")
                    if delay > 0 { try? await Task.sleep(for: .seconds(delay)) }
                    #endif
                } catch {
                    guard !Task.isCancelled else { return }
                    if error as? PeakError != .stillHeating {
                        note("Log not read: \(error)")
                        failures += 1
                    }
                    try? await Task.sleep(for: .seconds(2))
                }
            }
            if !Task.isCancelled { stopReadingLog() }
        }
    }

    private func stopReadingLog() {
        logWork?.cancel()
        logWork = nil
        logPeak = nil
        logSync = .none
    }

    private func recordSample() {
        guard snapshot.curve != nil, snapshot.state == .active,
              let elapsed = snapshot.elapsed, let celsius = snapshot.celsius else { return }
        let sample = CurveSample(
            seconds: Double(elapsed), fahrenheit: Double(Temperature.fahrenheit(celsius: celsius))
        )
        if let last = samples.last, sample.seconds < last.seconds + 0.25 { return }
        samples.append(sample)
    }

    private func resetSession() {
        snapshot = PeakSnapshot()
        isStarting = false
        isStopping = false
        isPoweringOff = false
        message = nil
    }

    private func run(_ body: @escaping @MainActor () async throws -> Void) {
        work?.cancel()
        work = Task {
            do {
                try await body()
            } catch {
                guard !Task.isCancelled else { return }
                note("Failed: \(error)")
                if case .reconnecting(wasHeating: true, _) = phase {
                    phase = .failed("\(explain(error)) \(Self.sessionWarning)")
                } else {
                    phase = .failed(explain(error))
                }
            }
        }
    }

    private func reached(_ step: BluetoothStep) {
        guard phase != .connected, self.step != step else { return }
        note("Step: \(step.rawValue)")
        self.step = step
    }

    private func note(_ text: String) {
        log.append("\(Date.now.formatted(date: .omitted, time: .standard))  \(text)")
        if log.count > 200 { log.removeFirst(log.count - 200) }
    }

    private func keepScreenOnDuringSession() {
        let isOn = snapshot.state.isHeating
        if UIApplication.shared.isIdleTimerDisabled != isOn {
            UIApplication.shared.isIdleTimerDisabled = isOn
        }
    }

    // MARK: Session

    func start() {
        guard let slot = snapshot.selectedSlot else { return }
        start(curve: nil) { try await $0.start(slot: slot) }
    }

    func start(_ curve: HeatCurve) {
        start(curve: curve) { try await $0.start(curve) }
    }

    func startCleaning(fahrenheit: Double) {
        sheet = nil
        start(.cleaning(fahrenheit: fahrenheit))
    }

    func start(curve: HeatCurve?, _ command: @escaping (PeakPro) async throws -> Void) {
        guard let peak, !isInSession else { return }
        isStarting = true
        startingCurve = curve
        if let curve {
            lastRun = curve
            samples = []
        }
        Task {
            do {
                try await command(peak)
                let deadline = ContinuousClock.now + .seconds(5)
                while isStarting, self.peak === peak, !snapshot.state.isHeating, ContinuousClock.now < deadline {
                    try await Task.sleep(for: .milliseconds(100))
                }
                if isStarting, self.peak === peak, !snapshot.state.isHeating {
                    message = "The Peak Pro didn't start heating."
                }
            } catch {
                report(error, from: peak)
            }
            if self.peak === peak { isStarting = false }
        }
    }

    func stop() {
        guard let peak, !isStopping else { return }
        isStopping = true
        isStarting = false
        Task {
            do {
                try await peak.stop()
            } catch {
                report(error, from: peak)
            }
            if self.peak === peak { isStopping = false }
        }
    }

    func addHeat() {
        let step: Float = usesCelsius ? 5 : 10 * 5 / 9
        perform { try await $0.addHeat(celsius: step) }
    }

    func addTime() { addTime(seconds: 10, isQuiet: false) }

    /// Runs in order, since each step builds on the one before.
    func addTime(seconds: Float, isQuiet: Bool) {
        guard let peak else { return }
        let previous = timeWork
        timeWork = Task {
            await previous?.value
            guard self.peak === peak, !isStopping else { return }
            do {
                try await peak.addTime(seconds: seconds)
            } catch {
                if isQuiet {
                    note("Time not added: \(error)")
                } else {
                    report(error, from: peak)
                }
            }
        }
    }

    // MARK: Profiles and settings

    func select(_ profile: HeatProfile) { perform { try await $0.select(slot: profile.slot) } }

    /// Returns an error message, or nil on success.
    func save(_ profile: HeatProfile) async -> String? {
        guard let peak else { return "The Peak Pro disconnected." }
        do {
            try await peak.save(profile)
            return nil
        } catch {
            return explain(error)
        }
    }

    /// Returns an error message, or nil on success.
    func save(_ edited: HeatProfile, to saved: SavedProfile) -> String? {
        do {
            var next = saved
            try next.apply(edited, layout: snapshot.info.lightLayout)
            try library.save(next)
            return nil
        } catch let error as PeakError {
            return explain(error)
        } catch {
            return Self.phoneProblem
        }
    }

    func delete(_ profile: SavedProfile) {
        do {
            try library.delete(profile)
        } catch {
            message = Self.phoneProblem
        }
    }

    func saveCopy(ofSlot slot: Int) {
        let library = library
        perform { [self] in
            let copy = try await $0.savedProfile(slot: slot)
            do {
                try library.save(copy)
            } catch {
                message = Self.phoneProblem
            }
        }
    }

    /// The slot's profile moves to the phone first, so a dropped connection can't lose it.
    func swap(_ saved: SavedProfile, withSlot slot: Int) {
        guard let peak, !isSwapping, !isInSession else { return }
        let chamber = snapshot.info.chamber
        if saved.vapor == .extreme, chamber == .classic || chamber == .threeD {
            message = "\(saved.title) uses Extreme vapor, which needs a 3DXL chamber."
            return
        }
        isSwapping = true
        Task {
            defer { isSwapping = false }
            let library = library
            do {
                try saved.check()
                let outgoing = try await peak.savedProfile(slot: slot)
                do {
                    try outgoing.check()
                } catch {
                    message = "\(outgoing.title) is outside Puffy's limits, so Puffy couldn't put it back later. \(explain(error))"
                    return
                }
                do {
                    try library.save(outgoing, before: saved)
                } catch {
                    message = Self.phoneProblem
                    return
                }
                do {
                    try await peak.replace(slot: slot, with: saved)
                } catch {
                    message = "The swap didn't finish. \(explain(error)) Both profiles are under Saved."
                    return
                }
                try? library.delete(saved)
            } catch {
                report(error, from: peak)
            }
        }
    }

    private static let phoneProblem = "That couldn't be saved on this iPhone."

    /// Returns an error message, or nil on success.
    func previewLight(_ light: ProfileLight) async -> String? {
        guard let peak else { return "The Peak Pro disconnected." }
        do {
            try await peak.preview(light)
            return nil
        } catch {
            return explain(error)
        }
    }

    /// Returns an error message, or nil on success.
    func previewTheme(_ theme: LightTheme) async -> String? {
        guard let peak else { return "The Peak Pro disconnected." }
        do {
            try await peak.preview(theme)
            return nil
        } catch {
            return explain(error)
        }
    }

    /// Nil when it failed.
    func lightReport() async -> String? {
        guard let peak else { return nil }
        do {
            return try await peak.lightReport()
        } catch {
            report(error, from: peak)
            return nil
        }
    }

    func endLightPreview() { perform { try await $0.endPreview() } }
    func setChargeLimit(_ percent: Int) { perform { try await $0.setChargeLimit(percent: Float(percent)) } }

    func setStealth(_ on: Bool) { perform { try await $0.setStealth(on) } }
    func setBrightness(_ level: Float) { perform { try await $0.setBrightness(level) } }
    func setReadyProfile(_ slot: Int?) { perform { try await $0.setReadyProfile(slot: slot) } }
    func lanternOn(_ color: LightColor?) { perform { try await $0.lanternOn(color) } }
    func lanternOff() { perform { try await $0.lanternOff() } }
    func rename(_ name: String) {
        perform { [self] in
            try await $0.rename(name)
            guard !isDemo, let index = devices.firstIndex(where: { $0.id == current?.id }) else { return }
            devices[index].name = name
            current?.name = name
        }
    }

    func sleep() { perform { try await $0.sleep() } }

    func powerOff() {
        guard let peak else { return }
        isPoweringOff = true
        Task {
            do {
                try await peak.powerOff()
                if self.peak === peak { cancel() }
            } catch {
                guard self.peak === peak else { return }
                isPoweringOff = false
                report(error, from: peak)
            }
        }
    }

    private func perform(_ action: @escaping @MainActor (PeakPro) async throws -> Void) {
        guard let peak else { return }
        Task {
            do {
                try await action(peak)
            } catch {
                report(error, from: peak)
            }
        }
    }

    private func report(_ error: Error, from peak: PeakPro) {
        guard self.peak === peak, phase == .connected else { return }
        switch error {
        // Expected when Stop interrupts something, or already on screen.
        case PeakError.stopped, PeakError.stopNotConfirmed, LoraxError.superseded, LoraxError.notConnected: return
        default:
            note("Failed: \(error)")
            message = explain(error)
        }
    }
}
