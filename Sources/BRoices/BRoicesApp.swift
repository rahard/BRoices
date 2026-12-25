import AppKit
import BRoicesCore
import SwiftUI

@main
struct BRoicesApp: App {
    @NSApplicationDelegateAdaptor(AppDelegate.self) private var appDelegate

    /// Shared so menu commands and the UI all talk to the same model.
    static let model = AppModel()

    var body: some Scene {
        WindowGroup("BRoices") {
            ContentView(model: BRoicesApp.model)
                .frame(minWidth: 1020, minHeight: 640)
        }
        .defaultSize(width: 1280, height: 800)
        .windowStyle(.titleBar)
        .windowToolbarStyle(.unified(showsTitle: true))
        .commands {
            CommandGroup(replacing: .newItem) { }
            CommandMenu("BRoices") {
                Button("Pindai Ulang Plugin VST3") { BRoicesApp.model.rescan() }
                    .keyboardShortcut("r", modifiers: .command)
                Divider()
                Button("Segarkan Perangkat Masukan") { BRoicesApp.model.refreshInputDevices() }
                    .keyboardShortcut("d", modifiers: .command)
                Button(BRoicesApp.model.monitorEnabled ? "Matikan Monitor Headphone" : "Aktifkan Monitor Headphone") {
                    BRoicesApp.model.setMonitorEnabled(!BRoicesApp.model.monitorEnabled)
                }
                    .keyboardShortcut("h", modifiers: [.command, .shift])
                Button("Pasang Driver BRoices ke Sistem…") { BRoicesApp.model.installDriver() }
                Divider()
                Button("Buka Pengaturan Mikrofon…") { BRoicesApp.model.openMicrophoneSettings() }
                Button("Kosongkan Rantai Efek") { BRoicesApp.model.clearRack() }
            }
        }
    }
}

final class AppDelegate: NSObject, NSApplicationDelegate {
    func applicationDidFinishLaunching(_ notification: Notification) {
        NSApp.setActivationPolicy(.regular)
        NSApp.activate(ignoringOtherApps: true)
        BRoicesApp.model.bootstrap()
    }

    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool {
        true
    }

    func applicationWillTerminate(_ notification: Notification) {
        BRoicesApp.model.shutdown()
    }
}
