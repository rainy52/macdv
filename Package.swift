// swift-tools-version: 5.9
import PackageDescription

let cWarningFlags: [String] = [
    "-Wall",
    "-Wextra",
    "-Werror",
    "-Wshadow",
    "-Wstrict-prototypes",
    "-Wmissing-prototypes",
]

let package = Package(
    name: "MacDV",
    platforms: [
        .macOS(.v13),
    ],
    products: [
        .library(
            name: "CDVCore",
            type: .static,
            targets: ["CDVCore"]
        ),
        .executable(
            name: "macdv-cli",
            targets: ["macdv-cli"]
        ),
    ],
    targets: [
        .target(
            name: "CDVCore",
            path: "Sources/CDVCore",
            publicHeadersPath: "include",
            cSettings: [
                .unsafeFlags(cWarningFlags),
            ],
            linkerSettings: [
                .linkedFramework("IOKit"),
                .linkedFramework("CoreFoundation"),
            ]
        ),
        .executableTarget(
            name: "macdv-cli",
            dependencies: ["CDVCore"],
            path: "Sources/macdv-cli",
            cSettings: [
                .unsafeFlags(cWarningFlags),
            ]
        ),
        .testTarget(
            name: "CDVCoreTests",
            dependencies: ["CDVCore"],
            path: "Tests/CDVCoreTests"
        ),
    ],
    cLanguageStandard: .c11
)
