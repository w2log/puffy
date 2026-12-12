import ActivityKit
import AppIntents
import SwiftUI
import WidgetKit

@main
struct PuffyWidgets: WidgetBundle {
    var body: some Widget { SessionActivityWidget() }
}

struct SessionActivityWidget: Widget {
    var body: some WidgetConfiguration {
        ActivityConfiguration(for: SessionAttributes.self) { context in
            LockScreenView(session: Session(context))
                .activityBackgroundTint(.black)
                .activitySystemActionForegroundColor(.white)
        } dynamicIsland: { context in
            let session = Session(context)
            return DynamicIsland {
                DynamicIslandExpandedRegion(.leading) {
                    Text(session.state.temperature)
                        .font(.system(size: 34, weight: .light))
                        .monospacedDigit()
                        .padding(.leading, 4)
                }
                DynamicIslandExpandedRegion(.trailing) {
                    MainAction(session: session)
                }
                DynamicIslandExpandedRegion(.bottom) {
                    VStack(spacing: 8) {
                        // Two buttons side by side would end up under the camera.
                        HStack(spacing: 12) {
                            StatusLine(session: session)
                            AddTimeButton(session: session)
                        }
                        TimeBar(session: session)
                    }
                    .padding(.horizontal, 4)
                }
            } compactLeading: {
                Text(session.state.temperature)
                    .monospacedDigit()
                    .foregroundStyle(session.accent)
            } compactTrailing: {
                if let range = session.timer {
                    Countdown(range: range).frame(maxWidth: 40)
                } else {
                    Image(systemName: session.symbol).foregroundStyle(.secondary)
                }
            } minimal: {
                Text(session.state.temperature)
                    .font(.caption2)
                    .monospacedDigit()
                    .minimumScaleFactor(0.7)
                    .foregroundStyle(session.accent)
            }
            .keylineTint(session.accent)
        }
    }
}

private struct Session {
    let state: SessionAttributes.ContentState
    let isStale: Bool

    init(_ context: ActivityViewContext<SessionAttributes>) {
        state = context.state
        isStale = context.isStale
    }

    var accent: Color {
        guard state.accent.count == 3 else { return .white }
        return Color(red: state.accent[0], green: state.accent[1], blue: state.accent[2])
    }

    var canStop: Bool { state.phase != .finished }

    var canAddTime: Bool { state.canAddTime && state.phase == .active && !isStale }
    var canRestart: Bool { state.canRestart && state.phase == .finished && !isStale }

    var timer: ClosedRange<Date>? {
        guard state.phase == .active || state.phase == .disconnected,
              let start = state.start, let end = state.end, start < end else { return nil }
        return start...end
    }

    var status: String {
        switch state.phase {
        case .starting: return "Starting \(state.name)"
        case .finished: return state.didNotStart ? "Didn't start. Open Puffy to see why." : "\(state.name), done"
        case .disconnected: return "Connection lost, may still be heating"
        case .heating: return isStale ? "Not up to date, may still be heating" : "Heating to \(state.target)"
        case .active: return isStale ? "Not up to date, may still be heating" : state.name
        }
    }

    var symbol: String {
        switch state.phase {
        case .finished: "checkmark"
        case .disconnected: "wifi.slash"
        case .starting, .heating, .active: "flame"
        }
    }
}

private struct LockScreenView: View {
    let session: Session

    var body: some View {
        VStack(spacing: 12) {
            HStack {
                Text(session.state.temperature)
                    .font(.system(size: 44, weight: .light))
                    .monospacedDigit()
                Spacer(minLength: 16)
                HStack(spacing: 8) {
                    AddTimeButton(session: session)
                    MainAction(session: session)
                }
            }
            StatusLine(session: session)
            TimeBar(session: session)
        }
        .padding(16)
        .foregroundStyle(.white)
    }
}

private struct StatusLine: View {
    let session: Session

    var body: some View {
        HStack(spacing: 16) {
            Text(session.status).foregroundStyle(.white.opacity(0.6))
            Spacer(minLength: 0)
            if let range = session.timer { Countdown(range: range).frame(maxWidth: 64) }
        }
        .font(.subheadline)
        .lineLimit(1)
    }
}

private struct TimeBar: View {
    let session: Session

    var body: some View {
        if let range = session.timer {
            ProgressView(timerInterval: range, countsDown: false) {
                EmptyView()
            } currentValueLabel: {
                EmptyView()
            }
            .tint(session.accent)
        }
    }
}

private struct Countdown: View {
    let range: ClosedRange<Date>

    var body: some View {
        Text(timerInterval: range, countsDown: true)
            .monospacedDigit()
            .multilineTextAlignment(.trailing)
    }
}

private struct AddTimeButton: View {
    let session: Session

    var body: some View {
        if session.canAddTime {
            Button(intent: AddTimeIntent()) {
                ActionLabel(text: "+5 s", background: Color(white: 0.16), foreground: .white)
            }
            .buttonStyle(.plain)
            .accessibilityLabel("Add 5 seconds")
        }
    }
}

private struct MainAction: View {
    let session: Session

    var body: some View {
        Group {
            if session.canStop {
                Button(intent: StopSessionIntent()) {
                    ActionLabel(text: "Stop", background: Color(red: 1, green: 0.27, blue: 0.23), foreground: .black)
                }
            } else if session.canRestart {
                Button(intent: RestartSessionIntent()) {
                    ActionLabel(text: "Restart", background: session.accent, foreground: .black)
                }
            }
        }
        .buttonStyle(.plain)
    }
}

private struct ActionLabel: View {
    let text: String
    let background: Color
    let foreground: Color

    var body: some View {
        Text(text)
            .font(.body.weight(.medium))
            .foregroundStyle(foreground)
            .lineLimit(1)
            .fixedSize()
            .padding(.horizontal, 16)
            .frame(minHeight: 44)
            .background(background, in: .capsule)
    }
}
