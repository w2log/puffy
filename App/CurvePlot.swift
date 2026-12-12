import PuffyKit
import SwiftUI

struct CurveSample: Equatable {
    var seconds: Double
    var fahrenheit: Double
}

/// The temperature range is fixed so curves can be compared at a glance.
struct PlotScale {
    /// Slightly wider than the limits so lines at the edge aren't clipped.
    private static let coldest = 390.0
    private static let hottest = 600.0

    let size: CGSize
    let seconds: Double

    func position(_ time: Double, _ fahrenheit: Double) -> CGPoint {
        CGPoint(
            x: time / max(1, seconds) * size.width,
            y: (Self.hottest - min(Self.hottest, max(Self.coldest, fahrenheit)))
                / (Self.hottest - Self.coldest) * size.height
        )
    }

    func point(at position: CGPoint) -> HeatCurve.Point {
        HeatCurve.Point(
            seconds: position.x / max(1, size.width) * seconds,
            fahrenheit: Self.hottest - position.y / max(1, size.height) * (Self.hottest - Self.coldest)
        )
    }
}

struct CurvePlot: View {
    let curve: HeatCurve
    var samples: [CurveSample] = []
    var shift: Double = 0
    var elapsed: Double?
    /// Length of the time axis, defaults to the curve's own.
    var seconds: Double?
    var lineWidth: CGFloat = 2

    var body: some View {
        Canvas { context, size in
            let scale = PlotScale(size: size, seconds: seconds ?? curve.seconds)
            var plan = Path()
            plan.addLines(curve.points.map { scale.position($0.seconds, $0.fahrenheit + shift) })
            let style = StrokeStyle(lineWidth: lineWidth, lineCap: .round, lineJoin: .round)
            let isPlanOnly = elapsed == nil && samples.isEmpty
            context.stroke(plan, with: .color(.white.opacity(isPlanOnly ? 1 : 0.38)), style: style)

            if samples.count > 1 {
                var actual = Path()
                actual.addLines(samples.map { scale.position($0.seconds, $0.fahrenheit) })
                context.stroke(actual, with: .color(.white), style: style)
            }
            if let elapsed {
                let time = min(elapsed, curve.seconds)
                let center = scale.position(time, curve.fahrenheit(at: time) + shift)
                let dot = CGRect(x: center.x - 4, y: center.y - 4, width: 8, height: 8)
                context.fill(Path(ellipseIn: dot), with: .color(.white))
            }
        }
        .accessibilityHidden(true)
    }
}
