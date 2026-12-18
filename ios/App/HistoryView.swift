import Charts
import PuffyKit
import SwiftUI

struct HistoryView: View {
    let model: PeakModel

    @AppStorage("historyPeriod") private var period = HistoryPeriod.week
    @State private var selectedDate: Date?
    @State private var opened: SessionRecord?
    @State private var isConfirmingClear = false
    @Environment(\.horizontalSizeClass) private var width

    private var store: HistoryStore { model.history }

    var body: some View {
        Group {
            if store.history.records.isEmpty {
                VStack(spacing: 12) {
                    if model.logSync == .none { Text("No sessions yet").foregroundStyle(Color.secondaryText) }
                    SyncStatus(model: model).frame(maxWidth: 280)
                }
                .padding(24)
                .frame(maxWidth: .infinity, maxHeight: .infinity)
            } else {
                content(HistoryMetrics(store.history, period: period))
            }
        }
        .sheet(item: $opened) { record in
            SessionDetail(model: model, record: record, background: .sheet(width))
        }
        .confirmationDialog(
            "Clear the history?", isPresented: $isConfirmingClear, titleVisibility: .visible
        ) {
            Button("Clear", role: .destructive, action: store.clear)
        } message: {
            Text("This removes every session from this iPhone. The Peak Pro keeps its lifetime count.")
        }
    }

    private func content(_ metrics: HistoryMetrics) -> some View {
        FoldLayout(compactShare: 0.5) {
            VStack(alignment: .leading, spacing: 16) {
                Picker("Period", selection: $period) {
                    Text("Week").tag(HistoryPeriod.week)
                    Text("Month").tag(HistoryPeriod.month)
                    Text("Year").tag(HistoryPeriod.year)
                }
                .pickerStyle(.segmented)
                headline(metrics)
                chart(metrics).frame(maxHeight: 280)
            }
            .padding(24)
            .onChange(of: period) { selectedDate = nil }
        } second: {
            ScrollView {
                LazyVStack(spacing: 0) {
                    SyncStatus(model: model).padding(.bottom, 4)
                    averages(metrics)
                    sessions
                    actions
                }
                .padding(.horizontal, 24)
                .padding(.vertical, 12)
            }
        }
    }

    // MARK: Chart

    private func headline(_ metrics: HistoryMetrics) -> some View {
        let bar = selectedBar(metrics)
        let perDay = metrics.perDay.formatted(.number.precision(.fractionLength(0...1)))
        let day: Date.FormatStyle = period == .year
            ? .dateTime.month(.wide).year() : .dateTime.weekday(.wide).day().month(.abbreviated)
        return VStack(alignment: .leading, spacing: 2) {
            Text(sessionCount(bar?.count ?? metrics.count)).font(.largeTitle.weight(.light))
            Text(bar.map { $0.date.formatted(day) } ?? "\(perDay) a day")
                .foregroundStyle(Color.secondaryText)
        }
        .monospacedDigit()
        .accessibilityElement(children: .combine)
    }

    private func chart(_ metrics: HistoryMetrics) -> some View {
        let unit: Calendar.Component = period == .year ? .month : .day
        let selected = selectedBar(metrics)
        return Chart(metrics.bars) { bar in
            BarMark(
                x: .value("Date", bar.date, unit: unit), y: .value("Sessions", bar.count), width: .ratio(0.6)
            )
            .cornerRadius(2)
            .foregroundStyle(.white.opacity(selected == nil || selected == bar ? 1 : 0.38))
            .accessibilityLabel(bar.date.formatted(date: .abbreviated, time: .omitted))
            .accessibilityValue(sessionCount(bar.count))
        }
        .chartXSelection(value: $selectedDate)
        .chartYAxis {
            AxisMarks(values: .automatic(desiredCount: 3)) { value in
                // Whole numbers only.
                if let count = value.as(Double.self), count == count.rounded() {
                    AxisGridLine().foregroundStyle(.white.opacity(0.12))
                    AxisValueLabel { Text("\(Int(count))").foregroundStyle(Color.secondaryText) }
                }
            }
        }
        .chartXAxis {
            switch period {
            case .week:
                AxisMarks(values: .stride(by: .day)) { _ in
                    AxisValueLabel(format: .dateTime.weekday(.abbreviated), centered: true)
                        .foregroundStyle(Color.secondaryText)
                }
            case .month:
                AxisMarks(values: .stride(by: .day, count: 7)) { _ in
                    AxisValueLabel(format: .dateTime.day().month(.abbreviated))
                        .foregroundStyle(Color.secondaryText)
                }
            case .year:
                AxisMarks(values: .stride(by: .month)) { _ in
                    AxisValueLabel(format: .dateTime.month(.narrow), centered: true)
                        .foregroundStyle(Color.secondaryText)
                }
            }
        }
    }

    private func selectedBar(_ metrics: HistoryMetrics) -> HistoryMetrics.Bar? {
        selectedDate.flatMap { date in metrics.bars.last { $0.date <= date } }
    }

    private func sessionCount(_ count: Int) -> String { count == 1 ? "1 session" : "\(count) sessions" }

    // MARK: List

