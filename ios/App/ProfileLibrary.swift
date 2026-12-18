import Foundation
import Observation
import PuffyKit

/// Heat profiles kept on the phone, to swap with the four on the device.
@MainActor @Observable
final class ProfileLibrary {
    private(set) var profiles: [SavedProfile] = []

    /// Nil for the demo.
    private let file: URL?

    static let standardFile = URL.applicationSupportDirectory.appending(path: "profiles.json")

    init(file: URL?) {
        self.file = file
        guard let file, let data = try? Data(contentsOf: file) else { return }
        do {
            profiles = try JSONDecoder().decode([SavedProfile].self, from: data)
        } catch {
            // Set an unreadable file aside instead of overwriting it.
            let copy = file.deletingLastPathComponent().appending(path: "profiles-unreadable.json")
            try? FileManager.default.removeItem(at: copy)
            try? FileManager.default.moveItem(at: file, to: copy)
        }
    }

    /// Replaces the one with the same ID, or goes in front of `next` or at the end.
    func save(_ profile: SavedProfile, before next: SavedProfile? = nil) throws {
        var changed = profiles
        if let index = changed.firstIndex(where: { $0.id == profile.id }) {
            changed[index] = profile
        } else {
            let index = next.flatMap { next in changed.firstIndex { $0.id == next.id } }
            changed.insert(profile, at: index ?? changed.endIndex)
        }
        try write(changed)
    }

    func delete(_ profile: SavedProfile) throws {
        try write(profiles.filter { $0.id != profile.id })
    }

    private func write(_ changed: [SavedProfile]) throws {
        if let file {
            try FileManager.default.createDirectory(
                at: file.deletingLastPathComponent(), withIntermediateDirectories: true
            )
            try JSONEncoder().encode(changed).write(to: file, options: .atomic)
        }
        profiles = changed
    }

    static func blank() -> SavedProfile {
        SavedProfile(
            name: "", celsius: Temperature.celsius(fahrenheit: 500), seconds: 45,
            light: StoredLight(color: LightColor(red: 255, green: 255, blue: 255, animation: .steady))
        )
    }
}
