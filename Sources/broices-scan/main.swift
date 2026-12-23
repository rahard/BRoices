import CVST3
import Foundation

// Headless helper: scans the standard VST3 folders in an isolated process and
// writes the resulting JSON document. Keeps crashes inside third-party plugins
// away from the app.
let arguments = CommandLine.arguments
let outputPath: String? = arguments.count > 1 ? arguments[1] : nil

guard let pointer = broices_scan_plugins_json() else {
    FileHandle.standardError.write(Data("broices-scan: failed to scan plugins\n".utf8))
    exit(1)
}
defer { broices_free(UnsafeMutableRawPointer(pointer)) }

let json = String(cString: pointer)
if let outputPath {
    do {
        try json.write(toFile: outputPath, atomically: true, encoding: .utf8)
    } catch {
        FileHandle.standardError.write(Data("broices-scan: \(error.localizedDescription)\n".utf8))
        exit(1)
    }
} else {
    print(json)
}
