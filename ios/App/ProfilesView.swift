import PuffyKit
import SwiftUI

struct ProfilesView: View {
    let model: PeakModel

    @State private var editing: Editing?
    @State private var deleting: SavedProfile?
    @Environment(\.horizontalSizeClass) private var width

    private enum Editing: Identifiable {
        case slot(HeatProfile), saved(SavedProfile)

        var id: String {
            switch self {
            case .slot(let profile): "slot \(profile.slot)"
            case .saved(let profile): profile.id.uuidString
            }
        }
    }

    private var saved: [SavedProfile] { model.library.profiles }
    private var slots: [HeatProfile] { model.phase == .connected ? model.snapshot.profiles : [] }
    private var layout: LightLayout { model.snapshot.info.lightLayout }

    var body: some View {
        FoldLayout {
            page { onDevice }
        } second: {
            page { onPhone }
        }
        .disabled(model.isSwapping)
        .sheet(item: $editing) { editor(for: $0) }
        .confirmationDialog(
            "Delete \(deleting?.title ?? "")?", isPresented: $deleting.isPresent(),
            titleVisibility: .visible, presenting: deleting
        ) { profile in
            Button("Delete", role: .destructive) { model.delete(profile) }
        } message: { _ in
            Text("This also deletes its lights or theme.")
        }
    }

    private func page(@ViewBuilder _ content: () -> some View) -> some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 0) { content() }
                .padding(24)
        }
        .scrollBounceBehavior(.basedOnSize)
    }

    @ViewBuilder private var onDevice: some View {
        HStack(spacing: 12) {
            Text("On your Peak Pro").font(.title3.weight(.medium))
            if model.isSwapping { ProgressView() }
        }
        .frame(minHeight: 44)
        if slots.isEmpty {
            Text("Connect to see its four profiles.").foregroundStyle(Color.secondaryText)
        }
        ForEach(slots) { profile in
            row(profile) { editing = .slot(profile) } actions: {
                Button("Edit") { editing = .slot(profile) }
                Button("Save a copy") { model.saveCopy(ofSlot: profile.slot) }
                if !saved.isEmpty {
                    Menu("Swap with") {
                        ForEach(saved) { other in
                            Button(other.title) { model.swap(other, withSlot: profile.slot) }
                        }
                    }
                }
            }
        }
    }

    @ViewBuilder private var onPhone: some View {
        HStack {
            Text("Saved").font(.title3.weight(.medium))
            Spacer()
            RowButton("New") { editing = .saved(ProfileLibrary.blank()) }
        }
        if saved.isEmpty {
            Text("The Peak Pro holds four profiles. Keep more here and swap them in. Nothing gets lost, because the one you swap out moves here.")
                .foregroundStyle(Color.secondaryText)
        }
        ForEach(saved) { profile in
            row(profile.profile(layout: layout)) { editing = .saved(profile) } actions: {
                Button("Edit") { editing = .saved(profile) }
                if !slots.isEmpty {
                    Menu("Swap with") {
                        ForEach(slots) { slot in
                            Button(slot.title) { model.swap(profile, withSlot: slot.slot) }
                        }
                    }
                }
                Button("Delete", role: .destructive) { deleting = profile }
            }
        }
    }

    private func row(
        _ profile: HeatProfile, edit: @escaping () -> Void, @ViewBuilder actions: () -> some View
    ) -> some View {
        HStack(spacing: 16) {
            Button(action: edit) {
                HStack(spacing: 12) {
                    ProfileLightDot(profile: profile)
                    VStack(alignment: .leading, spacing: 2) {
                        Text(profile.title).lineLimit(1)
                        Text(summary(profile))
                            .font(.footnote)
                            .monospacedDigit()
                            .foregroundStyle(Color.secondaryText)
                    }
                    Spacer(minLength: 0)
                }
                .frame(minHeight: 56)
                .contentShape(.rect)
            }
            .accessibilityHint("Edits this profile")
            Menu {
                actions()
            } label: {
                Image(systemName: "ellipsis")
                    .foregroundStyle(Color.secondaryText)
                    .frame(width: 44, height: 44)
                    .contentShape(.rect)
            }
            .accessibilityLabel("Actions for \(profile.title)")
        }
        .buttonStyle(.plain)
    }

    /// e.g. "520°, 45 s, Bold, boost +10° 15 s"
    private func summary(_ profile: HeatProfile) -> String {
        var parts = [model.temperature(profile.celsius), "\(Int(profile.seconds.rounded())) s"]
        if let vapor = profile.vapor { parts.append(vapor.title) }
        if let boost = profile.boost { parts.append("boost \(model.boostText(boost))") }
        return parts.joined(separator: ", ")
    }

    @ViewBuilder private func editor(for item: Editing) -> some View {
        switch item {
        case .slot(let profile):
            ProfileEditor(model: model, profile: profile, background: .sheet(width)) { await model.save($0) }
        case .saved(let profile):
            ProfileEditor(
                model: model, profile: profile.profile(layout: layout), background: .sheet(width),
                isNew: !saved.contains { $0.id == profile.id }
            ) { model.save($0, to: profile) }
        }
    }
}

/// A theme's colors, or the profile's main one.
private struct ProfileLightDot: View {
    let profile: HeatProfile

    var body: some View {
        Group {
            if let pattern = profile.shownPattern {
                Circle().fill(AngularGradient(colors: pattern.colors.map { Color($0) }, center: .center))
            } else {
                Circle().fill(profile.color.map { Color($0) } ?? .clear)
            }
        }
        .overlay { Circle().strokeBorder(.white.opacity(0.18)) }
        .frame(width: 20, height: 20)
        .accessibilityHidden(true)
    }
}

extension SavedProfile {
    var title: String { name.isEmpty ? "Untitled" : name }
}

extension VaporLevel {
    var title: String {
        switch self {
        case .smooth: "Smooth"
        case .bold: "Bold"
        case .intense: "Intense"
        case .extreme: "Extreme"
        }
    }
}
