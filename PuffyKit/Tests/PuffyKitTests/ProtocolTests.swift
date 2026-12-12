import XCTest
@testable import PuffyKit

/// Values marked "hardware" were recorded from a real Peak Pro by puffco-peak-control.
final class ProtocolTests: XCTestCase {
    func testWriteFrameLayout() {
        let payload = Lorax.writePayload(path: "/p/app/mc", value: Data([7]))
        let frame = Lorax.frame(sequence: 0x1234, opcode: .writeShort, payload: payload)
        XCTAssertEqual(frame, Data([0x34, 0x12, 0x11, 0, 0, 4]) + Data("/p/app/mc".utf8) + Data([0, 7]))
    }

    func testReadPayloadLayout() {
        XCTAssertEqual(
            Lorax.readPayload(path: "/p/bat/soc", maxLength: 241),
            Data([0, 0, 0xf1, 0]) + Data("/p/bat/soc".utf8)
        )
    }

    func testReplyParsing() {
        let reply = Lorax.parseReply(Data([5, 0, 2, 0xde, 0xad]))
        XCTAssertEqual(reply, Lorax.Reply(sequence: 5, status: 2, data: Data([0xde, 0xad])))
        XCTAssertNil(Lorax.parseReply(Data([5, 0])))
    }

    /// Expected value computed with Python's hashlib.
    func testUnlockToken() {
        let token = Lorax.unlockToken(seed: Data(0..<16))
        XCTAssertEqual(token.map { String(format: "%02x", $0) }.joined(), "cc4af4246a24eb8bb512bc7dc5157b9c")
    }

    func testHardwareTemperatures() throws {
        let bowl = try XCTUnwrap(PeakFields.temperature.decode(Data([0x93, 0x37, 0xd2, 0x41])))
        XCTAssertEqual(bowl, 26.3, accuracy: 0.05)
        let medium = try XCTUnwrap(PeakFields.profileTemperature(1).decode(Data([0x1d, 0xc7, 0x84, 0x43])))
        XCTAssertEqual(Temperature.fahrenheit(celsius: medium), 510, accuracy: 0.1)
    }

    func testHardwareColor() {
        let blue = Data([0, 0, 0xff, 0, 0, 0, 0, 0])
        XCTAssertEqual(LightColor(wire: blue), LightColor(red: 0, green: 0, blue: 255))
        XCTAssertEqual(LightColor(red: 0, green: 0, blue: 255).wire, blue)
        XCTAssertNil(LightColor(wire: Data([1, 2, 3, 1, 0, 0, 0, 0])), "an animation table isn't a plain color")
    }

    func testFirmwareLetters() {
        XCTAssertEqual(PeakInfo.letters(for: 39), "AW", "seen on a real Peak Pro")
        XCTAssertEqual(PeakInfo.letters(for: 1), "A")
        XCTAssertEqual(PeakInfo.letters(for: 21), "Z")
        XCTAssertEqual(PeakInfo.letters(for: 22), "AA")
        XCTAssertNil(PeakInfo.letters(for: 0))
    }

    func testReadableColors() {
        let blue = LightColor(red: 0, green: 0, blue: 255).readableOnBlack()
        XCTAssertGreaterThanOrEqual(blue.luminance, 0.2)
        XCTAssertEqual(blue.blue, 255)
        XCTAssertGreaterThan(blue.blue, blue.red, "it should still look blue")
        let green = LightColor(red: 47, green: 191, blue: 113)
        XCTAssertEqual(green.readableOnBlack(), green, "a readable color stays as it is")
        XCTAssertGreaterThanOrEqual(LightColor(red: 0, green: 0, blue: 0).readableOnBlack().luminance, 0.2)
    }

    func testBadValuesAreRejected() {
        XCTAssertNil(PeakFields.temperature.decode(Data([1, 2])))
        XCTAssertNil(PeakFields.temperature.decode(Data(littleEndian: Float.nan.bitPattern)))
    }

    func testSignedIntegers() {
        XCTAssertEqual(PeakFields.selectedProfile.encode(-1), Data([0xff]))
        XCTAssertEqual(PeakFields.selectedProfile.decode(Data([0xff])), -1)
    }
}
