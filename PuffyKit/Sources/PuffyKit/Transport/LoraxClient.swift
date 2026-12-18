import Foundation

public enum LoraxError: Error, Equatable {
    case readOnly
    case notConnected
    case timedOut
    /// Error code from the device, e.g. for a path its firmware lacks.
    case status(UInt8)
    case unreadableValue(String)
    /// Dropped from the queue by an urgent command.
    case superseded
}

/// Sends one request at a time.
actor LoraxClient {
    private struct Pending {
        let sequence: UInt16
        let continuation: CheckedContinuation<Data, Error>
        let timeout: Task<Void, Never>
    }

    private let link: any Link
    private let timeout: Duration
    private let isReadOnly: Bool
    private var connection = 0
    private var isOpen = false
    private var sequence: UInt16 = 0
    private var pending: Pending?
    private var isBusy = false
    private var urgentQueue: [CheckedContinuation<Void, Error>] = []
    private var queue: [CheckedContinuation<Void, Error>] = []
    private var maxPayload: UInt16 = 128

    init(link: any Link, timeout: Duration = .seconds(2), isReadOnly: Bool = false) {
        self.link = link
        self.isReadOnly = isReadOnly
        self.timeout = timeout
    }

    // MARK: Connection

    func connect() async throws {
        await disconnect()
        let replies = try await link.open()
        connection += 1
        let current = connection
        isOpen = true
        Task { [weak self] in
            for await bytes in replies { await self?.receive(bytes) }
            await self?.linkDropped(current)
        }
        do {
            try await unlock()
        } catch {
            await disconnect()
            throw error
        }
    }

    func disconnect() async {
        linkDropped(connection)
        // Also while opening, so cancelling ends an attempt in progress.
        await link.close()
    }

    private func unlock() async throws {
        let limits = try await request(.getLimits)
        if let size = limits.littleEndian(as: UInt16.self), size > 0 { maxPayload = size }
        let seed = try await request(.getAccessSeed)
        guard seed.count >= 16 else { throw LoraxError.unreadableValue("access seed") }
        _ = try await request(.unlockAccess, payload: Lorax.unlockToken(seed: seed))
    }

    private func linkDropped(_ dropped: Int) {
        guard dropped == connection, isOpen else { return }
        isOpen = false
        finish(.failure(LoraxError.notConnected))
        let waiting = urgentQueue + queue
        urgentQueue = []
        queue = []
        waiting.forEach { $0.resume(throwing: LoraxError.notConnected) }
    }

    // MARK: Values

    func read<Value>(_ field: Field<Value>, urgent: Bool = false) async throws -> Value {
        let payload = Lorax.readPayload(path: field.path, maxLength: maxPayload)
        let data = try await request(.readShort, payload: payload, urgent: urgent)
        guard let value = field.decode(data) else { throw LoraxError.unreadableValue(field.path) }
        return value
    }

    /// Nil when the firmware doesn't have the value or stores it differently.
    func readIfAvailable<Value>(_ field: Field<Value>) async throws -> Value? {
        do {
            return try await read(field)
        } catch LoraxError.status, LoraxError.unreadableValue {
            return nil
        }
    }

    func write<Value>(_ field: Field<Value>, _ value: Value, urgent: Bool = false) async throws {
        guard !isReadOnly else { throw LoraxError.readOnly }
        let payload = Lorax.writePayload(path: field.path, value: field.encode(value))
        _ = try await request(.writeShort, payload: payload, urgent: urgent)
    }

    // MARK: Long values

    /// Has to fit into one Bluetooth packet. Longer messages get no reply.
    private static let readPart = 96
    private static let writePart = 80
    static let longest = 1024

    func readAllIfAvailable(_ field: Field<Data>, longest: Int = LoraxClient.longest) async throws -> Data? {
        var value = Data()
        while value.count < longest {
            let payload = Lorax.readPayload(
                path: field.path, offset: UInt16(value.count), maxLength: UInt16(Self.readPart)
            )
            do {
                let part = try await request(.readShort, payload: payload)
                value += part
                if part.count < Self.readPart { break }
            } catch LoraxError.status {
                // Some firmware returns an error at the end.
                if value.isEmpty { return nil }
                break
            }
        }
        return value.isEmpty ? nil : value
    }

    func writeAll(_ field: Field<Data>, _ value: Data) async throws {
        guard !isReadOnly else { throw LoraxError.readOnly }
        let value = Data(value)
        for start in stride(from: 0, to: value.count, by: Self.writePart) {
            let part = value[start..<min(start + Self.writePart, value.count)]
            func payload(replacing: Bool) -> Data {
                Lorax.writePayload(
                    path: field.path, offset: UInt16(start), value: Data(part), replacing: replacing
                )
            }
            do {
                _ = try await request(.writeShort, payload: payload(replacing: start == 0))
            } catch LoraxError.status where start == 0 {
                // Fixed-size values can't be replaced, only overwritten.
                _ = try await request(.writeShort, payload: payload(replacing: false))
            }
        }
    }

    // MARK: Requests

    /// Urgent requests go first and cancel everything else that's waiting, so a stop never
    /// queues behind other traffic and nothing runs after it.
    private func request(
        _ opcode: Lorax.Opcode, payload: Data = Data(), urgent: Bool = false
    ) async throws -> Data {
        try await takeTurn(urgent: urgent)
        defer { endTurn() }
        guard isOpen else { throw LoraxError.notConnected }

        sequence = sequence == .max ? 1 : sequence + 1
        let id = sequence
        let frame = Lorax.frame(sequence: id, opcode: opcode, payload: payload)
        let link = link
        let limit = timeout

        return try await withCheckedThrowingContinuation { continuation in
            let timer = Task { [weak self] in
                do {
                    try await Task.sleep(for: limit)
                } catch {
                    return
                }
                await self?.fail(id, with: LoraxError.timedOut)
            }
            pending = Pending(sequence: id, continuation: continuation, timeout: timer)
            Task { [weak self] in
                do {
                    try await link.send(frame)
                } catch {
                    await self?.fail(id, with: error)
                }
            }
        }
    }

    private func takeTurn(urgent: Bool) async throws {
        if urgent {
            let waiting = queue
            queue = []
            waiting.forEach { $0.resume(throwing: LoraxError.superseded) }
        }
        guard isBusy else {
            isBusy = true
            return
        }
        // The turn is handed over directly, so `isBusy` stays true.
        try await withCheckedThrowingContinuation { continuation in
            if urgent {
                urgentQueue.append(continuation)
            } else {
                queue.append(continuation)
            }
        }
    }

    private func endTurn() {
        if !urgentQueue.isEmpty {
            urgentQueue.removeFirst().resume()
        } else if !queue.isEmpty {
            queue.removeFirst().resume()
        } else {
            isBusy = false
        }
    }

    private func receive(_ bytes: Data) {
        guard let reply = Lorax.parseReply(bytes), reply.sequence == pending?.sequence else { return }
        finish(reply.status == 0 ? .success(reply.data) : .failure(LoraxError.status(reply.status)))
    }

    private func fail(_ id: UInt16, with error: Error) {
        guard pending?.sequence == id else { return }
        finish(.failure(error))
    }

    private func finish(_ result: Result<Data, Error>) {
        guard let done = pending else { return }
        pending = nil
        done.timeout.cancel()
        done.continuation.resume(with: result)
    }
}
