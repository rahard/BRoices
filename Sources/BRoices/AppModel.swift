import AppKit
import AVFoundation
import Combine
import BRoicesCore
import SwiftUI

// MARK: - Rack slot

/// A plugin loaded into the rack together with the UI-side parameter cache.
@MainActor
final class RackSlot: ObservableObject, Identifiable {
    let id = UUID()
    let info: PluginInfo
    let plugin: VSTPluginInstance

    @Published var bypassed: Bool
    @Published var expanded: Bool
    @Published var values: [UInt32: Double] = [:]
    @Published var displays: [UInt32: String] = [:]

    init(plugin: VSTPluginInstance, bypassed: Bool = false, expanded: Bool = false) {
        self.info = plugin.info
        self.plugin = plugin
        self.bypassed = bypassed
        self.expanded = expanded
        refreshAll()
    }

    /// Parameters that make sense in a generic slider list (no hidden/internal/bypass entries).
    var visibleParameters: [PluginParameter] {
        plugin.parameters.filter { !$0.isHidden && !$0.isProgramChange && !$0.isBypass && !$0.isReadOnly }
    }

    var isInstrumentLike: Bool {
        info.isInstrument || plugin.isInstrument
    }

    var isEffectLike: Bool {
        info.isEffect || plugin.hasAudioInput
    }

    func refreshAll() {
        var newValues: [UInt32: Double] = [:]
        var newDisplays: [UInt32: String] = [:]
        for param in plugin.parameters {
            let value = plugin.parameterValue(id: param.id)
            newValues[param.id] = value
            newDisplays[param.id] = plugin.parameterDisplay(id: param.id, value: value)
        }
        values = newValues
        displays = newDisplays
    }

    /// Pulls parameter values changed by the plugin itself (e.g. from its native editor).
    func syncFromPlugin() {
        var changed = false
        for param in plugin.parameters {
            let value = plugin.parameterValue(id: param.id)
            let previous = values[param.id]
            if previous == nil || abs((previous ?? 0) - value) > 0.0008 {
                values[param.id] = value
                displays[param.id] = plugin.parameterDisplay(id: param.id, value: value)
                changed = true
            }
        }
        if changed { objectWillChange.send() }
    }
}

// MARK: - Small value types

struct Toast: Identifiable, Equatable {
    enum Style { case info, success, error }
    let id = UUID()
    let message: String
    let style: Style

    var symbol: String {
        switch style {
        case .info: return "info.circle.fill"
        case .success: return "checkmark.circle.fill"
        case .error: return "exclamationmark.triangle.fill"
        }
    }

    var tint: Color {
        switch style {
        case .info: return Theme.accent
        case .success: return Theme.green
        case .error: return Theme.danger
        }
    }
}

enum LibraryFilter: String, CaseIterable, Identifiable {
    case effects, all, instruments

    var id: String { rawValue }

    var title: String {
        switch self {
        case .effects: return "Efek"
        case .all: return "Semua"
        case .instruments: return "Instrumen"
        }
    }
}

// MARK: - App model

@MainActor
final class AppModel: ObservableObject {
    // Library
    @Published var library: [PluginInfo] = []
    @Published var libraryErrors: [ScanIssue] = []
    @Published var scannedAt: Date?
    @Published var isScanning = false
    @Published var hasScanCache = false
    @Published var searchText = ""
    @Published var categoryFilter: LibraryFilter = .effects

    // Rack
    @Published var slots: [RackSlot] = []
    @Published var selectedSlotID: UUID?
    @Published var editorSlotIDs: Set<UUID> = []

    // Input device
    @Published var inputDevices: [AudioInputDevice] = []
    @Published var selectedInputUID = ""
    @Published var deviceName = ""
    @Published var sampleRate: Double = 0

    // Headphone monitor
    @Published var monitorDevices: [AudioOutputDevice] = []
    @Published var selectedMonitorUID = ""
    @Published var monitorEnabled = false
    @Published var monitorRunning = false
    @Published var monitorError: String?

