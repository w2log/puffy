import PuffyKit
import SwiftUI

struct RootView: View {
    @Bindable var model: PeakModel
    let library: CurveLibrary
    /// Lives here because the tabs go away during a session.
    @State private var tab = Tab.home

    @Environment(\.horizontalSizeClass) private var width

    private enum Tab { case home, profiles, curves, history, device }

    var body: some View {
        ZStack {
            Color.black.ignoresSafeArea()
            if model.hasLostSession {
                OfflineView(model: model)
            } else if model.devices.isEmpty, !model.isDemo || model.phase == .idle {
                WelcomeView(model: model)
            } else if model.phase == .connected, model.isInSession {
                SessionView(model: model)
            } else {
                TabView(selection: $tab) {
                    homeTab
                        .tabItem { Label("Home", systemImage: "house") }
                        .tag(Tab.home)
                    ProfilesView(model: model)
                        .tabItem { Label("Profiles", systemImage: "flame") }
                        .tag(Tab.profiles)
                    CurvesView(model: model, library: library)
                        .tabItem { Label("Curves", systemImage: "chart.xyaxis.line") }
                        .tag(Tab.curves)
                    HistoryView(model: model)
                        .tabItem { Label("History", systemImage: "calendar") }
                        .tag(Tab.history)
                    DeviceView(model: model)
                        .tabItem { Label("Device", systemImage: "slider.horizontal.3") }
                        .tag(Tab.device)
                }
                .tint(.white)
            }
        }
        .foregroundStyle(.white)
        .animation(.easeInOut(duration: 0.25), value: model.phase)
        .sheet(item: $model.sheet) { sheet in
            switch sheet {
            case .addDevice: AddDeviceView(model: model, background: .sheet(width))
            case .care: CareView(model: model, background: .sheet(width))
            }
        }
        .onChange(of: model.isInSession || model.hasLostSession) { _, isHeating in
            // Nothing may cover Stop.
            if isHeating { model.sheet = nil }
        }
        .alert("Cleaning is done", isPresented: $model.isCleaningDone) {
            Button("Mark as cleaned") { model.care.markDone(.wipe) }
            Button("Not yet", role: .cancel) {}
        } message: {
            Text("Let the chamber cool until it's just warm, then wipe it out with a dry cotton swab.")
        }
        .sensoryFeedback(trigger: model.snapshot.state) { old, new in
            if new == .active { return .success }
            return old.isHeating && !new.isHeating ? .impact : nil
        }
        .alert(model.message ?? "", isPresented: $model.message.isPresent()) {
            Button("OK") {}
        }
    }

    @ViewBuilder private var homeTab: some View {
        if model.phase == .connected {
            ReadyView(model: model)
        } else {
            OfflineView(model: model)
        }
    }
}
