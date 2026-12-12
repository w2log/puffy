import PuffyKit
import SwiftUI

struct TemperatureView: View {
    let model: PeakModel
    let accent: Color

    @ScaledMetric(relativeTo: .largeTitle) private var numberSize: CGFloat = 88
    @Environment(\.accessibilityReduceMotion) private var reduceMotion

    private static let coldest: Float = 20

    private var snapshot: PeakSnapshot { model.snapshot }

    var body: some View {
        ZStack {
            TemperatureArc(from: 0, to: 1, color: .white.opacity(0.12))
            if snapshot.celsius != nil {
                TemperatureArc(from: 0, to: fraction(snapshot.celsius), color: accent)
                    .animation(reduceMotion ? nil : .linear(duration: 0.4), value: snapshot.celsius)
            }
            if snapshot.state.isHeating, let target = snapshot.targetCelsius {
                let mark = fraction(target)
                TemperatureArc(from: max(0, mark - 0.004), to: min(1, mark + 0.004), color: .white)
            }
            VStack(spacing: 2) {
                Text(snapshot.celsius.map { model.temperature($0) } ?? "–")
                    .font(.system(size: numberSize, weight: .light))
                    .monospacedDigit()
                    .lineLimit(1)
                    .minimumScaleFactor(0.4)
                Text(status)
                    .foregroundStyle(Color.secondaryText)
                    .monospacedDigit()
                    .multilineTextAlignment(.center)
            }
            .padding(36)
        }
        .aspectRatio(1, contentMode: .fit)
        .frame(maxWidth: 320, maxHeight: 320)
        .padding(24)
        .accessibilityElement(children: .combine)
    }

    private func fraction(_ celsius: Float?) -> Double {
        guard let celsius else { return 0 }
        let range = Limits.cutoffCelsius - Self.coldest
        return Double(min(1, max(0, (celsius - Self.coldest) / range)))
    }

    private var status: String {
        if model.isStopping { return "Stopping" }
        switch snapshot.state {
        case .preheating:
            return snapshot.targetCelsius.map { "Heating to \(model.temperature($0))" } ?? "Heating"
        case .active: return remaining
        case .fading: return "Cooling down"
        case _ where model.isStarting: return "Starting"
        case .sleep: return "Asleep"
        case .off: return "Off"
        case .pairing: return "Pairing"
        case .startingMemory, .startingVersion, .startingBattery: return "Starting up"
        case .idle, .choosingTemperature, .showingBattery, .showingVersion: return "Idle"
        case .factoryTest, .unknown: return "Unknown state"
        }
    }

    private var remaining: String {
        guard let total = snapshot.total, let elapsed = snapshot.elapsed else { return "Ready" }
        return "\(Int(max(0, total - elapsed).rounded())) s left"
    }
}

/// A segment of the arc, from 0 to 1. The full arc has a 100° gap at the bottom.
struct TemperatureArc: View {
    let from: Double
    let to: Double
    let color: Color

    private static let sweep = 260.0 / 360

    var body: some View {
        Circle()
            .trim(from: from * Self.sweep, to: to * Self.sweep)
            .stroke(color, style: StrokeStyle(lineWidth: 6, lineCap: .round))
            .rotationEffect(.degrees(140))
            .padding(3)
    }
}
