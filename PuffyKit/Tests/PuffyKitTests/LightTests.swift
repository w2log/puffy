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

    func testUnknownFormatIsNotEditable() async throws {
        let device = SimulatedPeak()
        await device.set(PeakFields.profileLight(1), Data([1, 2, 3]))
        let (peak, _) = try await connected(device)
        let profile = await peak.snapshot.profiles[1]
        XCTAssertFalse(profile.canEditLight)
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
