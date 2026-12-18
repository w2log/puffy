import ActivityKit
import AppIntents
import Foundation

struct SessionAttributes: ActivityAttributes {
    struct ContentState: Codable, Hashable {
        enum Phase: String, Codable { case starting, heating, active, finished, disconnected }

        var phase: Phase
        var name: String
        var temperature: String
        var target: String
        var start: Date?
        var end: Date?
        /// Red, green, blue from 0 to 1.
        var accent: [Double]
        var canAddTime = false
        var canRestart = false
        var didNotStart = false
    }
}

/// Live Activity intents run inside the app, which sets these closures at launch.
struct StopSessionIntent: LiveActivityIntent {
    static let title: LocalizedStringResource = "Stop session"
    static let isDiscoverable = false

    @MainActor static var stop: (() async -> Void)?

    func perform() async throws -> some IntentResult {
        await Self.stop?()
        return .result()
    }
}

struct AddTimeIntent: LiveActivityIntent {
    static let title: LocalizedStringResource = "Add 5 seconds"
    static let isDiscoverable = false

    @MainActor static var addTime: (() async -> Void)?

    func perform() async throws -> some IntentResult {
        await Self.addTime?()
        return .result()
    }
}

/// Starts the heater, so it requires an unlocked phone.
struct RestartSessionIntent: LiveActivityIntent {
    static let title: LocalizedStringResource = "Restart session"
    static let isDiscoverable = false
    static let authenticationPolicy = IntentAuthenticationPolicy.requiresAuthentication

    @MainActor static var restart: (() async -> Void)?

    func perform() async throws -> some IntentResult {
        await Self.restart?()
        return .result()
    }
}
