import PuffyKit
import SwiftUI
import UIKit

extension Color {
    static let secondaryText = Color.white.opacity(0.6)
    static let surface = Color(white: 0.1)
    static let stop = Color(red: 1, green: 0.27, blue: 0.23)

    /// Sheets float on wide screens, where black on black would have no edge.
    static func sheet(_ width: UserInterfaceSizeClass?) -> Color { width == .regular ? .surface : .black }

    init(_ light: LightColor) {
        self.init(
            red: Double(light.red) / 255, green: Double(light.green) / 255, blue: Double(light.blue) / 255
        )
    }

    static func accent(_ light: LightColor?) -> Color {
        guard let light else { return .white }
        return Color(light.readableOnBlack())
    }

    func light(animation: LightColor.Animation) -> LightColor {
        var red: CGFloat = 0
        var green: CGFloat = 0
        var blue: CGFloat = 0
        UIColor(self).getRed(&red, green: &green, blue: &blue, alpha: nil)
        func byte(_ value: CGFloat) -> UInt8 { UInt8((min(1, max(0, value)) * 255).rounded()) }
        return LightColor(red: byte(red), green: byte(green), blue: byte(blue), animation: animation)
    }
}

extension Binding {
    /// For alerts and dialogs that show while there is a value.
    @MainActor
    func isPresent<Wrapped: Sendable>() -> Binding<Bool> where Value == Wrapped? {
        Binding<Bool>(
            get: { wrappedValue != nil },
            set: { if !$0 { wrappedValue = nil } }
        )
    }
}

struct WideButtonStyle: ButtonStyle {
    var background = Color.surface
    var foreground = Color.white

    func makeBody(configuration: Configuration) -> some View {
        WideButton(configuration: configuration, background: background, foreground: foreground)
    }

    private struct WideButton: View {
        let configuration: ButtonStyleConfiguration
        let background: Color
        let foreground: Color
        @Environment(\.isEnabled) private var isEnabled

        var body: some View {
            configuration.label
                .font(.body.weight(.medium))
                .foregroundStyle(foreground)
                .frame(maxWidth: .infinity, minHeight: 52)
                .background(background, in: .capsule)
                .contentShape(.capsule)
                .opacity(isEnabled ? (configuration.isPressed ? 0.7 : 1) : 0.38)
        }
    }
}

struct QuietButtonStyle: ButtonStyle {
    func makeBody(configuration: Configuration) -> some View {
        configuration.label
            .foregroundStyle(.white.opacity(configuration.isPressed ? 0.38 : 0.6))
            .frame(maxWidth: .infinity, minHeight: 44)
            .contentShape(.rect)
    }
}

struct Row: View {
    let label: String
    let value: String

    init(_ label: String, _ value: String) {
        self.label = label
        self.value = value
    }

    var body: some View {
        HStack(alignment: .firstTextBaseline) {
            Text(label).foregroundStyle(Color.secondaryText)
            Spacer(minLength: 16)
            Text(value).monospacedDigit().multilineTextAlignment(.trailing)
        }
        .frame(minHeight: 44)
        .accessibilityElement(children: .combine)
    }
}

struct RowButton: View {
    let title: String
    let action: () -> Void

    init(_ title: String, action: @escaping () -> Void) {
        self.title = title
        self.action = action
    }

    var body: some View {
        Button(action: action) {
            Text(title)
                .foregroundStyle(Color.secondaryText)
                .frame(minWidth: 44, minHeight: 44)
                .contentShape(.rect)
        }
    }
}

/// Two areas, side by side or stacked, that keep clear of the fold on an iPhone Duo.
struct FoldLayout<First: View, Second: View>: View {
    /// Share of the height for `first` on a normal portrait screen.
    let compactShare: CGFloat
    let first: First
    let second: Second

    @Environment(\.horizontalSizeClass) private var width
    @Environment(\.verticalSizeClass) private var height

    init(
        compactShare: CGFloat = 0.5,
        @ViewBuilder first: () -> First,
        @ViewBuilder second: () -> Second
    ) {
        self.compactShare = compactShare
        self.first = first()
        self.second = second()
    }

    var body: some View {
        GeometryReader { area in
            // The fold is in the middle of the screen, not of the safe area.
            let insets = area.safeAreaInsets
            let screenWidth = area.size.width + insets.leading + insets.trailing
            let screenHeight = area.size.height + insets.top + insets.bottom
            let isSplit = width == .regular || height == .compact
            let isSideBySide = isSplit && screenWidth > screenHeight
            let layout = isSideBySide
                ? AnyLayout(HStackLayout(spacing: 0))
                : AnyLayout(VStackLayout(spacing: 0))
            let firstHeight = isSplit ? screenHeight / 2 - insets.top : area.size.height * compactShare

            layout {
                first
                    .frame(maxWidth: .infinity, maxHeight: .infinity)
                    .frame(
                        width: isSideBySide ? max(0, screenWidth / 2 - insets.leading) : nil,
                        height: isSideBySide ? nil : max(0, firstHeight)
                    )
                second
                    .frame(maxWidth: .infinity, maxHeight: .infinity)
            }
        }
    }
}
