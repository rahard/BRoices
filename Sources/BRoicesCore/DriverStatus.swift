import CoreAudio
import Foundation

/// Knowledge about the BRoices HAL driver bundle that makes the processed
/// audio show up as a virtual input device in other apps.
public enum DriverStatus {
    /// Where coreaudiod loads third-party HAL plug-ins from.
    public static let installDirectory = "/Library/Audio/Plug-Ins/HAL"
    public static let driverName = "BRoices.driver"
    public static let installedDriverPath = installDirectory + "/" + driverName
    /// CoreAudio device UID exposed by the driver (`kDevice_UID` in BRoicesDriver.c).
    public static let deviceUID = "com.brahard.BRoices.Device"
    public static let deviceName = "BRoices"

    /// True when the driver bundle sits in the HAL folder with its executable.
    public static var isInstalled: Bool {
        let executable = installedDriverPath + "/Contents/MacOS/BRoicesDriver"
        return FileManager.default.isExecutableFile(atPath: executable)
    }

    /// True when coreaudiod currently exposes the BRoices virtual input device.
    public static var isDevicePresent: Bool {
        for id in AudioDeviceCatalog.allDeviceIDs() {
            if AudioDeviceCatalog.deviceUID(id) == deviceUID { return true }
            if AudioDeviceCatalog.deviceName(id) == deviceName { return true }
        }
        return false
    }

    /// Source driver inside the app bundle (`Contents/Resources/BRoices.driver`).
    public static var bundledDriverURL: URL? {
        var candidates: [URL] = []
        if let resources = Bundle.main.resourceURL {
            candidates.append(resources.appendingPathComponent(driverName))
        }
        if let executable = Bundle.main.executableURL {
            let contents = executable.deletingLastPathComponent().deletingLastPathComponent()
            candidates.append(contents.appendingPathComponent("Resources").appendingPathComponent(driverName))
        }
        let cwd = URL(fileURLWithPath: FileManager.default.currentDirectoryPath)
        candidates.append(cwd.appendingPathComponent("Driver/BRoices.driver"))
        candidates.append(cwd.appendingPathComponent("build/BRoices.app/Contents/Resources").appendingPathComponent(driverName))
        return candidates.first {
            FileManager.default.isExecutableFile(atPath: $0.appendingPathComponent("Contents/MacOS/BRoicesDriver").path)
        }
    }

    /// The shell snippet that installs the driver and restarts coreaudiod.
    /// Quote-safe for paths without single quotes (bundle paths never have them).
    public static func installCommand(source: String) -> String {
        let src = source.replacingOccurrences(of: "'", with: "'\\''")
        let dest = installedDriverPath.replacingOccurrences(of: "'", with: "'\\''")
        return """
        set -e
        mkdir -p '\(installDirectory)'
        chmod 755 '\(installDirectory)'
        rm -rf '\(dest)'
        cp -R '\(src)' '\(dest)'
        chown -R root:wheel '\(dest)'
        find '\(dest)' -type d -exec chmod 755 {} +
        find '\(dest)' -type f -exec chmod 644 {} +
        chmod 755 '\(dest)/Contents/MacOS/BRoicesDriver'
        launchctl kickstart -k system/com.apple.audio.coreaudiod || killall coreaudiod || true
        """
    }
}
