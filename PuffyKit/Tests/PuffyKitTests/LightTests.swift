import XCTest
@testable import PuffyKit

final class LightTests: XCTestCase {
    private let red = LightColor(red: 255, green: 0, blue: 0)
    private let blue = LightColor(red: 0, green: 0, blue: 255)

    private func connected(_ device: SimulatedPeak = SimulatedPeak()) async throws -> (PeakPro, SimulatedPeak) {
        let peak = PeakPro(link: device)
        try await peak.connect()
        return (peak, device)
    }

    private func twoColors(_ layout: LightLayout = .original) -> ProfileLight {
        var light = ProfileLight(layout: layout, color: red, animation: .breathing)
        light[layout.zones[1]] = blue
        return light
    }

    /// Offsets from Puffco's app for six regions.
    func testOffsetsMatchPuffco() {
        XCTAssertEqual(ProfileLight(layout: .original, color: red).offsets, [
            0, 0, 16384, 16384, 16384, 0, 65536, 8192, 12288, 65536,
            4096, 4096, 65536, 65536, 20480, 20480, 65536, 65536, 65536, 4096,
        ])
        XCTAssertEqual(ProfileLight(layout: .later, color: red).offsets, [
            0, 0, 0, 0, 0, 0, 20480, 8192, 12288, 20480,
            4096, 4096, 16384, 16384, 4096, 4096, 65536, 65536, 65536, 4096,
        ])
    }

    func testShortFormat() {
        let light = twoColors()
        XCTAssertEqual(light.pointer(list: 3), Data([255, 64, 5, 1, 0, 1, 0xbb, 32]))
        XCTAssertEqual(light.colorList.count, 128)
        XCTAssertEqual(light.offsetList.count, 80)
        XCTAssertEqual(ProfileLight.list(inPointer: light.pointer(list: 3)), 3)
        XCTAssertNil(ProfileLight.list(inPointer: Data([255, 64, 1, 1, 0, 0, 0xbb, 32])), "it moves")
        XCTAssertNil(ProfileLight.list(inPointer: Data([255, 64, 1, 1, 0, 1, 0x33, 32])), "a firmware list")
        let decoded = ProfileLight(
            layout: .original, pointer: light.pointer(list: 3),
            colorList: light.colorList, offsetList: light.offsetList
        )
        XCTAssertEqual(decoded, light)
    }

    func testLampFormat() {
        for layout in [LightLayout.original, .later] {
            let light = twoColors(layout)
            let lamp = light.lamp
            XCTAssertEqual(LightFormat(lamp), .lamp)
            XCTAssertEqual(ProfileLight(layout: layout, lamp: lamp + Data(repeating: 0, count: 40)), light)
            for length in 0..<lamp.count {
                XCTAssertNil(ProfileLight(layout: layout, lamp: lamp.prefix(length)), "cut off at \(length)")
            }
        }
    }

    func testSavingZonesInTheShortFormat() async throws {
        let (peak, device) = try await connected()
        var profile = await peak.snapshot.profiles[2]
        XCTAssertTrue(profile.canEditLight)
        XCTAssertEqual(profile.light?.isOneColor, true)
        profile.light = twoColors()
        try await peak.save(profile)
        let saved = await peak.snapshot.profiles[2]
        XCTAssertEqual(saved.light, twoColors())
        let stored = await device.value(PeakFields.profileLight(2))
        XCTAssertEqual(stored, twoColors().pointer(list: 3))
        let other = await peak.snapshot.profiles[1]
        let otherStored = await device.value(PeakFields.profileLight(1))
        XCTAssertEqual(otherStored, other.light?.singleColor, "the other profiles stay as they are")

        profile.light = ProfileLight(layout: .original, color: blue, animation: .steady)
        try await peak.save(profile)
        let single = await device.value(PeakFields.profileLight(2))
        XCTAssertEqual(single, Data([0, 0, 255, 0, 1, 0, 0, 0]))
    }