    // Master / processing
    @Published var masterGain: Double = 0.8
    /// true = stereo output (L/R independent), false = mono output.
    @Published var stereoOutput: Bool = true
    @Published var audioRunning = false
    @Published var audioError: String?
    @Published var inputRunning = false
    @Published var cpuLoad: Double = 0
    @Published var meter = AudioEngineController.MeterReading()

    // Virtual driver
    @Published var driverInstalled = false
    @Published var driverDevicePresent = false
    @Published var installingDriver = false

    // Feedback
    @Published var toast: Toast?

    let engine = AudioEngineController()
    let editorCoordinator = EditorCoordinator()

    private var tickTimer: Timer?
    private var tickCounter = 0
    private var saveTask: Task<Void, Never>?
    private var toastTask: Task<Void, Never>?
    private var didBootstrap = false
    private var microphoneRequestPending = false
    private var microphoneDeniedHintShown = false
    private var lastDeviceSignature = ""
    private var lastMonitorDeviceSignature = ""

    init() {
        let timer = Timer(timeInterval: 1.0 / 20.0, repeats: true) { [weak self] _ in
            Task { @MainActor [weak self] in self?.tick() }
        }
        RunLoop.main.add(timer, forMode: .common)
        tickTimer = timer
    }

    deinit {
        tickTimer?.invalidate()
        saveTask?.cancel()
        toastTask?.cancel()
    }

    // MARK: Filtering

    var filteredPlugins: [PluginInfo] {
        let query = searchText.trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
        return library.filter { info in
            switch categoryFilter {
            case .all: break
            case .instruments: if !info.isInstrument { return false }
            case .effects: if !info.isEffect { return false }
            }
            guard !query.isEmpty else { return true }
            return info.name.lowercased().contains(query)
                || info.vendor.lowercased().contains(query)
                || info.bundleName.lowercased().contains(query)
                || info.genreText.lowercased().contains(query)
        }
    }

    // MARK: Lifecycle

    /// Loads the cache, restores the session, starts capture and triggers
    /// a background rescan when the cache is missing or stale.
    func bootstrap() {
        guard !didBootstrap else { return }
        didBootstrap = true
        if let cache = PluginScanner.loadCache() {
            applyScan(cache)
            hasScanCache = true
        } else {
            hasScanCache = false
        }
        refreshDriverStatus()
        refreshInputDevices()
        refreshMonitorDevices()
        restoreSession()
        // Request microphone permission first so the audio engine can start.
        ensureMicrophoneAccess { [weak self] granted in
            Task { @MainActor [weak self] in
                guard let self else { return }
                if granted {
                    self.startAudio()
                } else {
                    self.audioRunning = false
                    self.audioError = "Akses mikrofon ditolak. Aktifkan BRoices di System Settings → Privacy & Security → Mikrofon."
                    self.refreshDriverStatus()
                }
                let stale = self.scannedAt.map { Date().timeIntervalSince($0) > 24 * 3600 } ?? true
                if !self.hasScanCache || stale {
                    self.rescan(userInitiated: false)
                }
            }
        }
    }

    func shutdown() {
        saveNow()
        editorCoordinator.closeAll()
        engine.stop()
    }

    // MARK: Scanning

    func applyScan(_ result: ScanResult) {
        library = result.plugins.sorted {
            $0.name.localizedCaseInsensitiveCompare($1.name) == .orderedAscending
        }
        libraryErrors = result.errors
        scannedAt = result.scannedDate
    }

    func rescan(userInitiated: Bool = true) {
        guard !isScanning else { return }
        isScanning = true
        Task { @MainActor [weak self] in
            let outcome: Result<ScanResult, Error> = await Task.detached(priority: .userInitiated) {
                Result { try PluginScanner.scan() }
            }.value
            guard let self else { return }
            self.isScanning = false
            switch outcome {
            case .success(let result):
                self.applyScan(result)
                self.hasScanCache = true
                PluginScanner.saveCache(result)
                if userInitiated {
                    self.showToast("\(result.plugins.count) plugin ditemukan dalam \(String(format: "%.1f", Double(result.durationMs) / 1000)) detik",
                                   style: .success)
                }
            case .failure(let error):
                if userInitiated || !self.hasScanCache {
                    self.showToast(error.localizedDescription, style: .error)
                }
            }
        }
    }

