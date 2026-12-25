import CVST3
import Foundation

// MARK: - Errors

public enum BRoicesError: LocalizedError, Equatable {
    case plugin(String)
    case engine(String)
    case scan(String)
    case file(String)

    public var errorDescription: String? {
        switch self {
        case .plugin(let message): return message
        case .engine(let message): return message
        case .scan(let message): return message
        case .file(let message): return message
        }
    }
}

// MARK: - Scanner model

public struct ScanIssue: Codable, Hashable {
    public var path: String
    public var message: String

    public init(path: String, message: String) {
        self.path = path
        self.message = message
    }
}

public struct ScanResult: Codable, Equatable {
    /// Seconds since 1970.
    public var scannedAt: Double
    public var durationMs: Int
    public var plugins: [PluginInfo]
    public var errors: [ScanIssue]

    public var scannedDate: Date { Date(timeIntervalSince1970: scannedAt) }
    public var effectCount: Int { plugins.filter(\.isEffect).count }
    public var instrumentCount: Int { plugins.filter(\.isInstrument).count }
}

public struct PluginInfo: Codable, Identifiable, Hashable {
    /// `path#classUID`
    public var id: String
    public var name: String
    public var vendor: String
    public var version: String
    public var category: String
    public var subCategories: [String]
    public var path: String
    public var classUID: String
    public var bundleName: String
    public var sdkVersion: String
    public var modified: Double
    public var isInstrument: Bool
    public var isEffect: Bool

    public init(id: String, name: String, vendor: String, version: String, category: String,
                subCategories: [String], path: String, classUID: String, bundleName: String,
                sdkVersion: String = "", modified: Double = 0, isInstrument: Bool, isEffect: Bool) {
        self.id = id
        self.name = name
        self.vendor = vendor
        self.version = version
        self.category = category
        self.subCategories = subCategories
        self.path = path
        self.classUID = classUID
        self.bundleName = bundleName
        self.sdkVersion = sdkVersion
        self.modified = modified
        self.isInstrument = isInstrument
        self.isEffect = isEffect
    }

    enum CodingKeys: String, CodingKey {
        case id, name, vendor, version, category, subCategories, path, classUID
        case bundleName, sdkVersion, modified, isInstrument, isEffect
    }

    public init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        id = try c.decode(String.self, forKey: .id)
        name = try c.decode(String.self, forKey: .name)
        vendor = try c.decodeIfPresent(String.self, forKey: .vendor) ?? ""
        version = try c.decodeIfPresent(String.self, forKey: .version) ?? ""
        category = try c.decodeIfPresent(String.self, forKey: .category) ?? "Effect"
        subCategories = try c.decodeIfPresent([String].self, forKey: .subCategories) ?? []
        path = try c.decode(String.self, forKey: .path)
        classUID = try c.decode(String.self, forKey: .classUID)
        bundleName = try c.decodeIfPresent(String.self, forKey: .bundleName) ?? ""
        sdkVersion = try c.decodeIfPresent(String.self, forKey: .sdkVersion) ?? ""
        modified = try c.decodeIfPresent(Double.self, forKey: .modified) ?? 0
        isInstrument = try c.decodeIfPresent(Bool.self, forKey: .isInstrument) ?? false
        isEffect = try c.decodeIfPresent(Bool.self, forKey: .isEffect) ?? true
    }

    public var subtitle: String {
        if vendor.isEmpty { return version.isEmpty ? category : version }
        if version.isEmpty { return vendor }
        return "\(vendor) · \(version)"
    }

    /// A couple of representative sub categories, e.g. "Reverb, Modulation".
    public var genreText: String {
        let filtered = subCategories.filter {
            let lower = $0.lowercased()
            return lower != "fx" && lower != "instrument" && lower != "effect" && lower != "synth"
        }
        return filtered.prefix(3).joined(separator: ", ")
    }

    public var symbolName: String {
        if isInstrument && !isEffect { return "pianokeys" }
        if isInstrument && isEffect { return "waveform.badge.plus" }
        return "slider.horizontal.3"
    }
}

// MARK: - Parameters

public struct PluginParameter: Identifiable, Hashable {
    public let id: UInt32
    public let index: Int
    public let title: String
    public let units: String
    public let defaultValue: Double
    public let stepCount: Int
    public let flags: Int32

