import PuffyKit
import SwiftUI
import UIKit

struct DeviceView: View {
    @Bindable var model: PeakModel

    @State private var brightness: Float = 1
    /// Only set by the user, so opening this screen never writes to the device.
    @State private var pickedColor: Color?
    @State private var isConfirmingPowerOff = false
    @State private var isRenaming = false
    @State private var name = ""
    @State private var removing: SavedPeak?
    @Environment(\.horizontalSizeClass) private var width

    private var settings: PeakSettings { model.snapshot.settings }
    private var info: PeakInfo { model.snapshot.info }
    private var isConnected: Bool { model.phase == .connected }

    var body: some View {
        Group {
            if width == .regular {
                FoldLayout {
                    ScrollView { controls.padding(24) }
                } second: {
                    ScrollView { details.padding(24) }
                }
            } else {
                ScrollView {
                    VStack(spacing: 32) {
                        controls
                        details
                    }
                    .padding(24)
                }
            }
        }
        .onChange(of: settings.brightness, initial: true) { _, level in
            if let level { brightness = max(0.15, level) }
        }
        .task(id: pickedColor) { await sendPickedColor() }
        .confirmationDialog(
            "Turn off the Peak Pro?", isPresented: $isConfirmingPowerOff, titleVisibility: .visible
        ) {
            Button("Turn off", role: .destructive, action: model.powerOff)
        }
        .confirmationDialog(
            "Remove \(removing?.title ?? "")?",
            isPresented: $removing.isPresent(),
            titleVisibility: .visible, presenting: removing
        ) { device in
            Button("Remove", role: .destructive) { model.remove(device) }
        } message: { _ in
            Text("Puffy won't connect to it anymore. Your history stays. To pair from scratch, also forget it in Settings, Bluetooth.")
        }
        .alert("Rename", isPresented: $isRenaming) {
            TextField("Name", text: $name)
            Button("Cancel", role: .cancel) {}
            Button("Save") { model.rename(name) }
        }
    }

    private var controls: some View {
        VStack(spacing: 8) {
            devices.padding(.bottom, 16)
            Button { model.sheet = .care } label: { Row("Care", careSummary).contentShape(.rect) }
                .buttonStyle(.plain)
            if isConnected { settingRows }
            Toggle("Celsius", isOn: $model.usesCelsius)
                .frame(minHeight: 44)
        }
        .tint(Color(white: 0.5))
    }

    private var devices: some View {
        VStack(spacing: 0) {
            if model.isDemo {
                Row("Demo Peak", isConnected ? "Connected" : model.connectionStatus)
            }
            ForEach(model.devices) { device in
                HStack(spacing: 16) {
                    Button { model.connect(to: device) } label: {
                        HStack(spacing: 12) {
                            Text(device.title).lineLimit(1)
                            Spacer(minLength: 12)
                            Text(status(of: device)).foregroundStyle(Color.secondaryText)
                        }
                        .frame(minHeight: 44)
                        .contentShape(.rect)
                    }
                    RowButton("Remove") { removing = device }
                        .accessibilityLabel("Remove \(device.title)")
                }
                .buttonStyle(.plain)
            }
            Button(action: model.showAddDevice) {
                Text("Add a Peak Pro")
                    .frame(maxWidth: .infinity, minHeight: 44, alignment: .leading)
                    .contentShape(.rect)
            }
            .buttonStyle(.plain)
        }
    }

    private func status(of device: SavedPeak) -> String {
        guard device.id == model.current?.id else { return "Connect" }
        switch model.phase {
        case .connected: return "Connected"
        case .connecting, .reconnecting: return model.connectionStatus
        case .idle, .failed: return "Connect"
        }
    }

    private var careSummary: String {
        let care = model.care.log
        if let task = care.due.first { return "\(task.title), due" }
        let left = CareTask.allCases
            .filter { care.interval(for: $0) > 0 }
            .map { care.interval(for: $0) - care.sessionsSince($0) }
            .min()
        guard care.hasDevice, let left else { return "" }
        return left == 1 ? "Due in 1 session" : "Due in \(left) sessions"
    }

