import Foundation

/// Newer Peak Pros use either format, so check the stored bytes.
enum LightFormat {
    /// 8 bytes: a color, or a reference to a color list and an offset list.
    case short
    /// CBOR with everything in it.
    case lamp

    init?(_ stored: Data) {
        let bytes = [UInt8](stored)
        if bytes.count == 8, [0, 1, 255].contains(bytes[3]) {
            self = .short
        } else if let first = bytes.first, (0xa0...0xbf).contains(first) || first == 0xf6 {
            self = .lamp
        } else {
            return nil
        }
    }
}

/// Both formats have 32 colors, plus an offset per LED in 4096ths of an entry.
/// Entries after the zones are black, for LEDs that stay off.
extension ProfileLight {
    private static let entries = 32
    private static let unit: UInt32 = 4096
    private static let unlit: UInt32 = 16 * unit
    /// What Puffco uses for lights that don't move.
    private static let speed: UInt8 = 64

    private var entryColors: [LightColor] {
        let colors = layout.zones.map { self[$0] }
        let black = LightColor(red: 0, green: 0, blue: 0)
        return colors + Array(repeating: black, count: Self.entries - colors.count)
    }

    var offsets: [UInt32] {
        var offsets = Array(repeating: Self.unlit, count: LightLayout.ledCount)
        for (index, zone) in layout.zones.enumerated() {
            for led in layout.leds(in: zone) { offsets[led] = UInt32(index) * Self.unit }
        }
        return offsets
    }

    private var tableAnimation: UInt8 { (animation == .unchanged ? .steady : animation).rawValue }

    private init?(
        layout: LightLayout, colors: [LightColor], offsets: [UInt32], animation: LightColor.Animation
    ) {
        guard offsets.count >= LightLayout.ledCount else { return nil }
        self.init(layout: layout, color: LightColor(red: 0, green: 0, blue: 0), animation: animation)
        for zone in layout.zones {
            let offset = offsets[layout.leds(in: zone)[0]]
            let entry = Int(offset / Self.unit)
            // In between two entries is a blend, which zones can't represent.
            guard offset % Self.unit == 0, entry < Self.entries else { return nil }
            if entry < colors.count { self[zone] = colors[entry] }
        }
    }

    // MARK: Short format

    /// Only valid when `isOneColor`.
    var singleColor: Data {
        var color = main
        color.animation = animation
        return color.wire
    }

    var colorList: Data { Data(entryColors.flatMap { [$0.red, $0.green, $0.blue, 0] }) }

    var offsetList: Data { offsets.reduce(into: Data()) { $0 += Data(littleEndian: $1) } }

    /// User lists 0-7 come after the firmware's own 8.
    func pointer(list: UInt8) -> Data {
        let index = 8 + list
        return Data([255, Self.speed, tableAnimation, 1, 0, 1, index << 4 | index, UInt8(Self.entries)])
    }

    /// Nil for anything that moves or uses a firmware list.
    static func list(inPointer stored: Data) -> UInt8? {
        let bytes = [UInt8](stored)
        guard bytes.count == 8, bytes[3] == 1, bytes[4] == 0, bytes[5] != 0 else { return nil }
        let index = bytes[6] & 0x0f
        return index >= 8 && bytes[6] >> 4 == index ? index - 8 : nil
    }

    init?(layout: LightLayout, pointer: Data, colorList: Data, offsetList: Data) {
        guard pointer.count == 8 else { return nil }
        self.init(
            layout: layout,
            colors: LightColor.list(colorList),
            offsets: LightPattern.offsets(offsetList),
            animation: LightColor.Animation(rawValue: [UInt8](pointer)[2]) ?? .unchanged
        )
    }

    // MARK: Lamp format

    var lamp: Data {
        let colors = Data(entryColors.flatMap { [$0.red, $0.green, $0.blue] })
        return CBOR.lamp(
            animation: tableAnimation, colors: colors, steps: 0, turns: 1, speed: Self.speed, offsets: offsets
        )
    }

    /// Nil for anything zones can't represent.
    init?(layout: LightLayout, lamp: Data) {
        guard let lamp = CBOR(lamp)?["lamp"], case .text(let name)? = lamp["name"], let param = lamp["param"],
              case .bytes(let bytes)? = param["color"], bytes.count >= 3
        else { return nil }
        let raw = [UInt8](bytes)
        let colors = stride(from: 0, to: raw.count - 2, by: 3).map {
            LightColor(red: raw[$0], green: raw[$0 + 1], blue: raw[$0 + 2])
        }
        let animation = param["anim"]?.integer.flatMap { UInt8(exactly: $0) }
            .flatMap(LightColor.Animation.init(rawValue:)) ?? .unchanged
        if name == "solid" {
            self.init(layout: layout, color: colors[0], animation: animation)
            return
        }
        guard name == "pikaled2", param["plNum"]?.integer == 0, let lock = param["plDenom"]?.integer, lock != 0,
              case .array(let offsets)? = param["offset"]
        else { return nil }
        self.init(
            layout: layout, colors: colors,
            offsets: offsets.compactMap { $0.integer.flatMap { UInt32(exactly: $0) } }, animation: animation
        )
    }
}

