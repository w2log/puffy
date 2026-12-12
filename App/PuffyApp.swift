import SwiftUI
import UserNotifications

@main
struct PuffyApp: App {
    @State private var model: PeakModel
    @State private var library = CurveLibrary()
    @State private var wasInBackground = true
    /// The notification center only keeps a weak reference.
    private static let notifications = NotificationDelegate()
    @Environment(\.scenePhase) private var scenePhase

    init() {
        let model = PeakModel()
        _model = State(initialValue: model)
        Self.notifications.openCare = { if !model.isInSession { model.sheet = .care } }
        UNUserNotificationCenter.current().delegate = Self.notifications
        StopSessionIntent.stop = { await model.stopFromActivity() }
        AddTimeIntent.addTime = { await model.addTimeFromActivity() }
        RestartSessionIntent.restart = { await model.restartFromActivity() }
    }

    var body: some Scene {
        WindowGroup {
            RootView(model: model, library: library)
                .preferredColorScheme(.dark)
                .onChange(of: scenePhase, initial: true) { _, scene in
                    if scene == .background {
                        wasInBackground = true
                        model.setInBackground(true)
                    } else if scene == .active {
                        model.setInBackground(false)
                    }
                    guard scene == .active, wasInBackground else { return }
                    wasInBackground = false
                    // `-demo YES` launches straight into the demo.
                    if model.phase == .idle, UserDefaults.standard.bool(forKey: "demo") {
                        model.connectDemo()
                    } else {
                        model.resume()
                    }
                }
        }
    }
}