    @ViewBuilder private var settingRows: some View {
        if let stealth = settings.stealth {
            Toggle("Stealth", isOn: Binding(get: { stealth }, set: { model.setStealth($0) }))
                .frame(minHeight: 44)
        }
        if let isOn = settings.lanternOn {
            Toggle("Lantern", isOn: Binding(
                get: { isOn },
                set: { $0 ? model.lanternOn(pickedColor?.light(animation: .steady)) : model.lanternOff() }
            ))
            .frame(minHeight: 44)
            ColorPicker("Lantern color", selection: lanternColor, supportsOpacity: false)
                .frame(minHeight: 44)
        }
        if settings.brightness != nil {
            HStack(spacing: 24) {
                Text("Brightness")
                Slider(value: $brightness, in: 0.15...1) {
                    Text("Brightness")
                } onEditingChanged: { isEditing in
                    if !isEditing { model.setBrightness(brightness) }
                }
            }
            .frame(minHeight: 44)
        }
        HStack {
            Text("Ready mode")
            Spacer()
            Picker(
                "Ready mode",
                selection: Binding(get: { settings.readySlot }, set: { model.setReadyProfile($0) })
            ) {
                Text("Off").tag(Int?.none)
                ForEach(model.snapshot.profiles) { Text($0.title).tag(Int?.some($0.slot)) }
            }
            .labelsHidden()
        }
        .frame(minHeight: 44)
        if model.snapshot.canLimitCharge {
            HStack {
                Text("Charge limit")
                Spacer()
                Picker(
                    "Charge limit",
                    selection: Binding(get: { chargeLimit }, set: { model.setChargeLimit($0) })
                ) {
                    ForEach(chargeLimits, id: \.self) { Text($0 == 100 ? "None" : "\($0)%").tag($0) }
                }
                .labelsHidden()
            }
            .frame(minHeight: 44)
        }
    }

    @ViewBuilder private var details: some View {
        if isConnected { connectedDetails }
    }

    private var connectedDetails: some View {
        VStack(spacing: 24) {
            BatteryView(snapshot: model.snapshot)
            VStack(spacing: 0) {
                Row("Chamber", chamber)
                if let dabs = info.totalDabs { Row("Lifetime dabs", dabs.formatted()) }
                Row("Firmware", firmware)
                if let date = info.activated {
                    Row("Activated", date.formatted(date: .abbreviated, time: .omitted))
                }
                if !info.serialNumber.isEmpty { Row("Serial", info.serialNumber) }
                Button {
                    name = info.name
                    isRenaming = true
                } label: {
                    Row("Name", info.name.isEmpty ? "None" : info.name).contentShape(.rect)
                }
                .buttonStyle(.plain)
                .accessibilityHint("Renames the Peak Pro")
            }
            VStack(spacing: 8) {
                Button("Sleep", action: model.sleep).buttonStyle(WideButtonStyle())
                Button("Turn off") { isConfirmingPowerOff = true }.buttonStyle(WideButtonStyle())
                CopyLightsButton(model: model)
                Button(model.isDemo ? "Leave demo" : "Disconnect", action: model.disconnect)
                    .buttonStyle(QuietButtonStyle())
            }
        }
    }

    private var chargeLimit: Int { Int((model.snapshot.chargeLimit ?? 100).rounded()) }

    private var chargeLimits: [Int] { Set(stride(from: 50, through: 100, by: 5)).union([chargeLimit]).sorted() }

    private var lanternColor: Binding<Color> {
        Binding(
            get: { pickedColor ?? settings.lanternColor.map { Color($0) } ?? .white },
            set: { pickedColor = $0 }
        )
    }

    /// Debounced, dragging in the color picker would flood the link.
    private func sendPickedColor() async {
        guard let pickedColor, settings.lanternOn == true else { return }
        do {
            try await Task.sleep(for: .milliseconds(300))
        } catch {
            return
        }
        let color = pickedColor.light(animation: .steady)
        if model.snapshot.settings.lanternOn == true, color != model.snapshot.settings.lanternColor {
            model.lanternOn(color)
        }
    }

    private var chamber: String {
        switch info.chamber {
        case .none: "Not attached"
        case .classic: "Classic"
        case .xl: "3DXL"
        case .threeD: "3D"
        case .unknown: "Unknown"
        }
    }

    private var firmware: String {
        let build = info.firmwareBuild
        guard let letters = info.firmwareLetters else { return build.isEmpty ? "Unknown" : build }
        return build.isEmpty ? letters : "\(letters)-\(build)"
    }
}

private struct CopyLightsButton: View {
    let model: PeakModel
    @State private var isReading = false
    @State private var isCopied = false

    var body: some View {
        Button(isReading ? "Reading lights" : isCopied ? "Light data copied" : "Copy light data") {
            isReading = true
            isCopied = false
            Task {
                if let report = await model.lightReport() {
                    UIPasteboard.general.string = report
                    isCopied = true
                }
                isReading = false
            }
        }
        .buttonStyle(QuietButtonStyle())
        .disabled(isReading)
    }
}