extension LightColor {
    static func list(_ stored: Data) -> [LightColor] {
        let bytes = [UInt8](stored)
        return stride(from: 0, to: bytes.count - 3, by: 4).map {
            LightColor(red: bytes[$0], green: bytes[$0 + 1], blue: bytes[$0 + 2])
        }
    }
}

extension LightPattern {
    static func offsets(_ stored: Data) -> [UInt32] {
        let bytes = [UInt8](stored)
        return stride(from: 0, to: bytes.count - 3, by: 4).map { start in
            (0..<4).reduce(0) { $0 | UInt32(bytes[start + $1]) << UInt32(8 * $1) }
        }
    }

    /// Nil for the firmware's own lists, which can't be read.
    static func lists(inPointer stored: Data) -> (colors: UInt8, offsets: UInt8)? {
        let bytes = [UInt8](stored)
        guard bytes.count == 8, bytes[3] == 1 else { return nil }
        let colors = bytes[6] & 0x0f
        let offsets = bytes[6] >> 4
        return colors >= 8 && offsets >= 8 ? (colors - 8, offsets - 8) : nil
    }

    init?(pointer: Data, colorList: Data, offsetList: Data) {
        let bytes = [UInt8](pointer)
        guard bytes.count == 8 else { return nil }
        let colors = LightColor.list(colorList)
        // Themes store 0 and use the whole list.
        let count = bytes[7] == 0 ? colors.count : Int(bytes[7])
        self.init(
            colors: Array(colors.prefix(count)), offsets: Self.offsets(offsetList),
            speed: bytes[1], animation: bytes[2], steps: bytes[4], turns: bytes[5]
        )
    }

    init?(lamp: Data) {
        guard let lamp = CBOR(lamp)?["lamp"], case .text("pikaled2")? = lamp["name"], let param = lamp["param"],
              case .bytes(let bytes)? = param["color"], case .array(let offsets)? = param["offset"]
        else { return nil }
        func byte(_ key: String) -> UInt8? { param[key]?.integer.flatMap { UInt8(exactly: $0) } }
        guard let speed = byte("speed"), let steps = byte("plNum"), let turns = byte("plDenom") else { return nil }
        let raw = [UInt8](bytes)
        let colors = stride(from: 0, to: raw.count - 2, by: 3).map {
            LightColor(red: raw[$0], green: raw[$0 + 1], blue: raw[$0 + 2])
        }
        self.init(
            colors: Array(colors.prefix(byte("colorLen").map(Int.init) ?? colors.count)),
            offsets: offsets.compactMap { $0.integer.flatMap { UInt32(exactly: $0) } },
            speed: speed, animation: byte("anim") ?? 1, steps: steps, turns: turns
        )
    }

    private init?(
        colors: [LightColor], offsets: [UInt32], speed: UInt8, animation: UInt8, steps: UInt8, turns: UInt8
    ) {
        let isStill = steps == 0 && turns != 0
        self.init(
            colors: colors, offsets: offsets.map { Double($0) / 4096 }, speed: isStill ? 0 : speed,
            effect: LightColor.Animation(rawValue: animation) ?? .unchanged,
            lock: Lock(steps: steps, turns: turns)
        )
    }

    /// In whichever format the profile already uses.
    func stored(as format: LightFormat) -> StoredLight {
        let count = 32
        let pattern = colors.count > count ? resampled(to: count) : self
        let colors = pattern.colors
        let black = LightColor(red: 0, green: 0, blue: 0)
        let padded = colors + Array(repeating: black, count: count - colors.count)
        let offsets = pattern.offsets.prefix(LightLayout.ledCount).map { UInt32(($0 * 4096).rounded()) }
        let animation = effect.rawValue
        // What Puffco uses for lights that don't move.
        let speed = pattern.speed == 0 ? 64 : pattern.speed
        let turns = pattern.speed == 0 && lock.steps == 0 ? max(1, lock.turns) : lock.turns
        switch format {
        case .short:
            return StoredLight(
                value: Data([255, speed, animation, 1, lock.steps, turns, 0x88, UInt8(colors.count)]),
                colors: Data(padded.flatMap { [$0.red, $0.green, $0.blue, 0] }),
                offsets: offsets.reduce(into: Data()) { $0 += Data(littleEndian: $1) }
            )
        case .lamp:
            return StoredLight(value: CBOR.lamp(
                animation: animation, colors: Data(padded.flatMap { [$0.red, $0.green, $0.blue] }),
                steps: lock.steps, turns: turns, speed: speed, offsets: offsets, length: colors.count
            ))
        }
    }
}

