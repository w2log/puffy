import Foundation
import Observation
import PuffyKit

@MainActor @Observable
final class HistoryStore {
    private(set) var history = SessionHistory()
    /// Nil for the demo.
    let file: URL?

    init(file: URL?) {
        self.file = file
        guard let file, let data = try? Data(contentsOf: file) else { return }
        let decoder = JSONDecoder()
        decoder.dateDecodingStrategy = .iso8601
        if let saved = try? decoder.decode(SessionHistory.self, from: data) {
            history = saved
        } else {
            // Set an unreadable file aside instead of overwriting it.
            let copy = file.deletingLastPathComponent().appending(path: "history-unreadable.json")
            try? FileManager.default.removeItem(at: copy)
            try? FileManager.default.moveItem(at: file, to: copy)
        }
    }

    static let standardFile = URL.applicationSupportDirectory.appending(path: "history.json")

    func add(_ record: SessionRecord) {
        history.add(record)
        save()
    }

    func add(_ part: LogPart, device: String, profiles: [HeatProfile]) {
        history.add(part.sessions, profiles: profiles)
        history.cursors[device] = part.cursor
        history.lastSync = .init(date: .now, progress: part.isComplete ? 1 : min(part.progress, 0.99))
        save()
    }

    func clear() {
        history.removeAll()
        save()
    }

    private func save() {
        guard let file else { return }
        let encoder = JSONEncoder()
        encoder.dateEncodingStrategy = .iso8601
        encoder.outputFormatting = .sortedKeys
        try? FileManager.default.createDirectory(
            at: file.deletingLastPathComponent(), withIntermediateDirectories: true
        )
        // Has to be writable while the phone is locked.
        try? encoder.encode(history).write(
            to: file, options: [.atomic, .completeFileProtectionUntilFirstUserAuthentication]
        )
    }
}
