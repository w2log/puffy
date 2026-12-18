import PuffyKit
import SwiftUI
import UIKit

struct CareView: View {
    let model: PeakModel
    let background: Color

    @AppStorage("cleaningFahrenheit") private var heat = 325.0
    @State private var isConfirming = false
    @Environment(\.dismiss) private var dismiss
    @Environment(\.openURL) private var openURL

    private var care: CareStore { model.care }

    var body: some View {
        NavigationStack {
            ScrollView {
                VStack(alignment: .leading, spacing: 40) {
                    cleaning
                    if care.log.hasDevice {
                        VStack(alignment: .leading, spacing: 24) {
                            ForEach(CareTask.allCases) { TaskRow(care: care, task: $0) }
                        }
                        notifications
                    }
                }
                .padding(24)
            }
            .background(background)
            .navigationTitle("Care")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .confirmationAction) {
                    Button("Done") { dismiss() }
                }
            }
        }
        .presentationBackground(background)
        .foregroundStyle(.white)
        .tint(.white)
        .alert("Is the chamber empty and dry?", isPresented: $isConfirming) {
            Button("Cancel", role: .cancel) {}
            Button("Start cleaning") { model.startCleaning(fahrenheit: heat) }
        } message: {
            Text("Never heat it with alcohol or another cleaner inside. The vapor can catch fire.")
        }
    }

    private var cleaning: some View {
        VStack(alignment: .leading, spacing: 16) {
            VStack(alignment: .leading, spacing: 4) {
                Text("Cleaning").font(.title2.weight(.medium))
                Text("Warms the empty chamber for \(Int(Limits.cleaningSeconds)) seconds, so residue softens and wipes off.")
                    .foregroundStyle(Color.secondaryText)
            }
            Picker("Temperature", selection: $heat) {
                ForEach([300.0, 325, 350], id: \.self) { Text(model.temperature(fahrenheit: $0)).tag($0) }
            }
            .pickerStyle(.segmented)
            Button("Start cleaning") { isConfirming = true }
                .buttonStyle(WideButtonStyle(background: .white, foreground: .black))
                .disabled(model.phase != .connected)
            if model.phase != .connected {
                Text("Connect the Peak Pro first.").font(.subheadline).foregroundStyle(Color.secondaryText)
            }
        }
    }

    private var notifications: some View {
        VStack(alignment: .leading, spacing: 4) {
            Toggle("Notifications", isOn: Bindable(care).notifies)
                .tint(Color(white: 0.5))
                .frame(minHeight: 44)
            if care.notifies, care.isBlocked {
                Button("Allow them in Settings") {
                    if let url = URL(string: UIApplication.openNotificationSettingsURLString) { openURL(url) }
                }
                .foregroundStyle(Color.secondaryText)
                .frame(minHeight: 44)
            }
        }
        .task { if care.notifies { await care.askToNotify() } }
    }
}

private struct TaskRow: View {
    let care: CareStore
    let task: CareTask

    private var interval: Int { care.log.interval(for: task) }
    private var sessions: Int { care.log.sessionsSince(task) }
    private var isDue: Bool { care.log.isDue(task) }

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack(alignment: .firstTextBaseline) {
                Text(task.title)
                Spacer(minLength: 16)
                Picker(task.title, selection: Binding(get: { interval }, set: { care.setInterval($0, for: task) })) {
                    Text("Off").tag(0)
                    ForEach(choices, id: \.self) { Text("Every \($0)").tag($0) }
                }
                .labelsHidden()
                .tint(Color.secondaryText)
                .accessibilityLabel("Sessions between: \(task.title)")
            }
            if interval > 0 {
                ProgressView(value: min(1, Double(sessions) / Double(interval))).tint(.white)
                HStack {
                    Text(isDue ? "Due, \(sessions) sessions" : "\(sessions) of \(interval) sessions")
                        .foregroundStyle(isDue ? Color.white : Color.secondaryText)
                        .monospacedDigit()
                    Spacer(minLength: 16)
                    Button("Mark as done") { care.markDone(task) }
                        .foregroundStyle(isDue ? Color.white : Color.secondaryText)
                        .frame(minHeight: 44)
                        .disabled(sessions == 0)
                }
                .font(.subheadline)
                if isDue { Text(task.instructions).font(.subheadline).foregroundStyle(Color.secondaryText) }
            }
        }
    }

    private var choices: [Int] {
        Set([5, 10, 20, 30, 50, 75, 100, 150, 200]).union(interval > 0 ? [interval] : []).sorted()
    }
}