    // MARK: Audio engine

    func startAudio() {
        switch engine.start() {
        case .success:
            audioRunning = true
            audioError = nil
            refreshAudioInfo()
        case .failure(let error):
            audioRunning = false
            audioError = error.errorDescription
        }
        refreshDriverStatus()
    }

    func retryAudio() {
        startAudio()
        if audioRunning { showToast("Pemrosesan audio aktif", style: .success) }
    }

    private func refreshAudioInfo() {
        deviceName = engine.inputDeviceName
        sampleRate = engine.sampleRate
        inputRunning = engine.inputRunning
        monitorRunning = engine.monitorRunning
        let monitorMessage = engine.monitorError
        monitorError = monitorMessage.isEmpty ? nil : monitorMessage
    }

    private func applyChain() {
        let plugins = slots.map(\.plugin)
        let ok = engine.setChain(plugins)
        for (index, slot) in slots.enumerated() {
            engine.setBypass(index: index, bypassed: slot.bypassed)
        }
        if !ok {
            let message = engine.lastChainMessage
            showToast(message.isEmpty ? "Sebagian plugin gagal disiapkan" : message, style: .error)
        }
        audioRunning = engine.isRunning
        inputRunning = engine.inputRunning
    }

    func addPlugin(_ info: PluginInfo, silent: Bool = false) {
        do {
            let plugin = try VSTPluginInstance(info: info)
            let slot = RackSlot(plugin: plugin)
            slots.append(slot)
            selectedSlotID = slot.id
            applyChain()
            if !silent { showToast("\(info.name) ditambahkan ke rantai efek", style: .success) }
            scheduleSave()
        } catch {
            if !silent { showToast(error.localizedDescription, style: .error) }
        }
    }

    func removeSlot(_ slot: RackSlot) {
        guard let index = slots.firstIndex(where: { $0.id == slot.id }) else { return }
        editorCoordinator.close(slotID: slot.id)
        slots.remove(at: index)
        if selectedSlotID == slot.id {
            selectedSlotID = slots.indices.contains(index) ? slots[index].id : slots.last?.id
        }
        applyChain()
        showToast("\(slot.info.name) dihapus dari rantai efek", style: .info)
        scheduleSave()
    }

    func toggleBypass(_ slot: RackSlot) {
        guard let index = slots.firstIndex(where: { $0.id == slot.id }) else { return }
        slot.bypassed.toggle()
        engine.setBypass(index: index, bypassed: slot.bypassed)
        scheduleSave()
    }

    func moveSlot(_ slot: RackSlot, by delta: Int) {
        guard let index = slots.firstIndex(where: { $0.id == slot.id }) else { return }
        let moved = delta < 0 ? RackOrder.moveUp(&slots, at: index) : RackOrder.moveDown(&slots, at: index)
        guard let newIndex = moved else { return }
        engine.setChain(slots.map(\.plugin))
        for (i, item) in slots.enumerated() { engine.setBypass(index: i, bypassed: item.bypassed) }
        selectedSlotID = slots[newIndex].id
        scheduleSave()
    }

    func clearRack() {
        guard !slots.isEmpty else { return }
        editorCoordinator.closeAll()
        slots.removeAll()
        selectedSlotID = nil
        applyChain()
        showToast("Rantai efek dikosongkan", style: .info)
        scheduleSave()
    }

    func openEditor(_ slot: RackSlot) {
        editorCoordinator.open(slot: slot, model: self)
    }

    // MARK: Parameters