    func testSavingZonesInTheLampFormat() async throws {
        let device = SimulatedPeak()
        await device.set(PeakFields.modelCode, 13)
        let start = ProfileLight(layout: .later, color: red, animation: .steady)
        for slot in 0..<4 { await device.set(PeakFields.profileLight(slot), start.lamp) }
        let (peak, _) = try await connected(device)
        var profile = await peak.snapshot.profiles[0]
        XCTAssertEqual(profile.light, start)
        profile.light = twoColors(.later)
        try await peak.save(profile)
        let saved = await peak.snapshot.profiles[0]
        XCTAssertEqual(saved.light, twoColors(.later))
    }

    func testStageLightsFollowOnlyWhenUsed() async throws {
        let (peak, device) = try await connected()
        let fields = PeakFields.profileStageLights(0)
        let unused = Data([0, 0, 0, 255, 0, 0, 0, 0])
        await device.set(fields[0], red.wire)
        await device.set(fields[1], unused)
        var profile = await peak.snapshot.profiles[0]
        profile.light = twoColors()
        try await peak.save(profile)
        let preheat = await device.value(fields[0])
        let active = await device.value(fields[1])
        XCTAssertEqual(preheat, twoColors().pointer(list: 1))
        XCTAssertEqual(active, unused)
    }

    func testMovingPatternIsLeftAlone() async throws {
        let device = SimulatedPeak()
        let pattern = Data([255, 40, 1, 1, 0, 0, 0xaa, 15])
        await device.set(PeakFields.profileLight(1), pattern)
        let (peak, _) = try await connected(device)
        var profile = await peak.snapshot.profiles[1]
        XCTAssertNil(profile.light)
        XCTAssertTrue(profile.canEditLight)
        profile.seconds = 50
        try await peak.save(profile)
        let stored = await device.value(PeakFields.profileLight(1))
        XCTAssertEqual(stored, pattern)
    }

    func testThemeIsShownAndLeftAlone() async throws {
        let device = SimulatedPeak()
        // Pointer as stored for a downloaded theme on firmware AW.
        let pointer = Data([255, 14, 1, 1, 0, 0, 0x99, 0])
        let colors = (0..<32).map { $0 < 16 ? red : blue }
        await device.set(PeakFields.profileLight(0), pointer)
        await device.set(PeakFields.colorList(1), Data(colors.flatMap { [$0.red, $0.green, $0.blue, 0] }))
        await device.set(PeakFields.offsetList(1), (0..<20).reduce(Data()) { $0 + Data(littleEndian: UInt32($1 * 1024)) })
        let (peak, _) = try await connected(device)
        var profile = await peak.snapshot.profiles[0]
        XCTAssertNil(profile.light)
        XCTAssertEqual(profile.pattern?.colors, colors)
        XCTAssertEqual(profile.pattern?.offsets[5], 1.25)
        XCTAssertEqual(profile.pattern?.speed, 14)
        XCTAssertEqual(profile.color, red)
        profile.seconds = 50
        try await peak.save(profile)
        let stored = await device.value(PeakFields.profileLight(0))
        XCTAssertEqual(stored, pointer)
        let saved = await peak.snapshot.profiles[0]
        XCTAssertEqual(saved.pattern, profile.pattern)
    }

