import PuffyKit
import SwiftUI

struct ProfileEditor: View {
    let model: PeakModel
    let original: HeatProfile
    let background: Color

    @State private var draft: HeatProfile
    @State private var problem: String?
    @State private var isSaving = false
    @Environment(\.dismiss) private var dismiss

    init(model: PeakModel, profile: HeatProfile, background: Color) {
        self.model = model
        self.background = background
        original = profile
        _draft = State(initialValue: profile)
    }

    var body: some View {
        NavigationStack {
            ScrollView {
                VStack(alignment: .leading, spacing: 28) {
                    TextField("Name", text: $draft.name)
                        .font(.title2)
                        .submitLabel(.done)
                        .frame(minHeight: 44)

                    amount(
                        "Temperature", text: model.temperature(draft.celsius),
                        value: temperature, range: temperatureRange
                    )
                    amount(
                        "Time", text: "\(Int(draft.seconds.rounded())) s",
                        value: $draft.seconds, range: Limits.seconds
                    )

                    if draft.canEditLight { lights }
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
                    Button("Save", action: save).disabled(isSaving || draft == original)
                }
            }
        }
        .presentationBackground(background)
        .tint(.white)
        .interactiveDismissDisabled(isSaving)
    }

    private func amount(
        _ label: String, text: String, value: Binding<Float>, range: ClosedRange<Float>
    ) -> some View {
        // A Slider with a step would draw a tick for every value.
        let inFives = Binding(
            get: { value.wrappedValue },
            set: { value.wrappedValue = ($0 / 5).rounded() * 5 }
        )
        return VStack(spacing: 8) {
            Stepper(value: value, in: range, step: 1) {
                HStack {
                    Text(label).foregroundStyle(Color.secondaryText)
                    Spacer()
                    Text(text).monospacedDigit()
                }
                .padding(.trailing, 12)
            }
            Slider(value: inFives, in: range) { Text(label) }
                .tint(Color.accent(draft.color))
                .accessibilityValue(text)
        }
    }

    /// Rounds for display only, so the stored value doesn't change until it's edited.
    private var temperature: Binding<Float> {
        Binding(
            get: {
                let value = model.displayed(draft.celsius).rounded()
                return min(temperatureRange.upperBound, max(temperatureRange.lowerBound, value))
            },
            set: { draft.celsius = model.celsius(fromDisplayed: $0) }
        )
    }

    /// Multiples of 5, with some slack for the unit conversion.
    private var temperatureRange: ClosedRange<Float> {
        let low = model.displayed(Limits.celsius.lowerBound) - 0.01
        let high = model.displayed(Limits.celsius.upperBound) + 0.01
        let first = (low / 5).rounded(.up) * 5
        let last = (high / 5).rounded(.down) * 5
        return first...last
    }

    private var lights: some View {
        NavigationLink {
            LightEditor(
                model: model, light: $draft.light, originalAnimation: original.light?.animation,
                background: background
            )
        } label: {
            HStack(spacing: 6) {
                Text("Lights")
                Spacer()
                if let light = draft.light {
                    ForEach(light.layout.zonesByPart, id: \.self) { zone in
                        Circle()
                            .fill(Color(light[zone]))
                            .strokeBorder(.white.opacity(0.18))
                            .frame(width: 14, height: 14)
                    }
                } else {
                    Text("Moving pattern").foregroundStyle(Color.secondaryText)
                }
                Image(systemName: "chevron.right")
                    .font(.footnote.weight(.semibold))
                    .foregroundStyle(Color.secondaryText)
                    .padding(.leading, 6)
            }
            .frame(minHeight: 44)
            .contentShape(.rect)
        }
        .buttonStyle(.plain)
        .accessibilityElement(children: .ignore)
        .accessibilityLabel("Lights")
        .accessibilityAddTraits(.isButton)
    }

    private func save() {
        isSaving = true
        problem = nil
        Task {
            problem = await model.save(draft)
            isSaving = false
            if problem == nil { dismiss() }
        }
    }
}
