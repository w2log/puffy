import PuffyKit
import SwiftUI

struct BatteryView: View {
    let snapshot: PeakSnapshot

    var body: some View {
        if let level = snapshot.battery {
            VStack(spacing: 8) {
                bar(level: Double(level) / 100)
                HStack(alignment: .firstTextBaseline) {
                    Text(levelText(level))
                    Spacer(minLength: 16)
                    if let sessionsLeft { Text(sessionsLeft).foregroundStyle(Color.secondaryText) }
                }
                .font(.subheadline)
                .monospacedDigit()
            }
            .accessibilityElement(children: .combine)
            .accessibilityLabel("Battery")
            .accessibilityValue([levelText(level), sessionsLeft].compactMap { $0 }.joined(separator: ", "))
        }
    }

    private var sessionsLeft: String? {
        snapshot.sessionsLeft.map { $0 == 1 ? "1 session left" : "\($0) sessions left" }
    }

    private func bar(level: Double) -> some View {
        Canvas { context, size in
            let track = CGRect(x: 0, y: (size.height - 4) / 2, width: size.width, height: 4)
            context.fill(Path(roundedRect: track, cornerRadius: 2), with: .color(.white.opacity(0.12)))
            var fill = track
            fill.size.width *= min(1, max(0, level))
            context.fill(Path(roundedRect: fill, cornerRadius: 2), with: .color(.white))
            if let limit = snapshot.chargeLimit {
                let x = size.width * CGFloat(limit) / 100
                let mark = CGRect(x: x - 1, y: 0, width: 2, height: size.height)
                // Black gap so the mark shows on the filled part.
                context.fill(Path(mark.insetBy(dx: -2, dy: 0)), with: .color(.black))
                context.fill(Path(mark), with: .color(.white))
            }
        }
        .frame(height: 12)
    }

    private func levelText(_ level: Float) -> String {
        var parts = ["\(Int(level.rounded()))%"]
        switch snapshot.charge {
        case .charging, .toppingUp:
            parts.append(snapshot.timeToFull.map { "full in \(duration($0))" } ?? "charging")
        case .full: parts.append("full")
        case .pausedForTemperature: parts.append("charging paused")
        case .notCharging, .unknown: break
        }
        if let limit = snapshot.chargeLimit { parts.append("limit \(Int(limit.rounded()))%") }
        return parts.joined(separator: ", ")
    }

    private func duration(_ seconds: Float) -> String {
        let minutes = max(1, Int((seconds / 60).rounded()))
        return minutes < 60 ? "\(minutes) min" : "\(minutes / 60) h \(minutes % 60) min"
    }
}