    func testThemeSurvivesASwap() async throws {
        let device = SimulatedPeak()
        let pointer = Data([255, 14, 1, 1, 0, 0, 0x99, 0])
        let colors = Data((0..<128).map { UInt8($0) })
        let offsets = (0..<20).reduce(Data()) { $0 + Data(littleEndian: UInt32($1 * 1024)) }
        await device.set(PeakFields.profileLight(0), pointer)
        await device.set(PeakFields.colorList(1), colors)
        await device.set(PeakFields.offsetList(1), offsets)
        let unset = Data(count: 8)
        await device.set(PeakFields.profileStageLights(0)[0], unset)
        let (peak, _) = try await connected(device)

        let theme = try await peak.savedProfile(slot: 0)
        let plain = try await peak.savedProfile(slot: 2)
        // The phone keeps it as JSON.
        let stored = try JSONDecoder().decode(SavedProfile.self, from: JSONEncoder().encode(theme))
        XCTAssertEqual(stored, theme)
        try await peak.replace(slot: 2, with: stored)
        try await peak.replace(slot: 0, with: plain)

        let moved = await device.value(PeakFields.profileLight(2))
        XCTAssertEqual(moved, Data([255, 14, 1, 1, 0, 0, 0xbb, 0]), "points at the new slot's lists")
        let movedColors = await device.value(PeakFields.colorList(3))
        let movedOffsets = await device.value(PeakFields.offsetList(3))
        XCTAssertEqual(movedColors, colors)
        XCTAssertEqual(movedOffsets, offsets)
        let stage = await device.value(PeakFields.profileStageLights(0)[0])
        XCTAssertEqual(stage, unset)
        let profiles = await peak.snapshot.profiles
        XCTAssertEqual(profiles[2].name, "Low")
        XCTAssertEqual(profiles[0].name, "High")
        XCTAssertNil(profiles[0].pattern)

        // And back again.
        try await peak.replace(slot: 0, with: theme)
        let back = await device.value(PeakFields.profileLight(0))
        XCTAssertEqual(back, pointer)
    }

    func testEditingASavedProfileKeepsItsTheme() throws {
        let light = StoredLight(
            value: Data([255, 14, 1, 1, 0, 0, 0x99, 0]), colors: Data(count: 128), offsets: Data(count: 80)
        )
        var saved = SavedProfile(name: "Theme", celsius: 260, seconds: 45, light: light)
        var edited = saved.profile(layout: .original)
        edited.name = "Renamed"
        try saved.apply(edited, layout: .original)
        XCTAssertEqual(saved.light, light)
        edited.light = twoColors()
        try saved.apply(edited, layout: .original)
        XCTAssertEqual(saved.light?.light(layout: .original), twoColors())
        edited.celsius = 400
        XCTAssertThrowsError(try saved.apply(edited, layout: .original))
        XCTAssertEqual(saved.celsius, 260)
    }

    func testPatternBlendsAndWraps() throws {
        let pattern = try XCTUnwrap(
            LightPattern(colors: [red, blue], offsets: Array(repeating: 0, count: 20), speed: 0)
        )
        XCTAssertEqual(pattern.color(at: 0.5), LightColor(red: 128, green: 0, blue: 128))
        XCTAssertEqual(pattern.color(at: 1.5), LightColor(red: 128, green: 0, blue: 128))
        XCTAssertEqual(pattern.color(at: 321), blue)
        XCTAssertNil(LightPattern(colors: [], offsets: Array(repeating: 0, count: 20), speed: 0))
    }

    func testThemeStylesMatchPuffco() {
        var theme = LightTheme(colors: [red, blue], style: .split, speed: 40)
        func stored() -> [UInt8] { [UInt8](theme.pattern.stored(as: .short).value) }
        // Puffco's table has 10 entries for two colors, Puffy's always has 32.
        XCTAssertEqual(theme.pattern.offsets[7], 25600.0 / 40960 * 32)
        XCTAssertEqual(theme.pattern.offsets[0], 0)
        XCTAssertEqual(stored(), [255, 40, 1, 1, 0, 0, 0x88, 32])
        theme.setStyle(.spin)
        XCTAssertEqual(stored(), [255, 40, 7, 1, 1, 2, 0x88, 32])
        XCTAssertEqual(Set(theme.pattern.offsets), [0])
        theme.setStyle(.fill)
        XCTAssertEqual(theme.pattern.offsets[0], 16)
        for style in LightTheme.Style.allCases {
            for count in 2...LightTheme.maximumStops {
                let colors = (0..<count).map { LightColor(red: UInt8($0 * 20), green: 0, blue: 0) }
                let pattern = LightTheme(colors: colors, style: style).pattern
                XCTAssertEqual(pattern.offsets.count, 20)
                XCTAssertTrue(pattern.offsets.allSatisfy { (0..<32).contains($0) }, "\(style) \(count)")
            }
        }
    }

