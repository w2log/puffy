import CryptoKit
import Foundation

/// The profile values a curve overwrote, kept on disk so they survive a crash or lost link.
public struct CurveBackup: Codable, Equatable, Sendable {
    struct Value: Codable, Equatable, Sendable {
        var original: Data
        var written: Data
    }

    var slot: Int
    var temperature: Value
    var time: Value
    var selectedSlot: Int?
}

public protocol CurveBackupStore: Sendable {
    func load(for device: String) -> CurveBackup?
    func save(_ backup: CurveBackup, for device: String) throws
    func remove(for device: String)
}

public struct FileBackupStore: CurveBackupStore {
    private let directory: URL

    public init(directory: URL) { self.directory = directory }

    public func load(for device: String) -> CurveBackup? {
        guard let data = try? Data(contentsOf: file(for: device)) else { return nil }
        return try? JSONDecoder().decode(CurveBackup.self, from: data)
    }

    public func save(_ backup: CurveBackup, for device: String) throws {
        try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
        try JSONEncoder().encode(backup).write(to: file(for: device), options: .atomic)
    }

    public func remove(for device: String) {
        try? FileManager.default.removeItem(at: file(for: device))
    }

    /// Hashed to keep the serial number out of the file name.
    private func file(for device: String) -> URL {
        let hash = SHA256.hash(data: Data(device.utf8)).prefix(8).map { String(format: "%02x", $0) }.joined()
        return directory.appendingPathComponent("\(hash).json")
    }
}

public final class MemoryBackupStore: CurveBackupStore, @unchecked Sendable {
    struct Full: Error {}

    private let lock = NSLock()
    private var backups: [String: CurveBackup] = [:]
    private let refusesToSave: Bool

    public init() { refusesToSave = false }
    init(refusesToSave: Bool) { self.refusesToSave = refusesToSave }

    public func load(for device: String) -> CurveBackup? { lock.withLock { backups[device] } }

    public func save(_ backup: CurveBackup, for device: String) throws {
        if refusesToSave { throw Full() }
        lock.withLock { backups[device] = backup }
    }

    public func remove(for device: String) { lock.withLock { backups[device] = nil } }
}