    /// VST3 `ParameterInfo::ParameterFlags`.
    public var isReadOnly: Bool { flags & (1 << 1) != 0 }
    public var isList: Bool { flags & (1 << 3) != 0 }
    public var isHidden: Bool { flags & (1 << 4) != 0 }
    public var isProgramChange: Bool { flags & (1 << 15) != 0 }
    public var isBypass: Bool { flags & (1 << 16) != 0 }
    public var isAutomatable: Bool { flags & (1 << 0) != 0 }
}

// MARK: - Plugin instance

/// Owns a loaded VST3 component/controller pair (`broices_plugin*`).
/// Create and destroy on the main thread.
public final class VSTPluginInstance {
    public let info: PluginInfo
    public let rawPointer: OpaquePointer
    public let parameters: [PluginParameter]
    public let parameterIndex: [UInt32: Int]

    public let hasAudioInput: Bool
    public let inputChannels: Int
    public let outputChannels: Int
    public let acceptsMidi: Bool
    public let isInstrument: Bool

    public init(info: PluginInfo) throws {
        var created: OpaquePointer?
        var message: String?
        // Plugin loading can touch AppKit (and must happen on the main thread for
        // the VST3 connection proxy). The app always calls this from the main thread.
        created = info.path.withCString { path in
            info.classUID.withCString { uid in
                broices_plugin_create(path, uid)
            }
        }
        if created == nil {
            if let cMessage = broices_last_error() {
                message = String(cString: cMessage)
            }
            throw BRoicesError.plugin(message?.isEmpty == false ? message! : "Gagal memuat \(info.name)")
        }
        guard let pointer = created else {
            throw BRoicesError.plugin("Gagal memuat \(info.name)")
        }
        self.info = info
        self.rawPointer = pointer
        self.hasAudioInput = broices_plugin_has_audio_input(pointer) != 0
        self.inputChannels = Int(broices_plugin_audio_input_channels(pointer))
        self.outputChannels = Int(broices_plugin_audio_output_channels(pointer))
        self.acceptsMidi = broices_plugin_accepts_midi(pointer) != 0
        self.isInstrument = broices_plugin_is_instrument(pointer) != 0

        var params: [PluginParameter] = []
        let count = Int(broices_plugin_param_count(pointer))
        var titleBuffer = [CChar](repeating: 0, count: 256)
        var unitsBuffer = [CChar](repeating: 0, count: 128)
        for index in 0..<max(0, count) {
            var id: UInt32 = 0
            var defaultValue: Double = 0
            var steps: Int32 = 0
            var flags: Int32 = 0
            titleBuffer[0] = 0
            unitsBuffer[0] = 0
            let ok = broices_plugin_param_info(pointer, Int32(index), &id,
                                               &titleBuffer, Int32(titleBuffer.count),
                                               &unitsBuffer, Int32(unitsBuffer.count),
                                               &defaultValue, &steps, &flags)
            guard ok != 0 else { continue }
            let title = String(cString: titleBuffer)
            params.append(PluginParameter(
                id: id,
                index: index,
                title: title.isEmpty ? "Parameter \(index + 1)" : title,
                units: String(cString: unitsBuffer),
                defaultValue: defaultValue,
                stepCount: Int(steps),
                flags: flags
            ))
        }
        self.parameters = params
        var lookup: [UInt32: Int] = [:]
        for (offset, param) in params.enumerated() { lookup[param.id] = offset }
        self.parameterIndex = lookup
    }

    public convenience init(path: String, classUID: String, name: String? = nil) throws {
        let url = URL(fileURLWithPath: path)
        let bundleName = url.deletingPathExtension().lastPathComponent
        let fallback = PluginInfo(
            id: "\(path)#\(classUID)", name: name ?? bundleName, vendor: "", version: "",
            category: "Effect", subCategories: [], path: path, classUID: classUID,
            bundleName: bundleName, isInstrument: false, isEffect: true
        )
        try self.init(info: fallback)
    }

    deinit {
        broices_plugin_destroy(rawPointer)
    }

    // MARK: Parameters

    public func parameterValue(id: UInt32) -> Double {
        broices_plugin_param_get(rawPointer, id)
    }

    public func parameterDisplay(id: UInt32, value: Double? = nil) -> String {
        var buffer = [CChar](repeating: 0, count: 128)
        let v = value ?? parameterValue(id: id)
        broices_plugin_param_format(rawPointer, id, v, &buffer, Int32(buffer.count))
        return String(cString: buffer)
    }

