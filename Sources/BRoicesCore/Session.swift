import Foundation

/// One rack slot as stored on disk.
public struct SessionSlot: Codable, Equatable, Identifiable {
    public var id: String
    public var path: String
    public var classUID: String
    public var name: String
    public var vendor: String
    public var version: String
    public var category: String
    public var isInstrument: Bool
    public var isEffect: Bool
    public var bypassed: Bool
    /// Base64 encoded VST3 component state.
    public var componentState: String?
    /// Base64 encoded VST3 controller state.
    public var controllerState: String?
    /// Normalized parameter values, kept as a fallback for plugins whose
    /// controller state does not round-trip every parameter.
    public var parameters: [String: Double]?

    public init(id: String, path: String, classUID: String, name: String, vendor: String = "",
                version: String = "", category: String = "Effect", isInstrument: Bool = false,
                isEffect: Bool = true, bypassed: Bool = false, componentState: String? = nil,
                controllerState: String? = nil, parameters: [String: Double]? = nil) {
        self.id = id
        self.path = path
        self.classUID = classUID
        self.name = name
        self.vendor = vendor
        self.version = version
        self.category = category
        self.isInstrument = isInstrument
        self.isEffect = isEffect
        self.bypassed = bypassed
        self.componentState = componentState
        self.controllerState = controllerState
        self.parameters = parameters
    }

    public var pluginInfo: PluginInfo {
        PluginInfo(id: id, name: name, vendor: vendor, version: version, category: category,
                   subCategories: [], path: path, classUID: classUID,
                   bundleName: URL(fileURLWithPath: path).deletingPathExtension().lastPathComponent,
                   isInstrument: isInstrument, isEffect: isEffect)
    }
}

/// The whole rack + microphone choice, stored as JSON in Application Support.
public struct SessionFile: Codable, Equatable {
    public static let currentVersion = 4

    public var version: Int
    public var chain: [SessionSlot]
    public var masterGain: Double
    /// CoreAudio UID of the capture device; nil or empty means system default.
    public var inputDeviceUID: String?
    /// Human-readable device name recorded when the session was saved.
    public var inputDeviceName: String?
    /// true = stereo output (L/R independent), false = mono output.
    public var stereoOutput: Bool
    /// true = processed output is monitored on an output device (headphones).
    public var monitorEnabled: Bool
    /// CoreAudio UID of the monitor output device; nil or empty means system default.
    public var monitorDeviceUID: String?

    public init(version: Int = SessionFile.currentVersion, chain: [SessionSlot] = [],
                masterGain: Double = 0.8, inputDeviceUID: String? = nil,
                inputDeviceName: String? = nil, stereoOutput: Bool = true,
                monitorEnabled: Bool = false, monitorDeviceUID: String? = nil) {
        self.version = version
        self.chain = chain
        self.masterGain = masterGain
        self.inputDeviceUID = inputDeviceUID
        self.inputDeviceName = inputDeviceName
        self.stereoOutput = stereoOutput
        self.monitorEnabled = monitorEnabled
        self.monitorDeviceUID = monitorDeviceUID
    }

    enum CodingKeys: String, CodingKey {
        case version, chain, masterGain, inputDeviceUID, inputDeviceName, stereoOutput
        case monitorEnabled, monitorDeviceUID
    }

    public init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        version = try c.decodeIfPresent(Int.self, forKey: .version) ?? 1
        chain = try c.decodeIfPresent([SessionSlot].self, forKey: .chain) ?? []
        masterGain = try c.decodeIfPresent(Double.self, forKey: .masterGain) ?? 0.8
        inputDeviceUID = try c.decodeIfPresent(String.self, forKey: .inputDeviceUID)
        inputDeviceName = try c.decodeIfPresent(String.self, forKey: .inputDeviceName)
        stereoOutput = try c.decodeIfPresent(Bool.self, forKey: .stereoOutput) ?? true
        monitorEnabled = try c.decodeIfPresent(Bool.self, forKey: .monitorEnabled) ?? false
        monitorDeviceUID = try c.decodeIfPresent(String.self, forKey: .monitorDeviceUID)
    }

    public func encoded() throws -> Data {
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.prettyPrinted, .sortedKeys]
        return try encoder.encode(self)
    }

    public static func decoded(from data: Data) throws -> SessionFile {
        try JSONDecoder().decode(SessionFile.self, from: data)
    }
}

public enum SessionStore {
    public static func load(from url: URL = BRoicesPaths.sessionURL) -> SessionFile? {
        guard let data = try? Data(contentsOf: url) else { return nil }
        return try? SessionFile.decoded(from: data)
    }

    @discardableResult
    public static func save(_ session: SessionFile, to url: URL = BRoicesPaths.sessionURL) -> Bool {
        do {
            try FileManager.default.createDirectory(at: url.deletingLastPathComponent(),
                                                    withIntermediateDirectories: true)
            try session.encoded().write(to: url, options: .atomic)
            return true
        } catch {
            return false
        }
    }
}

// MARK: - Base64 state helpers

public extension Data {
    var base64String: String { base64EncodedString() }

    init?(base64: String?) {
        guard let base64, !base64.isEmpty, let data = Data(base64Encoded: base64) else { return nil }
        self = data
    }
}