    func setParameter(slot: RackSlot, parameter: PluginParameter, value: Double) {
        var clamped = min(max(value, 0.0), 1.0)
        if parameter.stepCount > 0 {
            let steps = Double(parameter.stepCount)
            clamped = (clamped * steps).rounded() / steps
        }
        slot.values[parameter.id] = clamped
        slot.displays[parameter.id] = slot.plugin.parameterDisplay(id: parameter.id, value: clamped)
        engine.setParameter(plugin: slot.plugin, id: parameter.id, value: clamped)
        scheduleSave()
    }

    // MARK: Master

    func setMasterGain(_ value: Double) {
        let clamped = min(max(value, 0.0), 1.5)
        masterGain = clamped
        engine.setMasterGain(clamped)
        scheduleSave()
    }

    func setStereoOutput(_ enabled: Bool) {
        stereoOutput = enabled
        engine.setOutputMode(stereo: enabled)
        scheduleSave()
        showToast(enabled ? "Mode keluaran: Stereo" : "Mode keluaran: Mono", style: .info)
    }

    // MARK: Microphone permission

    /// Runs `completion(true)` once microphone access is granted. Asks macOS
    /// the first time so the user sees the system prompt.
    func ensureMicrophoneAccess(_ completion: @escaping @MainActor (Bool) -> Void) {
        switch AVCaptureDevice.authorizationStatus(for: .audio) {
        case .authorized:
            completion(true)
        case .notDetermined:
            guard !microphoneRequestPending else { return }
            microphoneRequestPending = true
            AVCaptureDevice.requestAccess(for: .audio) { [weak self] granted in
                Task { @MainActor [weak self] in
                    self?.microphoneRequestPending = false
                    if granted {
                        completion(true)
                    } else {
                        self?.presentMicrophoneDenied()
                        completion(false)
                    }
                }
            }
        case .denied, .restricted:
            presentMicrophoneDenied()
            completion(false)
        @unknown default:
            completion(true)
        }
    }

    /// Explains the denial and, on the second attempt, opens the privacy pane.
    private func presentMicrophoneDenied() {
        if microphoneDeniedHintShown {
            openMicrophoneSettings()
            showToast("Membuka System Settings → Privacy & Security → Mikrofon. Aktifkan BRoices, lalu coba lagi.",
                      style: .info)
        } else {
            microphoneDeniedHintShown = true
            showToast("Akses mikrofon ditolak. Izinkan BRoices di System Settings → Privacy & Security → Mikrofon.",
                      style: .error)
        }
    }

    /// Opens the Microphone pane of System Settings.
    func openMicrophoneSettings() {
        guard let url = URL(string: "x-apple.systempreferences:com.apple.preference.security?Privacy_Microphone") else { return }
        NSWorkspace.shared.open(url)
    }

    // MARK: Input devices

    /// Reloads the list of capture devices, excluding BRoices' own virtual input.
    func refreshInputDevices() {
        let devices = AudioDeviceCatalog.inputDevices(excludingUIDs: [DriverStatus.deviceUID])
        let signature = devices.map { "\($0.uid)|\($0.name)|\($0.isDefault ? "1" : "0")" }.joined(separator: "\n")
        if signature != lastDeviceSignature {
            lastDeviceSignature = signature
            inputDevices = devices
        }
        // Drop a saved UID that is no longer plugged in (fall back to system default).
        if !selectedInputUID.isEmpty, !devices.contains(where: { $0.uid == selectedInputUID }) {
            selectedInputUID = ""
        }
    }

    /// Chooses the capture device. `nil` (or an empty UID) follows the system default input.
    func selectInputDevice(_ device: AudioInputDevice?) {
        let uid = device?.uid ?? ""
        let run = { @MainActor [weak self] in
            guard let self else { return }
            let wasRunning = self.engine.isRunning
            if !wasRunning { self.startAudio() }
            switch self.engine.setInputDevice(uid: uid) {
            case .success:
                self.selectedInputUID = uid
                self.refreshAudioInfo()
                self.audioRunning = self.engine.isRunning
                if self.inputRunning {
                    self.audioError = nil
                }
                let label = self.deviceName.isEmpty ? "Input sistem" : self.deviceName
                self.showToast("Mikrofon: \(label)", style: .success)
            case .failure(let error):
                self.audioError = error.localizedDescription
                self.showToast(error.localizedDescription, style: .error)
            }
            self.scheduleSave()
        }
        ensureMicrophoneAccess { granted in
            if granted { run() }
        }
    }

