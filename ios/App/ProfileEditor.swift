import PuffyKit
import SwiftUI

struct ProfileEditor: View {
    let model: PeakModel
    let original: HeatProfile
    let background: Color
    let isNew: Bool
    /// Returns an error message, or nil on success.
    let store: (HeatProfile) async -> String?

    @State private var draft: HeatProfile
    @State private var problem: String?
    @State private var isSaving = false
    @Environment(\.dismiss) private var dismiss

    init(
        model: PeakModel, profile: HeatProfile, background: Color, isNew: Bool = false,
        store: @escaping (HeatProfile) async -> String?
    ) {
        self.model = model
        self.background = background
        self.isNew = isNew
        self.store = store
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

                    if let level = draft.vapor { vapor(level) }
                    if let boost = draft.boost { boostSettings(boost) }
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
                    Button("Save", action: save).disabled(isSaving || (draft == original && !isNew))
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

    private func vapor(_ level: VaporLevel) -> some View {
        // Extreme is meant for the 3DXL. Saved profiles aren't tied to a chamber.
        let isLimited = draft.slot >= 0 && model.snapshot.info.chamber != .xl && original.vapor != .extreme
        return VStack(alignment: .leading, spacing: 8) {
            Text("Vapor control").foregroundStyle(Color.secondaryText)
            Picker("Vapor control", selection: Binding(get: { level }, set: { draft.vapor = $0 })) {
                ForEach(VaporLevel.allCases.filter { $0 != .extreme || !isLimited }, id: \.self) {
                    Text($0.title).tag($0)
                }
            }
            .pickerStyle(.segmented)
            if isLimited {
                Text("Extreme needs a 3DXL chamber.")
                    .font(.footnote)
                    .foregroundStyle(Color.secondaryText)
            }
        }
    }

    private func boostSettings(_ boost: Boost) -> some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack {
                Text("Boost").foregroundStyle(Color.secondaryText)
                Spacer()
                if boost != .standard {
                    RowButton("Reset") { draft.boost = .standard }.accessibilityLabel("Reset boost")
                }
            }
            .frame(minHeight: 44)
            Stepper(value: boostHeat, in: 0...model.displayedBoost(Boost(fahrenheit: 36, seconds: 0)), step: 1) {
                boostRow("Heat", "+\(Int(model.displayedBoost(boost).rounded()))°")
            }
            Stepper(value: boostTime, in: Boost.secondsRange, step: 1) {
                boostRow("Time", "+\(Int(boost.seconds.rounded())) s")
            }
            Text("Press the Peak Pro's button twice during a session to boost.")
                .font(.footnote)
                .foregroundStyle(Color.secondaryText)
        }
    }

    private func boostRow(_ label: String, _ text: String) -> some View {
        HStack {
            Text(label)
            Spacer()
            Text(text).monospacedDigit()
        }
        .padding(.trailing, 12)
    }

    private var boostHeat: Binding<Float> {
        Binding(
            get: { draft.boost.map { model.displayedBoost($0).rounded() } ?? 0 },
            set: { draft.boost?.fahrenheit = min(36, model.usesCelsius ? $0 * 9 / 5 : $0) }
        )
    }

    private var boostTime: Binding<Float> {
        Binding(get: { draft.boost?.seconds ?? 0 }, set: { draft.boost?.seconds = $0 })
    }

    private var lights: some View {
        NavigationLink {
            LightEditor(
                model: model, light: $draft.light, theme: $draft.theme,
                original: original, background: background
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
                } else if let pattern = draft.shownPattern {
                    ThemeStrip(pattern: pattern).frame(width: 96, height: 14)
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
            problem = await store(draft)
            isSaving = false
            if problem == nil { dismiss() }
        }
    }
}
