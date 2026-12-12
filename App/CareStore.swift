import Observation
import PuffyKit
import SwiftUI
import UserNotifications

@MainActor @Observable
final class CareStore {
    private(set) var log = CareLog()
    var notifies = UserDefaults.standard.object(forKey: "careNotifications") as? Bool ?? true {
        didSet {
            UserDefaults.standard.set(notifies, forKey: "careNotifications")
            if notifies { Task { await askToNotify() } }
        }
    }
    private(set) var isBlocked = false

    /// Nil for the demo.
    private let file: URL?

    static let standardFile = URL.applicationSupportDirectory.appending(path: "care.json")

    init(file: URL?) {
        self.file = file
        guard let file, let data = try? Data(contentsOf: file),
              let saved = try? JSONDecoder().decode(CareLog.self, from: data) else { return }
        log = saved
    }

    /// One session away from the first reminder.
    static func demo(serial: String, total: Int) -> CareStore {
        let store = CareStore(file: nil)
        _ = store.log.update(device: serial, total: total - 19)
        return store
    }

    func update(device: String, total: Int) {
        var next = log
        let new = next.update(device: device, total: total)
        change(to: next)
        guard notifies, !new.isEmpty else { return }
        Task { for task in new { await notify(task) } }
    }

    func markDone(_ task: CareTask) {
        var next = log
        next.markDone(task)
        change(to: next)
        UNUserNotificationCenter.current().removeDeliveredNotifications(withIdentifiers: [task.notificationID])
    }

    func setInterval(_ sessions: Int, for task: CareTask) {
        var next = log
        next.setInterval(sessions, for: task)
        change(to: next)
    }

    private func change(to next: CareLog) {
        guard next != log else { return }
        log = next
        guard let file else { return }
        try? FileManager.default.createDirectory(
            at: file.deletingLastPathComponent(), withIntermediateDirectories: true
        )
        // Has to be writable while the phone is locked.
        try? JSONEncoder().encode(log).write(
            to: file, options: [.atomic, .completeFileProtectionUntilFirstUserAuthentication]
        )
    }

    // MARK: Notifications

    /// Only prompts the first time, after that it returns the current setting.
    @discardableResult
    func askToNotify() async -> Bool {
        let center = UNUserNotificationCenter.current()
        let isAllowed = (try? await center.requestAuthorization(options: [.alert, .sound])) ?? false
        isBlocked = !isAllowed
        return isAllowed
    }

    private func notify(_ task: CareTask) async {
        guard await askToNotify() else { return }
        let content = UNMutableNotificationContent()
        let count = log.sessionsSince(task)
        content.title = "\(count) sessions: \(task.title.lowercasedFirst)"
        content.body = task.instructions
        content.sound = .default
        try? await UNUserNotificationCenter.current().add(
            UNNotificationRequest(identifier: task.notificationID, content: content, trigger: nil)
        )
    }
}

final class NotificationDelegate: NSObject, UNUserNotificationCenterDelegate {
    @MainActor var openCare: () -> Void = {}

    func userNotificationCenter(
        _ center: UNUserNotificationCenter, willPresent notification: UNNotification
    ) async -> UNNotificationPresentationOptions { [.banner, .list, .sound] }

    func userNotificationCenter(_ center: UNUserNotificationCenter, didReceive response: UNNotificationResponse) async {
        await MainActor.run { openCare() }
    }
}

extension CareTask {
    var notificationID: String { "care.\(rawValue)" }

    var title: String {
        switch self {
        case .water: "Change the water"
        case .wipe: "Clean the chamber"
        case .deepClean: "Deep clean"
        case .inspect: "Check the parts"
        }
    }

    var instructions: String {
        switch self {
        case .water: "Empty the glass, rinse it and fill it with fresh water."
        case .wipe: "Run Cleaning, let the chamber cool until it's just warm, then wipe it out with a dry cotton swab."
        case .deepClean: "Clean the glass, the carb cap and the cooled chamber. Let everything dry completely before you heat it again."
        case .inspect: "Look for cracks, worn seals and residue that won't come off. Replace the chamber if it heats poorly."
        }
    }
}

private extension String {
    var lowercasedFirst: String { prefix(1).lowercased() + dropFirst() }
}
