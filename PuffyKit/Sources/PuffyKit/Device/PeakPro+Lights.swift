import Foundation

extension PeakPro {
    /// Puffco's app uses list 0 as scratch, 1-4 for profiles and 5-6 for the lantern.
    private static let previewList: UInt8 = 7
    private static func profileList(_ slot: Int) -> UInt8 { UInt8(slot + 1) }

    func readLight(_ slot: Int) async throws -> StoredLight? {
        // Themes may be longer than anything Puffy writes.
        guard let value = try await client.readAllIfAvailable(PeakFields.profileLight(slot), longest: 4096) else {
            return nil
        }
        guard LightFormat(value) == .short, let lists = LightPattern.lists(inPointer: value) else {
            return StoredLight(value: value)
        }
        return StoredLight(
            value: value,
            colors: try await client.readAllIfAvailable(PeakFields.colorList(lists.colors)),
            offsets: try await client.readAllIfAvailable(PeakFields.offsetList(lists.offsets))
        )
    }

    func writeLight(_ light: ProfileLight, slot: Int) async throws {
        guard let stored = try await client.readAllIfAvailable(PeakFields.profileLight(slot)),
              let format = LightFormat(stored) else { throw PeakError.lightsNotSupported }
        let value = try await prepare(light, format: format, list: Self.profileList(slot))
        try await writeLight(value: value, format: format, slot: slot)
    }

    /// Byte for byte, so themes keep working in another slot.
    func writeLight(_ light: StoredLight, slot: Int) async throws {
        guard let stored = try await client.readAllIfAvailable(PeakFields.profileLight(slot)),
              let format = LightFormat(stored) else { throw PeakError.lightsNotSupported }
        guard format == light.format else {
            // Saved from a device with the other format.
            if let pattern = light.pattern(layout: lightLayout) {
                return try await writeLight(pattern.stored(as: format), slot: slot)
            }
            guard let light = light.light(layout: lightLayout) else { throw PeakError.lightsNotSupported }
            return try await writeLight(light, slot: slot)
        }
        let value = try await prepare(light, list: Self.profileList(slot))
        try await writeLight(value: value, format: format, slot: slot)
    }

    /// Returns what was written, to compare with what the device kept.
    func writeLight(_ theme: LightTheme, slot: Int) async throws -> StoredLight {
        guard let stored = try await client.readAllIfAvailable(PeakFields.profileLight(slot)),
              let format = LightFormat(stored) else { throw PeakError.lightsNotSupported }
        let light = theme.pattern.stored(as: format)
        try await writeLight(light, slot: slot)
        return light
    }

    func hasLight(_ profile: HeatProfile, _ light: StoredLight) -> Bool {
        // It was converted, so the bytes differ.
        guard light.format == profile.storedLight?.format else { return true }
        // The device may leave old bytes after a shorter value.
        let expected = light.value(inList: Self.profileList(profile.slot))
        return profile.storedLight?.value.prefix(expected.count) == expected
            && profile.storedLight?.colors == light.colors && profile.storedLight?.offsets == light.offsets
    }

    private func writeLight(value: Data, format: LightFormat, slot: Int) async throws {
        try await client.writeAll(PeakFields.profileLight(slot), value)
        guard format == .short else { return }
        // Some firmware has separate colors for preheat and session. 255 or all zeros means unused.
        for path in PeakFields.profileStageLights(slot) {
            guard let stage = try await client.readAllIfAvailable(path), LightFormat(stage) == .short,
                  stage[stage.startIndex + 3] != 255, stage.contains(where: { $0 != 0 }) else { continue }
            try await client.writeAll(path, value)
        }
    }

    /// Writes the lists the light needs and returns the value that refers to them.
    private func prepare(_ light: ProfileLight, format: LightFormat, list: UInt8) async throws -> Data {
        switch format {
        case .lamp: return light.lamp
        case .short where light.isOneColor: return light.singleColor
        case .short:
            try await client.writeAll(PeakFields.colorList(list), light.colorList)
            try await client.writeAll(PeakFields.offsetList(list), light.offsetList)
            return light.pointer(list: list)
        }
    }

    private func prepare(_ light: StoredLight, list: UInt8) async throws -> Data {
        if let colors = light.colors, let offsets = light.offsets {
            try await client.writeAll(PeakFields.colorList(list), colors)
            try await client.writeAll(PeakFields.offsetList(list), offsets)
        }
        return light.value(inList: list)
    }

