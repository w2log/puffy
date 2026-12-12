import Foundation

/// Turns snapshots into one record per session. Handles sessions that end during a dropped link.
public struct SessionRecorder: Sendable {
    private struct Draft {
        var heatingSince: Date?
        var record: SessionRecord?
        var elapsed: Double = 0
        var total: Double = 0
        var lastUpdate: Date
    }

    private var draft: Draft?

    public init() {}

    /// Returns the record once the session is over.
    public mutating func follow(_ snapshot: PeakSnapshot, at now: Date = .now) -> SessionRecord? {
        guard snapshot.connection == .connected else { return nil }
        switch snapshot.state {
        case .preheating:
            // If one was already hot, it ended without us seeing it.
            let finished = draft?.record == nil ? nil : finish(at: now)
            if draft == nil { draft = Draft(heatingSince: now, lastUpdate: now) }
            draft?.lastUpdate = now
            return finished
        case .active:
            return followActive(snapshot, at: now)
        case .unknown:
            return nil
        default:
            return finish(at: now)
        }
    }

    private mutating func followActive(_ snapshot: PeakSnapshot, at now: Date) -> SessionRecord? {
        guard let elapsed = snapshot.elapsed.map(Double.init) else { return nil }
        var finished: SessionRecord?
        if let draft, draft.record != nil, elapsed < draft.elapsed - 5 { finished = finish(at: now) }
        if draft == nil { draft = Draft(lastUpdate: now) }
        if draft?.record == nil {
            let date = now.addingTimeInterval(-elapsed)
            let heatingSince = draft?.heatingSince
            draft?.record = Self.record(for: snapshot, date: date, heatingSince: heatingSince)
        }
        draft?.elapsed = elapsed
        if let total = snapshot.total { draft?.total = Double(total) }
        draft?.lastUpdate = now
        let lastSample = draft?.record?.samples.last?.seconds ?? -1
        if let celsius = snapshot.celsius, elapsed >= lastSample + 1 {
            draft?.record?.samples.append(.init(seconds: (elapsed * 10).rounded() / 10, celsius: celsius))
        }
        return finished
    }

    private static func record(for snapshot: PeakSnapshot, date: Date, heatingSince: Date?) -> SessionRecord {
        let profile = snapshot.profiles.first { $0.slot == snapshot.selectedSlot }
        var name = snapshot.curve?.name ?? profile?.name ?? ""
        if name.isEmpty { name = snapshot.curve != nil ? "Untitled" : "Profile \((profile?.slot ?? 0) + 1)" }
        return SessionRecord(
            date: date, name: name,
            celsius: snapshot.curve?.celsius(at: 0) ?? profile?.celsius ?? snapshot.targetCelsius,
            heatUpSeconds: heatingSince.map { max(0, date.timeIntervalSince($0)) },
            curve: snapshot.curve?.points
        )
    }

    private mutating func finish(at now: Date) -> SessionRecord? {
        defer { draft = nil }
        guard let draft, var record = draft.record else { return nil }
        // After a gap, assume it ran until its timer ended.
        let gap = now.timeIntervalSince(draft.lastUpdate)
        record.seconds = gap < 3 ? draft.elapsed : max(draft.elapsed, min(draft.total, draft.elapsed + gap))
        return record
    }
}
