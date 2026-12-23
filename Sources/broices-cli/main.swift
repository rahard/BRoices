import BRoicesCore
import Foundation

// Command line companion for BRoices. Talks to the same BRoicesCore library as
// the app; never modifies the app's session.

let arguments = Array(CommandLine.arguments.dropFirst())

func printUsage() {
    print("""
    broices-cli — utilitas command-line BRoices

    Pemakaian:
      broices-cli scan [--json]
          Pindai plugin VST3 di folder standar dan tampilkan daftarnya.

      broices-cli probe <nama-plugin|path.vst3> [classUID] [--seconds N] [--json]
          Render plugin secara offline tanpa perangkat audio, lalu laporkan
          apakah plugin menghasilkan suara (peak/rms). Cocok untuk memeriksa
          plugin efek yang diam atau gagal dimuat.

      broices-cli devices
          Mulai engine sebentar, tampilkan perangkat masukan default CoreAudio
          dan status driver virtual BRoices.

      broices-cli help
          Tampilkan bantuan ini.
    """)
}

func fail(_ message: String) -> Never {
    FileHandle.standardError.write(Data((message + "\n").utf8))
    exit(1)
}

func formatSeconds(_ seconds: Double) -> String {
    let clamped = max(0, seconds)
    return String(format: "%.2f dtk", clamped)
}

let command = arguments.first ?? "help"
let rest = Array(arguments.dropFirst())

