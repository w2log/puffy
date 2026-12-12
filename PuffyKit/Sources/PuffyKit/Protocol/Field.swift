import Foundation

struct Field<Value: Sendable>: Sendable {
    let path: String
    let decode: @Sendable (Data) -> Value?
    let encode: @Sendable (Value) -> Data
}

extension Field where Value == Float {
    static func float(_ path: String) -> Self {
        Field(
            path: path,
            decode: { data in
                guard let bits = data.littleEndian(as: UInt32.self) else { return nil }
                let value = Float(bitPattern: bits)
                return value.isFinite ? value : nil
            },
            encode: { Data(littleEndian: $0.bitPattern) }
        )
    }
}

extension Field where Value: FixedWidthInteger {
    static func integer(_ path: String) -> Self {
        Field(path: path, decode: { $0.littleEndian() }, encode: { Data(littleEndian: $0) })
    }
}

extension Field where Value: RawRepresentable, Value.RawValue == UInt8 {
    static func code(_ path: String) -> Self {
        Field(
            path: path,
            decode: { $0.first.flatMap(Value.init(rawValue:)) },
            encode: { Data([$0.rawValue]) }
        )
    }
}

extension Field where Value == String {
    static func text(_ path: String) -> Self {
        Field(
            path: path,
            decode: { String(decoding: $0.prefix { $0 != 0 }, as: UTF8.self) },
            encode: { Data($0.utf8) }
        )
    }
}

extension Field where Value == Data {
    static func bytes(_ path: String) -> Self {
        Field(path: path, decode: { $0 }, encode: { $0 })
    }
}

extension Field where Value == LightColor {
    static func color(_ path: String) -> Self {
        Field(path: path, decode: { LightColor(wire: $0) }, encode: { $0.wire })
    }
}
