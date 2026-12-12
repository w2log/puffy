import CoreBluetooth
import Foundation

public struct DiscoveredPeak: Identifiable, Equatable, Sendable {
    public let id: UUID
    public let name: String
}

public enum BluetoothStep: String, Sendable {
    case connecting, findingServices, pairing, subscribing
}

public enum BluetoothError: Error, Equatable {
    case poweredOff
    case notAllowed
    /// e.g. the iOS Simulator.
    case unsupported
    case deviceNotFound
    case timedOut(BluetoothStep)
    case pairingRefused
    /// The Peak Pro forgot this iPhone, but not the other way around.
    case pairingOutdated
    case firmwareTooOld
    case notAPeakPro
    case messageTooLong
    case disconnected(String)
}

public enum Reconnect {
    /// The errors listed here need the user to do something first.
    public static func shouldRetry(after error: Error) -> Bool {
        switch error {
        case BluetoothError.notAllowed, BluetoothError.unsupported, BluetoothError.deviceNotFound,
             BluetoothError.timedOut(.pairing), BluetoothError.pairingRefused, BluetoothError.pairingOutdated,
             BluetoothError.firmwareTooOld, BluetoothError.notAPeakPro, PeakError.notAPeakPro: false
        default: true
        }
    }
}

enum PeakUUID {
    static let lorax = CBUUID(string: "E276967F-EA8A-478A-A92E-D78F5DD15DD5")
    static let version = CBUUID(string: "05434BCA-CC7F-4EF6-BBB3-B1C520B9800C")
    static let command = CBUUID(string: "60133D5C-5727-4F2C-9697-D842C5292A3C")
    static let reply = CBUUID(string: "8DC5EC05-8F7D-45AD-99DB-3FBDE65DBD9C")
    static let event = CBUUID(string: "43312CD1-7D34-46CE-A7D3-0A98FD9B4CB8")
    /// Firmware older than "AB" has this instead of Lorax.
    static let legacy = CBUUID(string: "06CAF9C0-74D3-454F-9BE9-E30CD999C17A")
    static let update = CBUUID(string: "1D14D6EE-FD63-4FA1-BFA4-8F47B42119F0")
    /// Needs an encrypted link, so reading it triggers pairing.
    static let updateVersion = CBUUID(string: "0D77CC11-4AC1-49F2-BFA9-CD96AC7A92F8")
}

/// All mutable state stays on `queue`, hence the unchecked Sendable.
public final class Bluetooth: NSObject, @unchecked Sendable {
    private static let puffcoCompany = 3075

    fileprivate let queue = DispatchQueue(label: "puffy.bluetooth")
    fileprivate var central: CBCentralManager?
    private var waitingForPower: [CheckedContinuation<Void, Error>] = []
    private var scan: (id: Int, output: AsyncStream<DiscoveredPeak>.Continuation)?
    private var scanCount = 0
    private var links: [UUID: WeakLink] = [:]

    private struct WeakLink { weak var link: BluetoothLink? }

    /// The first call triggers the permission prompt.
    public func ready() async throws {
        try await withCheckedThrowingContinuation { (continuation: CheckedContinuation<Void, Error>) in
            queue.async { [self] in
                waitingForPower.append(continuation)
                if central == nil { central = CBCentralManager(delegate: self, queue: queue) }
                settlePower()
            }
        }
    }

    /// Call `ready()` first. Scans until the caller stops iterating.
    public func discover() -> AsyncStream<DiscoveredPeak> {
        AsyncStream { output in
            queue.async { [self] in
                scan?.output.finish()
                scanCount += 1
                let id = scanCount
                scan = (id, output)
                output.onTermination = { [weak self] _ in
                    self?.queue.async { self?.endScan(id) }
                }
                // Devices iOS is already connected to don't show up in a scan.
                for peripheral in central?.retrieveConnectedPeripherals(withServices: [PeakUUID.lorax]) ?? [] {
                    output.yield(DiscoveredPeak(id: peripheral.identifier, name: peripheral.name ?? "Peak Pro"))
                }
                central?.scanForPeripherals(withServices: nil)
            }
        }
    }

    public func link(
        to id: UUID, onStep: @escaping @Sendable (BluetoothStep) -> Void = { _ in }
    ) -> BluetoothLink {
        BluetoothLink(bluetooth: self, id: id, onStep: onStep)
    }

    fileprivate func register(_ link: BluetoothLink) { links[link.id] = WeakLink(link: link) }

    private func endScan(_ id: Int) {
        guard scan?.id == id else { return }
        scan = nil
        if central?.state == .poweredOn { central?.stopScan() }
    }

    private func settlePower() {
        let result: Result<Void, Error>
        switch central?.state {
        case .poweredOn: result = .success(())
        case .poweredOff: result = .failure(BluetoothError.poweredOff)
        case .unauthorized: result = .failure(BluetoothError.notAllowed)
        case .unsupported: result = .failure(BluetoothError.unsupported)
        default: return
        }
        let waiting = waitingForPower
        waitingForPower = []
        waiting.forEach { $0.resume(with: result) }
    }