    // MARK: Headphone monitor

    /// Reloads playback devices, excluding BRoices' own virtual device.
    func refreshMonitorDevices() {
        let devices = AudioDeviceCatalog.outputDevices(excludingUIDs: [DriverStatus.deviceUID])
        let signature = devices.map { "\($0.uid)|\($0.name)|\($0.isDefault ? "1" : "0")" }.joined(separator: "\n")
        if signature != lastMonitorDeviceSignature {
            lastMonitorDeviceSignature = signature
            monitorDevices = devices
        }
        // Drop a saved UID whose device is no longer plugged in (fall back to system default).
        if !selectedMonitorUID.isEmpty, !devices.contains(where: { $0.uid == selectedMonitorUID }) {
            selectedMonitorUID = ""
            _ = engine.setMonitorDevice(uid: "")
        }
    }

    func setMonitorEnabled(_ enabled: Bool) {
        monitorEnabled = enabled
        switch engine.setMonitorEnabled(enabled) {
        case .success:
            monitorError = nil
            monitorRunning = engine.monitorRunning
            if enabled {
                let label = monitorDeviceLabel
                showToast("Monitor headphone aktif · \(label)", style: .success)
            } else {
                showToast("Monitor headphone dimatikan", style: .info)
            }
        case .failure(let error):
            monitorEnabled = false
            monitorError = error.localizedDescription
            monitorRunning = false
            showToast(error.localizedDescription, style: .error)
        }
        scheduleSave()
    }

    /// Chooses the monitor output device. `nil` (or an empty UID) follows the system default output.
    func selectMonitorDevice(_ device: AudioOutputDevice?) {
        let uid = device?.uid ?? ""
        switch engine.setMonitorDevice(uid: uid) {
        case .success:
            selectedMonitorUID = uid
            monitorError = nil
            monitorRunning = engine.monitorRunning
            if monitorEnabled {
                showToast("Monitor headphone: \(monitorDeviceLabel)", style: .success)
            }
        case .failure(let error):
            monitorError = error.localizedDescription
            showToast(error.localizedDescription, style: .error)
        }
        scheduleSave()
    }

    private var monitorDeviceLabel: String {
        if let match = monitorDevices.first(where: { $0.uid == selectedMonitorUID }) {
            return match.name
        }
        if let fallback = monitorDevices.first(where: \.isDefault) {
            return fallback.name
        }
        return monitorDevices.isEmpty ? "Tidak ada perangkat" : "Default sistem"
    }

    // MARK: Virtual driver

    func refreshDriverStatus() {
        let installed = DriverStatus.isInstalled
        let present = DriverStatus.isDevicePresent
        if installed != driverInstalled { driverInstalled = installed }
        if present != driverDevicePresent { driverDevicePresent = present }
    }

    /// Copies the bundled HAL driver into `/Library/Audio/Plug-Ins/HAL` and
    /// restarts coreaudiod using the standard macOS authorization prompt.
    func installDriver() {
        guard !installingDriver else { return }
        guard let source = DriverStatus.bundledDriverURL else {
            showToast("Driver BRoices tidak ditemukan di dalam aplikasi. Jalankan scripts/build-app.sh terlebih dahulu.",
                      style: .error)
            return
        }
        installingDriver = true
        let command = DriverStatus.installCommand(source: source.path)
        Task { @MainActor [weak self] in
            let outcome: Result<Void, Error> = await Task.detached(priority: .userInitiated) {
                let script = "do shell script \"\(Self.appleScriptEscaped(command))\" with administrator privileges"
                var errorInfo: NSDictionary?
                NSAppleScript(source: script)?.executeAndReturnError(&errorInfo)
                if let errorInfo {
                    let number = errorInfo[NSAppleScript.errorNumber] as? Int ?? -1
                    if number == -128 { return .success(()) } // user cancelled
                    let message = errorInfo[NSAppleScript.errorMessage] as? String ?? "Pemasangan driver gagal"
                    return .failure(NSError(domain: "BRoices", code: number,
                                            userInfo: [NSLocalizedDescriptionKey: message]))
                }
                return .success(())
            }.value
            guard let self else { return }
            self.installingDriver = false
            switch outcome {
            case .success:
                self.showToast("Driver dipasang. Jika perangkat \"BRoices\" belum muncul, jalankan ulang aplikasi.",
                               style: .success)
                // coreaudiod needs a moment to publish the new device.
                Task { @MainActor [weak self] in
                    try? await Task.sleep(nanoseconds: 1_500_000_000)
                    self?.refreshDriverStatus()
                    self?.refreshInputDevices()
                }
            case .failure(let error):
                self.showToast(error.localizedDescription, style: .error)
            }
        }
    }

