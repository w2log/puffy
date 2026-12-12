import CryptoKit
import Foundation

/// Framing for Lorax, the Peak Pro's request/reply protocol.
///
/// Request: sequence (u16 LE), opcode (u8), payload
/// Reply: sequence (u16 LE), status (u8, 0 = OK), data
enum Lorax {
    enum Opcode: UInt8 {
        case getAccessSeed = 0x00
        case unlockAccess = 0x01
        case getLimits = 0x02
        case readShort = 0x10
        case writeShort = 0x11
    }

    struct Reply: Equatable {
        var sequence: UInt16
        var status: UInt8
        var data: Data
    }

    /// Replace the whole value.
    static let truncate: UInt8 = 0x04

    private static let unlockKey = Data([
        0x64, 0xc6, 0x45, 0x62, 0x56, 0xf2, 0x6f, 0x5b,
        0x1c, 0xa1, 0x27, 0x37, 0xa5, 0xdd, 0x71, 0xfb,
    ])

    static func frame(sequence: UInt16, opcode: Opcode, payload: Data = Data()) -> Data {
        Data(littleEndian: sequence) + [opcode.rawValue] + payload
    }

    static func parseReply(_ bytes: Data) -> Reply? {
        let bytes = Data(bytes)
        guard bytes.count >= 3 else { return nil }
        return Reply(
            sequence: UInt16(bytes[0]) | UInt16(bytes[1]) << 8,
            status: bytes[2],
            data: Data(bytes.dropFirst(3))
        )
    }

    static func readPayload(path: String, offset: UInt16 = 0, maxLength: UInt16) -> Data {
        Data(littleEndian: offset) + Data(littleEndian: maxLength) + Data(path.utf8)
    }

    /// For long values, only the first part may replace what's there.
    static func writePayload(path: String, offset: UInt16 = 0, value: Data, replacing: Bool = true) -> Data {
        Data(littleEndian: offset) + [replacing ? truncate : 0] + Data(path.utf8) + [0] + value
    }

    /// Answers the device's 16-byte challenge.
    static func unlockToken(seed: Data) -> Data {
        Data(SHA256.hash(data: unlockKey + seed.prefix(16)).prefix(16))
    }
}

extension Data {
    init<T: FixedWidthInteger>(littleEndian value: T) {
        self = Swift.withUnsafeBytes(of: value.littleEndian) { Data($0) }
    }

    func littleEndian<T: FixedWidthInteger>(as type: T.Type = T.self) -> T? {
        let size = MemoryLayout<T>.size
        guard count >= size else { return nil }
        return prefix(size).reversed().reduce(T.zero) { $0 << 8 | T(truncatingIfNeeded: $1) }
    }
}
