import Foundation

public enum CareTask: String, CaseIterable, Codable, Sendable, Identifiable {
    case water, wipe, deepClean, inspect

    public var id: String { rawValue }

    /// 0 means off.
    public var defaultInterval: Int {
        switch self {
        case .water: 0
        case .wipe: 20
        case .deepClean: 50
        case .inspect: 100
        }
    }
}

/// Uses the device's lifetime counter, so sessions without Puffy count too.
public struct CareLog: Codable, Equatable, Sendable {
    struct Device: Codable, Equatable, Sendable {
        var total: Int
        /// Lifetime counter when each task was last done.
        var doneAt: [String: Int] = [:]
        var announced: Set<String> = []
    }

    private var intervals: [String: Int] = [:]
    private var devices: [String: Device] = [:]
    /// Serial number of the last device seen.
    private var current: String?

    public init() {}

    /// Returns the tasks that just came due, each only once.
    public mutating func update(device serial: String, total: Int) -> [CareTask] {
        current = serial
        var device = devices[serial] ?? Device(total: total)
        for task in CareTask.allCases {
            // New devices start counting now. A counter that went backwards was reset.
            device.doneAt[task.rawValue] = min(device.doneAt[task.rawValue] ?? total, total)
        }
        device.total = total
        devices[serial] = device
        let new = CareTask.allCases.filter { isDue($0) && !device.announced.contains($0.rawValue) }
        let announced = Set(due.map(\.rawValue))
        devices[serial]?.announced = announced
        return new
    }

    public var hasDevice: Bool { current.flatMap { devices[$0] } != nil }

    /// 0 means off.
    public func interval(for task: CareTask) -> Int { intervals[task.rawValue] ?? task.defaultInterval }

    public mutating func setInterval(_ sessions: Int, for task: CareTask) {
        // Start counting now, otherwise it would be due right away.
        if interval(for: task) == 0 { restart(task) }
        intervals[task.rawValue] = max(0, sessions)
        if let current, !isDue(task) { devices[current]?.announced.remove(task.rawValue) }
    }

    public func sessionsSince(_ task: CareTask) -> Int {
        guard let device = current.flatMap({ devices[$0] }) else { return 0 }
        return device.total - (device.doneAt[task.rawValue] ?? device.total)
    }

    public func isDue(_ task: CareTask) -> Bool {
        let interval = interval(for: task)
        return interval > 0 && sessionsSince(task) >= interval
    }

    public var due: [CareTask] { CareTask.allCases.filter(isDue) }

    public mutating func markDone(_ task: CareTask) {
        restart(task)
        if task == .deepClean { restart(.wipe) }
    }

    private mutating func restart(_ task: CareTask) {
        guard let current, let total = devices[current]?.total else { return }
        devices[current]?.doneAt[task.rawValue] = total
        devices[current]?.announced.remove(task.rawValue)
    }
}
