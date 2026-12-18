import PuffyKit
import SwiftUI

/// Colors on a loop, and how they move over the LEDs.
struct ThemeEditor: View {
    @Binding var theme: LightTheme
    let layout: LightLayout
    @Binding var isPreviewing: Bool
    let problem: String?
    let discard: () -> Void

    @State private var selection = 0
    @State private var undoSteps: [LightTheme] = []
    @State private var lastChange: (kind: Change, date: Date)?
    @State private var isConfirmingDiscard = false

    private enum Change { case move, color, speed, other }

    private var selected: Int { min(selection, theme.stops.count - 1) }

    var body: some View {
        FoldLayout(compactShare: 0.36) {
            MovingPeakDrawing(pattern: theme.pattern, layout: layout)
                .frame(maxWidth: 240, maxHeight: 280)
                .padding(16)
                .frame(maxWidth: .infinity, maxHeight: .infinity)
        } second: {
            ScrollView {
                VStack(alignment: .leading, spacing: 8) {
                    ColorTimeline(theme: theme, selection: selected) { selection = $0 } move: { index, position in
                        change(.move) { $0.move(index, to: position) }
                    } ended: {
                        lastChange = nil
                    }
                    stopButtons
                    stopSettings
                    movement.padding(.top, 16)
                    Toggle("Show on Peak Pro", isOn: $isPreviewing)
                        .tint(Color(white: 0.5))
                        .frame(minHeight: 44)
                    if let problem { Text(problem).foregroundStyle(Color.stop) }
                    Button("Discard theme changes") { isConfirmingDiscard = true }
                        .buttonStyle(QuietButtonStyle())
                }
                .padding(24)
            }
        }
        .toolbar {
            ToolbarItem(placement: .primaryAction) {
                Button("Undo", systemImage: "arrow.uturn.backward", action: undo)
                    .disabled(undoSteps.isEmpty)
            }
        }
        .confirmationDialog(
            "Discard theme changes?", isPresented: $isConfirmingDiscard, titleVisibility: .visible
        ) {
            Button("Discard", role: .destructive, action: discard)
        }
    }

    private var stopButtons: some View {
        HStack(spacing: 16) {
            Text("Color \(selected + 1) of \(theme.stops.count)")
                .foregroundStyle(Color.secondaryText)
                .monospacedDigit()
            Spacer()
            RowButton("Remove") { change(.other) { $0.removeStop(at: selected) } }
                .disabled(theme.stops.count < 2)
                .opacity(theme.stops.count < 2 ? 0.38 : 1)
            RowButton("Add") {
                change(.other) { theme in
                    if let index = theme.addStop() { selection = index }
                }
            }
            .disabled(theme.stops.count >= LightTheme.maximumStops)
            .opacity(theme.stops.count >= LightTheme.maximumStops ? 0.38 : 1)
        }
    }

    @ViewBuilder private var stopSettings: some View {
        ColorPicker("Color", selection: color, supportsOpacity: false).frame(minHeight: 44)
        HStack {
            Text("To the next color")
            Spacer()
            Picker("To the next color", selection: holds) {
                Text("Blend").tag(false)
                Text("Hard edge").tag(true)
            }
            .labelsHidden()
        }
        .frame(minHeight: 44)
    }

    @ViewBuilder private var movement: some View {
        HStack {
            Text("Style")
            Spacer()
            Picker("Style", selection: style) {
                if theme.hasOwnStyle { Text("As in the theme").tag(LightTheme.Style?.none) }
                ForEach(LightTheme.Style.allCases, id: \.self) { style in
                    Text(style.title).tag(Optional(style))
                }
            }
            .labelsHidden()
        }
        .frame(minHeight: 44)
        HStack(spacing: 24) {
            Text("Speed")
            Slider(value: pace, in: Self.paces) { Text("Speed") }
                .tint(Color.accent(theme.stops[selected].color))
                .accessibilityValue("\(Int((pace.wrappedValue * 100).rounded())) percent")
        }
        .frame(minHeight: 44)
    }

    // MARK: Values

    private var color: Binding<Color> {
        Binding(
            get: { Color(theme.stops[selected].color) },
            set: { new in change(.color) { $0.setColor(new.light(animation: .unchanged), at: selected) } }
        )
    }

    private var holds: Binding<Bool> {
        Binding(
            get: { theme.stops[selected].holds },
            set: { new in change(.other) { $0.setHolds(new, at: selected) } }
        )
    }

