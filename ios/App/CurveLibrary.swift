import Foundation
import Observation
import PuffyKit

/// Stored as `curves.json`, in the same format the web app uses.
@MainActor @Observable
final class CurveLibrary {
    private(set) var curves: [HeatCurve] = []
    var selectedID: String? = UserDefaults.standard.string(forKey: "selectedCurve") {
        didSet { UserDefaults.standard.set(selectedID, forKey: "selectedCurve") }
    }

    let file = URL.applicationSupportDirectory.appending(path: "curves.json")

    init() {
        if let data = try? Data(contentsOf: file) {
            do {
                curves = try HeatCurve.decode(data).curves
            } catch {
                // Set an unreadable file aside instead of overwriting it.
                let copy = file.deletingLastPathComponent().appending(path: "curves-unreadable.json")
                try? FileManager.default.removeItem(at: copy)
                try? FileManager.default.moveItem(at: file, to: copy)
                curves = Self.examples
            }
        } else {
            curves = Self.examples
        }
        if selected == nil { selectedID = curves.first?.id }
        try? write(curves)
    }

    var selected: HeatCurve? { curves.first { $0.id == selectedID } }

    func save(_ curve: HeatCurve) throws {
        var next = curves
        if let index = next.firstIndex(where: { $0.id == curve.id }) {
            next[index] = curve
        } else {
            next.append(curve)
        }
        try write(next)
        curves = next
        selectedID = curve.id
    }

    func delete(_ curve: HeatCurve) throws {
        let next = curves.filter { $0.id != curve.id }
        try write(next)
        curves = next
        if selected == nil { selectedID = next.first?.id }
    }

    /// Skips duplicates and returns a message for the user.
    func importCurves(from url: URL) throws -> String {
        let hasAccess = url.startAccessingSecurityScopedResource()
        defer { if hasAccess { url.stopAccessingSecurityScopedResource() } }
        let (found, adjusted) = try HeatCurve.decode(Data(contentsOf: url))

        var next = curves
        for curve in found where !next.contains(where: { $0.name == curve.name && $0.points == curve.points }) {
            let isTaken = next.contains { $0.id == curve.id }
            next.append(isTaken ? HeatCurve(name: curve.name, details: curve.details, points: curve.points) : curve)
        }
        let added = next.count - curves.count
        try write(next)
        curves = next
        if selected == nil { selectedID = next.first?.id }

        if added == 0 { return "No new curves in that file." }
        let result = added == 1 ? "Added 1 curve." : "Added \(added) curves."
        return adjusted == 0 ? result : "\(result) Some were changed to fit Puffy's temperature and time limits."
    }

    private func write(_ curves: [HeatCurve]) throws {
        try FileManager.default.createDirectory(at: file.deletingLastPathComponent(), withIntermediateDirectories: true)
        try HeatCurve.encode(curves).write(to: file, options: .atomic)
    }

    static func blank() -> HeatCurve {
        HeatCurve(name: "", points: [
            .init(seconds: 0, fahrenheit: 500),
            .init(seconds: 30, fahrenheit: 480),
            .init(seconds: 60, fahrenheit: 450),
        ])
    }

    private static let examples = [
        HeatCurve(id: "puffy-cool-down", name: "Cool down", points: [
            .init(seconds: 0, fahrenheit: 520), .init(seconds: 50, fahrenheit: 430),
        ]),
        HeatCurve(id: "puffy-two-steps", name: "Two steps", points: [
            .init(seconds: 0, fahrenheit: 510), .init(seconds: 20, fahrenheit: 510),
            .init(seconds: 25, fahrenheit: 460), .init(seconds: 55, fahrenheit: 460),
        ]),
        HeatCurve(id: "puffy-warm-finish", name: "Warm finish", points: [
            .init(seconds: 0, fahrenheit: 460), .init(seconds: 35, fahrenheit: 460),
            .init(seconds: 45, fahrenheit: 510), .init(seconds: 55, fahrenheit: 510),
        ]),
    ]
}