/// Just enough CBOR for lights.
indirect enum CBOR {
    case integer(UInt64)
    case bytes(Data)
    case text(String)
    case array([CBOR])
    case map([(String, CBOR)])
    /// Negative numbers, floats, booleans and null.
    case other

    var integer: UInt64? {
        if case .integer(let value) = self { return value }
        return nil
    }

    subscript(key: String) -> CBOR? {
        guard case .map(let entries) = self else { return nil }
        return entries.first { $0.0 == key }?.1
    }

    // MARK: Encoding

    /// Canonical key order, like Puffco's app.
    static func lamp(
        animation: UInt8, colors: Data, steps: UInt8, turns: UInt8, speed: UInt8, offsets: [UInt32],
        length: Int = 32
    ) -> Data {
        let param: [(String, CBOR)] = [
            ("anim", .integer(UInt64(animation))),
            ("color", .bytes(colors)),
            ("plNum", .integer(UInt64(steps))),
            ("speed", .integer(UInt64(speed))),
            ("bright", .integer(255)),
            ("offset", .array(offsets.map { .integer(UInt64($0)) })),
            ("plDenom", .integer(UInt64(turns))),
            ("colorLen", .integer(UInt64(length))),
        ]
        return CBOR.map([("lamp", .map([("name", .text("pikaled2")), ("param", .map(param))]))]).encoded
    }

    var encoded: Data {
        switch self {
        case .integer(let value): Self.head(0, value)
        case .bytes(let data): Self.head(2, UInt64(data.count)) + data
        case .text(let text): Self.head(3, UInt64(text.utf8.count)) + Data(text.utf8)
        case .array(let items): items.reduce(Self.head(4, UInt64(items.count))) { $0 + $1.encoded }
        case .map(let entries):
            entries.reduce(Self.head(5, UInt64(entries.count))) { $0 + CBOR.text($1.0).encoded + $1.1.encoded }
        case .other: Data([0xf6])
        }
    }

    private static func head(_ major: UInt8, _ value: UInt64) -> Data {
        let type = major << 5
        if value < 24 { return Data([type | UInt8(value)]) }
        if let value = UInt8(exactly: value) { return Data([type | 24, value]) }
        if let value = UInt16(exactly: value) { return Data([type | 25]) + bigEndian(value) }
        if let value = UInt32(exactly: value) { return Data([type | 26]) + bigEndian(value) }
        return Data([type | 27]) + bigEndian(value)
    }

    private static func bigEndian<T: FixedWidthInteger>(_ value: T) -> Data {
        Swift.withUnsafeBytes(of: value.bigEndian) { Data($0) }
    }

    // MARK: Decoding

    /// Only reads the first item, the device leaves old bytes after it.
    init?(_ data: Data) {
        var reader = Reader(bytes: [UInt8](data))
        guard let value = reader.item(depth: 0) else { return nil }
        self = value
    }

    private struct Reader {
        let bytes: [UInt8]
        var position = 0

        mutating func take(_ count: UInt64) -> [UInt8]? {
            guard count <= UInt64(bytes.count - position) else { return nil }
            defer { position += Int(count) }
            return Array(bytes[position..<position + Int(count)])
        }

        mutating func item(depth: Int) -> CBOR? {
            guard depth < 8, let first = take(1)?.first else { return nil }
            let info = first & 0x1f
            var value = UInt64(info)
            if info >= 24 {
                guard info <= 27, let extra = take(UInt64(1) << (info - 24)) else { return nil }
                value = extra.reduce(0) { $0 << 8 | UInt64($1) }
            }
            switch first >> 5 {
            case 0: return .integer(value)
            case 2: return take(value).map { .bytes(Data($0)) }
            case 3: return take(value).map { .text(String(decoding: $0, as: UTF8.self)) }
            case 4:
                var items: [CBOR] = []
                guard value <= UInt64(bytes.count) else { return nil }
                for _ in 0..<value {
                    guard let next = item(depth: depth + 1) else { return nil }
                    items.append(next)
                }
                return .array(items)
            case 5:
                var entries: [(String, CBOR)] = []
                guard value <= UInt64(bytes.count) else { return nil }
                for _ in 0..<value {
                    guard let key = item(depth: depth + 1), let next = item(depth: depth + 1) else { return nil }
                    if case .text(let name) = key { entries.append((name, next)) }
                }
                return .map(entries)
            case 6: return item(depth: depth + 1)
            default: return .other
            }
        }
    }
}