    private static func isPeak(name: String?, advertisement: [String: Any]) -> Bool {
        let services = advertisement[CBAdvertisementDataServiceUUIDsKey] as? [CBUUID] ?? []
        if services.contains(PeakUUID.lorax) || services.contains(PeakUUID.legacy) { return true }
        if let data = advertisement[CBAdvertisementDataManufacturerDataKey] as? Data,
           let company = data.littleEndian(as: UInt16.self), Int(company) == puffcoCompany { return true }
        let name = name?.lowercased() ?? ""
        return name.hasPrefix("peak") || name.hasPrefix("puffco")
    }
}

extension Bluetooth: CBCentralManagerDelegate {
    public func centralManagerDidUpdateState(_ central: CBCentralManager) {
        settlePower()
        guard central.state != .poweredOn, central.state != .unknown else { return }
        // Turning Bluetooth off doesn't trigger disconnect callbacks.
        for entry in links.values { entry.link?.dropped(BluetoothError.poweredOff) }
    }

    public func centralManager(
        _ central: CBCentralManager, didDiscover peripheral: CBPeripheral,
        advertisementData: [String: Any], rssi: NSNumber
    ) {
        let name = advertisementData[CBAdvertisementDataLocalNameKey] as? String ?? peripheral.name
        guard Self.isPeak(name: name, advertisement: advertisementData) else { return }
        scan?.output.yield(DiscoveredPeak(id: peripheral.identifier, name: name ?? "Peak Pro"))
    }

    public func centralManager(_ central: CBCentralManager, didConnect peripheral: CBPeripheral) {
        links[peripheral.identifier]?.link?.completed("connect", error: nil)
    }

    public func centralManager(
        _ central: CBCentralManager, didFailToConnect peripheral: CBPeripheral, error: Error?
    ) {
        links[peripheral.identifier]?.link?.dropped(error)
    }

    public func centralManager(
        _ central: CBCentralManager, didDisconnectPeripheral peripheral: CBPeripheral, error: Error?
    ) {
        links[peripheral.identifier]?.link?.dropped(error)
    }
}

/// State is confined to the owning `Bluetooth` queue.
public final class BluetoothLink: NSObject, Link, @unchecked Sendable {
    fileprivate let id: UUID
    private let bluetooth: Bluetooth
    private let onStep: @Sendable (BluetoothStep) -> Void
    private var peripheral: CBPeripheral?
    private var output: AsyncStream<Data>.Continuation?
    private var waiting: (key: String, continuation: CheckedContinuation<Void, Error>)?
    private var waitCount = 0

    private var queue: DispatchQueue { bluetooth.queue }

    fileprivate init(bluetooth: Bluetooth, id: UUID, onStep: @escaping @Sendable (BluetoothStep) -> Void) {
        self.bluetooth = bluetooth
        self.id = id
        self.onStep = onStep
    }

    // MARK: Link

    public func open() async throws -> AsyncStream<Data> {
        try await bluetooth.ready()
        do {
            return try await connectAndPair()
        } catch {
            await close()
            throw error
        }
    }

    public func send(_ frame: Data) async throws {
        try await onQueue { [self] in
            guard output != nil, let peripheral, let command = characteristic(PeakUUID.command) else {
                throw LoraxError.notConnected
            }
            guard frame.count <= peripheral.maximumWriteValueLength(for: .withoutResponse) else {
                throw BluetoothError.messageTooLong
            }
            peripheral.writeValue(frame, for: command, type: .withoutResponse)
        }
    }

    public func close() async {
        try? await onQueue { [self] in
            if let peripheral, bluetooth.central?.state == .poweredOn {
                bluetooth.central?.cancelPeripheralConnection(peripheral)
            }
            dropped(nil)
        }
    }

    // MARK: Opening

    private func connectAndPair() async throws -> AsyncStream<Data> {
        try await onQueue { [self] in
            guard let found = bluetooth.central?.retrievePeripherals(withIdentifiers: [id]).first else {
                throw BluetoothError.deviceNotFound
            }
            peripheral = found
            found.delegate = self
            bluetooth.register(self)
        }

        onStep(.connecting)
        try await wait(for: "connect", during: .connecting, seconds: 20) { [bluetooth] in
            bluetooth.central?.connect($0)
        }

        onStep(.findingServices)
        let wanted = [PeakUUID.lorax, PeakUUID.legacy, PeakUUID.update]
        try await wait(for: "services", during: .findingServices, seconds: 10) { $0.discoverServices(wanted) }
        let services = try await onQueue { [self] in (peripheral?.services ?? []).map(\.uuid) }
        guard services.contains(PeakUUID.lorax) else {
            throw services.contains(PeakUUID.legacy) ? BluetoothError.firmwareTooOld : .notAPeakPro
        }
        for uuid in services {
            try await wait(for: "service \(uuid)", during: .findingServices, seconds: 10) { peripheral in
                guard let service = peripheral.services?.first(where: { $0.uuid == uuid }) else { return }
                peripheral.discoverCharacteristics(nil, for: service)
            }
        }

        onStep(.pairing)
        try await pair()

        onStep(.subscribing)
        // The official app reads the version before subscribing, so we do too.
        try await read(PeakUUID.version, during: .subscribing, seconds: 6)
        let (stream, continuation) = AsyncStream<Data>.makeStream()
        try await onQueue { [self] in output = continuation }
        try await subscribe(to: PeakUUID.reply)
        // Optional, not every firmware has events.
        try? await subscribe(to: PeakUUID.event)
        return stream
    }

