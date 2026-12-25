import CoreAudio
import Foundation

// MARK: - Input device model

/// One CoreAudio device that can capture audio (microphone, interface, webcam…).
public struct AudioInputDevice: Identifiable, Hashable {
    /// CoreAudio device UID (stable across launches).
    public let uid: String
    public let name: String
    public let inputChannels: Int
    public let sampleRate: Double
    public let isDefault: Bool

    public var id: String { uid }

    public init(uid: String, name: String, inputChannels: Int, sampleRate: Double, isDefault: Bool) {
        self.uid = uid
        self.name = name
        self.inputChannels = inputChannels
        self.sampleRate = sampleRate
        self.isDefault = isDefault
    }

    /// "2 ch · 48 kHz", used under the device name.
    public var detail: String {
        var parts = ["\(inputChannels) ch"]
        if sampleRate > 0 { parts.append("\(Int(sampleRate.rounded())) Hz") }
        if isDefault { parts.append("default") }
        return parts.joined(separator: " · ")
    }
}

// MARK: - Output device model

/// One CoreAudio device that can play audio (headphones, earphones, speakers…).
public struct AudioOutputDevice: Identifiable, Hashable {
    public let uid: String
    public let name: String
    public let outputChannels: Int
    public let sampleRate: Double
    public let isDefault: Bool

    public var id: String { uid }

    public init(uid: String, name: String, outputChannels: Int, sampleRate: Double, isDefault: Bool) {
        self.uid = uid
        self.name = name
        self.outputChannels = outputChannels
        self.sampleRate = sampleRate
        self.isDefault = isDefault
    }

    public var detail: String {
        var parts = ["\(outputChannels) ch"]
        if sampleRate > 0 { parts.append("\(Int(sampleRate.rounded())) Hz") }
        if isDefault { parts.append("default") }
        return parts.joined(separator: " · ")
    }
}

// MARK: - CoreAudio helpers

/// Thin wrappers over the HAL property API used by the app and the CLI.
public enum AudioDeviceCatalog {
    public static let systemObject = AudioObjectID(kAudioObjectSystemObject)

    public static func allDeviceIDs() -> [AudioDeviceID] {
        var address = AudioObjectPropertyAddress(
            mSelector: kAudioHardwarePropertyDevices,
            mScope: kAudioObjectPropertyScopeGlobal,
            mElement: kAudioObjectPropertyElementMain
        )
        var size: UInt32 = 0
        guard AudioObjectGetPropertyDataSize(systemObject, &address, 0, nil, &size) == noErr,
              size > 0 else { return [] }
        var devices = [AudioDeviceID](repeating: 0, count: Int(size) / MemoryLayout<AudioDeviceID>.size)
        guard AudioObjectGetPropertyData(systemObject, &address, 0, nil, &size, &devices) == noErr else {
            return []
        }
        return devices
    }

    public static func defaultInputDeviceID() -> AudioDeviceID {
        var address = AudioObjectPropertyAddress(
            mSelector: kAudioHardwarePropertyDefaultInputDevice,
            mScope: kAudioObjectPropertyScopeGlobal,
            mElement: kAudioObjectPropertyElementMain
        )
        var device = AudioDeviceID(kAudioObjectUnknown)
        var size = UInt32(MemoryLayout<AudioDeviceID>.size)
        guard AudioObjectGetPropertyData(systemObject, &address, 0, nil, &size, &device) == noErr else {
            return AudioDeviceID(kAudioObjectUnknown)
        }
        return device
    }

    public static func defaultOutputDeviceID() -> AudioDeviceID {
        var address = AudioObjectPropertyAddress(
            mSelector: kAudioHardwarePropertyDefaultOutputDevice,
            mScope: kAudioObjectPropertyScopeGlobal,
            mElement: kAudioObjectPropertyElementMain
        )
        var device = AudioDeviceID(kAudioObjectUnknown)
        var size = UInt32(MemoryLayout<AudioDeviceID>.size)
        guard AudioObjectGetPropertyData(systemObject, &address, 0, nil, &size, &device) == noErr else {
            return AudioDeviceID(kAudioObjectUnknown)
        }
        return device
    }

    public static func outputChannelCount(_ device: AudioDeviceID) -> Int {
        var address = AudioObjectPropertyAddress(
            mSelector: kAudioDevicePropertyStreamConfiguration,
            mScope: kAudioObjectPropertyScopeOutput,
            mElement: kAudioObjectPropertyElementMain
        )
        var size: UInt32 = 0
        guard AudioObjectGetPropertyDataSize(device, &address, 0, nil, &size) == noErr, size > 0 else {
            return 0
        }
        let raw = UnsafeMutableRawPointer.allocate(
            byteCount: Int(size),
            alignment: MemoryLayout<AudioBufferList>.alignment
        )
        defer { raw.deallocate() }
        guard AudioObjectGetPropertyData(device, &address, 0, nil, &size, raw) == noErr else { return 0 }
        let list = UnsafeMutableAudioBufferListPointer(raw.assumingMemoryBound(to: AudioBufferList.self))
        return list.reduce(0) { $0 + Int($1.mNumberChannels) }
    }

    public static func deviceUID(_ device: AudioDeviceID) -> String? {
        var address = AudioObjectPropertyAddress(
            mSelector: kAudioDevicePropertyDeviceUID,
            mScope: kAudioObjectPropertyScopeGlobal,
            mElement: kAudioObjectPropertyElementMain
        )
        var value: Unmanaged<CFString>?
        var size = UInt32(MemoryLayout<Unmanaged<CFString>?>.size)
        guard AudioObjectGetPropertyData(device, &address, 0, nil, &size, &value) == noErr,
              let value else { return nil }
        return value.takeRetainedValue() as String
    }

