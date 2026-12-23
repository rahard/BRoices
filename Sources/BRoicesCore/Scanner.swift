import CVST3
import Foundation

// MARK: - Paths

public enum BRoicesPaths {
    /// Directory for session + scan cache. `BROICES_DATA_DIR` redirects it
    /// (handy for tests so they never touch the real session).
    public static var supportDirectory: URL {
        if let override = ProcessInfo.processInfo.environment["BROICES_DATA_DIR"], !override.isEmpty {
            return URL(fileURLWithPath: override, isDirectory: true)
        }
        let base = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask).first
            ?? URL(fileURLWithPath: NSHomeDirectory()).appendingPathComponent("Library/Application Support")
        return base.appendingPathComponent("BRoices", isDirectory: true)
    }

    public static var sessionURL: URL { supportDirectory.appendingPathComponent("session.json") }
    public static var scanCacheURL: URL { supportDirectory.appendingPathComponent("plugin-scan.json") }

    public static func ensureSupportDirectory() {
        try? FileManager.default.createDirectory(at: supportDirectory, withIntermediateDirectories: true)
    }
}

// MARK: - Scanner

public enum PluginScanner {
    public static func decode(_ data: Data) throws -> ScanResult {
        do {
            return try JSONDecoder().decode(ScanResult.self, from: data)
        } catch {
            throw BRoicesError.scan("Cache plugin tidak dapat dibaca: \(error.localizedDescription)")
        }
    }

    /// Scans plugins inside the current process. A crash in a third-party plugin
    /// takes this process down, so the app normally uses `scan()` instead.
    public static func scanInProcess() throws -> ScanResult {
        guard let pointer = broices_scan_plugins_json() else {
            throw BRoicesError.scan("Pemindaian plugin gagal dimulai")
        }
        defer { broices_free(UnsafeMutableRawPointer(pointer)) }
        let data = Data(String(cString: pointer).utf8)
        return try decode(data)
    }

    /// Finds the `broices-scan` helper next to the running executable
    /// (or wherever `BROICES_SCAN_HELPER` points).
    public static func locateHelper() -> URL? {
        let fm = FileManager.default
        let env = ProcessInfo.processInfo.environment
        if let custom = env["BROICES_SCAN_HELPER"], fm.isExecutableFile(atPath: custom) {
            return URL(fileURLWithPath: custom)
        }
        var candidates: [URL] = []
        if let executable = Bundle.main.executableURL {
            candidates.append(executable.deletingLastPathComponent().appendingPathComponent("broices-scan"))
        }
        if let argv0 = CommandLine.arguments.first {
            let resolved = URL(fileURLWithPath: argv0).resolvingSymlinksInPath()
            candidates.append(resolved.deletingLastPathComponent().appendingPathComponent("broices-scan"))
        }
        if let resolved = Bundle.main.executableURL?.resolvingSymlinksInPath() {
            candidates.append(resolved.deletingLastPathComponent().appendingPathComponent("broices-scan"))
        }
        return candidates.first { fm.isExecutableFile(atPath: $0.path) }
    }

    /// Runs the helper in a separate process. Throws on crash, timeout or bad output.
    public static func scanUsingHelper(_ helper: URL, timeout: TimeInterval = 180) throws -> ScanResult {
        let fm = FileManager.default
        let tempDirectory = fm.temporaryDirectory.appendingPathComponent("broices-scan-\(UUID().uuidString)",
                                                                         isDirectory: true)
        try? fm.createDirectory(at: tempDirectory, withIntermediateDirectories: true)
        defer { try? fm.removeItem(at: tempDirectory) }
        let outputURL = tempDirectory.appendingPathComponent("result.json")

        let process = Process()
        process.executableURL = helper
        process.arguments = [outputURL.path]
        process.standardOutput = FileHandle.nullDevice
        process.standardError = FileHandle.nullDevice
        do {
            try process.run()
        } catch {
            throw BRoicesError.scan("Tidak dapat menjalankan pemindai: \(error.localizedDescription)")
        }

        let finished = DispatchSemaphore(value: 0)
        process.terminationHandler = { _ in finished.signal() }
        if finished.wait(timeout: .now() + timeout) == .timedOut {
            process.terminate()
            _ = finished.wait(timeout: .now() + 3)
            throw BRoicesError.scan("Pemindaian plugin melebihi batas waktu")
        }
        guard process.terminationReason == .exit, process.terminationStatus == 0 else {
            throw BRoicesError.scan("Pemindai berhenti tidak normal (kode \(process.terminationStatus)). "
                                       + "Salah satu plugin mungkin crash saat dimuat.")
        }
        guard let data = try? Data(contentsOf: outputURL) else {
            throw BRoicesError.scan("Pemindai tidak menghasilkan data")
        }
        return try decode(data)
    }

    /// Preferred scan: helper process when available, in-process fallback.
    public static func scan() throws -> ScanResult {
        if let helper = locateHelper() {
            return try scanUsingHelper(helper)
        }
        return try scanInProcess()
    }

    public static func loadCache(from url: URL = BRoicesPaths.scanCacheURL) -> ScanResult? {
        guard let data = try? Data(contentsOf: url) else { return nil }
        return try? decode(data)
    }

    public static func saveCache(_ result: ScanResult, to url: URL = BRoicesPaths.scanCacheURL) {
        do {
            try FileManager.default.createDirectory(at: url.deletingLastPathComponent(),
                                                    withIntermediateDirectories: true)
            let encoder = JSONEncoder()
            encoder.outputFormatting = [.sortedKeys]
            let data = try encoder.encode(result)
            try data.write(to: url, options: .atomic)
        } catch {
            // Cache is best-effort; failing to persist it must never break the app.
        }
    }
}
