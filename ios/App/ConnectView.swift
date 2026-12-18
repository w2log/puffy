import PuffyKit
import SwiftUI
import UIKit

struct WelcomeView: View {
    let model: PeakModel

    var body: some View {
        FoldLayout(compactShare: 0.56) {
            ConnectionArc(title: "Puffy", detail: "No Peak Pro yet", isBusy: false)
        } second: {
            VStack(spacing: 8) {
                Spacer(minLength: 0)
                Button("Add your Peak Pro", action: model.showAddDevice)
                    .buttonStyle(WideButtonStyle(background: .white, foreground: .black))
                Button("Try the demo", action: model.connectDemo).buttonStyle(QuietButtonStyle())
            }
            .padding(24)
        }
    }
}

/// Same layout as the session screen, so the arc doesn't jump when it connects.
struct OfflineView: View {
    let model: PeakModel

    private var device: SavedPeak? { model.current ?? model.devices.first }

    var body: some View {
        FoldLayout(compactShare: model.hasLostSession ? 0.56 : 0.46) {
            ConnectionArc(title: device?.title ?? "Peak Pro", detail: status, isBusy: isBusy)
        } second: {
            ScrollView {
                VStack(alignment: .leading, spacing: 0) {
                    if let detail {
                        Text(detail)
                            .foregroundStyle(model.hasLostSession ? Color.stop : Color.secondaryText)
                            .frame(maxWidth: .infinity, alignment: .leading)
                            .padding(.bottom, 16)
                    }
                    if !model.hasLostSession { otherDevices }
                }
                .padding([.horizontal, .top], 24)
            }
            .scrollBounceBehavior(.basedOnSize)
            .safeAreaInset(edge: .bottom) {
                VStack(spacing: 8) { actions }
                    .padding(.horizontal, 24)
                    .padding(.vertical, 12)
                    .background(.black)
            }
        }
    }

    private var isBusy: Bool {
        switch model.phase {
        case .connecting, .reconnecting(_, bluetoothIsOff: false): true
        default: false
        }
    }

    private var status: String {
        switch model.phase {
        case .reconnecting(_, bluetoothIsOff: true): "Bluetooth is off"
        case .connecting, .reconnecting: model.connectionStatus
        default: "Not connected"
        }
    }

    private var detail: String? {
        switch model.phase {
        case .reconnecting(wasHeating: true, _): "The connection dropped during a session. \(PeakModel.sessionWarning)"
        case .reconnecting(_, bluetoothIsOff: true): "Turn Bluetooth on and Puffy connects by itself."
        case .reconnecting where model.step == nil || model.step == .connecting:
            "It connects by itself once the Peak Pro is on and nearby."
        case .failed(let reason): reason
        default: nil
        }
    }

    @ViewBuilder private var otherDevices: some View {
        let others = model.devices.filter { $0.id != device?.id }
        ForEach(others) { other in
            Button { model.connect(to: other) } label: {
                Row(other.title, "Connect").contentShape(.rect)
            }
            .buttonStyle(.plain)
        }
    }

    @ViewBuilder private var actions: some View {
        switch model.phase {
        case .connecting, .reconnecting:
            Button("Stop trying", action: model.disconnect).buttonStyle(QuietButtonStyle())
        case .idle, .failed, .connected:
            if case .failed = model.phase { CopyLogButton(model: model) }
            if let device {
                Button("Connect") { model.connect(to: device) }
                    .buttonStyle(WideButtonStyle(background: .white, foreground: .black))
            }
        }
    }
}

extension PeakModel {
    /// Without the slide. The sheet is black on black, so only its text would seem to fly in.
    func showAddDevice() {
        var transaction = Transaction()
        transaction.disablesAnimations = true
        withTransaction(transaction) { sheet = .addDevice }
    }
}

struct AddDeviceView: View {
    let model: PeakModel
    let background: Color
    @State private var picked: DiscoveredPeak?
    @Environment(\.dismiss) private var dismiss