    func testThemeTimeline() {
        var theme = LightTheme(colors: [red, blue])
        XCTAssertEqual(theme.stops.map(\.position), [0, 16])
        XCTAssertEqual(theme.colors[8], LightColor(red: 128, green: 0, blue: 128))
        XCTAssertEqual(theme.colors[24], LightColor(red: 128, green: 0, blue: 128), "it's a loop")
        theme.setHolds(true, at: 0)
        XCTAssertEqual(theme.colors[15], red)
        XCTAssertEqual(theme.colors[16], blue)
        XCTAssertEqual(theme.move(0, to: 40), 15, "stops can't pass each other")
        XCTAssertEqual(theme.move(1, to: -3), 16)
        XCTAssertEqual(theme.addStop(), 2, "the widest gap goes around the end")
        XCTAssertEqual(theme.stops.map(\.position), [15, 16, 31])
        while theme.addStop() != nil {}
        XCTAssertEqual(theme.stops.count, LightTheme.maximumStops)
        XCTAssertEqual(theme.stops.map(\.position), Array(Set(theme.stops.map(\.position))).sorted())
        while theme.stops.count > 1 { theme.removeStop(at: 0) }
        theme.removeStop(at: 0)
        XCTAssertEqual(theme.stops.count, 1)
        theme.setSpeed(255)
        XCTAssertEqual(theme.speed, 160)
    }

    func testExistingThemesBecomeStops() throws {
        let green = LightColor(red: 0, green: 255, blue: 0)
        let offsets = (0..<20).map { Double($0) / 2 }
        // Bands with hard edges.
        let bands = (0..<32).map { [red, green, blue, green][$0 / 8] }
        var theme = LightTheme(try XCTUnwrap(LightPattern(colors: bands, offsets: offsets, speed: 14)))
        XCTAssertEqual(theme.stops.map(\.position), [0, 8, 16, 24])
        XCTAssertTrue(theme.stops.allSatisfy(\.holds))
        XCTAssertEqual(theme.colors, bands)
        XCTAssertEqual(theme.pattern.offsets, offsets, "keeps its own movement")
        XCTAssertEqual(theme.pattern.speed, 14)
        theme.setStyle(.disco)
        XCTAssertNotEqual(theme.pattern.offsets, offsets)
        theme.setStyle(nil)
        XCTAssertEqual(theme.pattern.offsets, offsets)

        let made = LightTheme(colors: [red, green, blue])
        let again = LightTheme(made.pattern)
        XCTAssertTrue(zip(made.colors, again.colors).allSatisfy { $0.isClose(to: $1, 1) })
        XCTAssertLessThanOrEqual(again.stops.count, 4)

        // Every entry different.
        let busy = (0..<32).map { LightColor(red: UInt8($0 * 73 % 256), green: UInt8($0 * 151 % 256), blue: 0) }
        let simplified = LightTheme(try XCTUnwrap(LightPattern(colors: busy, offsets: offsets, speed: 1)))
        XCTAssertLessThanOrEqual(simplified.stops.count, LightTheme.maximumStops)
    }

    func testSavingATheme() async throws {
        let (peak, device) = try await connected()
        var profile = await peak.snapshot.profiles[2]
        let theme = LightTheme(colors: [red, blue], style: .spin, speed: 30)
        profile.light = nil
        profile.theme = theme
        try await peak.save(profile)
        let stored = await device.value(PeakFields.profileLight(2))
        XCTAssertEqual(stored, Data([255, 30, 7, 1, 1, 2, 0xbb, 32]))
        let saved = await peak.snapshot.profiles[2]
        XCTAssertNil(saved.theme)
        XCTAssertEqual(saved.pattern, theme.pattern)

        var kept = SavedProfile(name: "Kept", celsius: 260, seconds: 45, light: StoredLight(color: red))
        var edited = kept.profile(layout: .original)
        edited.light = nil
        edited.theme = theme
        try kept.apply(edited, layout: .original)
        XCTAssertEqual(kept.profile(layout: .original).pattern, theme.pattern)
    }