    public static func deviceName(_ device: AudioDeviceID) -> String? {
        var address = AudioObjectPropertyAddress(
            mSelector: kAudioObjectPropertyName,
            mScope: kAudioObjectPropertyScopeGlobal,
            mElement: kAudioObjectPropertyElementMain
        )
        var value: Unmanaged<CFString>?
        var size = UInt32(MemoryLayout<Unmanaged<CFString>?>.size)
        guard AudioObjectGetPropertyData(device, &address, 0, nil, &size, &value) == noErr,
              let value else { return nil }
        return value.takeRetainedValue() as String
    }

    public static func inputChannelCount(_ device: AudioDeviceID) -> Int {
        var address = AudioObjectPropertyAddress(
            mSelector: kAudioDevicePropertyStreamConfiguration,
            mScope: kAudioObjectPropertyScopeInput,
            mElement: kAudioObjectPropertyElementMain
        )
        var size: UInt32 = 0
        guard AudioObjectGetPropertyDataSize(device, &address, 0, nil, &size) == noErr, size > 0 else {
            return 0
        }
        let raw = UnsafeMutableRawPointer.allocate(
            byteCount: Int(size),
            alignment: MemoryLayout<AudioBufferList>.alignment
        )
        defer { raw.deallocate() }
        guard AudioObjectGetPropertyData(device, &address, 0, nil, &size, raw) == noErr else { return 0 }
        let list = UnsafeMutableAudioBufferListPointer(raw.assumingMemoryBound(to: AudioBufferList.self))
        return list.reduce(0) { $0 + Int($1.mNumberChannels) }
    }

    public static func nominalSampleRate(_ device: AudioDeviceID) -> Double {
        var address = AudioObjectPropertyAddress(
            mSelector: kAudioDevicePropertyNominalSampleRate,
            mScope: kAudioObjectPropertyScopeGlobal,
            mElement: kAudioObjectPropertyElementMain
        )
        var rate: Float64 = 0
        var size = UInt32(MemoryLayout<Float64>.size)
        guard AudioObjectGetPropertyData(device, &address, 0, nil, &size, &rate) == noErr else { return 0 }
        return rate
    }

    /// Every capture-capable device, default first then alphabetical.
    /// `excludingUIDs` hides devices such as BRoices' own virtual input (which
    /// would otherwise create a feedback loop when selected as microphone).
    public static func inputDevices(excludingUIDs: Set<String> = []) -> [AudioInputDevice] {
        let defaultID = defaultInputDeviceID()
        var result: [AudioInputDevice] = []
        for id in allDeviceIDs() {
            let channels = inputChannelCount(id)
            guard channels > 0 else { continue }
            guard let uid = deviceUID(id), !uid.isEmpty, !excludingUIDs.contains(uid) else { continue }
            result.append(AudioInputDevice(
                uid: uid,
                name: deviceName(id) ?? uid,
                inputChannels: channels,
                sampleRate: nominalSampleRate(id),
                isDefault: id == defaultID
            ))
        }
        return result.sorted { lhs, rhs in
            if lhs.isDefault != rhs.isDefault { return lhs.isDefault }
            return lhs.name.localizedCaseInsensitiveCompare(rhs.name) == .orderedAscending
        }
    }

    /// Every playback-capable device, default first then alphabetical.
    /// `excludingUIDs` hides BRoices' virtual device (monitoring it would loop
    /// the processed audio back into the virtual microphone).
    public static func outputDevices(excludingUIDs: Set<String> = []) -> [AudioOutputDevice] {
        let defaultID = defaultOutputDeviceID()
        var result: [AudioOutputDevice] = []
        for id in allDeviceIDs() {
            let channels = outputChannelCount(id)
            guard channels > 0 else { continue }
            guard let uid = deviceUID(id), !uid.isEmpty, !excludingUIDs.contains(uid) else { continue }
            result.append(AudioOutputDevice(
                uid: uid,
                name: deviceName(id) ?? uid,
                outputChannels: channels,
                sampleRate: nominalSampleRate(id),
                isDefault: id == defaultID
            ))
        }
        return result.sorted { lhs, rhs in
            if lhs.isDefault != rhs.isDefault { return lhs.isDefault }
            return lhs.name.localizedCaseInsensitiveCompare(rhs.name) == .orderedAscending
        }
    }

    /// Resolves a UID to a device ID using the HAL translation service.
    public static func deviceID(forUID uid: String) -> AudioDeviceID? {
        var address = AudioObjectPropertyAddress(
            mSelector: kAudioHardwarePropertyTranslateUIDToDevice,
            mScope: kAudioObjectPropertyScopeGlobal,
            mElement: kAudioObjectPropertyElementMain
        )
        let string = uid as CFString
        var device = AudioDeviceID(kAudioObjectUnknown)
        var size = UInt32(MemoryLayout<AudioDeviceID>.size)
        let status = withUnsafePointer(to: string) { pointer in
            AudioObjectGetPropertyData(systemObject, &address, UInt32(MemoryLayout<CFString>.size),
                                       pointer, &size, &device)
        }
        guard status == noErr, device != AudioDeviceID(kAudioObjectUnknown) else { return nil }
        return device
    }
}
