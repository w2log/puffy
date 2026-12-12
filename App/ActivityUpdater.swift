import ActivityKit
import Foundation

@MainActor
final class ActivityUpdater {
    typealias State = SessionAttributes.ContentState

    private var activity: Activity<SessionAttributes>?
    private(set) var shown: State?
    private var lastUpdate = Date.distantPast
    /// Chains updates so an older one can't land last.
    private var queue: Task<Void, Never>?

    func show(_ state: State, until: Date? = nil) {
        var state = state
        // Small timer corrections only make the countdown flicker.
        if let old = shown, let oldEnd = old.end, let end = state.end, abs(oldEnd.timeIntervalSince(end)) < 1.5 {
            state.start = old.start
            state.end = old.end
        }
        guard activity != nil else {
            guard ActivityAuthorizationInfo().areActivitiesEnabled else { return }
            // Fails in the background. The next update tries again.
            activity = try? Activity.request(
                attributes: SessionAttributes(), content: content(state, until: until), pushType: nil
            )
            guard activity != nil else { return }
            shown = state
            lastUpdate = .now
            return
        }
        // At most once a second, except when something visible changes.
        let age = Date.now.timeIntervalSince(lastUpdate)
        let isUrgent = state.phase != shown?.phase || state.canRestart != shown?.canRestart
            || state.didNotStart != shown?.didNotStart
        guard isUrgent || (state != shown && age >= 1) || age >= 10 else { return }
        shown = state
        lastUpdate = .now
        let content = content(state, until: until)
        send { await $0.update(content) }
    }

    /// Pass `isOver: false` if it may still be heating without a connection.
    func finish(isOver: Bool = true) {
        guard activity != nil, var state = shown else { return endAll() }
        if isOver { state.phase = .finished }
        state.canAddTime = false
        state.canRestart = false
        state.start = nil
        state.end = nil
        let content = ActivityContent(state: state, staleDate: nil)
        send { await $0.end(content, dismissalPolicy: .after(.now + 30)) }
        activity = nil
        shown = nil
    }

    /// Includes activities left over from an earlier launch.
    func endAll() {
        activity = nil
        shown = nil
        for activity in Activity<SessionAttributes>.activities
        where activity.activityState == .active || activity.activityState == .stale {
            Task { await activity.end(nil, dismissalPolicy: .immediate) }
        }
    }

    private func content(_ state: State, until: Date?) -> ActivityContent<State> {
        ActivityContent(state: state, staleDate: until ?? .now + 25)
    }

    private func send(_ work: @escaping @Sendable (Activity<SessionAttributes>) async -> Void) {
        guard let activity else { return }
        let previous = queue
        queue = Task {
            await previous?.value
            await work(activity)
        }
    }
}