    func testSavingAThemeInTheLampFormat() async throws {
        let device = SimulatedPeak()
        let start = ProfileLight(layout: .original, color: red, animation: .steady)
        for slot in 0..<4 { await device.set(PeakFields.profileLight(slot), start.lamp) }
        let (peak, _) = try await connected(device)
        var profile = await peak.snapshot.profiles[0]
        let theme = LightTheme(colors: [red, blue], style: .disco, speed: 30)
        profile.light = nil
        profile.theme = theme
        try await peak.save(profile)
        let saved = await peak.snapshot.profiles[0]
        XCTAssertEqual(saved.pattern, theme.pattern)

        // One kept from a device with the other format.
        let short = SavedProfile(
            name: "Short", celsius: 260, seconds: 45, light: theme.pattern.stored(as: .short)
        )
        try await peak.replace(slot: 1, with: short)
        let converted = await peak.snapshot.profiles[1]
        XCTAssertEqual(converted.pattern, theme.pattern)
    }

    func testThemePreviewPutsTheLanternBack() async throws {
        let (peak, device) = try await connected()
        let before = await device.value(PeakFields.lanternLight)
        try await peak.preview(LightTheme(colors: [red, blue], speed: 30))
        let shown = await device.value(PeakFields.lanternLight)
        XCTAssertEqual(shown, Data([255, 30, 1, 1, 0, 0, 0xff, 32]))
        try await peak.endPreview()
        let after = await device.value(PeakFields.lanternLight)
        XCTAssertEqual(after, before)
    }

    func testUnknownFormatIsNotEditable() async throws {
        let device = SimulatedPeak()
        await device.set(PeakFields.profileLight(1), Data([1, 2, 3]))
        let (peak, _) = try await connected(device)
        let profile = await peak.snapshot.profiles[1]
        XCTAssertFalse(profile.canEditLight)
    }

    func testLightReportHasEveryByteAndWritesNothing() async throws {
        let (peak, device) = try await connected()
        let theme = Data((0..<1500).map { UInt8($0 % 251) })
        await device.set(PeakFields.profileLight(1), theme)
        let writes = await device.writeCount
        let report = try await peak.lightReport()
        let hex = theme.map { String(format: "%02x", $0) }.joined()
        XCTAssertTrue(report.contains("/u/app/hc/1/colr 1500 \(hex)\n"))
        XCTAssertTrue(report.contains("/u/app/led/ca/7 none"))
        XCTAssertFalse(report.contains("SIMULATED"), "no serial number")
        let writesLater = await device.writeCount
        XCTAssertEqual(writes, writesLater)
    }

    func testPreviewPutsTheLanternBack() async throws {
        let (peak, device) = try await connected()
        let before = await device.value(PeakFields.lanternLight)
        let profileBefore = await device.value(PeakFields.profileLight(0))
        try await peak.preview(twoColors())
        let shown = await device.value(PeakFields.lanternLight)
        XCTAssertEqual(shown, twoColors().pointer(list: 7))
        var remaining = await device.value(PeakFields.lanternRemaining)
        XCTAssertEqual(remaining, 120)
        try await peak.preview(ProfileLight(layout: .original, color: blue))
        try await peak.endPreview()
        let after = await device.value(PeakFields.lanternLight)
        remaining = await device.value(PeakFields.lanternRemaining)
        XCTAssertEqual(after, before)
        XCTAssertEqual(remaining, 0)
        let profileAfter = await device.value(PeakFields.profileLight(0))
        XCTAssertEqual(profileAfter, profileBefore)
        let writes = await device.writeCount
        try await peak.endPreview()
        let writesLater = await device.writeCount
        XCTAssertEqual(writes, writesLater, "nothing left to put back")
    }

    func testNoPreviewWhileHeating() async throws {
        let (peak, _) = try await connected()
        try await peak.start(slot: 0)
        await assertThrows(.stillHeating) { try await peak.preview(twoColors()) }
        try await peak.stop()
    }
}
