import Foundation

extension PeakPro {
    /// Puffco's app uses list 0 as scratch, 1-4 for profiles and 5-6 for the lantern.
    private static let previewList: UInt8 = 7
    private static func profileList(_ slot: Int) -> UInt8 { UInt8(slot + 1) }

    /// The light is nil when zones can't represent it.
    func readLight(_ slot: Int) async throws -> (light: ProfileLight?, isEditable: Bool) {
        guard let stored = try await client.readAllIfAvailable(PeakFields.profileLight(slot)) else {
            return (nil, false)
        }
        switch LightFormat(stored) {
        case .lamp:
            return (ProfileLight(layout: lightLayout, lamp: stored), true)
        case .short:
            if let color = LightColor(wire: stored) { return (ProfileLight(layout: lightLayout, color: color), true) }
            guard let list = ProfileLight.list(inPointer: stored),
                  let colors = try await client.readAllIfAvailable(PeakFields.colorList(list)),
                  let offsets = try await client.readAllIfAvailable(PeakFields.offsetList(list))
            else { return (nil, true) }
            let light = ProfileLight(layout: lightLayout, pointer: stored, colorList: colors, offsetList: offsets)
            return (light, true)
        case nil:
            return (nil, false)
        }
    }

    func writeLight(_ light: ProfileLight, slot: Int) async throws {
        let path = PeakFields.profileLight(slot)
        guard let stored = try await client.readAllIfAvailable(path), let format = LightFormat(stored) else {
            throw PeakError.lightsNotSupported
        }
        let value = try await prepare(light, format: format, list: Self.profileList(slot))
        try await client.writeAll(path, value)
        guard format == .short else { return }
        // Some firmware has separate colors for preheat and session. 255 means unused.
        for path in PeakFields.profileStageLights(slot) {
            guard let stage = try await client.readAllIfAvailable(path), LightFormat(stage) == .short,
                  stage[stage.startIndex + 3] != 255 else { continue }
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

    // MARK: Preview

    /// Uses the lantern, for up to two minutes or until `endPreview`.
    public func preview(_ light: ProfileLight) async throws {
        try await inPreviewOrder { [self] in try await show(light) }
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

    private func show(_ light: ProfileLight) async throws {
        try await requireNotHeating()
        guard let stored = try await client.readAllIfAvailable(PeakFields.lanternLight),
              let format = LightFormat(stored) else { throw PeakError.lightsNotSupported }
        if lanternBeforePreview == nil {
            let isOn = try await client.readIfAvailable(PeakFields.lanternRemaining).map { $0 > 0 } ?? false
            lanternBeforePreview = (stored, isOn)
        }
        settingsChanges += 1
        let value = try await prepare(light, format: format, list: Self.previewList)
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