    /// Updates the controller's value without sending a change to the audio thread.
    public func setParameterLocal(id: UInt32, value: Double) {
        broices_plugin_param_set_local(rawPointer, id, value)
    }

    // MARK: State

    public func componentState() -> Data? {
        var size: Int32 = 0
        guard let pointer = broices_plugin_get_state(rawPointer, 0, &size) else { return nil }
        defer { broices_free(pointer) }
        guard size > 0 else { return nil }
        return Data(bytes: pointer, count: Int(size))
    }

    public func controllerState() -> Data? {
        var size: Int32 = 0
        guard let pointer = broices_plugin_get_state(rawPointer, 1, &size) else { return nil }
        defer { broices_free(pointer) }
        guard size > 0 else { return nil }
        return Data(bytes: pointer, count: Int(size))
    }

    @discardableResult
    public func restore(component: Data?, controller: Data?) -> Bool {
        var ok: Int32 = 0
        if let component {
            component.withUnsafeBytes { raw in
                let base = raw.bindMemory(to: UInt8.self).baseAddress
                if let controller {
                    controller.withUnsafeBytes { rawController in
                        let ctrl = rawController.bindMemory(to: UInt8.self).baseAddress
                        ok = broices_plugin_set_state(rawPointer, base, Int32(component.count),
                                                      ctrl, Int32(controller.count))
                    }
                } else {
                    ok = broices_plugin_set_state(rawPointer, base, Int32(component.count), nil, 0)
                }
            }
        } else if let controller {
            controller.withUnsafeBytes { rawController in
                let ctrl = rawController.bindMemory(to: UInt8.self).baseAddress
                ok = broices_plugin_set_state(rawPointer, nil, 0, ctrl, Int32(controller.count))
            }
        } else {
            ok = 1
        }
        return ok != 0
    }

    /// Asks the plugin which of its own parameters is the bypass switch, if any.
    public var bypassParameterID: UInt32? {
        parameters.first(where: { $0.isBypass })?.id
    }
}

// MARK: - Engine

/// Swift wrapper around the CoreAudio-input → VST3 → shared-memory engine.
public final class AudioEngineController {
    public let rawPointer: OpaquePointer

    public init() {
        rawPointer = broices_engine_create()
    }

    deinit {
        broices_engine_destroy(rawPointer)
    }

    // MARK: Transport

    @discardableResult
    public func start() -> Result<Void, BRoicesError> {
        if broices_engine_start(rawPointer) != 0 { return .success(()) }
        return .failure(.engine(errorMessage.isEmpty ? "Tidak dapat memulai penangkapan mikrofon" : errorMessage))
    }

    public func stop() {
        broices_engine_stop(rawPointer)
    }

    public var isRunning: Bool { broices_engine_is_running(rawPointer) != 0 }
    public var errorMessage: String { string(from: broices_engine_error(rawPointer)) }
    public var sampleRate: Double { broices_engine_sample_rate(rawPointer) }
    public var inputDeviceName: String { string(from: broices_engine_input_device_name(rawPointer)) }
    public var inputRunning: Bool { broices_engine_input_running(rawPointer) != 0 }

    public var inputDeviceUID: String {
        var buffer = [CChar](repeating: 0, count: 512)
        broices_engine_input_device_uid(rawPointer, &buffer, Int32(buffer.count))
        return String(cString: buffer)
    }

    /// Selects the capture device by CoreAudio UID; an empty string means the
    /// system default input. Restarts capture when already running.
    @discardableResult
    public func setInputDevice(uid: String) -> Result<Void, BRoicesError> {
        let ok = uid.withCString { broices_engine_set_input_device(rawPointer, $0) }
        if ok != 0 { return .success(()) }
        let message = string(from: broices_last_error())
        return .failure(.engine(message.isEmpty ? "Perangkat masukan tidak dapat dipilih" : message))
    }

    // MARK: Chain

    /// Installs the processing chain. Plugins are prepared lazily on first use.
    @discardableResult
    public func setChain(_ plugins: [VSTPluginInstance]) -> Bool {
        var pointers: [OpaquePointer?] = plugins.map { $0.rawPointer }
        let ok = broices_engine_set_chain(rawPointer, &pointers, Int32(pointers.count))
        let message = string(from: broices_last_error())
        lastChainMessage = message
        return ok != 0
    }