    var body: some View {
        NavigationStack {
            ScrollView {
                VStack(alignment: .leading, spacing: 32) {
                    if let picked {
                        connecting(to: picked)
                    } else {
                        search
                    }
                }
                .frame(maxWidth: .infinity, alignment: .leading)
                .padding(24)
            }
            .scrollBounceBehavior(.basedOnSize)
            .background(background)
            .navigationTitle("Add a Peak Pro")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .cancellationAction) {
                    Button("Cancel") { dismiss() }
                }
            }
        }
        .presentationBackground(background)
        .foregroundStyle(.white)
        .tint(.white)
        .onAppear { model.startSearch() }
        .onDisappear {
            model.endSearch()
            guard picked != nil, model.phase != .connected else { return }
            model.cancel()
            model.resume()
        }
        .onChange(of: model.phase) { _, phase in
            if picked != nil, phase == .connected { dismiss() }
        }
    }

    @ViewBuilder private var search: some View {
        VStack(alignment: .leading, spacing: 16) {
            Step(number: 1, text: "Hold the Peak Pro's button until it glows blue.")
            Step(number: 2, text: "Pick it here when it shows up.")
        }
        if let problem = model.searchProblem {
            VStack(alignment: .leading, spacing: 16) {
                Text(problem)
                Button("Try again", action: model.startSearch).buttonStyle(WideButtonStyle())
            }
        } else {
            VStack(spacing: 8) {
                HStack(spacing: 12) {
                    Text(model.found.isEmpty ? "Searching" : "Nearby").foregroundStyle(Color.secondaryText)
                    Spacer(minLength: 0)
                    ProgressView()
                }
                .frame(minHeight: 44)
                ForEach(model.found) { device in
                    Button(device.name) {
                        picked = device
                        model.add(device)
                    }
                    .buttonStyle(WideButtonStyle(background: Color(white: 0.16)))
                }
            }
        }
    }

    @ViewBuilder private func connecting(to device: DiscoveredPeak) -> some View {
        if case .failed(let reason) = model.phase {
            VStack(alignment: .leading, spacing: 8) {
                Text("\(device.name) didn't connect").font(.title2.weight(.medium))
                Text(reason).foregroundStyle(Color.secondaryText)
            }
            VStack(spacing: 8) {
                Button("Try again") { model.add(device) }
                    .buttonStyle(WideButtonStyle(background: .white, foreground: .black))
                Button("Search again") {
                    picked = nil
                    model.cancel()
                    model.startSearch()
                }
                .buttonStyle(QuietButtonStyle())
                CopyLogButton(model: model)
            }
        } else {
            VStack(alignment: .leading, spacing: 8) {
                HStack(spacing: 12) {
                    Text(device.name).font(.title2.weight(.medium))
                    Spacer(minLength: 0)
                    ProgressView()
                }
                Text(model.step == .pairing ? "Accept the pairing request if one appears." : model.connectionStatus)
                    .foregroundStyle(Color.secondaryText)
            }
        }
    }
}

private struct Step: View {
    let number: Int
    let text: String

    var body: some View {
        HStack(alignment: .firstTextBaseline, spacing: 16) {
            Text("\(number)").monospacedDigit().foregroundStyle(Color.secondaryText)
            Text(text)
        }
        .accessibilityElement(children: .combine)
    }
}

private struct CopyLogButton: View {
    let model: PeakModel
    @State private var isCopied = false

    var body: some View {
        Button(isCopied ? "Copied" : "Copy log") {
            UIPasteboard.general.string = model.log.joined(separator: "\n")
            isCopied = true
        }
        .buttonStyle(QuietButtonStyle())
    }
}

private struct ConnectionArc: View {
    let title: String
    let detail: String
    let isBusy: Bool
    @Environment(\.accessibilityReduceMotion) private var reduceMotion

    var body: some View {
        ZStack {
            TemperatureArc(from: 0, to: 1, color: .white.opacity(0.12))
            if isBusy, !reduceMotion {
                TimelineView(.animation) { context in
                    let seconds = context.date.timeIntervalSinceReferenceDate
                    let start = (1 - cos(seconds * 1.6)) / 2 * 0.82
                    TemperatureArc(from: start, to: start + 0.18, color: .white.opacity(0.6))
                }
                .transition(.opacity)
            }
            VStack(spacing: 4) {
                Text(title)
                    .font(.title.weight(.medium))
                    .lineLimit(2)
                    .minimumScaleFactor(0.6)
                Text(detail).foregroundStyle(Color.secondaryText)
            }
            .multilineTextAlignment(.center)
            .padding(44)
        }
        .aspectRatio(1, contentMode: .fit)
        .frame(maxWidth: 320, maxHeight: 320)
        .padding(24)
        .accessibilityElement(children: .combine)
    }
}