    // MARK: Report

    /// The stored lights as hex, to work out formats Puffy can't show yet. Only reads, and
    /// leaves out the serial number.
    public func lightReport() async throws -> String {
        try await requireNotHeating()
        let model = try await client.readIfAvailable(PeakFields.modelCode)
        var lines = [
            "Puffy light data",
            "firmware \(snapshot.info.firmwareLetters ?? "?") \(snapshot.info.firmwareBuild)",
            "model \(model.map { String($0) } ?? "?")",
        ]
        for slot in Limits.slots {
            let name = try await client.readIfAvailable(PeakFields.profileName(slot)) ?? ""
            lines += ["", "profile \(slot + 1) \(name)"]
            for field in [PeakFields.profileLight(slot)] + PeakFields.profileStageLights(slot) {
                lines.append(try await reportLine(field))
            }
            let numbers = [
                PeakFields.profileVapor(slot), PeakFields.profileBoostHeat(slot), PeakFields.profileBoostTime(slot),
            ]
            for field in numbers {
                let value = try await client.readIfAvailable(field)
                lines.append("\(field.path) \(value.map { String($0) } ?? "none")")
            }
        }
        lines += ["", "lists"]
        for index in UInt8(0)..<8 {
            lines.append(try await reportLine(PeakFields.colorList(index)))
            lines.append(try await reportLine(PeakFields.offsetList(index)))
        }
        return lines.joined(separator: "\n")
    }

    private func reportLine(_ field: Field<Data>) async throws -> String {
        // Themes may be longer than anything Puffy writes.
        let longest = 8192
        guard let value = try await client.readAllIfAvailable(field, longest: longest) else {
            return "\(field.path) none"
        }
        let size = value.count < longest ? "\(value.count)" : "\(value.count)+"
        return "\(field.path) \(size) \(value.map { String(format: "%02x", $0) }.joined())"
    }

    // MARK: Preview

    /// Uses the lantern, for up to two minutes or until `endPreview`.
    public func preview(_ light: ProfileLight) async throws {
        try await inPreviewOrder { [self] in try await show(.zones(light)) }
    }

    public func preview(_ theme: LightTheme) async throws {
        try await inPreviewOrder { [self] in try await show(.theme(theme)) }
    }

    private enum Preview: Sendable {
        case zones(ProfileLight)
        case theme(LightTheme)
    }

    public func endPreview() async throws {
        try await inPreviewOrder { [self] in try await restoreLantern() }
    }

    /// A preview takes several writes, so they have to run one after the other.
    private func inPreviewOrder(_ work: @escaping @Sendable () async throws -> Void) async throws {
        let previous = previewWork
        let task = Task {
            _ = await previous?.result
            try await work()
        }
        previewWork = task
        try await task.value
    }

    private func show(_ preview: Preview) async throws {
        try await requireNotHeating()
        guard let stored = try await client.readAllIfAvailable(PeakFields.lanternLight),
              let format = LightFormat(stored) else { throw PeakError.lightsNotSupported }
        if lanternBeforePreview == nil {
            let isOn = try await client.readIfAvailable(PeakFields.lanternRemaining).map { $0 > 0 } ?? false
            lanternBeforePreview = (stored, isOn)
        }
        settingsChanges += 1
        let value: Data
        switch preview {
        case .zones(let light):
            value = try await prepare(light, format: format, list: Self.previewList)
        case .theme(let theme):
            value = try await prepare(theme.pattern.stored(as: format), list: Self.previewList)
        }
        try await client.writeAll(PeakFields.lanternLight, value)
        try await client.write(PeakFields.lantern, 1)
        try await client.write(PeakFields.lanternTime, 120)
    }

    private func restoreLantern() async throws {
        guard let before = lanternBeforePreview else { return }
        settingsChanges += 1
        if before.isOn {
            try await client.write(PeakFields.lanternTime, 7200)
        } else {
            try await client.write(PeakFields.lantern, 0)
        }
        try await client.writeAll(PeakFields.lanternLight, before.light)
        lanternBeforePreview = nil
        update {
            $0.settings.lanternOn = before.isOn
            $0.settings.lanternColor = LightColor(wire: before.light)
        }
    }
}