    public private(set) var lastChainMessage: String = ""

    public func setBypass(index: Int, bypassed: Bool) {
        broices_engine_set_bypass(rawPointer, Int32(index), bypassed ? 1 : 0)
    }

    public func setMasterGain(_ gain: Double) {
        broices_engine_set_master_gain(rawPointer, Float(max(0, min(2, gain))))
    }

    /// true = output stereo (L/R independent), false = mono (both channels carry the mono mix).
    public func setOutputMode(stereo: Bool) {
        broices_engine_set_output_mode(rawPointer, stereo ? 1 : 0)
    }

    // MARK: Headphone monitoring

    /// Plays the processed output on an output device (headphones/earphones).
    @discardableResult
    public func setMonitorEnabled(_ enabled: Bool) -> Result<Void, BRoicesError> {
        if broices_engine_set_monitor_enabled(rawPointer, enabled ? 1 : 0) != 0 {
            return .success(())
        }
        let message = string(from: broices_last_error())
        return .failure(.engine(message.isEmpty ? "Monitor headphone tidak dapat dimulai" : message))
    }

    public var monitorEnabled: Bool { broices_engine_monitor_enabled(rawPointer) != 0 }
    public var monitorRunning: Bool { broices_engine_monitor_running(rawPointer) != 0 }

    /// Selects the monitor output device by CoreAudio UID; empty means the
    /// system default output. Restarts the monitor when it is active.
    @discardableResult
    public func setMonitorDevice(uid: String) -> Result<Void, BRoicesError> {
        let ok = uid.withCString { broices_engine_set_monitor_device(rawPointer, $0) }
        if ok != 0 { return .success(()) }
        let message = string(from: broices_last_error())
        return .failure(.engine(message.isEmpty ? "Perangkat keluaran tidak dapat dipilih" : message))
    }

    public var monitorDeviceUID: String {
        var buffer = [CChar](repeating: 0, count: 512)
        broices_engine_monitor_device_uid(rawPointer, &buffer, Int32(buffer.count))
        return String(cString: buffer)
    }

    public var monitorError: String {
        string(from: broices_engine_monitor_error(rawPointer))
    }

    public func setParameter(plugin: VSTPluginInstance, id: UInt32, value: Double) {
        broices_engine_set_param(rawPointer, plugin.rawPointer, id, value)
    }

    // MARK: Metering

    public struct MeterReading: Equatable {
        public var peakLeft: Float
        public var peakRight: Float
        public var rmsLeft: Float
        public var rmsRight: Float

        public init(peakLeft: Float = 0, peakRight: Float = 0, rmsLeft: Float = 0, rmsRight: Float = 0) {
            self.peakLeft = peakLeft
            self.peakRight = peakRight
            self.rmsLeft = rmsLeft
            self.rmsRight = rmsRight
        }
    }

    public func meter() -> MeterReading {
        var reading = MeterReading()
        broices_engine_get_meter(rawPointer, &reading.peakLeft, &reading.peakRight,
                                 &reading.rmsLeft, &reading.rmsRight)
        return reading
    }

    public var cpuLoad: Double { broices_engine_cpu_load(rawPointer) }

    private func string(from pointer: UnsafePointer<CChar>?) -> String {
        guard let pointer else { return "" }
        return String(cString: pointer)
    }
}

// MARK: - Offline probe

public struct OfflineProbeResult: Equatable {
    public var producedAudio: Bool
    public var hasAudioInput: Bool
    public var peak: Double
    public var rms: Double
    public var message: String
}

/// Renders the plugin offline (no audio hardware). Used by `broices-cli probe`.
public enum OfflineProbe {
    public static func run(path: String, classUID: String, seconds: Double = 1.5,
                           sampleRate: Double = 48000) -> OfflineProbeResult {
        var hasInput: Int32 = 0
        var peak: Double = 0
        var rms: Double = 0
        let ok = path.withCString { cPath in
            classUID.withCString { cUID in
                broices_offline_probe(cPath, cUID, sampleRate, seconds, &hasInput, &peak, &rms)
            }
        }
        let message = broices_last_error().map { String(cString: $0) } ?? ""
        return OfflineProbeResult(producedAudio: ok != 0, hasAudioInput: hasInput != 0,
                                  peak: peak, rms: rms, message: message)
    }
}
