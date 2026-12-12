import PuffyKit
import SwiftUI

struct CurveEditor: View {
    let model: PeakModel
    let library: CurveLibrary
    let original: HeatCurve
    let background: Color

    @State private var draft: HeatCurve
    @State private var selected = 0
    @State private var problem: String?
    @State private var isConfirmingDelete = false
    @Environment(\.dismiss) private var dismiss

    init(model: PeakModel, library: CurveLibrary, curve: HeatCurve, background: Color) {
        self.model = model
        self.library = library
        self.background = background
        original = curve
        _draft = State(initialValue: curve)
    }

    private var isNew: Bool { !library.curves.contains { $0.id == original.id } }

    var body: some View {
        NavigationStack {
            ScrollView {
                VStack(alignment: .leading, spacing: 24) {
                    TextField("Name", text: $draft.name)
                        .font(.title2)
                        .submitLabel(.done)
                        .frame(minHeight: 44)

                    plot

                    amount("Temperature", text: model.temperature(fahrenheit: point.fahrenheit)) { step in
                        move(seconds: 0, fahrenheit: Double(step) * (model.usesCelsius ? 1.8 : 1))
                    }
                    amount(isLast ? "Ends at" : "Time", text: "\(Int(point.seconds.rounded())) s") { step in
                        move(seconds: Double(step), fahrenheit: 0)
                    }
                    .disabled(selected == 0)

                    HStack(spacing: 12) {
                        Button("Add point") {
                            if let index = draft.addPoint() { selected = index }
                        }
                        .disabled(draft.points.count >= HeatCurve.maximumPoints)
                        Button("Remove point") {
                            draft.removePoint(selected)
                            selected = min(selected, draft.points.count - 1)
                        }
                        .disabled(!draft.canRemove(selected))
                    }
                    .buttonStyle(WideButtonStyle(background: .white.opacity(0.1)))

                    if !isNew {
                        Button("Delete curve") { isConfirmingDelete = true }
                            .buttonStyle(QuietButtonStyle())
                    }
                    if let problem { Text(problem).foregroundStyle(Color.stop) }
                }
                .padding(24)
            }
            .background(background)
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .cancellationAction) {
                    Button("Cancel") { dismiss() }
                }
                ToolbarItem(placement: .confirmationAction) {
                    Button("Save", action: save).disabled(!draft.isValid || (draft == original && !isNew))
                }
            }
        }
        .presentationBackground(background)
        .tint(.white)
        // Dragging a point down would otherwise dismiss the sheet.
        .interactiveDismissDisabled()
        .confirmationDialog("Delete \(original.title)?", isPresented: $isConfirmingDelete, titleVisibility: .visible) {
            Button("Delete", role: .destructive, action: delete)
        }
    }

    private var point: HeatCurve.Point { draft.points[min(selected, draft.points.count - 1)] }
    private var isLast: Bool { selected == draft.points.count - 1 }

    // MARK: Plot

    /// Always spans the longest session, so the end point can move both ways.
    private var plot: some View {
        GeometryReader { area in
            let scale = PlotScale(size: area.size, seconds: HeatCurve.length.upperBound)
            ZStack {
                CurvePlot(curve: draft, seconds: HeatCurve.length.upperBound)
                ForEach(draft.points.indices, id: \.self) { index in
                    if index < draft.points.count { handle(index, scale: scale) }
                }
            }
            .coordinateSpace(.named("plot"))
        }
        .frame(height: 220)
        .padding(.horizontal, 12)
    }

    private func handle(_ index: Int, scale: PlotScale) -> some View {
        let point = draft.points[index]
        let isSelected = index == selected
        return Circle()
            .fill(isSelected ? Color.white : background)
            .stroke(.white, lineWidth: 2)
            .frame(width: isSelected ? 18 : 12, height: isSelected ? 18 : 12)
            .frame(width: 44, height: 44)
            .contentShape(.circle)
            .position(scale.position(point.seconds, point.fahrenheit))
            .zIndex(isSelected ? 1 : 0)
            .highPriorityGesture(
                DragGesture(minimumDistance: 0, coordinateSpace: .named("plot")).onChanged { drag in
                    selected = index
                    guard hypot(drag.translation.width, drag.translation.height) > 4 else { return }
                    let wanted = scale.point(at: drag.location)
                    draft.move(index, to: .init(
                        seconds: wanted.seconds.rounded(), fahrenheit: (wanted.fahrenheit / 5).rounded() * 5
                    ))
                }
            )
            .accessibilityElement()
            .accessibilityLabel("Point \(index + 1) of \(draft.points.count)")
            .accessibilityValue(
                "\(model.temperature(fahrenheit: point.fahrenheit)) at \(Int(point.seconds.rounded())) seconds"
            )
            .accessibilityAddTraits(isSelected ? [.isButton, .isSelected] : .isButton)
            .accessibilityAction { selected = index }
    }

    private func amount(_ label: String, text: String, change: @escaping (Int) -> Void) -> some View {
        Stepper {
            HStack {
                Text(label).foregroundStyle(Color.secondaryText)
                Spacer()
                Text(text).monospacedDigit()
            }
            .padding(.trailing, 12)
        } onIncrement: {
            change(1)
        } onDecrement: {
            change(-1)
        }
    }

    private func move(seconds: Double, fahrenheit: Double) {
        draft.move(selected, to: .init(seconds: point.seconds + seconds, fahrenheit: point.fahrenheit + fahrenheit))
    }

    // MARK: Saving

    private func save() {
        do {
            try library.save(draft)
            dismiss()
        } catch {
            problem = "The curve couldn't be saved on this iPhone."
        }
    }

    private func delete() {
        do {
            try library.delete(original)
            dismiss()
        } catch {
            problem = "The curve couldn't be deleted."
        }
    }
}
