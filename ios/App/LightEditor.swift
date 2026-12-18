import PuffyKit
import SwiftUI

struct LightEditor: View {
    let model: PeakModel
    @Binding var light: ProfileLight?
    /// Used instead of `light` when set.
    @Binding var theme: LightTheme?
    let original: HeatProfile
    let background: Color

    @State private var isPreviewing = false
    @State private var problem: String?

    private struct Preview: Equatable {
        let light: ProfileLight?
        let theme: LightTheme?
        let isOn: Bool
    }

    var body: some View {
        Group {
            if let theme {
                ThemeEditor(
                    theme: Binding(get: { self.theme ?? theme }, set: { self.theme = $0 }),
                    layout: model.snapshot.info.lightLayout,
                    isPreviewing: $isPreviewing, problem: problem, discard: discardTheme
                )
            } else if let current = light {
                editor(current)
            } else if let pattern = original.pattern {
                themePreview(pattern)
            } else {
                movingPattern
            }
        }
        .background(background)
        .navigationTitle("Lights")
        .navigationBarTitleDisplayMode(.inline)
        .task(id: Preview(light: light, theme: theme, isOn: isPreviewing)) { await preview() }
        .onDisappear { model.endLightPreview() }
    }

    private func editor(_ current: ProfileLight) -> some View {
        FoldLayout(compactShare: 0.4) {
            PeakDrawing(light: current)
                .frame(maxWidth: 260, maxHeight: 300)
                .padding(24)
                .frame(maxWidth: .infinity, maxHeight: .infinity)
        } second: {
            ScrollView {
                VStack(spacing: 8) {
                    ColorPicker("All zones", selection: allZones(current), supportsOpacity: false)
                        .frame(minHeight: 44)
                    ForEach(current.layout.zonesByPart, id: \.self) { zone in
                        ColorPicker(zone.title, selection: color(of: zone), supportsOpacity: false)
                            .foregroundStyle(Color.secondaryText)
                            .frame(minHeight: 44)
                    }
                    HStack {
                        Text("Effect")
                        Spacer()
                        Picker("Effect", selection: animation) {
                            if original.light?.animation == .unchanged {
                                Text("Default").tag(LightColor.Animation.unchanged)
                            }
                            Text("Steady").tag(LightColor.Animation.steady)
                            Text("Breathing").tag(LightColor.Animation.breathing)
                            Text("Rising").tag(LightColor.Animation.rising)
                            Text("Circling").tag(LightColor.Animation.circling)
                            Text("Circling slowly").tag(LightColor.Animation.circlingSlowly)
                        }
                        .labelsHidden()
                    }
                    .frame(minHeight: 44)
                    Toggle("Show on Peak Pro", isOn: $isPreviewing)
                        .tint(Color(white: 0.5))
                        .frame(minHeight: 44)
                    if let problem {
                        Text(problem)
                            .foregroundStyle(Color.stop)
                            .frame(maxWidth: .infinity, alignment: .leading)
                    }
                    Button("Make it move") {
                        theme = LightTheme(current)
                        light = nil
                    }
                    .buttonStyle(WideButtonStyle())
                    .padding(.top, 16)
                }
                .padding(24)
            }
        }
    }

    private var movingPattern: some View {
        VStack(spacing: 24) {
            Text("This profile has a moving pattern, which Puffy can't edit.")
                .foregroundStyle(Color.secondaryText)
                .multilineTextAlignment(.center)
            replaceButton
        }
        .padding(24)
        .frame(maxWidth: 480, maxHeight: .infinity)
        .frame(maxWidth: .infinity)
    }

    private var replaceButton: some View {
        Button("Replace with colors") {
            light = ProfileLight(
                layout: model.snapshot.info.lightLayout,
                color: LightColor(red: 255, green: 255, blue: 255, animation: .steady)
            )
        }
        .buttonStyle(WideButtonStyle())
    }

    private func discardTheme() {
        theme = nil
        light = original.light
    }

    private func themePreview(_ pattern: LightPattern) -> some View {
        FoldLayout(compactShare: 0.5) {
            MovingPeakDrawing(pattern: pattern, layout: model.snapshot.info.lightLayout)
                .frame(maxWidth: 260, maxHeight: 300)
                .padding(24)
                .frame(maxWidth: .infinity, maxHeight: .infinity)
        } second: {
            VStack(spacing: 24) {
                ThemeStrip(pattern: pattern).frame(height: 20)
                Text("Saving changes replaces this theme. To keep it, save a copy under Profiles first.")
                    .foregroundStyle(Color.secondaryText)
                    .multilineTextAlignment(.center)
                Spacer(minLength: 0)
                Button("Edit theme") { theme = LightTheme(pattern) }
                    .buttonStyle(WideButtonStyle(background: .white, foreground: .black))
                replaceButton
            }
            .padding(24)
        }
    }

    private func allZones(_ current: ProfileLight) -> Binding<Color> {
        Binding(
            get: { Color(current.main) },
            set: { light?.setAll($0.light(animation: .unchanged)) }
        )
    }

    private func color(of zone: LightZone) -> Binding<Color> {
        Binding(
            get: { light.map { Color($0[zone]) } ?? .black },
            set: { light?[zone] = $0.light(animation: .unchanged) }
        )
    }

