import PuffyKit
import UIKit

// Live Activity and background time
extension PeakModel {
    func setInBackground(_ inBackground: Bool) {
        guard isInBackground != inBackground else { return }
        isInBackground = inBackground
        guard let peak, phase == .connected else { return }
        Task { await peak.setInBackground(inBackground) }
        if !inBackground { readLog(from: peak) }
    }

    func updateActivity() {
        switch phase {
        case .connected:
            if snapshot.state.isHeating {
                endRestartOffer()
                rememberSession()
                activity.show(activityState())
            } else if snapshot.state != .unknown {
                offerRestart()
            }
        case .reconnecting(wasHeating: true, _):
            endRestartOffer()
            guard var state = activity.shown else { return }
            state.phase = .disconnected
            state.canAddTime = false
            state.canRestart = false
            activity.show(state)
        case .failed:
            // It may still be heating, so don't claim it's done.
            endActivity(isOver: activity.shown?.phase != .disconnected)
        case .idle, .connecting, .reconnecting:
            endActivity()
        }
    }

    private func endActivity(isOver: Bool = true) {
        endRestartOffer()
        if activity.shown != nil {
            activity.finish(isOver: isOver)
        } else if !hasClearedOldActivities {
            activity.endAll()
        }
        hasClearedOldActivities = true
    }

    /// After a reconnect a curve looks like a plain profile, so keep the previous answer.
    private func rememberSession() {
        if let curve = currentCurve {
            lastSession = .curve(curve)
        } else if !snapshot.hasBorrowedProfile {
            lastSession = snapshot.selectedSlot.map { .profile(slot: $0) }
        }
    }

    /// Keeps the Live Activity around for two minutes with a Restart button.
    private func offerRestart() {
        guard restartOffer == nil else { return }
        guard activity.shown != nil, lastSession != nil, snapshot.fault == nil else { return endActivity() }
        restartFailed = false
        // iOS would otherwise suspend us right after Stop.
        backgroundTime = UIApplication.shared.beginBackgroundTask { [weak self] in
            MainActor.assumeIsolated { self?.endBackgroundTime() }
        }
        let began = Date.now
        let end = began.addingTimeInterval(120)
        restartOffer = Task {
            while !Task.isCancelled, Date.now < end || isStarting {
                var state = activity.shown ?? activityState()
                state.phase = isStarting ? .starting : .finished
                state.temperature = snapshot.celsius.map { temperature($0) } ?? "–"
                state.start = nil
                state.end = nil
                state.canAddTime = false
                // Delayed so a double tap on Stop can't hit Restart.
                state.canRestart = canRestart && Date.now.timeIntervalSince(began) >= 3
                state.didNotStart = restartFailed && !isStarting
                activity.show(state, until: end)
                try? await Task.sleep(for: .milliseconds(500))
            }
            guard !Task.isCancelled else { return }
            activity.endAll()
            endRestartOffer()
        }
    }

    func endRestartOffer() {
        restartOffer?.cancel()
        restartOffer = nil
        endBackgroundTime()
    }

    private func endBackgroundTime() {
        guard backgroundTime != .invalid else { return }
        UIApplication.shared.endBackgroundTask(backgroundTime)
        backgroundTime = .invalid
    }

    private var canRestart: Bool {
        phase == .connected && lastSession != nil && !isInSession && snapshot.state.canStartHeating
            && !snapshot.hasBorrowedProfile && snapshot.fault == nil
    }

    private func activityState() -> SessionAttributes.ContentState {
        let light = currentCurve == nil ? selectedProfile?.color?.readableOnBlack() : nil
        // The target is still 0 °C for a moment after the state changes.
        let target = snapshot.targetCelsius.flatMap { $0 > 100 ? $0 : nil }
            ?? (currentCurve == nil ? selectedProfile?.celsius : nil)
        var state = SessionAttributes.ContentState(
            phase: snapshot.state == .active ? .active : .heating,
            name: currentCurve?.title ?? selectedProfile?.title ?? "Session",
            temperature: snapshot.celsius.map { temperature($0) } ?? "–",
            target: target.map { temperature($0) } ?? "–",
            accent: light.map { [$0.red, $0.green, $0.blue].map { Double($0) / 255 } } ?? [1, 1, 1]
        )
        if snapshot.state == .active, let elapsed = snapshot.elapsed, let total = snapshot.total {
            state.start = .now.addingTimeInterval(-Double(elapsed))
            state.end = .now.addingTimeInterval(Double(total - elapsed))
            state.canAddTime = allowsMoreTime && total + Self.activityTimeStep <= Limits.seconds.upperBound
        }
        return state
    }

    /// iOS may have launched the app just for this, so reconnect first if needed.
    func stopFromActivity() async {
        if peak != nil, phase == .connected {
            stop()
        } else {
            stopOwedSince = .now
            resume()
        }
        for _ in 0..<100 {
            try? await Task.sleep(for: .milliseconds(250))
            if phase == .connected, stopOwedSince == nil, !isStopping, !snapshot.state.isHeating { return }
        }
    }

    private static let activityTimeStep: Float = 5

    /// Unlike Stop, this is dropped if it can't be sent right away.
    func addTimeFromActivity() async {
        guard phase == .connected, snapshot.state == .active, !isStopping, allowsMoreTime else { return }
        addTime(seconds: Self.activityTimeStep, isQuiet: true)
        await timeWork?.value
    }

    /// Starts right away or not at all. Nothing may heat up later on.
    func restartFromActivity() async {
        guard canRestart, let offer = restartOffer, !offer.isCancelled, let lastSession else { return }
        restartFailed = false
        message = nil
        switch lastSession {
        case .profile(let slot): start(curve: nil) { try await $0.start(slot: slot) }
        case .curve(let curve): start(curve)
        }
        while isStarting { try? await Task.sleep(for: .milliseconds(100)) }
        restartFailed = !snapshot.state.isHeating && message != nil
        // Leave time for the activity to update before iOS suspends us.
        try? await Task.sleep(for: .seconds(2))
    }
}
