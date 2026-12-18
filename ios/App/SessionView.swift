import PuffyKit
import SwiftUI

struct ReadyView: View {
    let model: PeakModel
    @State private var editing: HeatProfile?
    @Environment(\.horizontalSizeClass) private var width

    private var accent: Color { .accent(model.selectedProfile?.color) }

    var body: some View {
        FoldLayout(compactShare: 0.46) {
            TemperatureView(model: model, accent: accent)
        } second: {
            ScrollView {
                VStack(alignment: .leading, spacing: 0) {
                    if let fault = model.faultMessage {
                        Text(fault).foregroundStyle(Color.stop).padding(.bottom, 12)
                    }
                    ForEach(model.care.log.due.prefix(1)) { task in
                        Button { model.sheet = .care } label: {
                            Row(task.title, "\(model.care.log.sessionsSince(task)) sessions").contentShape(.rect)
                        }
                        .buttonStyle(.plain)
                        .padding(.bottom, 8)
                        .accessibilityHint("Opens Care")
                    }
                    ForEach(model.snapshot.profiles) { profile in
                        ProfileRow(
                            model: model,
                            profile: profile,
                            isSelected: profile.slot == model.snapshot.selectedSlot,
                            edit: { editing = profile }
                        )
                    }
                }
                .padding(.horizontal, 24)
            }
            .scrollBounceBehavior(.basedOnSize)
            .defaultScrollAnchor(.center)
            .safeAreaInset(edge: .bottom) {
                VStack(spacing: 16) {
                    BatteryView(snapshot: model.snapshot)
                    Button("Start", action: model.start)
                        .buttonStyle(WideButtonStyle(background: accent, foreground: .black))
                        .disabled(model.selectedProfile == nil)
                }
                .padding(.horizontal, 24)
                .padding(.vertical, 12)
                .background(.black)
            }
        }
        .sheet(item: $editing) { profile in
            ProfileEditor(model: model, profile: profile, background: .sheet(width))
        }
    }
}

private struct ProfileRow: View {
    let model: PeakModel
    let profile: HeatProfile
    let isSelected: Bool
    let edit: () -> Void

    var body: some View {
        HStack(spacing: 16) {
            Button { model.select(profile) } label: {
                HStack(spacing: 12) {
                    Circle()
                        .fill(isSelected ? Color.accent(profile.color) : Color.clear)
                        .frame(width: 8, height: 8)
                    Text(profile.title).lineLimit(1)
                    Spacer(minLength: 12)
                    Text("\(model.temperature(profile.celsius))  \(Int(profile.seconds.rounded())) s")
                        .monospacedDigit()
                }
                .foregroundStyle(isSelected ? Color.white : Color.secondaryText)
                .frame(minHeight: 44)
                .contentShape(.rect)
            }
            .accessibilityAddTraits(isSelected ? .isSelected : [])
            RowButton("Edit", action: edit)
                .accessibilityLabel("Edit \(profile.title)")
        }
        .buttonStyle(.plain)
    }
}

extension HeatProfile {
    var title: String { name.isEmpty ? "Profile \(slot + 1)" : name }
}

struct SessionView: View {
    let model: PeakModel

    var body: some View {
        FoldLayout(compactShare: model.currentCurve == nil || isCleaning ? 0.56 : 0.48) {
            TemperatureView(
                model: model, accent: model.currentCurve == nil ? .accent(model.selectedProfile?.color) : .white
            )
        } second: {
            VStack(spacing: 12) {
                if let curve = model.currentCurve, !isCleaning {
                    CurvePlot(
                        curve: curve,
                        samples: model.samples,
                        shift: Double(model.snapshot.curveShift) * 9 / 5,
                        elapsed: model.snapshot.state == .active ? Double(model.snapshot.elapsed ?? 0) : 0
                    )
                    .frame(maxHeight: 260)
                    .padding(.bottom, 12)
                }
                Spacer(minLength: 0)
                if model.snapshot.stopUnconfirmed {
                    Text("The Peak Pro didn't confirm the stop. Use its button.")
                        .foregroundStyle(Color.stop)
                        .multilineTextAlignment(.center)
                }
                if isCleaning {
                    Text("Cleaning").foregroundStyle(Color.secondaryText).padding(.bottom, 12)
                } else {
                    moreButtons
                }
                Button("Stop", action: model.stop)
                    .buttonStyle(WideButtonStyle(background: .stop, foreground: .black))
            }
            .padding(24)
        }
    }

    private var isCleaning: Bool { model.currentCurve?.isCleaning == true }

    private var moreButtons: some View {
        HStack(spacing: 12) {
            Button(model.usesCelsius ? "+5°" : "+10°", action: model.addHeat)
                .accessibilityLabel("Add \(model.usesCelsius ? 5 : 10) degrees")
                .disabled(!canAddHeat)
            if model.allowsMoreTime {
                Button("+10 s", action: model.addTime)
                    .accessibilityLabel("Add 10 seconds")
                    .disabled(model.snapshot.state != .active)
            }
        }
        .buttonStyle(WideButtonStyle())
    }

    private var canAddHeat: Bool {
        model.currentCurve == nil ? model.snapshot.state.isHeating : model.snapshot.state == .active
    }
}