    private nonisolated static func appleScriptEscaped(_ text: String) -> String {
        text.replacingOccurrences(of: "\\", with: "\\\\")
            .replacingOccurrences(of: "\"", with: "\\\"")
    }

    // MARK: Toast

    func showToast(_ message: String, style: Toast.Style) {
        toast = Toast(message: message, style: style)
        toastTask?.cancel()
        let delay: UInt64 = style == .error ? 5_500_000_000 : 3_500_000_000
        toastTask = Task { @MainActor [weak self] in
            try? await Task.sleep(nanoseconds: delay)
            guard !Task.isCancelled else { return }
            self?.toast = nil
        }
    }

    // MARK: Periodic updates

    private func tick() {
        tickCounter += 1
        let reading = engine.meter()
        if !metersClose(reading, meter) { meter = reading }
        let load = engine.cpuLoad
        if abs(load - cpuLoad) > 0.002 { cpuLoad = load }
        let running = engine.isRunning
        if running != audioRunning { audioRunning = running }
        let input = engine.inputRunning
        if input != inputRunning { inputRunning = input }
        let monitoring = engine.monitorRunning
        if monitoring != monitorRunning { monitorRunning = monitoring }
        if monitorEnabled && !monitoring && tickCounter % 40 == 0 {
            // The output device may have been unplugged; try to recover.
            if case .success = engine.setMonitorEnabled(true) {
                let message = engine.monitorError
                monitorError = message.isEmpty ? nil : message
                monitorRunning = engine.monitorRunning
            } else {
                let message = engine.monitorError
                monitorError = message.isEmpty ? "Monitor headphone tidak aktif" : message
            }
        }
        if tickCounter % 8 == 0 {
            let name = engine.inputDeviceName
            if !name.isEmpty, name != deviceName { deviceName = name }
            let rate = engine.sampleRate
            if rate > 0, abs(rate - sampleRate) > 0.5 { sampleRate = rate }
        }
        if tickCounter % 4 == 0 {
            for slot in slots where editorSlotIDs.contains(slot.id) {
                slot.syncFromPlugin()
            }
        }
        if tickCounter % 40 == 0 {
            refreshInputDevices()
            refreshMonitorDevices()
            refreshDriverStatus()
        }
    }

    private func metersClose(_ a: AudioEngineController.MeterReading, _ b: AudioEngineController.MeterReading) -> Bool {
        abs(a.peakLeft - b.peakLeft) < 0.002 && abs(a.peakRight - b.peakRight) < 0.002
            && abs(a.rmsLeft - b.rmsLeft) < 0.002 && abs(a.rmsRight - b.rmsRight) < 0.002
    }

    // MARK: Session persistence

