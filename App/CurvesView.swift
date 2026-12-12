import PuffyKit
import SwiftUI
import UniformTypeIdentifiers

struct CurvesView: View {
    let model: PeakModel
    @Bindable var library: CurveLibrary

    @State private var editing: HeatCurve?
    @State private var isImporting = false
    @State private var message: String?
    @Environment(\.horizontalSizeClass) private var width

    var body: some View {
        FoldLayout(compactShare: 0.4) {
            selectedCurve
        } second: {
            ScrollView {
                VStack(spacing: 0) {
                    if let fault = model.faultMessage {
                        Text(fault)
                            .foregroundStyle(Color.stop)
                            .frame(maxWidth: .infinity, alignment: .leading)
                            .padding(.bottom, 12)
                    }
                    ForEach(library.curves) { row($0) }
                    fileActions
                }
                .padding(.horizontal, 24)
                .padding(.top, 24)
            }
            .scrollBounceBehavior(.basedOnSize)
            .safeAreaInset(edge: .bottom) {
                Button("Start") {
                    if let curve = library.selected { model.start(curve) }
                }
                .buttonStyle(WideButtonStyle(background: .white, foreground: .black))
                .disabled(library.selected == nil || model.phase != .connected)
                .padding(.horizontal, 24)
                .padding(.vertical, 12)
                .background(.black)
            }
        }
        .sheet(item: $editing) { curve in
            CurveEditor(model: model, library: library, curve: curve, background: .sheet(width))
        }
        .fileImporter(isPresented: $isImporting, allowedContentTypes: [.json]) { result in
            do {
                message = try library.importCurves(from: result.get())
            } catch {
                message = "That file has no curves Puffy can read."
            }
        }
        .alert(message ?? "", isPresented: $message.isPresent()) {
            Button("OK") {}
        }
    }

    @ViewBuilder private var selectedCurve: some View {
        if let curve = library.selected {
            VStack(alignment: .leading, spacing: 16) {
                CurvePlot(curve: curve, samples: model.lastRun == curve ? model.samples : [])
                    .frame(maxHeight: 260)
                Text(summary(curve))
                    .foregroundStyle(Color.secondaryText)
                    .monospacedDigit()
            }
            .padding(24)
        } else {
            Text("No curves")
                .foregroundStyle(Color.secondaryText)
        }
    }

    private func row(_ curve: HeatCurve) -> some View {
        let isSelected = curve.id == library.selectedID
        return HStack(spacing: 16) {
            Button { library.selectedID = curve.id } label: {
                HStack(spacing: 12) {
                    Circle()
                        .fill(isSelected ? Color.white : Color.clear)
                        .frame(width: 8, height: 8)
                    Text(curve.title).lineLimit(1)
                    Spacer(minLength: 12)
                    Text("\(Int(curve.seconds.rounded())) s").monospacedDigit()
                }
                .foregroundStyle(isSelected ? Color.white : Color.secondaryText)
                .frame(minHeight: 44)
                .contentShape(.rect)
            }
            .accessibilityAddTraits(isSelected ? .isSelected : [])
            .accessibilityHint(summary(curve))
            RowButton("Edit") { editing = curve }
                .accessibilityLabel("Edit \(curve.title)")
        }
        .buttonStyle(.plain)
    }

    private var fileActions: some View {
        HStack(spacing: 0) {
            Button("New") { editing = CurveLibrary.blank() }
            Button("Import") { isImporting = true }
            ShareLink("Export", item: library.file)
                .labelStyle(.titleOnly)
                .disabled(library.curves.isEmpty)
        }
        .buttonStyle(QuietButtonStyle())
        .padding(.vertical, 12)
    }

    /// e.g. "520° to 430°, 50 s"
    private func summary(_ curve: HeatCurve) -> String {
        let temperatures = curve.points.map(\.fahrenheit)
        guard let first = temperatures.first, let last = temperatures.last else { return "" }
        let start = model.temperature(fahrenheit: first)
        let end = model.temperature(fahrenheit: last)
        return "\(start) to \(end), \(Int(curve.seconds.rounded())) s"
    }
}

extension HeatCurve {
    var title: String { name.isEmpty ? "Untitled" : name }
}
