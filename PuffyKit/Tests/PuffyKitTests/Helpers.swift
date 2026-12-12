import XCTest
@testable import PuffyKit

extension XCTestCase {
    func wait(
        _ what: String, for peak: PeakPro, file: StaticString = #filePath, line: UInt = #line,
        until done: (PeakSnapshot) -> Bool
    ) async throws {
        for _ in 0..<800 {
            if done(await peak.snapshot) { return }
            try await Task.sleep(for: .milliseconds(50))
        }
        XCTFail("timed out waiting until \(what)", file: file, line: line)
    }

    func assertThrows<T>(
        _ expected: PeakError, file: StaticString = #filePath, line: UInt = #line,
        _ work: () async throws -> T
    ) async {
        do {
            _ = try await work()
            XCTFail("expected \(expected)", file: file, line: line)
        } catch {
            XCTAssertEqual(error as? PeakError, expected, "got \(error)", file: file, line: line)
        }
    }

    /// The simulated device starts with 550°F for 30 s in slot 3, and slot 1 selected.
    func assertProfileRestored(
        _ device: SimulatedPeak, file: StaticString = #filePath, line: UInt = #line
    ) async {
        let celsius = await device.value(PeakFields.profileTemperature(3)) ?? 0
        let seconds = await device.value(PeakFields.profileTime(3))
        let selected = await device.value(PeakFields.selectedProfile)
        XCTAssertEqual(celsius, Temperature.celsius(fahrenheit: 550), accuracy: 0.01, file: file, line: line)
        XCTAssertEqual(seconds, 30, file: file, line: line)
        XCTAssertEqual(selected, 1, file: file, line: line)
    }
}
