// swift-tools-version: 6.2
// SPDX-License-Identifier: GPL-2.0-or-later
// The Swift code of the Mac app. No package from outside: add none without a decision record.
import PackageDescription

// An async method starts on the actor of its caller, so DaemonClient sees two requests of one view in their order.
let settings: [SwiftSetting] = [.enableUpcomingFeature("NonisolatedNonsendingByDefault")]

var targets: [Target] = [
    .target(name: "NtfsmacClient", swiftSettings: settings),
    .target(name: "NtfsmacModel", dependencies: ["NtfsmacClient"], swiftSettings: settings),
    .testTarget(name: "NtfsmacClientTests", dependencies: ["NtfsmacClient"], swiftSettings: settings),
    .testTarget(name: "NtfsmacModelTests", dependencies: ["NtfsmacModel"], swiftSettings: settings),
]

// The program needs the sentences of the C library ntfsmac_cli, so only app/build-app.sh builds it: it names the
// build directory of CMake here. `swift test` needs no C library.
if let build = Context.environment["NTFSMAC_BUILD_DIR"] {
    targets += [
        .systemLibrary(name: "CNtfsmacTexts"),
        .executableTarget(
            name: "NtfsmacApp", dependencies: ["NtfsmacClient", "NtfsmacModel", "CNtfsmacTexts"],
            swiftSettings: settings,
            linkerSettings: [.unsafeFlags(["cli/libntfsmac_cli.a", "daemon/libntfsmac_daemon.a", "common/libntfsmac_common.a"].map { "\(build)/src/\($0)" })]),
    ]
}

let package = Package(
    name: "ntfs-macos-app",
    platforms: [.macOS("27.0")],
    products: [.library(name: "NtfsmacClient", targets: ["NtfsmacClient"])],
    targets: targets
)