    /// Reading a protected value makes iOS show the pairing prompt. Without pairing, the
    /// Peak Pro accepts commands but never replies.
    private func pair() async throws {
        guard try await onQueue({ [self] in characteristic(PeakUUID.updateVersion) != nil }) else { return }
        for attempt in 1...4 {
            do {
                return try await read(PeakUUID.updateVersion, during: .pairing, seconds: 40)
            } catch let error as CBATTError where Self.needsPairing(error) {
                if attempt == 4 { throw BluetoothError.pairingRefused }
                try await Task.sleep(for: .seconds(1))
            }
        }
    }

    private static func needsPairing(_ error: CBATTError) -> Bool {
        switch error.code {
        case .insufficientEncryption, .insufficientAuthentication, .insufficientAuthorization,
             .insufficientEncryptionKeySize: true
        default: false
        }
    }

    private func read(_ uuid: CBUUID, during step: BluetoothStep, seconds: Double) async throws {
        try await wait(for: "read \(uuid)", during: step, seconds: seconds) { [self] peripheral in
            guard let target = characteristic(uuid) else {
                return completed("read \(uuid)", error: BluetoothError.notAPeakPro)
            }
            peripheral.readValue(for: target)
        }
    }

    private func subscribe(to uuid: CBUUID) async throws {
        try await wait(for: "notify \(uuid)", during: .subscribing, seconds: 10) { [self] peripheral in
            guard let target = characteristic(uuid) else {
                return completed("notify \(uuid)", error: BluetoothError.notAPeakPro)
            }
            peripheral.setNotifyValue(true, for: target)
        }
    }

    // MARK: Waiting for callbacks

    private func wait(
        for key: String, during step: BluetoothStep, seconds: Double,
        action: @escaping @Sendable (CBPeripheral) -> Void
    ) async throws {
        try await withCheckedThrowingContinuation { (continuation: CheckedContinuation<Void, Error>) in
            queue.async { [self] in
                guard let peripheral, waiting == nil else {
                    continuation.resume(throwing: LoraxError.notConnected)
                    return
                }
                waitCount += 1
                let count = waitCount
                waiting = (key, continuation)
                action(peripheral)
                queue.asyncAfter(deadline: .now() + seconds) { [weak self] in
                    guard let self, waitCount == count else { return }
                    completed(key, error: BluetoothError.timedOut(step))
                }
            }
        }
    }

    fileprivate func completed(_ key: String, error: Error?) {
        guard let current = waiting, current.key == key else { return }
        waiting = nil
        if let error {
            current.continuation.resume(throwing: error)
        } else {
            current.continuation.resume()
        }
    }

    fileprivate func dropped(_ error: Error?) {
        output?.finish()
        output = nil
        peripheral?.delegate = nil
        peripheral = nil
        guard let current = waiting else { return }
        waiting = nil
        current.continuation.resume(throwing: Self.explain(error))
    }

    private static func explain(_ error: Error?) -> Error {
        switch error {
        case let error as BluetoothError: error
        case let error as CBError where error.code == .peerRemovedPairingInformation:
            BluetoothError.pairingOutdated
        default: BluetoothError.disconnected(error?.localizedDescription ?? "The connection closed.")
        }
    }

    private func characteristic(_ uuid: CBUUID) -> CBCharacteristic? {
        peripheral?.services?.lazy.compactMap { $0.characteristics?.first { $0.uuid == uuid } }.first
    }

    private func onQueue<T: Sendable>(_ work: @escaping @Sendable () throws -> T) async throws -> T {
        try await withCheckedThrowingContinuation { continuation in
            queue.async { continuation.resume(with: Result { try work() }) }
        }
    }
}

extension BluetoothLink: CBPeripheralDelegate {
    public func peripheral(_ peripheral: CBPeripheral, didDiscoverServices error: Error?) {
        completed("services", error: error)
    }

    public func peripheral(
        _ peripheral: CBPeripheral, didDiscoverCharacteristicsFor service: CBService, error: Error?
    ) {
        completed("service \(service.uuid)", error: error)
    }

    public func peripheral(
        _ peripheral: CBPeripheral, didUpdateValueFor characteristic: CBCharacteristic, error: Error?
    ) {
        if characteristic.uuid == PeakUUID.reply {
            if let value = characteristic.value, error == nil { output?.yield(value) }
        } else {
            completed("read \(characteristic.uuid)", error: error)
        }
    }

    public func peripheral(
        _ peripheral: CBPeripheral, didUpdateNotificationStateFor characteristic: CBCharacteristic, error: Error?
    ) {
        completed("notify \(characteristic.uuid)", error: error)
    }
}