    private var style: Binding<LightTheme.Style?> {
        Binding(get: { theme.style }, set: { new in change(.other) { $0.setStyle(new) } })
    }

    /// Squared, like the slider in Puffco's app, because slow speeds need finer steps.
    private var pace: Binding<Double> {
        Binding(
            get: { min(1, max(Self.paces.lowerBound, Self.pace(theme.speed))) },
            set: { new in
                let speed = UInt8((new * new * Double(LightTheme.speeds.upperBound)).rounded())
                if speed != theme.speed { change(.speed) { $0.setSpeed(speed) } }
            }
        )
    }

    private static let paces = pace(LightTheme.speeds.lowerBound)...1

    private static func pace(_ speed: UInt8) -> Double {
        (Double(speed) / Double(LightTheme.speeds.upperBound)).squareRoot()
    }

    // MARK: Undo

    /// Dragging makes many small changes, which undo as one.
    private func change(_ kind: Change, _ edit: (inout LightTheme) -> Void) {
        var next = theme
        edit(&next)
        guard next != theme else { return }
        let continues = kind != .other && lastChange.map { $0.kind == kind && $0.date.timeIntervalSinceNow > -1 } ?? false
        if !continues {
            undoSteps.append(theme)
            if undoSteps.count > 50 { undoSteps.removeFirst() }
        }
        lastChange = (kind, .now)
        theme = next
    }

    private func undo() {
        guard let previous = undoSteps.popLast() else { return }
        lastChange = nil
        theme = previous
    }
}

/// The loop from left to right, with a handle for each color.
private struct ColorTimeline: View {
    let theme: LightTheme
    let selection: Int
    let select: (Int) -> Void
    let move: (Int, Int) -> Void
    let ended: () -> Void

    @State private var dragged: Int?

    private static let handle: CGFloat = 28

    var body: some View {
        let colors = theme.colors
        GeometryReader { area in
            let step = (area.size.width - Self.handle) / CGFloat(LightTheme.length - 1)
            ZStack(alignment: .topLeading) {
                HStack(spacing: 0) {
                    ForEach(colors.indices, id: \.self) { Color(colors[$0]) }
                }
                .frame(height: 36)
                .clipShape(.rect(cornerRadius: 8))
                .overlay { RoundedRectangle(cornerRadius: 8).strokeBorder(.white.opacity(0.18)) }
                ForEach(theme.stops.indices, id: \.self) { index in
                    handle(index)
                        .offset(x: CGFloat(theme.stops[index].position) * step, y: 44)
                }
            }
            .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
            .contentShape(.rect)
            .gesture(drag(step: step))
        }
        .frame(height: 44 + Self.handle + 8)
    }

    private func handle(_ index: Int) -> some View {
        let isSelected = index == selection
        return Circle()
            .fill(Color(theme.stops[index].color))
            .strokeBorder(.white.opacity(isSelected ? 1 : 0.38), lineWidth: isSelected ? 3 : 1)
            .frame(width: Self.handle, height: Self.handle)
            .zIndex(isSelected ? 1 : 0)
            .accessibilityElement()
            .accessibilityLabel("Color \(index + 1)")
            .accessibilityValue("Step \(theme.stops[index].position + 1) of \(LightTheme.length)")
            .accessibilityAddTraits(isSelected ? [.isButton, .isSelected] : .isButton)
            .accessibilityAction { select(index) }
            .accessibilityAdjustableAction { direction in
                select(index)
                move(index, theme.stops[index].position + (direction == .increment ? 1 : -1))
                ended()
            }
    }

    private func drag(step: CGFloat) -> some Gesture {
        DragGesture(minimumDistance: 0)
            .onChanged { touch in
                func position(_ x: CGFloat) -> CGFloat { (x - Self.handle / 2) / step }
                let index: Int
                if let dragged {
                    index = dragged
                } else {
                    let start = position(touch.startLocation.x)
                    func distance(_ index: Int) -> CGFloat { abs(CGFloat(theme.stops[index].position) - start) }
                    index = theme.stops.indices.min { distance($0) < distance($1) } ?? 0
                    dragged = index
                    select(index)
                }
                // A tap only selects.
                guard abs(touch.translation.width) > 4 else { return }
                move(index, Int(position(touch.location.x).rounded()))
            }
            .onEnded { _ in
                dragged = nil
                ended()
            }
    }
}

extension LightTheme.Style {
    var title: String {
        switch self {
        case .fade: "Fade"
        case .spin: "Spin"
        case .disco: "Disco"
        case .split: "Split"
        case .fill: "Fill"
        }
    }
}
