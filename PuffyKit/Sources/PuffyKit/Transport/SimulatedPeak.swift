import Foundation

/// Speaks real Lorax frames, for the demo, the simulator and tests.
/// Time advances whenever it gets a request, so there's no timer.
public actor SimulatedPeak: Link {
    private static let denied: UInt8 = 1
    private static let notFound: UInt8 = 2
    private static let invalid: UInt8 = 22
    private static let roomCelsius: Float = 24
    private static let longestMessage = 128

    private let speed: Double
    private let latency: Duration
    private let clock = ContinuousClock()
    private var lastStep: ContinuousClock.Instant
    private var values: [String: Data] = [:]
    private var replies: AsyncStream<Data>.Continuation?
    private var seed = Data()
    private var isUnlocked = false
    private var state = PeakState.idle
    private var celsius = SimulatedPeak.roomCelsius
    /// Session target before added heat.
    private var base: Float = 0
    /// Like the real firmware, a single value with an upper limit.
    private var offset: Float = 0
    private static let maximumOffset: Float = 15 * 5 / 9
    private var target: Float { state.isHeating ? max(minimumTarget, base + offset) : base + offset }
    private var elapsed: Float = 0
    private var total: Float = 0

    // Faults for tests
    private var ignoresStop = false
    private var isSilent = false
    private var ignoresTarget = false
    private var ignoresOffset = false
    private var minimumTarget: Float = 0
    private var replacesAddedTime = false
    private var addedTime: Float = 0
    /// Indices start at 1.
    private var log: [Data] = SimulatedPeak.initialLog()
    private var logPosition: UInt32 = 0
    private(set) var modeLog: [UInt8] = []
    private(set) var requestCount = 0
    private(set) var writeCount = 0

    /// `speed` scales simulated time, `latency` delays each request.
    public init(speed: Double = 1, latency: Duration = .zero) {
        self.speed = speed
        self.latency = latency
        lastStep = ContinuousClock().now
        values = Self.initialValues()
    }

    private static func initialValues() -> [String: Data] {
        var values: [String: Data] = [:]
        func set<Value>(_ field: Field<Value>, _ value: Value) { values[field.path] = field.encode(value) }
        set(PeakFields.apiVersion, 46)
        set(PeakFields.firmware, 39)
        set(PeakFields.firmwareBuild, "simulated")
        set(PeakFields.serialNumber, "SIMULATED")
        set(PeakFields.name, "Demo Peak")
        set(PeakFields.activated, 1_700_000_000)
        set(PeakFields.chamber, Chamber.classic.rawValue)
        set(PeakFields.totalDabs, 128)
        set(PeakFields.battery, 82)
        set(PeakFields.chargeLimit, 90)
        set(PeakFields.sessionsLeft, 24)
        set(PeakFields.chargeState, ChargeState.charging.rawValue)
        set(PeakFields.timeToFull, 1500)
        set(PeakFields.modelCode, 0)
        set(PeakFields.selectedProfile, 1)
        set(PeakFields.readyProfile, -1)
        set(PeakFields.stealth, 0)
        set(PeakFields.brightness, Data(repeating: 191, count: 4))
        set(PeakFields.lanternRemaining, 0)
        set(PeakFields.lanternColor, LightColor(red: 255, green: 255, blue: 255, animation: .steady))
        let profiles: [(String, Float, Float, LightColor)] = [
            ("Low", 450, 45, LightColor(red: 61, green: 139, blue: 255)),
            ("Medium", 490, 45, LightColor(red: 47, green: 191, blue: 113)),
            ("High", 520, 40, LightColor(red: 255, green: 120, blue: 40)),
            ("Max", 550, 30, LightColor(red: 240, green: 240, blue: 240)),
        ]
        for (slot, profile) in profiles.enumerated() {
            set(PeakFields.profileName(slot), profile.0)
            set(PeakFields.profileTemperature(slot), Temperature.celsius(fahrenheit: profile.1))
            set(PeakFields.profileTime(slot), profile.2)
            set(PeakFields.profileLight(slot), profile.3.wire)
            set(PeakFields.profileVapor(slot), VaporLevel.smooth.rawValue)
            set(PeakFields.profileBoostHeat(slot), Boost.standard.fahrenheit)
            set(PeakFields.profileBoostTime(slot), Boost.standard.seconds)
        }
        // A theme that moves from orange over pink to blue and back.
        let theme = (0..<32).map { entry in
            let amount = Double(entry < 16 ? entry : 32 - entry) / 16
            return Data([UInt8(255 - 195 * amount), UInt8(120 - 40 * amount), UInt8(40 + 215 * amount), 0])
        }
        set(PeakFields.profileLight(3), Data([255, 20, 1, 1, 0, 0, 0xcc, 0]))
        set(PeakFields.colorList(4), theme.reduce(Data(), +))
        set(PeakFields.offsetList(4), (0..<20).reduce(Data()) { $0 + Data(littleEndian: UInt32($1 * 4096)) })
        return values
    }

    /// A boot entry, then up to three sessions a day.
    private static func initialLog() -> [Data] {
        var log = [logEntry(date: .now.addingTimeInterval(-120 * 86_400), code: 8)]
        let counts = [1, 2, 0, 1, 3, 2, 1, 0, 2]
        let slots = [1, 2, 1, 0, 1, 3, 2]
        let temperatures = [232, 254, 271, 288]
        for day in (1..<120).reversed() {
            for number in 0..<counts[day * 7 % 9] {
                let slot = slots[(day + number) % 7]
                log.append(logEntry(
                    date: .now.addingTimeInterval(Double(number * 5400 - day * 86_400)), code: 20,
                    slot: slot, celsius: temperatures[slot], heatUp: UInt16(1700 + day * 37 % 600)
                ))
            }
        }
        return log
    }

    static func logEntry(
        date: Date, code: UInt8, slot: Int = 0, celsius: Int = 0, heatUp: UInt16 = 0
    ) -> Data {
        var bytes = Data(littleEndian: UInt32(date.timeIntervalSince1970))
        bytes += Data([code, 0, UInt8(slot), UInt8(max(0, celsius - 150)), 0, 0])
        bytes += Data(littleEndian: UInt16(2000))
        bytes += Data(littleEndian: heatUp)
        bytes += Data([0, 0])
        return bytes
    }

    // MARK: Link

    public func open() -> AsyncStream<Data> {
        let (stream, continuation) = AsyncStream<Data>.makeStream()
        replies?.finish()
        replies = continuation
        isUnlocked = false
        return stream
    }

    public func close() {
        replies?.finish()
        replies = nil
    }

    public func send(_ frame: Data) async throws {
        if latency > .zero { try await Task.sleep(for: latency) }
        guard replies != nil else { throw LoraxError.notConnected }
        requestCount += 1
        advance()
        let frame = Data(frame)
        guard !isSilent, frame.count >= 3, let sequence = frame.littleEndian(as: UInt16.self) else { return }
        let (status, data) = answer(opcode: frame[2], payload: Data(frame.dropFirst(3)))
        replies?.yield(Data(littleEndian: sequence) + [status] + data)
    }

    // MARK: Test controls

    func set<Value>(_ field: Field<Value>, _ value: Value) { values[field.path] = field.encode(value) }
    func value<Value>(_ field: Field<Value>) -> Value? { values[field.path].flatMap(field.decode) }
    func setLog(_ entries: [Data]) { log = entries }
    func appendLog(_ entry: Data) { log.append(entry) }
    func setIgnoresStop(_ on: Bool) { ignoresStop = on }
    func setSilent(_ on: Bool) { isSilent = on }
    func setTarget(celsius: Float) { base = celsius }
    func setIgnoresTarget(_ on: Bool) { ignoresTarget = on }
    func setIgnoresOffset(_ on: Bool) { ignoresOffset = on }
    func setMinimumTarget(celsius: Float) { minimumTarget = celsius }
    func setReplacesAddedTime(_ on: Bool) { replacesAddedTime = on }
    func currentTarget() -> Float { target }
    func currentState() -> PeakState { state }
    func reset() { enter(.idle, for: 0) }

    // MARK: Requests

    private func answer(opcode: UInt8, payload: Data) -> (UInt8, Data) {
        switch Lorax.Opcode(rawValue: opcode) {
        case .getLimits:
            return (0, Data([0xf1, 0x00, 0x24, 0x00, 0x08, 0x00]))
        case .getAccessSeed:
            seed = Data((0..<16).map { _ in UInt8.random(in: 0...255) })
            return (0, seed)
        case .unlockAccess:
            isUnlocked = seed.count == 16 && payload == Lorax.unlockToken(seed: seed)
            return (isUnlocked ? 0 : Self.denied, Data())
        case .readShort:
            guard isUnlocked else { return (Self.denied, Data()) }
            let body = Data(payload)
            let offset = Int(body.littleEndian(as: UInt16.self) ?? 0)
            let size = Int(Data(body.dropFirst(2)).littleEndian(as: UInt16.self) ?? 0)
            let path = String(decoding: body.dropFirst(4), as: UTF8.self)
            return read(path).map { (0, Data($0.dropFirst(offset).prefix(size))) } ?? (Self.notFound, Data())
        case .writeShort:
            writeCount += 1
            guard isUnlocked else { return (Self.denied, Data()) }
            // A real link drops messages longer than one packet.
            guard payload.count + 3 <= Self.longestMessage else { return (Self.invalid, Data()) }
            let offset = Int(Data(payload).littleEndian(as: UInt16.self) ?? 0)
            let body = Data(payload.dropFirst(3))
            guard let end = body.firstIndex(of: 0) else { return (Self.invalid, Data()) }
            let path = String(decoding: body[..<end], as: UTF8.self)
            let data = Data(body[(end + 1)...])
            guard offset > 0 else {
                write(path, data)
                return (0, Data())
            }
            guard let start = values[path], start.count >= offset else { return (Self.invalid, Data()) }
            values[path] = Data(start.prefix(offset)) + data
            return (0, Data())
        case nil:
            return (Self.invalid, Data())
        }
    }

    private func read(_ path: String) -> Data? {
        switch path {
        case PeakFields.state.path: PeakFields.state.encode(state.rawValue)
        case PeakFields.temperature.path: PeakFields.temperature.encode(celsius)
        case PeakFields.target.path: PeakFields.target.encode(target)
        case PeakFields.sessionTarget.path: PeakFields.sessionTarget.encode(base)
        case PeakFields.temperatureBoost.path: PeakFields.temperatureBoost.encode(offset)
        case PeakFields.timeBoost.path: PeakFields.timeBoost.encode(addedTime)
        case PeakFields.elapsed.path: PeakFields.elapsed.encode(elapsed)
        case PeakFields.total.path: PeakFields.total.encode(total)
        case PeakFields.clock.path:
            values[path] ?? PeakFields.clock.encode(UInt32(Date.now.timeIntervalSince1970))
        case PeakFields.logBegin.path: PeakFields.logBegin.encode(0)
        case PeakFields.logEnd.path: PeakFields.logEnd.encode(UInt32(log.count + 1))
        case PeakFields.logPosition.path: PeakFields.logPosition.encode(logPosition)
        case PeakFields.logEntry.path:
            log.indices.contains(Int(logPosition) - 1) ? log[Int(logPosition) - 1] : Data(count: 16)
        default: values[path]
        }
    }

    private func write(_ path: String, _ data: Data) {
        switch path {
        case PeakFields.mode.path:
            guard let code = data.first else { return }
            modeLog.append(code)
            ModeCommand(rawValue: code).map(perform)
        case PeakFields.temperatureBoost.path:
            if state.isHeating, !ignoresOffset {
                offset = min(Self.maximumOffset, PeakFields.temperatureBoost.decode(data) ?? 0)
            }
        case PeakFields.sessionTarget.path:
            if state.isHeating, !ignoresTarget { base = PeakFields.sessionTarget.decode(data) ?? base }
        case PeakFields.timeBoost.path:
            guard state == .active, let seconds = PeakFields.timeBoost.decode(data) else { return }
            total += replacesAddedTime ? seconds - addedTime : seconds
            addedTime = seconds
        case PeakFields.logSelection.path:
            logPosition = data.littleEndian() ?? 0
        case PeakFields.lantern.path:
            if data.first == 0 { set(PeakFields.lanternRemaining, 0) }
        case PeakFields.lanternTime.path:
            values[PeakFields.lanternRemaining.path] = data
        default:
            values[path] = data
        }
    }

    private func perform(_ command: ModeCommand) {
        switch command {
        case .startHeating:
            guard !state.isHeating else { return }
            let slot = Int(value(PeakFields.selectedProfile) ?? 0)
            base = value(PeakFields.profileTemperature(slot)) ?? 0
            offset = 0
            enter(.preheating, for: 14)
        case .abortHeating:
            if state.isHeating, !ignoresStop { enter(.fading, for: 4) }
        case .idle:
            if !state.isHeating { enter(.idle, for: 0) }
        case .sleep:
            if !state.isHeating { enter(.sleep, for: 0) }
        case .off:
            enter(.off, for: 0)
            close()
        }
    }

    // MARK: Time

    private func enter(_ next: PeakState, for seconds: Float) {
        state = next
        elapsed = 0
        total = seconds
        addedTime = 0
        if !next.isHeating {
            base = 0
            offset = 0
        }
    }

    private func advance() {
        let now = clock.now
        let parts = (now - lastStep).components
        lastStep = now
        let seconds = (Double(parts.seconds) + Double(parts.attoseconds) / 1e18) * speed
        var remaining = Float(min(seconds, 600))
        while remaining > 0 {
            let step = min(remaining, 0.25)
            move(by: step)
            remaining -= step
        }
    }

    private func move(by seconds: Float) {
        let goal = state.isHeating ? target : Self.roomCelsius
        let rate: Float = state.isHeating ? 0.35 : 0.03
        celsius += (goal - celsius) * min(1, rate * seconds)
        guard total > 0 else { return }
        elapsed += seconds
        guard elapsed >= total else { return }
        switch state {
        case .preheating:
            let slot = Int(value(PeakFields.selectedProfile) ?? 0)
            log.append(Self.logEntry(
                date: .now, code: 20, slot: slot,
                celsius: Int((value(PeakFields.profileTemperature(slot)) ?? 0).rounded()),
                heatUp: UInt16(min(600, elapsed) * 100)
            ))
            set(PeakFields.totalDabs, (value(PeakFields.totalDabs) ?? 0) + 1)
            enter(.active, for: value(PeakFields.profileTime(slot)) ?? 30)
        case .active:
            enter(.fading, for: 4)
        default:
            enter(.idle, for: 0)
        }
    }
}