    private func averages(_ metrics: HistoryMetrics) -> some View {
        VStack(spacing: 0) {
            if let name = metrics.mostUsed { Row("Most used", name) }
            if let celsius = metrics.averageCelsius { Row("Average temperature", model.temperature(celsius)) }
            if let seconds = metrics.averageHeatUp { Row("Average heat-up", "\(Int(seconds.rounded())) s") }
        }
        .padding(.bottom, 16)
    }

    private var sessions: some View {
        let records = store.history.records
        return ForEach(Array(records.enumerated()), id: \.element.id) { index, record in
            if index == 0 || !Calendar.current.isDate(records[index - 1].date, inSameDayAs: record.date) {
                Text(record.date.formatted(.dateTime.weekday(.wide).day().month(.abbreviated)))
                    .font(.subheadline)
                    .foregroundStyle(Color.secondaryText)
                    .frame(maxWidth: .infinity, alignment: .leading)
                    .padding(.top, 16)
                    .accessibilityAddTraits(.isHeader)
            }
            Button { opened = record } label: {
                HStack(spacing: 12) {
                    Text(record.name).lineLimit(1)
                    Spacer(minLength: 12)
                    if let celsius = record.celsius { Text(model.temperature(celsius)) }
                    Text(record.date.formatted(date: .omitted, time: .shortened))
                        .foregroundStyle(Color.secondaryText)
                        .frame(minWidth: 72, alignment: .trailing)
                }
                .monospacedDigit()
                .frame(minHeight: 44)
                .contentShape(.rect)
            }
            .buttonStyle(.plain)
        }
    }

    private var actions: some View {
        HStack(spacing: 0) {
            if let file = store.file { ShareLink("Export", item: file).labelStyle(.titleOnly) }
            Button("Clear") { isConfirmingClear = true }
        }
        .buttonStyle(QuietButtonStyle())
        .padding(.vertical, 12)
    }
}

private struct SyncStatus: View {
    let model: PeakModel

    private var last: SessionHistory.Sync? { model.history.history.lastSync }

    var body: some View {
        if let text {
            VStack(spacing: 8) {
                HStack {
                    Text(text)
                    Spacer(minLength: 16)
                    if let percent { Text(percent).monospacedDigit() }
                }
                .font(.subheadline)
                .foregroundStyle(Color.secondaryText)
                if model.logSync == .reading {
                    ProgressView(value: last?.progress ?? 0).tint(.white)
                }
            }
            .frame(minHeight: 44)
            .accessibilityElement(children: .combine)
        }
    }

    private var text: String? {
        switch model.logSync {
        case .reading: return "Syncing from the Peak Pro"
        case .waitingForSession: return "Sync continues after the session"
        case .none:
            guard let last else { return nil }
            if last.isComplete {
                return "Synced \(last.date.formatted(date: .abbreviated, time: .shortened))"
            }
            return model.phase == .connected ? "Sync interrupted" : "Sync continues once connected"
        }
    }

    private var percent: String? {
        guard let last, !last.isComplete else { return nil }
        return last.progress.formatted(.percent.precision(.fractionLength(0)))
    }
}

private struct SessionDetail: View {
    let model: PeakModel
    let record: SessionRecord
    let background: Color
    @Environment(\.dismiss) private var dismiss

    var body: some View {
        NavigationStack {
            ScrollView {
                VStack(alignment: .leading, spacing: 24) {
                    if record.samples.count > 1 {
                        CurvePlot(
                            curve: plan,
                            samples: record.samples.map {
                                CurveSample(
                                    seconds: $0.seconds,
                                    fahrenheit: Double(Temperature.fahrenheit(celsius: $0.celsius))
                                )
                            }
                        )
                        .frame(height: 220)
                    }
                    VStack(spacing: 0) {
                        Row("Date", record.date.formatted(date: .abbreviated, time: .shortened))
                        if let celsius = record.celsius { Row("Temperature", model.temperature(celsius)) }
                        if let hottest = record.samples.map(\.celsius).max() {
                            Row("Hottest reading", model.temperature(hottest))
                        }
                        if let seconds = record.heatUpSeconds { Row("Heat-up", "\(Int(seconds.rounded())) s") }
                        if let seconds = record.seconds { Row("Time hot", "\(Int(seconds.rounded())) s") }
                    }
                    if record.samples.count < 2 {
                        Text("From the Peak Pro's log. Puffy wasn't connected, so there's no temperature line.")
                            .foregroundStyle(Color.secondaryText)
                    }
                }
                .padding(24)
            }
            .background(background)
            .navigationTitle(record.name)
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .confirmationAction) {
                    Button("Done") { dismiss() }
                }
            }
        }
        .presentationBackground(background)
        .tint(.white)
    }

    private var plan: HeatCurve {
        if let points = record.curve, points.count > 1 { return HeatCurve(name: record.name, points: points) }
        let fahrenheit = Double(Temperature.fahrenheit(celsius: record.celsius ?? 0))
        let end = max(record.seconds ?? 0, record.samples.last?.seconds ?? 0)
        return HeatCurve(name: record.name, points: [
            .init(seconds: 0, fahrenheit: fahrenheit), .init(seconds: end, fahrenheit: fahrenheit),
        ])
    }
}