    private var animation: Binding<LightColor.Animation> {
        Binding(get: { light?.animation ?? .steady }, set: { light?.animation = $0 })
    }

    private func preview() async {
        guard isPreviewing, light != nil || theme != nil else {
            model.endLightPreview()
            return
        }
        // Debounced, dragging in the color picker would flood the link.
        do {
            try await Task.sleep(for: .milliseconds(400))
        } catch {
            return
        }
        let result: String?
        if let theme {
            result = await model.previewTheme(theme)
        } else if let light {
            result = await model.previewLight(light)
        } else {
            return
        }
        guard !Task.isCancelled else { return }
        problem = result
        if result != nil { isPreviewing = false }
    }
}

struct MovingPeakDrawing: View {
    let pattern: LightPattern
    let layout: LightLayout

    @Environment(\.accessibilityReduceMotion) private var reduceMotion

    var body: some View {
        TimelineView(.animation(minimumInterval: 1 / 30, paused: reduceMotion)) { context in
            let seconds = reduceMotion ? 0 : context.date.timeIntervalSinceReferenceDate
            PeakDrawing(light: pattern.light(layout: layout, seconds: seconds))
        }
    }
}

/// The theme's colors in order.
struct ThemeStrip: View {
    let pattern: LightPattern

    var body: some View {
        LinearGradient(colors: pattern.colors.map { Color($0) }, startPoint: .leading, endPoint: .trailing)
            .clipShape(.capsule)
            .accessibilityHidden(true)
    }
}

extension LightZone {
    var title: String {
        switch self {
        case .base: "Base"
        case .baseLeft: "Base left"
        case .baseRight: "Base right"
        case .glass: "Glass"
        case .glassLeft: "Glass left"
        case .glassRight: "Glass right"
        case .logoTop: "Logo top"
        case .logoBottom: "Logo bottom"
        case .back: "Back"
        case .sides: "Sides"
        }
    }
}

struct PeakDrawing: View {
    let light: ProfileLight

    var body: some View {
        Canvas { context, size in
            // The paths are drawn on a 200 x 240 grid.
            let scale = min(size.width / 200, size.height / 240)
            context.translateBy(x: (size.width - 200 * scale) / 2, y: (size.height - 240 * scale) / 2)
            context.scaleBy(x: scale, y: scale)
            for zone in light.layout.zones { draw(zone, in: context) }
        }
        .accessibilityHidden(true)
    }

    private func draw(_ zone: LightZone, in context: GraphicsContext) {
        var context = context
        let left = Path(CGRect(x: -10, y: -10, width: 108, height: 260))
        let right = Path(CGRect(x: 102, y: -10, width: 108, height: 260))
        switch zone {
        case .baseLeft, .glassLeft: context.clip(to: left)
        case .baseRight, .glassRight: context.clip(to: right)
        default: break
        }
        let style = StrokeStyle(lineWidth: 4, lineCap: .round, lineJoin: .round)
        context.stroke(Self.path(for: zone), with: .color(shade(zone)), style: style)
    }

    private func shade(_ zone: LightZone) -> Color {
        let color = light[zone]
        let isOff = color == LightColor(red: 0, green: 0, blue: 0)
        return isOff ? .white.opacity(0.18) : Color(color.readableOnBlack())
    }

    private static func path(for zone: LightZone) -> Path {
        Path { path in
            switch zone {
            case .glass, .glassLeft, .glassRight:
                path.move(to: CGPoint(x: 52, y: 126))
                path.addLine(to: CGPoint(x: 86, y: 8))
                path.addLine(to: CGPoint(x: 114, y: 8))
                path.addLine(to: CGPoint(x: 148, y: 126))
            case .base, .baseLeft, .baseRight:
                path.move(to: CGPoint(x: 100, y: 138))
                path.addLine(to: CGPoint(x: 152, y: 138))
                path.addLine(to: CGPoint(x: 172, y: 222))
                path.addQuadCurve(to: CGPoint(x: 160, y: 236), control: CGPoint(x: 174, y: 236))
                path.addLine(to: CGPoint(x: 40, y: 236))
                path.addQuadCurve(to: CGPoint(x: 28, y: 222), control: CGPoint(x: 26, y: 236))
                path.addLine(to: CGPoint(x: 48, y: 138))
                path.closeSubpath()
            case .logoTop:
                path.addArc(
                    center: CGPoint(x: 100, y: 184), radius: 14,
                    startAngle: .degrees(200), endAngle: .degrees(340), clockwise: false
                )
            case .logoBottom:
                path.addArc(
                    center: CGPoint(x: 100, y: 190), radius: 14,
                    startAngle: .degrees(20), endAngle: .degrees(160), clockwise: false
                )
            case .back:
                path.move(to: CGPoint(x: 72, y: 116))
                path.addLine(to: CGPoint(x: 128, y: 116))
            case .sides:
                path.move(to: CGPoint(x: 26, y: 160))
                path.addLine(to: CGPoint(x: 16, y: 204))
                path.move(to: CGPoint(x: 174, y: 160))
                path.addLine(to: CGPoint(x: 184, y: 204))
            }
        }
    }
}
