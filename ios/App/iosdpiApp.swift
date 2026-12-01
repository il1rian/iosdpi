import SwiftUI

@main
struct iosdpiApp: App {
    @StateObject private var model = AppModel()
    @Environment(\.scenePhase) private var scenePhase

    var body: some Scene {
        WindowGroup {
            ContentView(model: model)
                .onChangeCompat(of: scenePhase) { phase in
                    model.handleScenePhase(phase)
                }
        }
    }
}
