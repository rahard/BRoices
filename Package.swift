// swift-tools-version:5.9
import PackageDescription

let package = Package(
    name: "BRoices",
    // macOS 13 keeps the SwiftUI surface to APIs that build with the Command
    // Line Tools toolchain (whose SwiftUIMacros plugin is missing; the app
    // therefore avoids @State and uses @StateObject wrappers instead).
    platforms: [.macOS(.v13)],
    products: [
        .executable(name: "BRoices", targets: ["BRoices"]),
        .executable(name: "broices-scan", targets: ["broices-scan"]),
        .executable(name: "broices-cli", targets: ["broices-cli"]),
        .library(name: "BRoicesCore", targets: ["BRoicesCore"]),
    ],
    targets: [
        // Subset of the official Steinberg VST 3 SDK (3.8.1) used for hosting.
        .target(
            name: "VST3SDK",
            path: "Sources/VST3SDK",
            publicHeadersPath: "include",
            cxxSettings: [
                .headerSearchPath("."),
                .unsafeFlags([
                    "-std=c++17",
                    "-fobjc-arc",
                    "-Wno-deprecated-declarations",
                    "-Wno-unused-parameter",
                    "-Wno-unused-variable",
                    "-Wno-deprecated-builtins",
                ]),
            ],
            linkerSettings: [
                .linkedFramework("Cocoa"),
                .linkedFramework("CoreFoundation"),
            ]
        ),
        .target(
            name: "CVST3",
            dependencies: ["VST3SDK"],
            path: "Sources/CVST3",
            publicHeadersPath: "include",
            cxxSettings: [
                .headerSearchPath("../VST3SDK"),
                .unsafeFlags([
                    "-std=c++17",
                    "-fobjc-arc",
                    "-Wno-deprecated-declarations",
                    "-Wno-unused-parameter",
                    "-Wno-unused-variable",
                ]),
            ],
            linkerSettings: [
                .linkedFramework("Cocoa"),
                .linkedFramework("AVFoundation"),
                .linkedFramework("AudioToolbox"),
                .linkedFramework("CoreAudio"),
                .linkedFramework("CoreFoundation"),
                .linkedFramework("CoreMedia"),
            ]
        ),
        .target(
            name: "BRoicesCore",
            dependencies: ["CVST3"],
            path: "Sources/BRoicesCore"
        ),
        .executableTarget(
            name: "BRoices",
            dependencies: ["BRoicesCore", "CVST3"],
            path: "Sources/BRoices"
        ),
        .executableTarget(
            name: "broices-scan",
            dependencies: ["CVST3"],
            path: "Sources/broices-scan"
        ),
        .executableTarget(
            name: "broices-cli",
            dependencies: ["BRoicesCore", "CVST3"],
            path: "Sources/broices-cli"
        ),
    ],
    cxxLanguageStandard: .cxx17
)
