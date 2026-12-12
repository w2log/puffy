import Foundation

struct SavedPeak: Codable, Equatable, Identifiable {
    let id: UUID
    var name: String

    var title: String { name.isEmpty ? "Peak Pro" : name }

    private static let key = "devices"

    static func load() -> [SavedPeak] {
        #if DEBUG
        // `-savedDevices 2` adds fake devices for the simulator.
        let count = UserDefaults.standard.integer(forKey: "savedDevices")
        if count > 0 { return (1...count).map { SavedPeak(id: UUID(), name: $0 == 1 ? "Peak Pro" : "Peak Pro \($0)") } }
        #endif
        if let data = UserDefaults.standard.data(forKey: key),
           let devices = try? JSONDecoder().decode([SavedPeak].self, from: data) { return devices }
        // 0.5 only stored the last ID.
        let last = UserDefaults.standard.string(forKey: "lastPeak").flatMap(UUID.init(uuidString:))
        return last.map { [SavedPeak(id: $0, name: "Peak Pro")] } ?? []
    }

    static func save(_ devices: [SavedPeak]) {
        UserDefaults.standard.set(try? JSONEncoder().encode(devices), forKey: key)
    }
}