switch command {
case "help", "--help", "-h":
    printUsage()

case "scan":
    let asJSON = rest.contains("--json")
    do {
        let result = try PluginScanner.scan()
        if asJSON {
            let data = try JSONEncoder().encode(result)
            print(String(decoding: data, as: UTF8.self))
        } else {
            let sorted = result.plugins.sorted {
                $0.name.localizedCaseInsensitiveCompare($1.name) == .orderedAscending
            }
            let nameWidth = min(36, max(12, sorted.map(\.name.count).max() ?? 12))
            for plugin in sorted {
                let kind = plugin.isInstrument && plugin.isEffect ? "Instrumen+Efek"
                    : (plugin.isInstrument ? "Instrumen" : "Efek")
                let name = plugin.name.count > nameWidth
                    ? String(plugin.name.prefix(nameWidth - 1)) + "…"
                    : plugin.name
                let padded = name + String(repeating: " ", count: max(0, nameWidth - name.count))
                print("\(padded)  \(kind.padding(toLength: 15, withPad: " ", startingAt: 0)) \(plugin.path)")
            }
            print("")
            print("\(result.plugins.count) plugin (\(result.instrumentCount) instrumen, "
                  + "\(result.effectCount) efek), \(result.errors.count) gagal dimuat, "
                  + "\(result.durationMs) ms")
            for issue in result.errors {
                print("  ! \(URL(fileURLWithPath: issue.path).lastPathComponent): \(issue.message)")
            }
        }
    } catch {
        fail("Gagal memindai plugin: \(error.localizedDescription)")
    }

case "probe":
    var positional: [String] = []
    var seconds = 1.5
    var asJSON = false
    var index = 0
    while index < rest.count {
        let arg = rest[index]
        if arg == "--json" {
            asJSON = true
            index += 1
        } else if arg == "--seconds" || arg == "-s" {
            guard index + 1 < rest.count, let value = Double(rest[index + 1]), value > 0 else {
                fail("Nilai --seconds harus berupa angka positif")
            }
            seconds = value
            index += 2
        } else if arg.hasPrefix("--seconds=") {
            guard let value = Double(arg.dropFirst("--seconds=".count)), value > 0 else {
                fail("Nilai --seconds harus berupa angka positif")
            }
            seconds = value
            index += 1
        } else if arg.hasPrefix("-") {
            fail("Opsi tidak dikenal: \(arg)")
        } else {
            positional.append(arg)
            index += 1
        }
    }
    guard let target = positional.first else {
        fail("Pemakaian: broices-cli probe <nama-plugin|path.vst3> [classUID] [--seconds N] [--json]")
    }
    let explicitUID = positional.count > 1 ? positional[1] : nil

    // Resolve the target to a bundle path + class UID.
    var path = target
    var classUID = explicitUID ?? ""
    var resolved: PluginInfo?
    if FileManager.default.fileExists(atPath: target) {
        if explicitUID == nil {
            let scan = try? PluginScanner.scan()
            resolved = scan?.plugins.first { $0.path == target }
            if let info = resolved { classUID = info.classUID }
        }
    } else {
        let scan: ScanResult?
        if let cached = PluginScanner.loadCache() {
            scan = cached
        } else {
            scan = try? PluginScanner.scan()
        }
        guard let info = scan?.plugins.first(where: {
            $0.name.localizedCaseInsensitiveCompare(target) == .orderedSame
                || $0.id == target
                || $0.path == target
                || $0.classUID.caseInsensitiveCompare(target) == .orderedSame
        }) ?? scan?.plugins.first(where: { $0.name.localizedCaseInsensitiveContains(target) }) else {
            fail("Plugin '\(target)' tidak ditemukan. Jalankan 'broices-cli scan' untuk melihat daftar.")
        }
        resolved = info
        path = info.path
        if classUID.isEmpty { classUID = info.classUID }
    }
    guard !classUID.isEmpty else {
        fail("classUID untuk '\(target)' tidak diketahui. Berikan classUID sebagai argumen kedua.")
    }

    let started = Date()
    let result = OfflineProbe.run(path: path, classUID: classUID, seconds: seconds)
    let elapsed = Date().timeIntervalSince(started)
    if asJSON {
        let payload: [String: Any] = [
            "name": resolved?.name ?? URL(fileURLWithPath: path).deletingPathExtension().lastPathComponent,
            "path": path,
            "classUID": classUID,
            "seconds": seconds,
            "ok": result.producedAudio,
            "hasAudioInput": result.hasAudioInput,
            "peak": result.peak,
            "rms": result.rms,
            "message": result.message,
        ]
        if let data = try? JSONSerialization.data(withJSONObject: payload, options: [.sortedKeys]),
           let text = String(data: data, encoding: .utf8) {
            print(text)
        }
    } else {
        let name = resolved?.name ?? URL(fileURLWithPath: path).deletingPathExtension().lastPathComponent
        print("Plugin    : \(name)")
        print("Path      : \(path)")
        print("classUID  : \(classUID)")
        print("Input     : \(result.hasAudioInput ? "ya (efek)" : "tidak (instrumen/generator)")")
        print("Hasil     : \(result.producedAudio ? "menghasilkan audio" : "GAGAL")")
        print(String(format: "Peak/RMS  : %.5f / %.5f  (%.1f dBFS peak)",
                     result.peak, result.rms,
                     result.peak > 0.00001 ? 20 * log10(result.peak) : -120.0))
        print("Durasi    : \(formatSeconds(seconds)) (proses \(formatSeconds(elapsed)))")
        if !result.message.isEmpty { print("Pesan     : \(result.message)") }
    }
    exit(result.producedAudio ? 0 : 1)

case "devices":
    let engine = AudioEngineController()
    switch engine.start() {
    case .success:
        print("Status    : penangkapan aktif")
        print("Mikrofon  : \(engine.inputDeviceName.isEmpty ? "(tidak diketahui)" : engine.inputDeviceName)")
        print("Sample    : \(Int(engine.sampleRate)) Hz")
        print("CPU       : \(String(format: "%.1f%%", engine.cpuLoad * 100))")
        engine.stop()
    case .failure(let error):
        fail("Gagal memulai penangkapan mikrofon: \(error.localizedDescription)")
    }
    print("")
    print("Perangkat masukan (CoreAudio):")
    let defaultID = AudioDeviceCatalog.defaultInputDeviceID()
    for device in AudioDeviceCatalog.inputDevices() {
        let isDefault = AudioDeviceCatalog.deviceUID(defaultID) == device.uid
        print("  \(isDefault ? "*" : " ") \(device.name)  [\(device.detail)]")
        print("      UID: \(device.uid)")
    }
    if !DriverStatus.isInstalled {
        print("")
        print("Driver virtual BRoices belum terpasang di \(DriverStatus.installedDriverPath).")
        print("Jalankan: sudo scripts/install-driver.sh")
    } else if !DriverStatus.isDevicePresent {
        print("")
        print("Driver terpasang, tetapi perangkat \"BRoices\" belum terdaftar.")
        print("Coba: sudo killall coreaudiod")
    } else {
        print("")
        print("Perangkat virtual \"BRoices\" terdeteksi sebagai input audio.")
    }

default:
    FileHandle.standardError.write(Data("Perintah tidak dikenal: \(command)\n\n".utf8))
    printUsage()
    exit(2)
}