    func makeSession() -> SessionFile {
        let chain = slots.map { slot -> SessionSlot in
            let component = slot.plugin.componentState()
            let controller = slot.plugin.controllerState()
            var params: [String: Double] = [:]
            for (id, value) in slot.values { params[String(id)] = value }
            return SessionSlot(
                id: slot.info.id, path: slot.info.path, classUID: slot.info.classUID,
                name: slot.info.name, vendor: slot.info.vendor, version: slot.info.version,
                category: slot.info.category, isInstrument: slot.info.isInstrument,
                isEffect: slot.info.isEffect, bypassed: slot.bypassed,
                componentState: component?.base64String, controllerState: controller?.base64String,
                parameters: params.isEmpty ? nil : params
            )
        }
        return SessionFile(chain: chain, masterGain: masterGain,
                           inputDeviceUID: selectedInputUID.isEmpty ? nil : selectedInputUID,
                           inputDeviceName: deviceName.isEmpty ? nil : deviceName,
                           stereoOutput: stereoOutput,
                           monitorEnabled: monitorEnabled,
                           monitorDeviceUID: selectedMonitorUID.isEmpty ? nil : selectedMonitorUID)
    }

    func restoreSession() {
        guard let session = SessionStore.load() else { return }
        masterGain = min(max(session.masterGain, 0.0), 1.5)
        engine.setMasterGain(masterGain)
        stereoOutput = session.stereoOutput
        engine.setOutputMode(stereo: stereoOutput)

        if let uid = session.monitorDeviceUID, !uid.isEmpty,
           monitorDevices.contains(where: { $0.uid == uid }) {
            selectedMonitorUID = uid
            _ = engine.setMonitorDevice(uid: uid)
        }
        monitorEnabled = session.monitorEnabled
        if monitorEnabled {
            _ = engine.setMonitorEnabled(true)
            monitorRunning = engine.monitorRunning
        }

        if let uid = session.inputDeviceUID, !uid.isEmpty,
           inputDevices.contains(where: { $0.uid == uid }) {
            selectedInputUID = uid
            let result = engine.setInputDevice(uid: uid)
            if case .failure = result {
                // Saved device is gone: fall back to the system default input.
                selectedInputUID = ""
                _ = engine.setInputDevice(uid: "")
            }
        } else if session.inputDeviceUID?.isEmpty == false {
            // Saved device is not plugged in anymore: follow the system default.
            selectedInputUID = ""
            _ = engine.setInputDevice(uid: "")
        }

        var failed: [String] = []
        for stored in session.chain {
            let info = library.first(where: { $0.id == stored.id }) ?? stored.pluginInfo
            do {
                let plugin = try VSTPluginInstance(info: info)
                let component = Data(base64: stored.componentState)
                let controller = Data(base64: stored.controllerState)
                if component != nil || controller != nil {
                    plugin.restore(component: component, controller: controller)
                }
                if let params = stored.parameters {
                    for (key, value) in params {
                        guard let id = UInt32(key), plugin.parameterIndex[id] != nil else { continue }
                        plugin.setParameterLocal(id: id, value: value)
                    }
                }
                let slot = RackSlot(plugin: plugin, bypassed: stored.bypassed)
                slots.append(slot)
            } catch {
                failed.append(stored.name)
            }
        }
        applyChain()
        // Push the stored parameter values through the audio queue so the DSP state
        // matches even when a plugin's controller state does not cover everything.
        for (index, stored) in session.chain.enumerated() where index < slots.count {
            let slot = slots[index]
            if let params = stored.parameters {
                for (key, value) in params {
                    guard let id = UInt32(key), slot.plugin.parameterIndex[id] != nil else { continue }
                    engine.setParameter(plugin: slot.plugin, id: id, value: value)
                }
            }
        }
        if !slots.isEmpty {
            selectedSlotID = slots.first?.id
        }
        if !failed.isEmpty {
            showToast("Tidak dapat memulihkan: \(failed.joined(separator: ", "))", style: .error)
        }
    }

    func scheduleSave() {
        saveTask?.cancel()
        saveTask = Task { @MainActor [weak self] in
            try? await Task.sleep(nanoseconds: 700_000_000)
            guard !Task.isCancelled else { return }
            self?.saveNow()
        }
    }

    func saveNow() {
        guard didBootstrap else { return }
        saveTask?.cancel()
        SessionStore.save(makeSession())
    }
}
